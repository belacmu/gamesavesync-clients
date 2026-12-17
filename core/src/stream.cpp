#include "gss/stream.hpp"

#include "gss/sha256.hpp"
#include "gss/transform.hpp"
#include "gss/util.hpp"

#include <algorithm>
#include <functional>

namespace gss
{
    bool can_stream(Codec *codec, bool needDeflate)
    {
        if (!codec) { return false; }
        const ByteSink discard = [](const char *, size_t) { return true; };
        if (!codec->inflate_stream(discard)) { return false; }
        return !needDeflate || codec->deflate_stream(discard) != nullptr;
    }

    bool pack_bundle(FileAccess &files, Codec &codec, const std::string &root, const std::map<std::string, std::string> &expected,
                     std::string &compressed, std::string &error)
    {
        compressed.clear();
        std::unique_ptr<ByteStream> deflater = codec.deflate_stream([&compressed](const char *data, size_t size) { compressed.append(data, size); return true; });
        if (!deflater) { error = "this device cannot compress"; return false; }
        char buffer[8192];
        for (const auto &[path, hash] : expected)
        {
            std::unique_ptr<FileReader> reader = files.begin_read(root, path);
            std::string whole;   // only used when the platform cannot read in pieces
            uint64_t size = 0;
            size_t wholePos = 0;
            if (reader) { size = reader->size(); }
            else
            {
                if (!files.read(root, path, whole)) { error = "could not read " + path; return false; }
                size = whole.size();
            }
            const std::string header = path + "\n" + std::to_string(size) + "\n";
            if (!deflater->write(header.data(), header.size())) { error = "could not compress " + path; return false; }
            Sha256 sum;
            uint64_t seen = 0;
            for (;;)
            {
                size_t got = 0;
                const char *piece = buffer;
                if (reader) { got = reader->read(buffer, sizeof(buffer)); }
                else { got = std::min(sizeof(buffer), whole.size() - wholePos); piece = whole.data() + wholePos; wholePos += got; }
                if (got == 0) { break; }
                sum.update(piece, got);
                seen += got;
                if (!deflater->write(piece, got)) { error = "could not compress " + path; return false; }
            }
            if (seen != size || sum.hex() != hash) { error = path + " changed while syncing; run the sync again"; return false; }
        }
        if (!deflater->finish()) { error = "could not finish compressing"; return false; }
        return true;
    }

    namespace
    {
        // A writer for platforms without streaming files: it holds the file in memory and writes it at commit.
        class BufferedWriter : public FileWriter
        {
            public:
                BufferedWriter(FileAccess &files, std::string root, std::string path) : m_files(files), m_root(std::move(root)), m_path(std::move(path)) {}
                bool write(const char *data, size_t size) override { m_data.append(data, size); return true; }
                bool commit() override { return m_files.write(m_root, m_path, m_data); }
                void abort() override { m_data.clear(); }

            private:
                FileAccess &m_files;
                std::string m_root, m_path;
                std::string m_data;
        };

        // Chooses at the first bytes whether a conversion step applies, then streams through it or passes through.
        // zlib_inflate: only a stream that looks like zlib is inflated. zlib_deflate: only data that is not already zlib is deflated.
        class StepStream : public ByteStream
        {
            public:
                StepStream(Codec &codec, bool inflate, ByteSink next) : m_codec(codec), m_inflate(inflate), m_next(std::move(next)) {}
                bool write(const char *data, size_t size) override
                {
                    if (!m_decided)
                    {
                        m_head.append(data, size);
                        if (m_head.size() < 6) { return true; }
                        if (!decide()) { return false; }
                        std::string head;
                        head.swap(m_head);
                        return forward(head.data(), head.size());
                    }
                    return forward(data, size);
                }
                bool finish() override
                {
                    if (!m_decided)
                    {
                        if (!decide()) { return false; }
                        std::string head;
                        head.swap(m_head);
                        if (!forward(head.data(), head.size())) { return false; }
                    }
                    return m_inner ? m_inner->finish() : true;
                }

            private:
                bool decide()
                {
                    m_decided = true;
                    const bool zlibLike = looks_like_zlib(m_head.size() >= 6 ? m_head : m_head + std::string(6 - m_head.size(), '\0'));
                    // Shorter than 6 bytes can never be a real zlib stream with data in it.
                    const bool isZlib = m_head.size() >= 6 && zlibLike;
                    if (m_inflate && isZlib) { m_inner = m_codec.inflate_stream(m_next); return m_inner != nullptr; }
                    if (!m_inflate && !isZlib) { m_inner = m_codec.deflate_stream(m_next); return m_inner != nullptr; }
                    return true;   // pass through
                }
                bool forward(const char *data, size_t size)
                {
                    if (size == 0) { return true; }
                    return m_inner ? m_inner->write(data, size) : m_next(data, size);
                }
                Codec &m_codec;
                bool m_inflate;
                ByteSink m_next;
                bool m_decided{false};
                std::string m_head;
                std::unique_ptr<ByteStream> m_inner;
        };
    } // namespace

    // Reads "path\nsize\nbytes" records as they come out of the inflater and routes each file's bytes.
    struct StreamedDownload::Parser
    {
        StreamedDownload &d;
        const Manifest &manifest;
        std::string error;
        bool failed{false};

        // current file
        enum class State { Path, Size, Body } state{State::Path};
        std::string header;
        std::string path;
        size_t remaining{0};
        Sha256 sourceHash;
        std::vector<std::unique_ptr<ByteStream>> stages;       // conversion steps, first to last
        std::unique_ptr<ByteStream> terminal;                  // hashes the final bytes and writes them
        std::unique_ptr<Sha256> finalHash;
        FileWriter *writer{nullptr};
        std::map<std::string, std::string> sourceHashes;       // path -> sha256 of the bytes as stored in the bundle
        bool writing{false};

        Parser(StreamedDownload &dl, const Manifest &m) : d(dl), manifest(m) {}

        bool fail(const std::string &message) { failed = true; error = message; return false; }

        class Terminal : public ByteStream
        {
            public:
                Terminal(Sha256 *hash, FileWriter *writer) : m_hash(hash), m_writer(writer) {}
                bool write(const char *data, size_t size) override
                {
                    if (m_hash) { m_hash->update(data, size); }
                    return !m_writer || m_writer->write(data, size);
                }
                bool finish() override { return true; }

            private:
                Sha256 *m_hash;
                FileWriter *m_writer;
        };

        bool begin_file()
        {
            if (!is_safe_relative_path(path)) { return fail("the version contains an unsafe path: " + path); }
            sourceHash = Sha256();
            stages.clear();
            writing = matches_any(d.m_location.include, path) && !matches_any(d.m_location.exclude, path);
            finalHash.reset();
            writer = nullptr;
            if (writing)
            {
                std::unique_ptr<FileWriter> w = d.m_files.begin_write(d.m_root, path);
                if (!w) { w = std::make_unique<BufferedWriter>(d.m_files, d.m_root, path); }
                writer = w.get();
                d.m_writers.emplace_back(path, std::move(w));
                finalHash = std::make_unique<Sha256>();
                terminal = std::make_unique<Terminal>(finalHash.get(), writer);
                // Build the conversion chain from the last step back, each stage writing into the next.
                ByteStream *next = terminal.get();
                if (d.m_transform)
                {
                    std::vector<const TransformStep *> steps;
                    for (const TransformStep &step : d.m_transform->steps)
                    {
                        if (matches_any(step.match, path) && !matches_any(step.skip, path)) { steps.push_back(&step); }
                    }
                    for (size_t i = steps.size(); i-- > 0;)
                    {
                        ByteStream *target = next;
                        auto stage = std::make_unique<StepStream>(d.m_codec, steps[i]->op == "zlib_inflate", [target](const char *p, size_t n) { return target->write(p, n); });
                        next = stage.get();
                        stages.insert(stages.begin(), std::move(stage));
                    }
                }
                head = next;
            }
            else { head = nullptr; }
            return true;
        }
        ByteStream *head{nullptr};

        bool end_file()
        {
            if (head)
            {
                for (auto &stage : stages) { if (!stage->finish()) { return fail("could not convert " + path); } }
                d.m_written[path] = finalHash->hex();
            }
            const std::string actual = sourceHash.hex();
            auto expected = manifest.files.find(path);
            if (expected == manifest.files.end()) { return fail("the bundle has a file the manifest does not list: " + path); }
            if (actual != expected->second) { return fail("does not match its manifest: " + path); }
            sourceHashes[path] = actual;
            return true;
        }

        bool feed(const char *data, size_t size)
        {
            if (failed) { return false; }
            size_t i = 0;
            while (i < size)
            {
                if (state == State::Path || state == State::Size)
                {
                    const char c = data[i++];
                    if (c != '\n') { header.push_back(c); if (header.size() > 4096) { return fail("the version's bundle is damaged"); } continue; }
                    if (state == State::Path) { path = header; header.clear(); state = State::Size; continue; }
                    size_t size2 = 0;
                    for (char digit : header) { if (digit < '0' || digit > '9') { return fail("the version's bundle is damaged"); } size2 = size2 * 10 + static_cast<size_t>(digit - '0'); }
                    header.clear();
                    remaining = size2;
                    if (!begin_file()) { return false; }
                    state = State::Body;
                    if (remaining == 0)
                    {
                        if (head && !head->write("", 0)) { return fail("could not write " + path); }
                        if (!end_file()) { return false; }
                        state = State::Path;
                    }
                    continue;
                }
                const size_t take = std::min(remaining, size - i);
                sourceHash.update(data + i, take);
                if (head && !head->write(data + i, take)) { return fail("could not write or convert " + path); }
                i += take; remaining -= take;
                if (remaining == 0)
                {
                    if (!end_file()) { return false; }
                    state = State::Path;
                }
            }
            return true;
        }

        bool finished_cleanly() const { return !failed && state == State::Path && header.empty(); }
    };

    StreamedDownload::StreamedDownload(FileAccess &files, Codec &codec, const Location &location, const Transform *transform, std::string root)
        : m_files(files), m_codec(codec), m_location(location), m_transform(transform), m_root(std::move(root))
    {
    }

    StreamedDownload::~StreamedDownload() { abort(); }

    bool StreamedDownload::run(const std::string &compressedBundle, const Manifest &manifest, std::string &error)
    {
        Parser parser(*this, manifest);
        std::unique_ptr<ByteStream> inflater = m_codec.inflate_stream([&parser](const char *data, size_t size) { return parser.feed(data, size); });
        if (!inflater) { error = "this device cannot unpack the version"; return false; }
        const size_t slice = 16384;
        for (size_t pos = 0; pos < compressedBundle.size(); pos += slice)
        {
            if (!inflater->write(compressedBundle.data() + pos, std::min(slice, compressedBundle.size() - pos)) || parser.failed)
            {
                error = parser.failed ? parser.error : "the version's bundle is damaged";
                abort();
                return false;
            }
        }
        if (!inflater->finish() || !parser.finished_cleanly())
        {
            error = parser.failed ? parser.error : "the version's bundle is damaged";
            abort();
            return false;
        }
        for (const auto &[path, hash] : manifest.files)
        {
            if (!parser.sourceHashes.count(path)) { error = "missing in the bundle: " + path; abort(); return false; }
        }
        if (parser.sourceHashes.size() != manifest.files.size()) { error = "the bundle has files the manifest does not list"; abort(); return false; }
        return true;
    }

    bool StreamedDownload::commit(std::string &error)
    {
        for (auto &[path, writer] : m_writers)
        {
            if (!writer->commit()) { error = "could not write " + path; abort(); return false; }
        }
        m_writers.clear();
        return true;
    }

    void StreamedDownload::abort()
    {
        for (auto &[path, writer] : m_writers) { writer->abort(); }
        m_writers.clear();
    }
} // namespace gss

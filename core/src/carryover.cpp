#include "gss/carryover.hpp"

#include "gss/json.hpp"
#include "gss/sha256.hpp"
#include "gss/snapshot.hpp"
#include "gss/transform.hpp"
#include "gss/util.hpp"
#include "gss/zipread.hpp"
#include "gss/zstd.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <set>

namespace gss::carryover
{
    namespace
    {
        /// Wall-clock laps, to say in the log where the time of a sync went.
        struct Lap
        {
            std::chrono::steady_clock::time_point at = std::chrono::steady_clock::now();
            double take() { const auto now = std::chrono::steady_clock::now(); const double seconds = std::chrono::duration<double>(now - at).count(); at = now; return seconds; }
        };
        std::string seconds_text(double seconds) { char text[32]; std::snprintf(text, sizeof(text), "%.1f s", seconds); return text; }
    } // namespace

    // ---- rclone-style globs ------------------------------------------------------------------------------------------
    namespace
    {
        // "a{b,c}d" becomes "abd" and "acd" (nesting works); an unmatched brace is just a character.
        void expand_braces(const std::string &pattern, std::vector<std::string> &out, int depth = 0)
        {
            size_t open = std::string::npos;
            for (size_t i = 0; i < pattern.size(); ++i)
            {
                if (pattern[i] == '\\') { ++i; continue; }
                if (pattern[i] == '{') { open = i; break; }
            }
            if (open == std::string::npos || depth > 8 || out.size() > 64) { out.push_back(pattern); return; }
            int level = 0;
            size_t close = std::string::npos;
            std::vector<size_t> commas;
            for (size_t i = open; i < pattern.size(); ++i)
            {
                if (pattern[i] == '\\') { ++i; continue; }
                if (pattern[i] == '{') { ++level; }
                else if (pattern[i] == '}') { if (--level == 0) { close = i; break; } }
                else if (pattern[i] == ',' && level == 1) { commas.push_back(i); }
            }
            if (close == std::string::npos) { out.push_back(pattern); return; }
            const std::string head = pattern.substr(0, open), tail = pattern.substr(close + 1);
            size_t from = open + 1;
            commas.push_back(close);
            for (size_t comma : commas) { expand_braces(head + pattern.substr(from, comma - from) + tail, out, depth + 1); from = comma + 1; }
        }

        // Matching with a memory of the places that already failed: each (star, position in the text) pair is tried once, so a pattern full of stars
        // costs at most pattern x text steps. (Patterns come from the shared cloud, so they cannot be trusted to be sensible.)
        struct Glob
        {
            const std::string &pat;
            const std::string &text;
            std::vector<unsigned char> dead;

            Glob(const std::string &p, const std::string &t) : pat(p), text(t), dead((p.size() + 1) * (t.size() + 1), 0) {}

            bool run(size_t pi, size_t ti)
            {
                while (pi < pat.size())
                {
                    const char c = pat[pi];
                    if (c == '*')
                    {
                        const bool deep = pi + 1 < pat.size() && pat[pi + 1] == '*';
                        size_t next = pi + (deep ? 2 : 1);
                        while (next < pat.size() && pat[next] == '*') { ++next; }   // a longer run of stars is the same as two
                        unsigned char &seen = dead[pi * (text.size() + 1) + ti];
                        if (seen) { return false; }
                        for (size_t k = ti;; ++k)
                        {
                            if (run(next, k)) { return true; }
                            if (k >= text.size() || (!deep && text[k] == '/')) { break; }
                        }
                        seen = 1;
                        return false;
                    }
                    if (c == '?')
                    {
                        if (ti >= text.size() || text[ti] == '/') { return false; }
                        ++pi; ++ti;
                        continue;
                    }
                    if (c == '[')
                    {
                        size_t j = pi + 1;
                        const bool negate = j < pat.size() && (pat[j] == '!' || pat[j] == '^');
                        if (negate) { ++j; }
                        const size_t first = j;
                        while (j < pat.size() && (pat[j] != ']' || j == first)) { ++j; }
                        if (j < pat.size())   // a real class
                        {
                            if (ti >= text.size() || text[ti] == '/') { return false; }
                            bool inside = false;
                            for (size_t k = first; k < j; ++k)
                            {
                                if (k + 2 < j && pat[k + 1] == '-') { if (text[ti] >= pat[k] && text[ti] <= pat[k + 2]) { inside = true; } k += 2; }
                                else if (text[ti] == pat[k]) { inside = true; }
                            }
                            if (inside == negate) { return false; }
                            pi = j + 1; ++ti;
                            continue;
                        }
                    }
                    size_t at = pi;
                    if (c == '\\' && pi + 1 < pat.size()) { ++at; }
                    if (ti >= text.size() || text[ti] != pat[at]) { return false; }
                    pi = at + 1; ++ti;
                }
                return ti == text.size();
            }
        };

        bool glob_here(const std::string &pat, size_t pi, const std::string &text, size_t ti) { return Glob(pat, text).run(pi, ti); }
    } // namespace

    bool rclone_glob_match(const std::string &pattern, const std::string &path)
    {
        if (pattern.empty() || pattern.back() == '/') { return false; }   // a folder rule: a file is never one
        std::vector<std::string> alternatives;
        expand_braces(pattern, alternatives);
        for (const std::string &alt : alternatives)
        {
            if (!alt.empty() && alt[0] == '/') { if (glob_here(alt, 1, path, 0)) { return true; } continue; }
            if (glob_here(alt, 0, path, 0)) { return true; }
            for (size_t i = 0; i < path.size(); ++i) { if (path[i] == '/' && glob_here(alt, 0, path, i + 1)) { return true; } }
        }
        return false;
    }

    bool filter_allows(const std::vector<std::string> &include, const std::vector<std::string> &exclude, const std::string &path)
    {
        for (const std::string &rule : exclude) { if (rclone_glob_match(rule, path)) { return false; } }
        if (include.empty()) { return true; }
        for (const std::string &rule : include) { if (rclone_glob_match(rule, path)) { return true; } }
        return false;
    }

    namespace
    {
        // ---- time (UTC only, no library calls that depend on the machine's locale or zone) ----------------------------
        int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
        {
            y -= m <= 2;
            const int64_t era = (y >= 0 ? y : y - 399) / 400;
            const unsigned yoe = static_cast<unsigned>(y - era * 400);
            const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
            const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
            return era * 146097 + static_cast<int64_t>(doe) - 719468;
        }

        void civil_from_days(int64_t z, int64_t &y, unsigned &m, unsigned &d)
        {
            z += 719468;
            const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
            const unsigned doe = static_cast<unsigned>(z - era * 146097);
            const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
            y = static_cast<int64_t>(yoe) + era * 400;
            const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
            const unsigned mp = (5 * doy + 2) / 153;
            d = doy - (153 * mp + 2) / 5 + 1;
            m = mp < 10 ? mp + 3 : mp - 9;
            y += m <= 2;
        }

        struct Civil { int64_t year; unsigned month, day, hour, minute, second; int millis; };

        Civil to_civil(double epoch)
        {
            if (epoch < 0) { epoch = 0; }
            const int64_t whole = static_cast<int64_t>(epoch);
            Civil c{};
            c.millis = static_cast<int>((epoch - static_cast<double>(whole)) * 1000.0 + 0.5);
            int64_t secs = whole;
            if (c.millis >= 1000) { c.millis = 0; ++secs; }
            int64_t days = secs / 86400;
            const int64_t rem = secs % 86400;
            civil_from_days(days, c.year, c.month, c.day);
            c.hour = static_cast<unsigned>(rem / 3600);
            c.minute = static_cast<unsigned>((rem % 3600) / 60);
            c.second = static_cast<unsigned>(rem % 60);
            return c;
        }

        bool safe_name(const std::string &name) { return !name.empty() && name.find('/') == std::string::npos && is_safe_relative_path(name); }

        std::string manifest_path(const std::string &game) { return game_dir(game) + "/manifest.json"; }
        std::string lock_path(const std::string &game) { return game_dir(game) + "/lock.json"; }
        std::string backups_dir(const std::string &game) { return game_dir(game) + "/backups"; }
        std::string pins_path(const std::string &game) { return game_dir(game) + "/pinned.json"; }
        std::string safety_path(const std::string &game, const std::string &name) { return "carryover/safety/" + game + "/" + name + ".zip"; }   // under the state root

        constexpr size_t CONFLICT_KEEP = 5;   // how many "conflict" backups are kept while cloud backups are off (Carryover's ConflictKeep)

        constexpr double LOCK_STALE_SECONDS = 12 * 3600;

        /// Clears a string when it goes out of scope (the backup being restored from is only protected while it is used).
        struct Release
        {
            std::string &value;
            explicit Release(std::string &v) : value(v) {}
            ~Release() { value.clear(); }
        };

        // ---- crc32 for the zip writer -------------------------------------------------------------------------------
        uint32_t crc32_update(uint32_t crc, const char *data, size_t size)   // continues a CRC-32 (start from 0)
        {
            static uint32_t table[256];
            static bool ready = false;
            if (!ready)
            {
                for (uint32_t i = 0; i < 256; ++i)
                {
                    uint32_t c = i;
                    for (int k = 0; k < 8; ++k) { c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1; }
                    table[i] = c;
                }
                ready = true;
            }
            crc = ~crc;
            for (size_t i = 0; i < size; ++i) { crc = table[(crc ^ static_cast<unsigned char>(data[i])) & 0xFF] ^ (crc >> 8); }
            return ~crc;
        }

        void put16(std::string &out, uint32_t v) { out.push_back(static_cast<char>(v & 0xFF)); out.push_back(static_cast<char>((v >> 8) & 0xFF)); }
        void put32(std::string &out, uint32_t v) { put16(out, v & 0xFFFF); put16(out, (v >> 16) & 0xFFFF); }

        // ---- a manifest limited to the slots this device has ---------------------------------------------------------
        bool in_slot(const Slot &slot, const std::string &rel)
        {
            if (!filter_allows(slot.include, slot.exclude, rel)) { return false; }
            if (!slot.device_include.empty() && !matches_any(slot.device_include, rel)) { return false; }
            return !matches_any(slot.device_exclude, rel);
        }

        // ---- streaming: no file is ever held whole -------------------------------------------------------------------------
        // A Switch job has a heap of 2 MiB and a real Stardew farm is 3.4 MB of XML, so files go through in pieces: read, converted, hashed and written
        // as they pass. (A cloud or a storage that cannot stream falls back to whole files, and is then only as good as its files are small.)
        constexpr size_t PIECE = 16 * 1024;

        struct Digest
        {
            Sha256 sum;
            uint64_t size{0};
            void add(const char *data, size_t n) { sum.update(data, n); size += n; }
        };

        /// A reader that hashes and counts what passes through it.
        class CheckedReader : public FileReader
        {
            public:
                explicit CheckedReader(FileReader &inner) : m_inner(inner) {}
                uint64_t size() const override { return m_inner.size(); }
                size_t read(char *buffer, size_t size) override { const size_t got = m_inner.read(buffer, size); if (got) { m_digest.add(buffer, got); } return got; }
                uint64_t seen() const { return m_digest.size; }
                std::string hex() { return m_digest.sum.hex(); }

            private:
                FileReader &m_inner;
                Digest m_digest;
        };

        /// All of `in` into `sink`, in pieces. False if the sink refuses or the file ends before its size says.
        bool pump(FileReader &in, const ByteSink &sink, std::string &error)
        {
            std::vector<char> piece(PIECE);
            uint64_t total = 0;
            for (;;)
            {
                const size_t got = in.read(piece.data(), piece.size());
                if (got == 0) { break; }
                total += got;
                if (!sink(piece.data(), got)) { error = "the data could not be written"; return false; }
            }
            if (total != in.size()) { error = "a file could not be read to its end"; return false; }
            return true;
        }

        /// One conversion step. It looks at the first bytes to see whether the step applies (an inflate step only to a zlib stream, a deflate step only to
        /// something that is not one), the same rule apply_transform follows for whole files.
        class OpStage : public ByteStream
        {
            public:
                OpStage(Codec *codec, bool inflate, ByteSink out) : m_codec(codec), m_inflate(inflate), m_out(std::move(out)) {}
                bool write(const char *data, size_t size) override
                {
                    if (!m_decided)
                    {
                        m_head.append(data, size);
                        return m_head.size() < 6 ? true : decide();
                    }
                    return forward(data, size);
                }
                bool finish() override
                {
                    if (!m_decided && !decide()) { return false; }
                    return m_inner ? m_inner->finish() : true;
                }

            private:
                bool decide()
                {
                    const bool zlib = looks_like_zlib(m_head);
                    if (m_inflate == zlib)
                    {
                        m_inner = m_inflate ? m_codec->inflate_stream(m_out) : m_codec->deflate_stream(m_out);
                        if (!m_inner) { return false; }
                    }
                    m_decided = true;
                    const std::string head = std::move(m_head);
                    m_head.clear();
                    return head.empty() || forward(head.data(), head.size());
                }
                bool forward(const char *data, size_t size) { return m_inner ? m_inner->write(data, size) : m_out(data, size); }

                Codec *m_codec;
                bool m_inflate;
                ByteSink m_out;
                std::unique_ptr<ByteStream> m_inner;
                std::string m_head;
                bool m_decided{false};
        };

        /// The steps of a transform that apply to one file, chained.
        class Chain
        {
            public:
                bool build(const Transform *transform, Codec *codec, const std::string &rel, const ByteSink &sink, std::string &error)
                {
                    m_sink = sink;
                    std::vector<bool> inflates;
                    if (transform)
                    {
                        for (const TransformStep &step : transform->steps)
                        {
                            if (!matches_any(step.match, rel) || matches_any(step.skip, rel)) { continue; }
                            if (step.op == "zlib_inflate") { inflates.push_back(true); }
                            else if (step.op == "zlib_deflate") { inflates.push_back(false); }
                        }
                    }
                    if (inflates.empty()) { return true; }
                    if (!codec) { error = "this device cannot convert this game's saves (no compression support)"; return false; }
                    ByteSink next = sink;
                    for (size_t i = inflates.size(); i-- > 0;)
                    {
                        auto stage = std::make_unique<OpStage>(codec, inflates[i], next);
                        OpStage *raw = stage.get();
                        next = [raw](const char *data, size_t size) { return raw->write(data, size); };
                        m_stages.insert(m_stages.begin(), std::move(stage));
                    }
                    m_head = next;
                    return true;
                }
                bool write(const char *data, size_t size) { return m_stages.empty() ? m_sink(data, size) : m_head(data, size); }
                bool finish() { for (auto &stage : m_stages) { if (!stage->finish()) { return false; } } return true; }

            private:
                ByteSink m_sink, m_head;
                std::vector<std::unique_ptr<OpStage>> m_stages;
        };

        /// `in` through the transform's steps for `rel` (if any) into `sink`.
        bool stream_convert(const Transform *transform, Codec *codec, const std::string &rel, FileReader &in, const ByteSink &sink, std::string &error)
        {
            Chain chain;
            if (!chain.build(transform, codec, rel, sink, error)) { return false; }
            const ByteSink into = [&chain](const char *data, size_t size) { return chain.write(data, size); };
            if (!pump(in, into, error)) { return false; }
            if (!chain.finish()) { error = "it is damaged or not in the form it should be"; return false; }
            return true;
        }

        std::unique_ptr<FileReader> open_local(FileAccess &files, const std::string &root, const std::string &rel)
        {
            if (std::unique_ptr<FileReader> reader = files.begin_read(root, rel)) { return reader; }
            std::string data;
            if (!files.exists(root) || !files.read(root, rel, data)) { return nullptr; }
            return std::make_unique<StringReader>(std::move(data));
        }

        /// A writer for storage that cannot write in pieces: collected, then written whole.
        class BufferedFileWriter : public FileWriter
        {
            public:
                BufferedFileWriter(FileAccess &files, std::string root, std::string path) : m_files(files), m_root(std::move(root)), m_path(std::move(path)) {}
                bool write(const char *data, size_t size) override { m_data.append(data, size); return true; }
                bool commit() override { return m_files.write(m_root, m_path, m_data); }
                void abort() override { m_data.clear(); }

            private:
                FileAccess &m_files;
                std::string m_root, m_path, m_data;
        };

        std::unique_ptr<FileWriter> open_writer(FileAccess &files, const std::string &root, const std::string &path)
        {
            if (std::unique_ptr<FileWriter> writer = files.begin_write(root, path)) { return writer; }
            return std::make_unique<BufferedFileWriter>(files, root, path);
        }

        /// Copies a file in pieces; nothing appears at the destination unless all of it was copied.
        bool copy_file(FileAccess &files, const std::string &fromRoot, const std::string &fromPath, const std::string &toRoot, const std::string &toPath)
        {
            std::unique_ptr<FileReader> in = open_local(files, fromRoot, fromPath);
            if (!in) { return false; }
            std::unique_ptr<FileWriter> out = open_writer(files, toRoot, toPath);
            std::string error;
            const ByteSink sink = [&out](const char *data, size_t size) { return out->write(data, size); };
            if (!pump(*in, sink, error)) { out->abort(); return false; }
            return out->commit();
        }

        /// The cloud object holding the file `key` of a folder in `format`.
        std::string current_path(const std::string &game, const std::string &key, int format) { return game_dir(game) + "/current/" + key + (format == 1 ? ".zst" : ""); }
        /// The file an object under current/ holds in `format`; false for an object that is not named that way (left from a push in the other form).
        bool logical_name(const std::string &object, int format, std::string &key)
        {
            if (format != 1) { key = object; return true; }
            if (object.size() <= 4 || object.compare(object.size() - 4, 4, ".zst") != 0) { return false; }
            key = object.substr(0, object.size() - 4);
            return true;
        }
        zstd::Options unpack_options(FileAccess &files, const std::string &state, const std::string &game, uint64_t size)
        {
            zstd::Options options;
            options.memory     = files.unpack_memory();
            options.max_output = size;
            options.scratch    = [&files, state, game]() { return files.begin_scratch(state, "carryover/unpack-" + game + ".tmp"); };
            return options;
        }
        /// A file of the cloud's current/ folder, as it is (unpacked if the folder is compressed), into `sink`, checked against the manifest as it passes.
        /// With `actual`, a file that is not what the manifest says (an upload that was cut short left it behind) is still read, and what it really is goes into `actual`.
        bool read_current(Cloud &cloud, FileAccess &files, const std::string &state, const std::string &game, const std::string &key, int format, const FileInfo &want, const ByteSink &sink, std::string &error, FileInfo *actual = nullptr)
        {
            std::unique_ptr<FileReader> reader;
            if (cloud.open_read(current_path(game, key, format), reader) != Result::Ok || !reader) { error = "could not read " + key; return false; }
            Digest digest;
            const ByteSink checked = [&](const char *data, size_t size) { digest.add(data, size); return sink(data, size); };
            std::string why;
            if (format == 1 ? !zstd::decompress(*reader, checked, unpack_options(files, state, game, actual ? (1ull << 32) : want.size), why) : !pump(*reader, checked, why)) { error = "could not read " + key + " (" + why + ")"; return false; }
            if (actual) { actual->size = digest.size; actual->sha256 = digest.sum.hex(); return true; }
            if (digest.size != want.size || digest.sum.hex() != want.sha256) { error = key + " in the cloud does not match its manifest"; return false; }
            return true;
        }

        /// A zip written in one pass: each entry is stored (no compression) with its size and CRC after the data (a data descriptor), so no file has to be
        /// known in advance or held whole. Readers use the central directory at the end, which has the real sizes.
        class ZipStream
        {
            public:
                ZipStream(FileWriter &out, double modified) : m_out(out)
                {
                    const Civil c = to_civil(modified);
                    m_time = (c.hour << 11) | (c.minute << 5) | (c.second / 2);
                    m_date = static_cast<uint32_t>(((c.year < 1980 ? 0 : c.year - 1980) << 9) | (c.month << 5) | c.day);
                }
                bool begin_entry(const std::string &name)
                {
                    m_name = name; m_crc = 0; m_size = 0; m_start = m_offset;
                    std::string h;
                    put32(h, 0x04034B50); put16(h, 20); put16(h, 0x0808); put16(h, 0); put16(h, m_time); put16(h, m_date);
                    put32(h, 0); put32(h, 0); put32(h, 0); put16(h, static_cast<uint32_t>(name.size())); put16(h, 0);
                    h += name;
                    return emit(h);
                }
                bool write(const char *data, size_t size) { m_crc = crc32_update(m_crc, data, size); m_size += size; return m_out.write(data, size) && count(size); }
                bool end_entry()
                {
                    std::string d;
                    put32(d, 0x08074B50); put32(d, m_crc); put32(d, static_cast<uint32_t>(m_size)); put32(d, static_cast<uint32_t>(m_size));
                    m_entries.push_back({m_name, m_crc, static_cast<uint32_t>(m_size), static_cast<uint32_t>(m_start)});
                    return emit(d);
                }
                bool finish()
                {
                    const uint32_t centralOffset = static_cast<uint32_t>(m_offset);
                    std::string central;
                    for (const Entry &e : m_entries)
                    {
                        put32(central, 0x02014B50); put16(central, 20); put16(central, 20); put16(central, 0x0808); put16(central, 0); put16(central, m_time); put16(central, m_date);
                        put32(central, e.crc); put32(central, e.size); put32(central, e.size);
                        put16(central, static_cast<uint32_t>(e.name.size())); put16(central, 0); put16(central, 0); put16(central, 0); put16(central, 0); put32(central, 0); put32(central, e.offset);
                        central += e.name;
                    }
                    std::string end;
                    put32(end, 0x06054B50); put16(end, 0); put16(end, 0);
                    put16(end, static_cast<uint32_t>(m_entries.size())); put16(end, static_cast<uint32_t>(m_entries.size()));
                    put32(end, static_cast<uint32_t>(central.size())); put32(end, centralOffset); put16(end, 0);
                    return emit(central) && emit(end);
                }

            private:
                struct Entry { std::string name; uint32_t crc, size, offset; };
                bool emit(const std::string &bytes) { return m_out.write(bytes.data(), bytes.size()) && count(bytes.size()); }
                bool count(size_t n) { m_offset += n; return true; }

                FileWriter &m_out;
                uint32_t m_time{}, m_date{}, m_crc{};
                uint64_t m_size{}, m_offset{}, m_start{};
                std::string m_name;
                std::vector<Entry> m_entries;
        };

        class StringWriter : public FileWriter
        {
            public:
                std::string data;
                bool write(const char *d, size_t n) override { data.append(d, n); return true; }
                bool commit() override { return true; }
                void abort() override { data.clear(); }
        };

        /// The files of one slot, keyed by path inside the slot, passing the slot's filters.
        std::map<std::string, FileInfo> slot_files(const Manifest &manifest, const Slot &slot)
        {
            std::map<std::string, FileInfo> out;
            const std::string prefix = slot.key + "/";
            for (const auto &[key, info] : manifest.files)
            {
                if (key.compare(0, prefix.size(), prefix) != 0) { continue; }
                const std::string rel = key.substr(prefix.size());
                if (in_slot(slot, rel)) { out[rel] = info; }
            }
            return out;
        }

        /// Only what this device can see and manage: the files of its slots that pass their filters. Other slots' files are not its business.
        Manifest restricted(const Manifest &manifest, const std::vector<Slot> &slots)
        {
            Manifest out = manifest;
            out.files.clear();
            for (const Slot &slot : slots)
            {
                for (const auto &[rel, info] : slot_files(manifest, slot)) { out.files[slot.key + "/" + rel] = info; }
            }
            return out;
        }

        bool same_info(const FileInfo &a, const FileInfo &b) { return a.size == b.size && a.sha256 == b.sha256; }

        bool check_slots(const std::string &game, const std::vector<Slot> &slots, std::string &error)
        {
            if (!safe_name(game)) { error = "the game id is not usable as a cloud folder name"; return false; }
            if (slots.empty()) { error = "the game has no save locations"; return false; }
            std::set<std::string> seen;
            for (const Slot &slot : slots)
            {
                if (!safe_name(slot.key)) { error = "a save location has an unusable name"; return false; }
                if (!seen.insert(slot.key).second) { error = "two save locations share the name " + slot.key; return false; }
            }
            return true;
        }

        // SHA-256 over "slot/path<TAB>size<TAB>mtime" lines of the device's own files (as they are on disk, in this device's form): a change to any of them shows.
        std::string signature_of(const std::vector<std::string> &lines)
        {
            if (lines.empty()) { return {}; }
            std::string all;
            for (const std::string &line : lines) { all += line; all += '\n'; }
            return sha256_hex(all);
        }

        /// The signature from a listing alone (no file is opened).
        bool list_signature(FileAccess &files, const std::vector<Slot> &slots, std::string &out, std::string &error)
        {
            std::vector<std::string> lines;
            for (const Slot &slot : slots)
            {
                if (!files.exists(slot.root)) { continue; }
                std::vector<FileEntry> entries;
                if (!files.list(slot.root, entries)) { error = "could not read the save folder " + slot.root; return false; }
                for (const FileEntry &entry : entries)
                {
                    if (!is_safe_relative_path(entry.path) || !in_slot(slot, entry.path)) { continue; }
                    lines.push_back(slot.key + "/" + entry.path + "\t" + std::to_string(entry.size) + "\t" + std::to_string(entry.mtime));
                }
            }
            std::sort(lines.begin(), lines.end());
            out = signature_of(lines);
            return true;
        }

        bool scan(FileAccess &files, Codec *codec, const std::vector<Slot> &slots, Manifest &out, std::string &error)
        {
            out = Manifest{};
            for (const Slot &slot : slots)
            {
                // A folder that is not there is an empty slot. A folder that is there but cannot be read is an error: it must never look empty.
                if (!files.exists(slot.root)) { continue; }
                std::vector<FileEntry> entries;
                if (!files.list(slot.root, entries)) { error = "could not read the save folder " + slot.root; return false; }
                for (const FileEntry &entry : entries)
                {
                    if (!is_safe_relative_path(entry.path)) { continue; }
                    if (!in_slot(slot, entry.path)) { continue; }
                    std::unique_ptr<FileReader> reader = open_local(files, slot.root, entry.path);
                    if (!reader) { error = "could not read " + entry.path; return false; }
                    // Hashed in the form the cloud holds, as it is converted, never held whole.
                    Digest digest;
                    const ByteSink sink = [&digest](const char *data, size_t size) { digest.add(data, size); return true; };
                    std::string streamError;
                    if (!stream_convert(slot.to_cloud, codec, entry.path, *reader, sink, streamError)) { error = entry.path + ": " + streamError; return false; }
                    out.files[slot.key + "/" + entry.path] = FileInfo{digest.size, digest.sum.hex(), format_time(static_cast<double>(entry.mtime))};
                }
            }
            return true;
        }
    } // namespace

    // ---- time ------------------------------------------------------------------------------------------------------
    std::string format_time(double epochSeconds, bool millis)
    {
        const Civil c = to_civil(epochSeconds);
        char buffer[48];
        if (millis) { std::snprintf(buffer, sizeof(buffer), "%04lld-%02u-%02uT%02u:%02u:%02u.%03dZ", static_cast<long long>(c.year), c.month, c.day, c.hour, c.minute, c.second, c.millis); }
        else { std::snprintf(buffer, sizeof(buffer), "%04lld-%02u-%02uT%02u:%02u:%02uZ", static_cast<long long>(c.year), c.month, c.day, c.hour, c.minute, c.second); }
        return buffer;
    }

    double parse_time(const std::string &text)
    {
        unsigned y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
        int consumed = 0;
        if (std::sscanf(text.c_str(), "%4u-%2u-%2uT%2u:%2u:%2u%n", &y, &mo, &d, &h, &mi, &s, &consumed) != 6 || consumed != 19) { return -1; }
        if (mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || s > 60) { return -1; }
        size_t pos = static_cast<size_t>(consumed);
        double fraction = 0;
        if (pos < text.size() && text[pos] == '.')
        {
            ++pos;
            double scale = 0.1;
            size_t digits = 0;
            while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') { fraction += (text[pos] - '0') * scale; scale /= 10; ++pos; ++digits; }
            if (digits == 0) { return -1; }
        }
        int offset = 0;   // seconds east of UTC
        if (pos < text.size() && text[pos] == 'Z') { ++pos; }
        else if (pos < text.size() && (text[pos] == '+' || text[pos] == '-'))
        {
            unsigned oh = 0, om = 0; int used = 0;
            if (std::sscanf(text.c_str() + pos + 1, "%2u:%2u%n", &oh, &om, &used) != 2 || used != 5) { return -1; }
            offset = static_cast<int>(oh * 3600 + om * 60) * (text[pos] == '-' ? -1 : 1);
            pos += 6;
        }
        else { return -1; }
        if (pos != text.size()) { return -1; }
        return static_cast<double>(days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 + s - offset) + fraction;
    }

    std::string game_dir(const std::string &game) { return "games/" + game; }

    std::string backup_name(double epochSeconds, const std::string &deviceName, const std::string &kind)
    {
        const Civil c = to_civil(epochSeconds);
        char stamp[40];
        std::snprintf(stamp, sizeof(stamp), "%04lld%02u%02uT%02u%02u%02u.%03dZ", static_cast<long long>(c.year), c.month, c.day, c.hour, c.minute, c.second, c.millis);
        std::string device;
        bool pendingUnderscore = false;
        for (char ch : deviceName)
        {
            const bool plain = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' || ch == '-';
            if (plain) { if (pendingUnderscore && !device.empty()) { device += '_'; } pendingUnderscore = false; device += ch; }
            else { pendingUnderscore = true; }
        }
        while (!device.empty() && device.back() == '_') { device.pop_back(); }
        while (!device.empty() && device.front() == '_') { device.erase(device.begin()); }
        if (device.empty()) { device = "device"; }
        return std::string(stamp) + "_" + device + "_" + kind;
    }

    // ---- manifest and lock -----------------------------------------------------------------------------------------
    bool parse_manifest(const std::string &text, Manifest &out)
    {
        Json json;
        if (!Json::parse(text, json) || !json.is_object() || !json.get("files").is_object()) { return false; }
        Manifest manifest;
        manifest.revision    = json.get("revision").str();
        manifest.device      = json.get("device").str();
        manifest.device_name = json.get("deviceName").str();
        manifest.time        = json.get("time").str();
        // Where the files are and in what form depends on this: one we do not know is never guessed at.
        const double format  = json.get("format").num(0);
        if (format != 0 && format != 1) { return false; }
        manifest.format      = static_cast<int>(format);
        for (const auto &[key, value] : json.get("files").members())
        {
            // "<slot>/<path>": both parts must be plain names, so that a hostile cloud cannot write outside the save folder.
            const size_t slash = key.find('/');
            if (slash == std::string::npos || slash == 0 || !is_safe_relative_path(key) || !value.is_object()) { return false; }
            FileInfo info;
            info.size   = static_cast<uint64_t>(value.get("size").num(0));
            info.sha256 = value.get("sha256").str();
            info.mtime  = value.get("mtime").str();
            info.stored = static_cast<uint64_t>(value.get("storedSize").num(0));
            if (info.sha256.size() != 64) { return false; }
            manifest.files[key] = info;
        }
        out = std::move(manifest);
        return true;
    }

    std::string write_manifest(const Manifest &manifest)
    {
        Json files = Json::object();
        for (const auto &[key, info] : manifest.files)
        {
            Json entry = Json::object();
            entry.set("size", static_cast<long long>(info.size)).set("sha256", info.sha256).set("mtime", info.mtime);
            if (info.stored && manifest.format == 1) { entry.set("storedSize", static_cast<long long>(info.stored)); }
            files.set(key, entry);
        }
        Json json = Json::object();
        json.set("revision", manifest.revision).set("device", manifest.device).set("deviceName", manifest.device_name).set("time", manifest.time).set("files", files);
        if (manifest.format != 0) { json.set("format", static_cast<long long>(manifest.format)); }
        return json.dump(true);
    }

    bool parse_lock(const std::string &text, Lock &out)
    {
        Json json;
        if (!Json::parse(text, json) || !json.is_object()) { return false; }
        out.device      = json.get("device").str();
        out.device_name = json.get("deviceName").str();
        out.since       = json.get("since").str();
        return true;
    }

    std::string write_lock(const Lock &lock)
    {
        Json json = Json::object();
        json.set("device", lock.device).set("deviceName", lock.device_name).set("since", lock.since);
        return json.dump(true);
    }

    bool same_files(const Manifest *a, const Manifest *b)
    {
        static const Files none;
        const Files &fa = a ? a->files : none;
        const Files &fb = b ? b->files : none;
        if (fa.size() != fb.size()) { return false; }
        for (const auto &[key, info] : fa)
        {
            const auto other = fb.find(key);
            if (other == fb.end() || !same_info(info, other->second)) { return false; }
        }
        return true;
    }

    // ---- the decision ----------------------------------------------------------------------------------------------
    Action decide(const Manifest &local, const Manifest *remote, const Manifest *last)
    {
        const bool localEmpty = local.files.empty();
        if (!last)
        {
            if (!remote) { return localEmpty ? Action::None : Action::Push; }
            if (localEmpty) { return Action::Pull; }
            return same_files(&local, remote) ? Action::None : Action::Conflict;
        }
        const bool localChanged = !same_files(&local, last);
        if (!remote)
        {
            // What the cloud held is gone: put this device's saves back, unless there is nothing here either.
            return localEmpty ? Action::None : Action::Push;
        }
        const bool remoteChanged = remote->revision != last->revision;
        if (!localChanged && !remoteChanged) { return Action::None; }
        if (localChanged && !remoteChanged)
        {
            // Everything here is gone while the cloud still has saves. A missing, unmounted or emptied folder looks just like a deliberate
            // delete, and pushing it would erase the cloud copy on every device: the player decides.
            if (localEmpty && !remote->files.empty()) { return Action::Conflict; }
            return Action::Push;
        }
        if (!localChanged) { return same_files(&local, remote) ? Action::None : Action::Pull; }
        return same_files(&local, remote) ? Action::None : Action::Conflict;
    }

    // ---- zip -------------------------------------------------------------------------------------------------------
    std::string make_zip(const std::vector<std::pair<std::string, std::string>> &entries, double modified)
    {
        StringWriter out;
        ZipStream zip(out, modified);
        for (const auto &[name, data] : entries) { zip.begin_entry(name); zip.write(data.data(), data.size()); zip.end_entry(); }
        zip.finish();
        return std::move(out.data);
    }

    // ---- Syncer ----------------------------------------------------------------------------------------------------
    Syncer::Syncer(Cloud &cloud, FileAccess &files, Clock &clock, Device device, std::string stateRoot, int keep, Codec *codec)
        : m_cloud(cloud), m_files(files), m_clock(clock), m_device(std::move(device)), m_state(std::move(stateRoot)), m_keep(keep), m_codec(codec) {}

    std::string uuid_from(const std::string &seed)
    {
        const std::string hex = sha256_hex(seed);
        std::string uuid = hex.substr(0, 32);
        uuid[12] = '4';
        uuid[16] = "89ab"[std::strtol(std::string(1, uuid[16]).c_str(), nullptr, 16) & 3];
        return uuid.substr(0, 8) + "-" + uuid.substr(8, 4) + "-" + uuid.substr(12, 4) + "-" + uuid.substr(16, 4) + "-" + uuid.substr(20, 12);
    }

    bool Syncer::save_state(const std::string &game, const Manifest &manifest, const std::string &signature)
    {
        Json json;
        Json::parse(write_manifest(manifest), json);
        json.set("gss_signature", signature);   // ours: a Carryover client never reads this file
        return m_files.write(m_state, "carryover/" + game + ".json", json.dump(true));
    }

    bool Syncer::load_state(const std::string &game, Manifest &manifest, std::string &signature)
    {
        std::string text;
        if (!m_files.read(m_state, "carryover/" + game + ".json", text) || !parse_manifest(text, manifest)) { return false; }
        Json json;
        signature = Json::parse(text, json) ? json.get("gss_signature").str() : std::string();
        return true;
    }

    std::string Syncer::new_revision(const Manifest &manifest)
    {
        return uuid_from(m_device.id + "|" + m_clock.stamp() + "|" + std::to_string(++m_counter) + "|" + write_manifest(manifest));
    }

    bool Syncer::list_cloud_files(const std::string &dir, const std::string &prefix, std::vector<std::string> &out)
    {
        std::vector<CloudEntry> entries;
        const Result result = m_cloud.list(dir, entries);
        if (result == Result::NotFound) { return true; }
        if (result != Result::Ok) { return false; }
        for (const CloudEntry &entry : entries)
        {
            if (!is_safe_relative_path(entry.name)) { continue; }
            if (entry.is_dir) { if (!list_cloud_files(dir + "/" + entry.name, prefix + entry.name + "/", out)) { return false; } }
            else { out.push_back(prefix + entry.name); }
        }
        return true;
    }

    bool Syncer::plan(const std::string &game, const std::vector<Slot> &slots, Plan &out, std::string &error)
    {
        if (!check_slots(game, slots, error)) { return false; }
        Plan plan;
        if (!scan(m_files, m_codec, slots, plan.local, error)) { return false; }

        std::string text;
        const Result remote = m_cloud.read(manifest_path(game), text);
        if (remote == Result::Error) { error = "could not reach the cloud"; return false; }
        if (remote == Result::Ok)
        {
            // A manifest that cannot be read is never taken for "the cloud has nothing": that would let a push replace saves we failed to parse.
            Manifest parsed;
            if (!parse_manifest(text, parsed)) { error = "the cloud's manifest.json is damaged or not in a form this version understands"; return false; }
            plan.has_remote = true;
            plan.remote_all = parsed;
            plan.remote     = std::move(parsed);
        }
        {
            Manifest parsed;
            std::string savedSignature;
            if (load_state(game, parsed, savedSignature)) { plan.has_last = true; plan.last = std::move(parsed); }   // damaged state: as if never synced
        }
        if (!list_signature(m_files, slots, plan.signature, error)) { return false; }

        const Manifest remoteView = restricted(plan.remote, slots);
        const Manifest lastView   = restricted(plan.last, slots);
        plan.action = decide(plan.local, plan.has_remote ? &remoteView : nullptr, plan.has_last ? &lastView : nullptr);
        // The view the decision used is what a later push or pull works from too.
        if (plan.has_remote) { plan.remote.files = remoteView.files; }
        if (plan.has_last) { plan.last.files = lastView.files; }

        std::string lockText;
        Lock lock;
        if (m_cloud.read(lock_path(game), lockText) == Result::Ok && parse_lock(lockText, lock) && lock.device != m_device.id)
        {
            const double since = parse_time(lock.since);
            if (since < 0 || m_clock.now() - since < LOCK_STALE_SECONDS) { plan.locked_elsewhere = true; plan.lock = lock; }
        }

        switch (plan.action)
        {
            case Action::None:     plan.summary = "Already in sync."; break;
            case Action::Push:     plan.summary = "This device's saves changed, so they will be uploaded."; break;
            case Action::Pull:     plan.summary = "The cloud has newer saves (from " + (plan.remote.device_name.empty() ? std::string("another device") : plan.remote.device_name) + ")."; break;
            case Action::Conflict: plan.summary = "Both this device and the cloud changed since the last sync. Choose which save becomes the active one; the other is kept."; break;
        }
        if (plan.locked_elsewhere) { plan.summary += " The game is being played on " + (plan.lock.device_name.empty() ? std::string("another device") : plan.lock.device_name) + "."; }
        out = std::move(plan);
        return true;
    }

    Outcome Syncer::apply(const std::string &game, const std::vector<Slot> &slots, const Plan &plan, Resolution resolution)
    {
        std::string error;
        if (!check_slots(game, slots, error)) { return fail(error); }
        Action action = plan.action;
        if (resolution == Resolution::KeepLocal)
        {
            // Never upload an empty folder as "the new truth": that is how a missing or unmounted folder erases the cloud.
            if (plan.local.files.empty()) { return fail("This device has no saves to keep, so nothing was uploaded."); }
            action = Action::Push;
        }
        else if (resolution == Resolution::DeleteCloud && plan.action == Action::Conflict)
        {
            // Only for the conflict it answers: a device that has saves is never emptied from the cloud's side by this.
            if (!plan.local.files.empty()) { return fail("This device has saves again, so nothing was deleted. Sync again."); }
            action = Action::Push;
        }
        else if (resolution == Resolution::KeepCloud)
        {
            if (!plan.has_remote) { return fail("There are no saves in the cloud to use."); }
            action = Action::Pull;
        }
        switch (action)
        {
            case Action::Conflict: return Outcome{true, false, false, "Left alone: both sides changed. Choose which save to keep."};
            case Action::None:
            {
                if (plan.has_remote && same_files(&plan.local, &plan.remote))
                {
                    Manifest adopted = plan.remote;
                    if (!save_state(game, adopted, plan.signature)) { return fail("could not record the sync state"); }
                }
                return Outcome{true, false, false, "Already in sync."};
            }
            case Action::Push: return push(game, slots, plan, (resolution == Resolution::KeepLocal || resolution == Resolution::DeleteCloud) && plan.action != Action::Push);   // forced over a conflict or a newer cloud: the cloud holds saves this device never had (Carryover's `overUnseen`)
            case Action::Pull: return pull(game, slots, plan, true);
        }
        return fail("unknown action");
    }

    namespace
    {
        Outcome stopped()
        {
            Outcome out;
            out.ok        = false;
            out.cancelled = true;
            out.message   = "Sync cancelled. Files already transferred are kept; the next sync continues.";   // Carryover's words
            return out;
        }
    } // namespace

    Outcome Syncer::push(const std::string &game, const std::vector<Slot> &slots, const Plan &plan, bool overUnseen)
    {
        Lap lap;
        // What is really in the cloud's current/ folder, per slot: the manifest is only trusted for files that are there.
        std::vector<std::string> listed;
        if (!list_cloud_files(game_dir(game) + "/current", "", listed)) { return fail("could not list the cloud folder"); }
        const double tList = lap.take();
        // Saves are stored compressed, as Carryover 0.8 does (each file as "<name>.zst", format 1). A folder in the plain form changes to it the next time its saves do:
        // every file is uploaded once more, and the plain ones go only when the new manifest is there. A folder that holds files this device leaves alone (another save
        // location, a filtered one) keeps its form, or they would be listed in one they are not stored in.
        int format = plan.has_remote ? plan.remote.format : 1;
        auto managed = [&](const std::string &key)
        {
            return std::any_of(slots.begin(), slots.end(), [&](const Slot &s) { return key.compare(0, s.key.size() + 1, s.key + "/") == 0 && in_slot(s, key.substr(s.key.size() + 1)); });
        };
        std::set<std::string> inCloud;
        std::vector<std::string> copy, del, late;   // late: objects of the plain form, removed after the manifest
        auto compare = [&]()
        {
            inCloud.clear(); copy.clear(); del.clear();
            for (const std::string &object : listed) { std::string key; if (logical_name(object, format, key)) { inCloud.insert(key); } }
            const bool sameForm = plan.has_remote && plan.remote.format == format;
            for (const auto &[key, info] : plan.local.files)
            {
                const auto remote = plan.remote.files.find(key);
                if (!sameForm || remote == plan.remote.files.end() || !same_info(info, remote->second) || !inCloud.count(key)) { copy.push_back(key); }
            }
            for (const std::string &key : inCloud) { if (managed(key) && !plan.local.files.count(key)) { del.push_back(key); } }   // outside the filters: left as it is
        };
        compare();
        if (plan.has_remote && plan.remote.format == 0 && !copy.empty())
        {
            bool whole = true;
            for (const auto &[key, info] : plan.remote_all.files) { (void)info; if (!managed(key)) { whole = false; } }
            // A save really called "<name>.zst" next to a "<name>" would be taken for its compressed form: such a folder stays as it is.
            for (const std::string &object : listed) { std::string key; if (logical_name(object, 1, key) && (plan.remote_all.files.count(object) || plan.local.files.count(object))) { whole = false; } }
            if (whole) { format = 1; compare(); }
        }
        if (format == 1) { for (const std::string &object : listed) { std::string key; if (!logical_name(object, 1, key) && managed(object)) { late.push_back(object); } } }
        std::sort(copy.begin(), copy.end());
        std::sort(del.begin(), del.end());
        std::map<std::string, uint64_t> stored;     // the length of each compressed object uploaded

        const bool changes = !copy.empty() || !del.empty();
        std::string error;
        if (cancelled()) { return stopped(); }
        // Carryover's rule: the cloud's saves are backed up whenever they are about to change with backups on, and with them off only if this device never had them.
        const std::string backupKind = !changes || !plan.has_remote ? "" : m_keep > 0 ? "cloud" : overUnseen ? "conflict" : "";
        if (!backupKind.empty() && !back_up_cloud(game, plan.remote_all, backupKind, error)) { return cancelled() ? stopped() : fail("The cloud's saves could not be backed up, so nothing was changed: " + error); }

        const double tBackup = lap.take();
        auto slot_of = [&](const std::string &key) -> const Slot * { for (const Slot &s : slots) { if (key.compare(0, s.key.size() + 1, s.key + "/") == 0) { return &s; } } return nullptr; };
        for (const std::string &key : copy)
        {
            if (cancelled()) { return stopped(); }
            const Slot *slot = slot_of(key);
            if (!slot) { return fail("could not find the save location of " + key); }
            const std::string rel = key.substr(slot->key.size() + 1);
            const FileInfo &want = plan.local.files.at(key);
            std::unique_ptr<FileReader> reader = open_local(m_files, slot->root, rel);
            if (!reader) { return fail("could not read " + key + " on this device"); }
            std::unique_ptr<FileWriter> writer = m_cloud.begin_write(current_path(game, key, format));
            if (!writer) { return fail("could not start uploading " + key); }
            zstd::PackWriter *packer = nullptr;
            if (format == 1) { auto wrapped = std::make_unique<zstd::PackWriter>(std::move(writer)); packer = wrapped.get(); writer = std::move(wrapped); }
            // Read, converted to the cloud's form, hashed and uploaded in one pass; the upload only becomes the cloud's file if it is what was planned.
            Digest digest;
            const ByteSink sink = [this, &digest, &writer](const char *data, size_t size) { digest.add(data, size); return !cancelled() && writer->write(data, size); };
            std::string streamError;
            if (!stream_convert(slot->to_cloud, m_codec, rel, *reader, sink, streamError)) { writer->abort(); return cancelled() ? stopped() : fail("could not upload " + key + ": " + streamError); }
            if (digest.size != want.size || digest.sum.hex() != want.sha256) { writer->abort(); return fail(key + " changed while it was being uploaded; try again"); }
            if (!writer->commit()) { return fail("could not upload " + key); }
            if (packer) { stored[key] = packer->stored(); }
        }
        // The last chance to stop: from here the old files go and the manifest is written, which is one step for the other devices.
        if (cancelled()) { return stopped(); }
        for (const std::string &key : del)
        {
            if (!m_cloud.remove(current_path(game, key, format))) { return fail("could not remove " + key + " from the cloud"); }
        }
        const double tUpload = lap.take();

        // Another device may have pushed since the plan was made: stacking our files on top of its files would leave the cloud with a mixture
        // that matches no manifest.
        std::string text;
        const Result now = m_cloud.read(manifest_path(game), text);
        if (now == Result::Error) { return fail("could not reach the cloud"); }
        Manifest current;
        const bool exists = now == Result::Ok && parse_manifest(text, current);
        if (now == Result::Ok && !exists) { return fail("the cloud's manifest.json became unreadable; nothing was marked as uploaded"); }
        if (exists != plan.has_remote || (exists && current.revision != plan.remote.revision)) { return fail("The cloud's saves changed while syncing (another device uploaded). Sync again."); }

        Manifest manifest;
        manifest.device      = m_device.id;
        manifest.device_name = m_device.name;
        manifest.time        = format_time(m_clock.now());
        // Files of slots this device does not manage stay as they were.
        if (exists)
        {
            for (const auto &[key, info] : current.files) { if (!slot_of(key)) { manifest.files[key] = info; } }
        }
        manifest.format = format;
        for (const auto &[key, info] : plan.local.files)
        {
            FileInfo entry = info;
            if (format == 1)
            {
                const auto before = plan.remote.files.find(key);
                const auto sent = stored.find(key);
                entry.stored = sent != stored.end() ? sent->second : before != plan.remote.files.end() ? before->second.stored : 0;
            }
            manifest.files[key] = entry;
        }
        // Files outside a slot's filters that are in the cloud stay listed, since they stay in the cloud.
        if (exists)
        {
            for (const auto &[key, info] : current.files)
            {
                const Slot *slot = slot_of(key);
                if (slot && !in_slot(*slot, key.substr(slot->key.size() + 1))) { manifest.files[key] = info; }
            }
        }
        manifest.revision = new_revision(manifest);
        if (!m_cloud.write(manifest_path(game), write_manifest(manifest))) { return fail("the files were uploaded but manifest.json could not be written"); }
        for (const std::string &object : late) { m_cloud.remove(game_dir(game) + "/current/" + object); }   // only clutter now

        if (!save_state(game, manifest, plan.signature)) { return fail("uploaded, but the sync state could not be recorded"); }
        if (backupKind == "cloud") { prune_backups(game); }   // only now that the upload worked
        else if (backupKind == "conflict") { prune_conflicts(game); }
        Outcome done{true, false, true, "Uploaded " + std::to_string(copy.size()) + (copy.size() == 1 ? " file" : " files") + (del.empty() ? "" : ", removed " + std::to_string(del.size()) + " from the cloud") + "."};
        done.timing = "list " + seconds_text(tList) + ", backup " + seconds_text(tBackup) + ", files " + seconds_text(tUpload) + ", manifest " + seconds_text(lap.take());
        return done;
    }

    Outcome Syncer::pull(const std::string &game, const std::vector<Slot> &slots, const Plan &plan, bool keepCopy)
    {
        Lap lap;
        double tDownload = 0;
        struct Change { const Slot *slot; std::string rel; std::string key; };
        std::vector<Change> toWrite, toDelete;
        for (const Slot &slot : slots)
        {
            const auto remote = slot_files(plan.remote, slot);
            const auto local  = slot_files(plan.local, slot);
            for (const auto &[rel, info] : remote)
            {
                const auto mine = local.find(rel);
                if (mine == local.end() || !same_info(mine->second, info)) { toWrite.push_back({&slot, rel, slot.key + "/" + rel}); }
            }
            for (const auto &[rel, info] : local) { (void)info; if (!remote.count(rel)) { toDelete.push_back({&slot, rel, slot.key + "/" + rel}); } }
        }

        const std::string stageBase = "carryover/stage/" + game + "/", undoBase = "carryover/undo/" + game + "/";
        auto clear_under = [&](const std::string &base)
        {
            std::vector<FileEntry> entries;
            if (!m_files.exists(m_state) || !m_files.list(m_state, entries)) { return; }
            for (const FileEntry &entry : entries) { if (entry.path.compare(0, base.size(), base) == 0) { m_files.remove(m_state, entry.path); } }
        };
        auto clear_stage = [&]() { clear_under(stageBase); };
        clear_stage();   // what an interrupted pull left behind
        clear_under(undoBase);

        // 1. Each changed file is downloaded into a staging file on this device's own storage, converted to this device's form and checked against the manifest as
        //    it passes. Nothing here has been touched, and nothing is ever held whole.
        for (const Change &change : toWrite)
        {
            if (cancelled()) { clear_stage(); return stopped(); }
            std::unique_ptr<FileReader> remote;
            const int format = plan.remote.format;
            if (m_cloud.open_read(current_path(game, change.key, format), remote) != Result::Ok || !remote) { clear_stage(); return fail("could not download " + change.key + ". Nothing on this device was changed."); }
            const FileInfo &want = plan.remote.files.at(change.key);
            std::unique_ptr<FileWriter> writer = open_writer(m_files, m_state, stageBase + change.key);
            const ByteSink sink = [&writer](const char *data, size_t size) { return writer->write(data, size); };
            std::string streamError;
            // The cloud's file (unpacked first if the folder is compressed) is hashed in the cloud's form on its way into the conversion.
            Digest digest;
            Chain chain;
            bool ok = chain.build(change.slot->from_cloud, m_codec, change.rel, sink, streamError);
            if (ok)
            {
                const ByteSink into = [&](const char *data, size_t size) { digest.add(data, size); return !cancelled() && chain.write(data, size); };
                ok = format == 1 ? zstd::decompress(*remote, into, unpack_options(m_files, m_state, game, want.size), streamError) : pump(*remote, into, streamError);
                if (ok && !chain.finish()) { ok = false; streamError = "it is damaged or not in the form it should be"; }
            }
            if (!ok)
            {
                writer->abort(); clear_stage();
                if (cancelled()) { return stopped(); }
                return fail("could not download or convert " + change.key + " (" + streamError + "). Nothing on this device was changed.");
            }
            if (digest.size != want.size || digest.sum.hex() != want.sha256)
            {
                writer->abort(); clear_stage();
                return fail(change.key + " in the cloud does not match its manifest (another device may be uploading). Nothing on this device was changed; try again in a moment.");
            }
            if (!writer->commit()) { clear_stage(); return fail("could not keep the downloaded " + change.key + " on this device. Nothing on this device was changed."); }
        }

        if (cancelled()) { clear_stage(); return stopped(); }
        tDownload = lap.take();
        // 2. Keep what is about to be replaced, as Carryover does: all of this device's saves as a backup in the cloud (backups on) or as a safety copy on this device
        //    (backups off). The files being replaced are also held here until the write has worked, to undo it.
        const bool toCloud = m_keep > 0;
        std::string backupName, safetyName;
        if (keepCopy && !plan.local.files.empty() && (!toWrite.empty() || !toDelete.empty()))
        {
            std::string why;
            if (toCloud)
            {
                if (!back_up_local(game, slots, plan.local, "local", backupName, why)) { clear_stage(); return cancelled() ? stopped() : fail("This device's saves could not be backed up, so nothing was changed: " + why); }
            }
            else
            {
                safetyName = backup_name(m_clock.now(), m_device.name, "safety");
                if (!write_saves_zip(open_writer(m_files, m_state, safety_path(game, safetyName)), slots, plan.local, why))
                {
                    clear_stage();
                    return cancelled() ? stopped() : fail("could not keep a copy of this device's saves, so nothing was changed: " + why);
                }
            }
        }
        auto discard_copy = [&]()
        {
            if (!backupName.empty()) { m_cloud.remove(backups_dir(game) + "/" + backupName + ".zip"); }
            if (!safetyName.empty()) { m_files.remove(m_state, safety_path(game, safetyName)); }
        };
        if (cancelled()) { discard_copy(); clear_stage(); return stopped(); }   // the saves were not touched: the copy of them is not wanted
        const std::string folder = undoBase + m_clock.stamp();
        std::set<std::string> kept;
        auto keep_original = [&](const Change &change) -> bool
        {
            if (!m_files.exists(change.slot->root) || !open_local(m_files, change.slot->root, change.rel)) { return true; }   // not there: nothing to keep
            if (!copy_file(m_files, change.slot->root, change.rel, m_state, folder + "/" + change.key)) { return false; }
            kept.insert(change.key);
            return true;
        };
        for (const Change &change : toWrite) { if (!keep_original(change)) { discard_copy(); clear_stage(); clear_under(undoBase); return fail("could not keep a copy of this device's saves, so nothing was changed"); } }
        for (const Change &change : toDelete) { if (!keep_original(change)) { discard_copy(); clear_stage(); clear_under(undoBase); return fail("could not keep a copy of this device's saves, so nothing was changed"); } }

        // 3. Write, one file at a time from the staging copy. If any step fails, put everything back.
        std::vector<const Change *> done, doneDeletes;
        auto undo = [&]()
        {
            for (const Change *change : done)
            {
                if (kept.count(change->key)) { copy_file(m_files, m_state, folder + "/" + change->key, change->slot->root, change->rel); }
                else { m_files.remove(change->slot->root, change->rel); }
            }
            for (const Change *change : doneDeletes) { copy_file(m_files, m_state, folder + "/" + change->key, change->slot->root, change->rel); }
        };
        // After a failure the new copy is dropped only if the saves are exactly as it holds them again (Carryover's rule), so retries do not pile up copies.
        auto give_up = [&](const std::string &what) -> Outcome
        {
            undo();
            Manifest now;
            std::string why;
            const bool unchanged = scan(m_files, m_codec, slots, now, why) && same_files(&now, &plan.local);
            if (unchanged) { discard_copy(); }
            clear_stage();
            if (unchanged) { clear_under(undoBase); }
            return fail(what + (unchanged ? " This device's saves were put back as they were." : " This device's saves could not all be put back; what they were is in the backups."));
        };
        for (const Change &change : toWrite)
        {
            if (!m_files.make_dirs(change.slot->root) || !copy_file(m_files, m_state, stageBase + change.key, change.slot->root, change.rel)) { return give_up("could not write " + change.rel + "."); }
            done.push_back(&change);
        }
        for (const Change &change : toDelete)
        {
            if (!m_files.remove(change.slot->root, change.rel)) { return give_up("could not remove " + change.rel + "."); }
            doneDeletes.push_back(&change);
        }
        clear_stage();
        clear_under(undoBase);
        if (!backupName.empty()) { prune_backups(game); }   // only now that the download worked
        if (!safetyName.empty()) { prune_safety(game); }

        // The files here changed (and so did their times): the signature is of what is on disk now.
        std::string after, signatureError;
        list_signature(m_files, slots, after, signatureError);
        Manifest remembered = plan.remote;
        if (!save_state(game, remembered, after)) { return fail("saves were updated, but the sync state could not be recorded"); }
        Outcome result{true, true, false, "Downloaded " + std::to_string(toWrite.size()) + (toWrite.size() == 1 ? " file" : " files") + (toDelete.empty() ? "" : ", removed " + std::to_string(toDelete.size()) + " here") + "."};
        result.timing = "download and convert " + seconds_text(tDownload) + ", put in place " + seconds_text(lap.take());
        return result;
    }

    bool Syncer::back_up_cloud(const std::string &game, const Manifest &remote, const std::string &kind, std::string &error)
    {
        // A zip written as the files stream past (see ZipStream); nothing is held whole. It lists the files as they really are in the cloud.
        const std::string name = backup_name(m_clock.now(), m_device.name, kind);
        std::unique_ptr<FileWriter> writer = m_cloud.begin_write(backups_dir(game) + "/" + name + ".zip");
        if (!writer) { error = "could not write the backup"; return false; }
        auto give_up = [&](const std::string &why) { writer->abort(); error = why; return false; };
        ZipStream zip(*writer, m_clock.now());
        Manifest plain = remote;   // what is in the zip: uncompressed files, listed as they really are (an upload cut short may have left a file that is not what the manifest says)
        plain.format = 0;
        for (const auto &[key, info] : remote.files)
        {
            // A backup holds the files uncompressed, whatever the folder's form.
            std::string readError;
            const ByteSink sink = [this, &zip](const char *data, size_t size) { return !cancelled() && zip.write(data, size); };
            if (!zip.begin_entry(key)) { return give_up("could not write the backup"); }
            FileInfo actual = info;
            if (!read_current(m_cloud, m_files, m_state, game, key, remote.format, info, sink, readError, &actual)) { return give_up(readError); }
            if (!zip.end_entry()) { return give_up("could not write the backup"); }
            plain.files[key].size = actual.size;
            plain.files[key].sha256 = actual.sha256;
            plain.files[key].stored = 0;
        }
        const std::string manifestText = write_manifest(plain);
        if (!zip.begin_entry("manifest.json") || !zip.write(manifestText.data(), manifestText.size()) || !zip.end_entry()) { return give_up("could not write the backup"); }
        if (!zip.finish() || !writer->commit()) { error = "could not write the backup"; return false; }
        return true;   // old backups are pruned by the caller once the whole sync has worked, not here: a sync that keeps failing makes a backup on every try
    }

    bool Syncer::set_pinned(const std::string &game, const std::string &name, bool pinned, std::string &error)
    {
        const std::vector<std::string> copies = safety_names(game);
        if (std::find(copies.begin(), copies.end(), name) != copies.end()) { error = "a copy kept on this device cannot be pinned"; return false; }
        std::vector<std::string> pins;
        backups(game, &pins);
        const auto found = std::find(pins.begin(), pins.end(), name);
        if (pinned == (found != pins.end())) { return true; }
        if (pinned) { pins.push_back(name); } else { pins.erase(found); }
        Json list = Json::array();
        for (const std::string &n : pins) { list.push(n); }
        if (!m_cloud.write(pins_path(game), list.dump(true))) { error = "could not keep the backup"; return false; }
        return true;
    }

    bool Syncer::delete_backup(const std::string &game, const std::string &name, std::string &error)
    {
        const std::vector<std::string> copies = safety_names(game);
        if (std::find(copies.begin(), copies.end(), name) != copies.end())
        {
            if (!m_files.remove(m_state, safety_path(game, name))) { error = "could not delete the copy"; return false; }
            return true;
        }
        const std::vector<std::string> names = backups(game);
        if (std::find(names.begin(), names.end(), name) == names.end()) { error = "that backup is already gone"; return false; }
        if (!set_pinned(game, name, false, error)) { return false; }
        if (!m_cloud.remove(backups_dir(game) + "/" + name + ".zip")) { error = "could not delete the backup"; return false; }
        return true;
    }

    bool Syncer::back_up_local(const std::string &game, const std::vector<Slot> &slots, const Manifest &saves, const std::string &kind, std::string &name, std::string &error)
    {
        // A zip written as the files stream past; nothing is held whole. The files are in the cloud's form, which is what a restore on any device puts back.
        name = backup_name(m_clock.now(), m_device.name, kind);
        return write_saves_zip(m_cloud.begin_write(backups_dir(game) + "/" + name + ".zip"), slots, saves, error);
    }

    bool Syncer::write_saves_zip(std::unique_ptr<FileWriter> writer, const std::vector<Slot> &slots, const Manifest &saves, std::string &error)
    {
        if (!writer) { error = "could not write the backup"; return false; }
        auto give_up = [&](const std::string &why) { writer->abort(); error = why; return false; };
        ZipStream zip(*writer, m_clock.now());
        Manifest local = saves;
        for (const auto &[key, want] : local.files)
        {
            const Slot *slot = nullptr;
            for (const Slot &candidate : slots) { if (key.compare(0, candidate.key.size() + 1, candidate.key + "/") == 0) { slot = &candidate; break; } }
            if (!slot) { return give_up("could not find the save location of " + key); }
            const std::string rel = key.substr(slot->key.size() + 1);
            std::unique_ptr<FileReader> reader = open_local(m_files, slot->root, rel);
            if (!reader || !zip.begin_entry(key)) { return give_up("could not read " + key + " on this device"); }
            Digest digest;
            const ByteSink sink = [this, &digest, &zip](const char *data, size_t size) { digest.add(data, size); return !cancelled() && zip.write(data, size); };
            std::string streamError;
            if (!stream_convert(slot->to_cloud, m_codec, rel, *reader, sink, streamError)) { return give_up("could not back up " + key + ": " + streamError); }
            if (digest.size != want.size || digest.sum.hex() != want.sha256) { return give_up(key + " changed while it was being backed up; try again"); }
            if (!zip.end_entry()) { return give_up("could not write the backup"); }
        }
        local.device      = m_device.id;
        local.device_name = m_device.name;
        local.time        = format_time(m_clock.now());
        local.format      = 0;
        local.revision    = new_revision(local);
        for (auto &[key, info] : local.files) { info.stored = 0; }
        const std::string manifestText = write_manifest(local);
        if (!zip.begin_entry("manifest.json") || !zip.write(manifestText.data(), manifestText.size()) || !zip.end_entry()) { return give_up("could not write the backup"); }
        if (!zip.finish() || !writer->commit()) { error = "could not write the backup"; return false; }
        return true;
    }

    Outcome Syncer::back_up_now(const std::string &game, const std::vector<Slot> &slots)
    {
        std::string error;
        if (!check_slots(game, slots, error)) { return fail(error); }
        Manifest local;
        if (!scan(m_files, m_codec, slots, local, error)) { return fail(error); }
        if (local.files.empty()) { return fail("This device has no saves to back up."); }
        // Carryover's "Back up now": pinned, so it is never pruned.
        std::string name;
        if (!back_up_local(game, slots, local, "manual", name, error)) { return fail(error); }
        if (!set_pinned(game, name, true, error)) { return fail(error); }
        Outcome out{true, false, false, "Backup saved and pinned: " + std::to_string(local.files.size()) + (local.files.size() == 1 ? " file." : " files.")};
        return out;
    }

    std::vector<std::string> Syncer::backups(const std::string &game, std::vector<std::string> *pinned)
    {
        std::vector<std::string> names;
        std::vector<CloudEntry> entries;
        if (m_cloud.list(backups_dir(game), entries) == Result::Ok)
        {
            for (const CloudEntry &entry : entries)
            {
                if (!entry.is_dir && entry.name.size() > 4 && entry.name.compare(entry.name.size() - 4, 4, ".zip") == 0) { names.push_back(entry.name.substr(0, entry.name.size() - 4)); }
            }
        }
        std::sort(names.begin(), names.end());   // the time prefix sorts chronologically
        if (pinned)
        {
            pinned->clear();
            std::string text;
            Json json;
            if (m_cloud.read(pins_path(game), text) == Result::Ok && Json::parse(text, json)) { for (const Json &item : json.items()) { if (item.is_string()) { pinned->push_back(item.str()); } } }
        }
        return names;
    }

    void Syncer::prune_backups(const std::string &game)
    {
        if (m_keep <= 0) { return; }
        std::vector<std::string> pinned;
        std::vector<std::string> names = backups(game, &pinned);
        std::vector<std::string> unpinned;
        for (const std::string &name : names) { if (std::find(pinned.begin(), pinned.end(), name) == pinned.end()) { unpinned.push_back(name); } }
        for (size_t i = 0; i + static_cast<size_t>(m_keep) < unpinned.size(); ++i)
        {
            if (unpinned[i] == m_protectBackup) { continue; }
            m_cloud.remove(backups_dir(game) + "/" + unpinned[i] + ".zip");
        }
    }

    void Syncer::prune_conflicts(const std::string &game)
    {
        // With backups off nothing else prunes, and no other kind is touched: the player may have made those while backups were on. Pinned ones stay and do not count.
        std::vector<std::string> pinned;
        std::vector<std::string> names = backups(game, &pinned);
        std::vector<std::string> conflicts;
        for (const std::string &name : names)
        {
            if (std::find(pinned.begin(), pinned.end(), name) == pinned.end() && name.size() > 9 && name.compare(name.size() - 9, 9, "_conflict") == 0) { conflicts.push_back(name); }
        }
        for (size_t i = 0; i + CONFLICT_KEEP < conflicts.size(); ++i)
        {
            if (conflicts[i] != m_protectBackup) { m_cloud.remove(backups_dir(game) + "/" + conflicts[i] + ".zip"); }
        }
    }

    std::vector<std::string> Syncer::safety_names(const std::string &game)
    {
        std::vector<std::string> names;
        std::vector<FileEntry> entries;
        const std::string base = "carryover/safety/" + game + "/";
        if (!m_files.exists(m_state) || !m_files.list(m_state, entries)) { return names; }
        for (const FileEntry &entry : entries)
        {
            if (entry.path.compare(0, base.size(), base) != 0 || entry.path.size() <= base.size() + 4) { continue; }
            const std::string file = entry.path.substr(base.size());
            if (file.find('/') == std::string::npos && file.compare(file.size() - 4, 4, ".zip") == 0) { names.push_back(file.substr(0, file.size() - 4)); }
        }
        std::sort(names.begin(), names.end());
        return names;
    }

    void Syncer::prune_safety(const std::string &game)
    {
        const std::vector<std::string> names = safety_names(game);
        const size_t keep = m_safety > 0 ? static_cast<size_t>(m_safety) : 5;
        for (size_t i = 0; i + keep < names.size(); ++i)
        {
            if (names[i] != m_protectBackup) { m_files.remove(m_state, safety_path(game, names[i])); }
        }
    }

    std::vector<Syncer::BackupInfo> Syncer::list_backups(const std::string &game)
    {
        std::vector<std::string> pinned;
        std::vector<std::string> names = backups(game, &pinned);
        std::set<std::string> onDevice;
        for (const std::string &name : safety_names(game))
        {
            if (std::find(names.begin(), names.end(), name) == names.end()) { onDevice.insert(name); }
        }
        names.insert(names.end(), onDevice.begin(), onDevice.end());
        std::sort(names.begin(), names.end());
        std::vector<BackupInfo> out;
        for (auto it = names.rbegin(); it != names.rend(); ++it)
        {
            BackupInfo info;
            info.name   = *it;
            info.pinned = std::find(pinned.begin(), pinned.end(), *it) != pinned.end();
            info.on_device = onDevice.count(*it) != 0;
            // "<time>_<device>_<kind>": the time has no underscore, the kind is the last part, and the device (which may have underscores) is what is between.
            const size_t first = it->find('_'), last = it->rfind('_');
            if (first != std::string::npos && last != std::string::npos && last > first)
            {
                int y = 0, mo = 0, d = 0, h = 0, mi = 0, sec = 0, ms = 0;
                if (std::sscanf(it->c_str(), "%4d%2d%2dT%2d%2d%2d.%3dZ", &y, &mo, &d, &h, &mi, &sec, &ms) == 7)
                {
                    info.time = static_cast<double>(days_from_civil(y, static_cast<unsigned>(mo), static_cast<unsigned>(d)) * 86400 + h * 3600 + mi * 60 + sec) + ms / 1000.0;
                }
                info.device = it->substr(first + 1, last - first - 1);
                info.kind   = it->substr(last + 1);
            }
            out.push_back(std::move(info));
        }
        return out;
    }

    Outcome Syncer::restore_backup(const std::string &game, const std::vector<Slot> &slots, const std::string &name)
    {
        std::string error;
        if (!check_slots(game, slots, error)) { return fail(error); }
        if (name.empty() || name.find_first_of("/\\") != std::string::npos || name.find("..") != std::string::npos) { return fail("that is not a backup name"); }
        const std::vector<std::string> copies = safety_names(game);
        const bool onDevice = std::find(copies.begin(), copies.end(), name) != copies.end();
        if (!onDevice)
        {
            const std::vector<std::string> known = backups(game);
            if (std::find(known.begin(), known.end(), name) == known.end()) { return fail("That backup is not on the cloud any more."); }
        }
        FolderCloud device(m_files, m_state);   // a safety copy is a zip like a backup, on this device
        Cloud &source = onDevice ? static_cast<Cloud &>(device) : m_cloud;
        const std::string zipPath = onDevice ? safety_path(game, name) : backups_dir(game) + "/" + name + ".zip";
        auto slot_of = [&](const std::string &key) -> const Slot * { for (const Slot &s : slots) { if (key.compare(0, s.key.size() + 1, s.key + "/") == 0) { return &s; } } return nullptr; };

        // 1. Read the backup: its directory, its manifest, and every file it holds for these slots, checked whole before anything is touched.
        std::vector<ZipEntryInfo> entries;
        if (!zip_list(source, zipPath, entries, error)) { return fail("The backup cannot be read: " + error + ". Nothing was changed."); }
        std::string manifestText;
        Manifest backed;
        if (!zip_read_entry(source, zipPath, entries, m_codec, "manifest.json", manifestText, error) || !parse_manifest(manifestText, backed)) { return fail("The backup cannot be read: it has no usable list of its files. Nothing was changed."); }
        std::map<std::string, const ZipEntryInfo *> wanted;
        for (const ZipEntryInfo &entry : entries)
        {
            if (entry.directory || entry.name == "manifest.json") { continue; }
            const Slot *slot = slot_of(entry.name);
            if (!slot || !is_safe_relative_path(entry.name) || !in_slot(*slot, entry.name.substr(slot->key.size() + 1))) { continue; }
            wanted[entry.name] = &entry;
        }
        if (wanted.empty()) { return fail("That backup holds no saves for this game's save locations here. Nothing was changed."); }
        for (const auto &[key, entry] : wanted)
        {
            const auto info = backed.files.find(key);
            if (info == backed.files.end() || info->second.size != entry->size) { return fail("The backup cannot be trusted: its list of files does not match its contents. Nothing was changed."); }
        }
        {
            std::map<std::string, Digest> digests;
            const bool ok = zip_extract(source, zipPath, entries, m_codec, [&](const ZipEntryInfo &entry) -> ZipDestination
            {
                ZipDestination destination;
                if (!wanted.count(entry.name)) { return destination; }
                Digest *digest = &digests[entry.name];
                destination.sink = [digest](const char *data, size_t size) { digest->add(data, size); return true; };
                destination.done = [&digests, &backed, key = entry.name]() { return digests[key].sum.hex() == backed.files.at(key).sha256; };
                return destination;
            }, error);
            if (!ok) { return fail("The backup is damaged (" + error + "). Nothing was changed."); }
        }

        // 2. Backups first, as Carryover takes them: this device's saves, always (a restore overwrites them); the cloud's when backups are on, or when this device never
        //    had them. None is pinned.
        Plan plan;
        if (!this->plan(game, slots, plan, error)) { return fail(error); }
        bool differs = false;
        for (const auto &[key, entry] : wanted)
        {
            (void)entry;
            const auto mine = plan.remote.files.find(key);
            if (mine == plan.remote.files.end() || mine->second.sha256 != backed.files.at(key).sha256) { differs = true; }
        }
        for (const auto &[key, info] : plan.remote.files) { (void)info; if (!wanted.count(key)) { differs = true; } }
        const bool unseen = !plan.has_last || !same_files(&plan.remote, &plan.last);
        const std::string cloudKind = !differs || !plan.has_remote || plan.remote.files.empty() ? "" : m_keep > 0 ? "cloud" : unseen ? "conflict" : "";
        // A backup is named by the moment it is made: never write a new one over the very file being restored from.
        if (backup_name(m_clock.now(), m_device.name, "local") == name || (!cloudKind.empty() && backup_name(m_clock.now(), m_device.name, cloudKind) == name)) { return fail("That backup was made this very moment. Try again in a second. Nothing was changed."); }
        m_protectBackup = name;
        const Release protectDone{m_protectBackup};
        std::string mine;
        if (!plan.local.files.empty() && !back_up_local(game, slots, plan.local, "local", mine, error)) { return fail("This device's saves could not be backed up, so nothing was changed: " + error); }
        if (!cloudKind.empty() && !back_up_cloud(game, plan.remote_all, cloudKind, error)) { return fail("The cloud's current saves could not be backed up, so nothing was changed: " + error); }
        const std::string saved = !cloudKind.empty() ? " Drive's previous saves are in the newest backups." : !mine.empty() ? " What this device had is in the newest backup." : "";

        // 3. The cloud's files become the backup's.
        std::vector<std::string> listed;
        if (!list_cloud_files(game_dir(game) + "/current", "", listed)) { return fail("could not list the cloud folder"); }
        const int format = plan.has_remote ? plan.remote.format : 1;   // the folder keeps its form
        std::map<std::string, uint64_t> stored;
        {
            std::unique_ptr<FileWriter> writer;
            bool failed = false;
            const bool ok = zip_extract(source, zipPath, entries, m_codec, [&](const ZipEntryInfo &entry) -> ZipDestination
            {
                ZipDestination destination;
                if (!wanted.count(entry.name)) { return destination; }
                writer = m_cloud.begin_write(current_path(game, entry.name, format));
                if (!writer) { failed = true; return destination; }
                zstd::PackWriter *packer = nullptr;
                if (format == 1) { auto wrapped = std::make_unique<zstd::PackWriter>(std::move(writer)); packer = wrapped.get(); writer = std::move(wrapped); }
                FileWriter *w = writer.get();
                const std::string name = entry.name;
                destination.sink  = [w](const char *data, size_t size) { return w->write(data, size); };
                destination.done  = [w, packer, name, &stored]() { if (!w->commit()) { return false; } if (packer) { stored[name] = packer->stored(); } return true; };
                destination.abort = [w]() { w->abort(); };
                return destination;
            }, error);
            if (!ok || failed) { return fail("The saves could not be put back on the cloud (" + (error.empty() ? std::string("could not start a file") : error) + ")." + saved); }
        }
        for (const std::string &object : listed)
        {
            std::string key;
            if (!logical_name(object, format, key)) { continue; }
            const Slot *slot = slot_of(key);
            if (!slot || !in_slot(*slot, key.substr(slot->key.size() + 1)) || wanted.count(key)) { continue; }
            if (!m_cloud.remove(current_path(game, key, format))) { return fail("could not remove " + key + " from the cloud"); }
        }
        std::string text;
        Manifest current;
        const Result now = m_cloud.read(manifest_path(game), text);
        if (now == Result::Error) { return fail("could not reach the cloud"); }
        const bool exists = now == Result::Ok && parse_manifest(text, current);
        if (exists != plan.has_remote || (exists && current.revision != plan.remote.revision)) { return fail("The cloud's saves changed while restoring (another device uploaded)." + saved); }
        Manifest manifest;
        manifest.device      = m_device.id;
        manifest.device_name = m_device.name;
        manifest.time        = format_time(m_clock.now());
        if (exists)
        {
            for (const auto &[key, info] : current.files)
            {
                const Slot *slot = slot_of(key);
                if (!slot || !in_slot(*slot, key.substr(slot->key.size() + 1))) { manifest.files[key] = info; }
            }
        }
        manifest.format = format;
        for (const auto &[key, entry] : wanted)
        {
            (void)entry;
            FileInfo info = backed.files.at(key);
            info.stored = format == 1 ? stored[key] : 0;
            manifest.files[key] = info;
        }
        manifest.revision = new_revision(manifest);
        if (!m_cloud.write(manifest_path(game), write_manifest(manifest))) { return fail("the files were put back but manifest.json could not be written"); }

        // 4. This device follows the cloud; what it had was backed up above.
        Plan after;
        if (!this->plan(game, slots, after, error)) { return fail("The cloud has the restored saves, but this device could not be updated: " + error); }
        Outcome pulled = pull(game, slots, after, false);
        if (!pulled.ok) { return fail("The cloud has the restored saves, but this device could not be updated: " + pulled.message); }
        pulled.changed_cloud = true;
        if (cloudKind == "conflict") { prune_conflicts(game); }
        prune_backups(game);   // only now that the restore worked (does nothing with backups off)
        pulled.message = std::string("Backup restored and uploaded.") + (mine.empty() ? "" : " The saves this device had were backed up first, so this can be undone.");
        return pulled;
    }

    bool Syncer::probe(const std::string &game, const std::vector<Slot> &slots, Probe &out, std::string &error)
    {
        if (!check_slots(game, slots, error)) { return false; }
        Probe probe;
        Manifest last;
        std::string savedSignature;
        const bool hasLast = load_state(game, last, savedSignature);
        probe.first = !hasLast;
        std::string current;
        if (!list_signature(m_files, slots, current, error)) { return false; }
        probe.local_changed = current != savedSignature;

        std::string text;
        const Result remote = m_cloud.read(manifest_path(game), text);
        if (remote == Result::Error) { error = "could not reach the cloud"; return false; }
        if (remote == Result::NotFound) { probe.cloud_changed = hasLast; }
        else
        {
            Manifest parsed;
            if (!parse_manifest(text, parsed)) { error = "the cloud's manifest.json is damaged or not in a form this version understands"; return false; }
            probe.cloud_changed = !hasLast || parsed.revision != last.revision;
        }
        out = probe;
        return true;
    }

    bool Syncer::local_changed(const std::string &game, const std::vector<Slot> &slots, bool &changed, std::string &signature, std::string &error)
    {
        if (!check_slots(game, slots, error)) { return false; }
        if (!list_signature(m_files, slots, signature, error)) { return false; }
        Manifest last;
        std::string saved;
        changed = !load_state(game, last, saved) || signature != saved;
        return true;
    }

    std::string Syncer::last_revision(const std::string &game)
    {
        Manifest last;
        std::string signature;
        return load_state(game, last, signature) ? last.revision : std::string();
    }

    bool Syncer::acquire_lock(const std::string &game)
    {
        if (!safe_name(game)) { return false; }
        return m_cloud.write(lock_path(game), write_lock(Lock{m_device.id, m_device.name, format_time(m_clock.now())}));
    }

    bool Syncer::lock_elsewhere(const std::string &game, Lock &out)
    {
        if (!safe_name(game)) { return false; }
        std::string text;
        Lock lock;
        if (m_cloud.read(lock_path(game), text) != Result::Ok || !parse_lock(text, lock) || lock.device == m_device.id) { return false; }
        const double since = parse_time(lock.since);
        if (since >= 0 && m_clock.now() - since >= LOCK_STALE_SECONDS) { return false; }
        out = lock;
        return true;
    }

    bool Syncer::release_lock(const std::string &game)
    {
        if (!safe_name(game)) { return false; }
        std::string text;
        Lock lock;
        const Result result = m_cloud.read(lock_path(game), text);
        if (result == Result::NotFound) { return true; }
        if (result != Result::Ok || !parse_lock(text, lock) || lock.device != m_device.id) { return result == Result::Ok; }   // someone else's lock stays
        return m_cloud.remove(lock_path(game));
    }
} // namespace gss::carryover

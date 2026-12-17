#include "gss/zipread.hpp"

#include <algorithm>
#include <cstring>

namespace gss
{
    namespace
    {
        constexpr size_t PIECE = 16 * 1024;
        constexpr size_t TAIL = 1u << 20;   // the end of the file kept while it passes: the directory is in it

        uint32_t crc32_next(uint32_t crc, const char *data, size_t size)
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

        uint32_t get16(const std::string &s, size_t at) { return static_cast<unsigned char>(s[at]) | (static_cast<uint32_t>(static_cast<unsigned char>(s[at + 1])) << 8); }
        uint32_t get32(const std::string &s, size_t at) { return get16(s, at) | (get16(s, at + 2) << 16); }

        bool open_file(Cloud &cloud, const std::string &path, std::unique_ptr<FileReader> &reader, std::string &error)
        {
            if (cloud.open_read(path, reader) != Result::Ok || !reader) { error = "could not open the backup file"; return false; }
            return true;
        }

        /// Reads `count` bytes (all of them or fails).
        bool read_exact(FileReader &reader, char *buffer, size_t count)
        {
            size_t done = 0;
            while (done < count)
            {
                const size_t got = reader.read(buffer + done, count - done);
                if (got == 0) { return false; }
                done += got;
            }
            return true;
        }

        bool skip(FileReader &reader, uint64_t count)
        {
            std::vector<char> scratch(PIECE);
            while (count > 0)
            {
                const size_t want = static_cast<size_t>(std::min<uint64_t>(count, scratch.size()));
                const size_t got = reader.read(scratch.data(), want);
                if (got == 0) { return false; }
                count -= got;
            }
            return true;
        }
    } // namespace

    bool zip_list(Cloud &cloud, const std::string &path, std::vector<ZipEntryInfo> &out, std::string &error)
    {
        out.clear();
        std::unique_ptr<FileReader> reader;
        if (!open_file(cloud, path, reader, error)) { return false; }
        const uint64_t total = reader->size();
        if (total < 22) { error = "the backup file is too short to be a zip"; return false; }
        // Stream through, keeping only the last TAIL bytes.
        std::string tail;
        uint64_t seen = 0;
        std::vector<char> piece(PIECE);
        for (;;)
        {
            const size_t got = reader->read(piece.data(), piece.size());
            if (got == 0) { break; }
            seen += got;
            tail.append(piece.data(), got);
            if (tail.size() > TAIL + PIECE) { tail.erase(0, tail.size() - TAIL); }
        }
        if (seen != total) { error = "the backup file could not be read to its end"; return false; }
        if (tail.size() > TAIL) { tail.erase(0, tail.size() - TAIL); }

        // The end-of-central-directory record: the last 0x06054b50 whose comment length reaches exactly the end.
        size_t eocd = std::string::npos;
        for (size_t i = tail.size() - 22 + 1; i-- > 0;)
        {
            if (get32(tail, i) == 0x06054B50 && i + 22 + get16(tail, i + 20) == tail.size()) { eocd = i; break; }
        }
        if (eocd == std::string::npos) { error = "this is not a zip file (no directory at its end)"; return false; }
        const uint32_t entries = get16(tail, eocd + 10), dirSize = get32(tail, eocd + 12), dirOffset = get32(tail, eocd + 16);
        if (get16(tail, eocd + 8) != entries || entries == 0xFFFF || dirSize == 0xFFFFFFFFu || dirOffset == 0xFFFFFFFFu) { error = "this zip file is of a kind this app cannot read (too big, or in pieces)"; return false; }
        const uint64_t tailStart = total - tail.size();
        if (dirOffset < tailStart || dirOffset + static_cast<uint64_t>(dirSize) > total) { error = "the zip file's directory is too large to read here"; return false; }
        size_t at = static_cast<size_t>(dirOffset - tailStart);
        const size_t end = at + dirSize;
        for (uint32_t n = 0; n < entries; ++n)
        {
            if (at + 46 > end || get32(tail, at) != 0x02014B50) { error = "the zip file's directory is damaged"; return false; }
            const uint32_t flags = get16(tail, at + 8), method = get16(tail, at + 10), crc = get32(tail, at + 16);
            const uint32_t comp = get32(tail, at + 20), size = get32(tail, at + 24), nameLen = get16(tail, at + 28), extraLen = get16(tail, at + 30), commentLen = get16(tail, at + 32), offset = get32(tail, at + 42);
            if (at + 46 + nameLen + extraLen + commentLen > end) { error = "the zip file's directory is damaged"; return false; }
            if (flags & 1) { error = "this zip file is encrypted"; return false; }
            if (comp == 0xFFFFFFFFu || size == 0xFFFFFFFFu || offset == 0xFFFFFFFFu) { error = "this zip file is of a kind this app cannot read (too big)"; return false; }
            ZipEntryInfo info;
            info.name       = tail.substr(at + 46, nameLen);
            info.method     = method;
            info.compressed = comp;
            info.size       = size;
            info.crc        = crc;
            info.offset     = offset;
            info.directory  = !info.name.empty() && info.name.back() == '/';
            out.push_back(std::move(info));
            at += 46 + nameLen + extraLen + commentLen;
        }
        std::stable_sort(out.begin(), out.end(), [](const ZipEntryInfo &a, const ZipEntryInfo &b) { return a.offset < b.offset; });
        return true;
    }

    bool zip_extract(Cloud &cloud, const std::string &path, const std::vector<ZipEntryInfo> &entries, Codec *codec, const ZipOpen &open, std::string &error)
    {
        std::unique_ptr<FileReader> reader;
        if (!open_file(cloud, path, reader, error)) { return false; }
        uint64_t position = 0;
        std::vector<char> piece(PIECE);
        for (const ZipEntryInfo &entry : entries)
        {
            if (entry.directory) { continue; }
            ZipDestination destination = open(entry);
            if (!destination.sink) { continue; }
            auto fail = [&](const std::string &why) { if (destination.abort) { destination.abort(); } error = entry.name + ": " + why; return false; };
            if (entry.offset < position) { return fail("the zip file lists its entries out of order"); }
            if (!skip(*reader, entry.offset - position)) { return fail("the zip file ended early"); }
            std::string header(30, '\0');
            if (!read_exact(*reader, header.data(), 30) || get32(header, 0) != 0x04034B50) { return fail("the zip file is damaged (no entry here)"); }
            const uint32_t nameLen = get16(header, 26), extraLen = get16(header, 28);
            if (!skip(*reader, static_cast<uint64_t>(nameLen) + extraLen)) { return fail("the zip file ended early"); }
            position = entry.offset + 30 + nameLen + extraLen;

            uint32_t crc = 0;
            uint64_t produced = 0;
            const ByteSink checked = [&](const char *data, size_t size) { crc = crc32_next(crc, data, size); produced += size; return destination.sink(data, size); };
            std::unique_ptr<ByteStream> inflater;
            if (entry.method == 8)
            {
                inflater = codec ? codec->inflate_raw_stream(checked) : nullptr;
                if (!inflater) { return fail("this app cannot unpack compressed backups on this device"); }
            }
            else if (entry.method != 0) { return fail("it is packed in a way this app cannot read"); }

            uint64_t left = entry.compressed;
            while (left > 0)
            {
                const size_t want = static_cast<size_t>(std::min<uint64_t>(left, piece.size()));
                const size_t got = reader->read(piece.data(), want);
                if (got == 0) { return fail("the zip file ended early"); }
                left -= got;
                position += got;
                if (inflater ? !inflater->write(piece.data(), got) : !checked(piece.data(), got)) { return fail("could not unpack it or keep it"); }
            }
            if (inflater && !inflater->finish()) { return fail("it is damaged (the compressed data is incomplete)"); }
            if (produced != entry.size || crc != entry.crc) { return fail("it is damaged (its size or checksum is wrong)"); }
            if (destination.done && !destination.done()) { error = entry.name + ": could not be kept"; return false; }
        }
        return true;
    }

    bool zip_read_entry(Cloud &cloud, const std::string &path, const std::vector<ZipEntryInfo> &entries, Codec *codec, const std::string &name, std::string &out, std::string &error, size_t limit)
    {
        bool found = false;
        for (const ZipEntryInfo &entry : entries) { if (entry.name == name) { if (entry.size > limit) { error = name + " is too large"; return false; } found = true; } }
        if (!found) { error = "the backup has no " + name; return false; }
        out.clear();
        std::string text;
        bool kept = false;
        const bool ok = zip_extract(cloud, path, entries, codec, [&](const ZipEntryInfo &entry) -> ZipDestination
        {
            ZipDestination destination;
            if (entry.name != name) { return destination; }
            destination.sink  = [&text](const char *data, size_t size) { text.append(data, size); return true; };
            destination.done  = [&kept]() { kept = true; return true; };
            return destination;
        }, error);
        if (!ok) { return false; }
        if (!kept) { error = "the backup has no " + name; return false; }
        out = std::move(text);
        return true;
    }
} // namespace gss

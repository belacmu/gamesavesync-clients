// Reading a zip file that is too big to hold whole (a Carryover backup). Written for the shapes Carryover's own apps and this core write: entries stored or deflated,
// sizes and CRC after the data (a "data descriptor"), the real sizes in the central directory at the end. Fixed memory: the file is read in pieces, twice (the end
// first, for the directory; then the entries in order). Zip64 (4 GB) and encryption are not supported and are refused with a plain message.
#pragma once
#include "gss/adapters.hpp"
#include "gss/cloud.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace gss
{
    struct ZipEntryInfo
    {
        std::string name;
        uint32_t method{};      // 0 stored, 8 deflated
        uint64_t compressed{};
        uint64_t size{};        // uncompressed
        uint32_t crc{};
        uint64_t offset{};      // of the entry's local header
        bool directory{};
    };

    /// The entries of the zip file at `path` in the cloud, in the order they are stored. False, with the reason, if it is not a zip this reader can read.
    bool zip_list(Cloud &cloud, const std::string &path, std::vector<ZipEntryInfo> &out, std::string &error);

    /// Where one entry's bytes go. `sink` gets the uncompressed bytes in pieces; `done` is called once, after the last piece, only if the size and CRC were right (false:
    /// the consumer could not keep the file). Return a null sink to skip the entry.
    struct ZipDestination
    {
        ByteSink sink;
        std::function<bool()> done;
        std::function<void()> abort;   // called if the entry turned out damaged, or the sink refused
    };
    using ZipOpen = std::function<ZipDestination(const ZipEntryInfo &)>;

    /// Streams every entry for which `open` gives a destination, in file order. `entries` is what zip_list gave. Deflated entries need `codec` to support inflate_raw_stream.
    bool zip_extract(Cloud &cloud, const std::string &path, const std::vector<ZipEntryInfo> &entries, Codec *codec, const ZipOpen &open, std::string &error);

    /// One small entry whole (a manifest.json); refused above `limit` bytes.
    bool zip_read_entry(Cloud &cloud, const std::string &path, const std::vector<ZipEntryInfo> &entries, Codec *codec, const std::string &name, std::string &out, std::string &error, size_t limit = 4u << 20);
} // namespace gss

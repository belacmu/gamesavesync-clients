// Zstandard (RFC 8878), as far as shared saves need it. Carryover 0.8 stores cloud saves compressed, each file as "<name>.zst".
//
// Reading: a decoder written for little memory. Carryover's compressor asks for an 8 MiB window for any save past a few hundred KB, which a Switch
// background job (2 MiB heap) does not have, so only the recent output is kept in memory and, when a save is longer than that, the older part is read
// back from a scratch file. The frame's own checksum is not checked: every file is checked against the size and SHA-256 in the cloud's manifest.
//
// Writing: a compressor for little memory (under half a megabyte): blocks of up to 60 KiB, looking back 64 KiB. Every compressed block is unpacked again and compared
// with what went in before it is sent; one that did not come out the same, or did not get smaller, is sent as it is.
#pragma once
#include "gss/adapters.hpp"

#include <functional>
#include <memory>
#include <string>

namespace gss::zstd
{
    struct Options
    {
        size_t memory{8u << 20};                                    // history kept in memory (at least 256 KiB is used)
        std::function<std::unique_ptr<Scratch>()> scratch;          // asked for only when a save is longer than `memory`; empty or null result: such a save cannot be read here
        uint64_t max_output{~0ull};                                 // more than this is refused (the manifest says how long the file is)
    };

    /// A scratch file at `path` (its folder exists), removed again when the object goes. Null if it cannot be made.
    std::unique_ptr<Scratch> file_scratch(const std::string &path);

    /// Decompresses every frame of `in` into `out`. False, with the reason, if the data is damaged, needs something this device has not, or `out` refuses.
    bool decompress(FileReader &in, const ByteSink &out, const Options &options, std::string &error);

    /// Compresses what is written to it into one zstd frame, written to `target` as it comes.
    class PackWriter : public FileWriter
    {
        public:
            explicit PackWriter(std::unique_ptr<FileWriter> target);
            ~PackWriter() override;
            bool write(const char *data, size_t size) override;
            bool commit() override;
            void abort() override;
            /// The length of the frame written, known after commit().
            uint64_t stored() const { return m_stored; }

        private:
            struct Packer;
            bool block(bool last);
            bool put(const char *data, size_t size);
            std::unique_ptr<FileWriter> m_target;
            std::unique_ptr<Packer> m_packer;
            uint64_t m_stored{0};
            bool m_started{false};
            bool m_ok{true};
    };
} // namespace gss::zstd

// Zstandard (RFC 8878), as far as shared saves need it. Carryover 0.8 stores cloud saves compressed, each file as "<name>.zst".
//
// Reading: a decoder written for little memory. Carryover's compressor asks for an 8 MiB window for any save past a few hundred KB, which a Switch
// background job (2 MiB heap) does not have, so only the recent output is kept in memory and, when a save is longer than that, the older part is read
// back from a scratch file. The frame's own checksum is not checked: every file is checked against the size and SHA-256 in the cloud's manifest.
//
// Writing: frames of uncompressed blocks. Valid zstd that Carryover reads, so a folder that is already compressed can be added to without mixing forms.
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

    /// Wraps what is written to it in one zstd frame of uncompressed blocks, written to `target` as it comes.
    class StoreWriter : public FileWriter
    {
        public:
            explicit StoreWriter(std::unique_ptr<FileWriter> target);
            bool write(const char *data, size_t size) override;
            bool commit() override;
            void abort() override;
            /// The length of the frame written, known after commit().
            uint64_t stored() const { return m_stored; }
            /// The length of the frame for `size` bytes of content.
            static uint64_t stored_size(uint64_t size);

        private:
            bool block(bool last);
            bool put(const char *data, size_t size);
            std::unique_ptr<FileWriter> m_target;
            std::string m_pending;
            uint64_t m_stored{0};
            bool m_started{false};
            bool m_ok{true};
    };
} // namespace gss::zstd

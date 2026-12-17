// Applying a downloaded version in fixed memory: the compressed bundle is unpacked piece by piece, each file is checked
// against its manifest hash while it streams past, converted by the recipe's transform (also piece by piece), and written
// to a temporary file. Nothing replaces a real file until commit(), so a failed or damaged download changes nothing.
#pragma once
#include "gss/adapters.hpp"
#include "gss/layout.hpp"
#include "gss/recipe.hpp"

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace gss
{
    /// True if this codec can inflate and (when `needDeflate`) deflate as streams.
    bool can_stream(Codec *codec, bool needDeflate);

    /// Reads the files in `expected` (path -> sha256) from `root` in pieces, checks each against its hash as it goes, and
    /// deflates them into one bundle ("path\nsize\nbytes" records) held only in compressed form.
    bool pack_bundle(FileAccess &files, Codec &codec, const std::string &root, const std::map<std::string, std::string> &expected,
                     std::string &compressed, std::string &error);

    class StreamedDownload
    {
        public:
            /// `transform` may be null (no conversion). Files are written under `root` if the location's include/exclude accept them.
            StreamedDownload(FileAccess &files, Codec &codec, const Location &location, const Transform *transform, std::string root);
            ~StreamedDownload();

            /// Unpacks `compressedBundle`, verifies against the manifest and writes the temporary files. False on any problem.
            bool run(const std::string &compressedBundle, const Manifest &manifest, std::string &error);
            /// Replaces the real files with the new ones. Call only after run() succeeded and any backup was made.
            bool commit(std::string &error);
            /// Discards everything written so far.
            void abort();

            /// path -> sha256 of the bytes written for it (the content as it will be on this device).
            const std::map<std::string, std::string> &written() const { return m_written; }

        private:
            struct Parser;
            FileAccess &m_files;
            Codec &m_codec;
            const Location &m_location;
            const Transform *m_transform;
            std::string m_root;
            std::map<std::string, std::string> m_written;
            std::vector<std::pair<std::string, std::unique_ptr<FileWriter>>> m_writers;
            friend struct Parser;
    };
} // namespace gss

#include "gss/fileio.hpp"

#include "gss/sha256.hpp"

namespace gss
{
    bool hash_file(FileAccess &files, const std::string &root, const std::string &path, std::string &hex)
    {
        if (std::unique_ptr<FileReader> reader = files.begin_read(root, path))
        {
            Sha256 hash;
            char buffer[8192];
            while (size_t got = reader->read(buffer, sizeof(buffer))) { hash.update(buffer, got); }
            hex = hash.hex();
            return true;
        }
        std::string data;
        if (!files.read(root, path, data)) { return false; }
        hex = sha256_hex(data);
        return true;
    }
} // namespace gss

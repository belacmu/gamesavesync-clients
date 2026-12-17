// Reading files without holding them whole.
#pragma once
#include "gss/adapters.hpp"

#include <string>

namespace gss
{
    /// SHA-256 (hex) of a file, read in pieces when the platform can, whole otherwise.
    bool hash_file(FileAccess &files, const std::string &root, const std::string &path, std::string &hex);
} // namespace gss

// A snapshot of a save root: which files are in scope and their hashes, plus the fingerprint that summarises them.
#pragma once
#include "gss/adapters.hpp"

#include <map>
#include <string>
#include <vector>

namespace gss
{
    struct Snapshot
    {
        std::map<std::string, std::string> files;  // relative path -> sha256, sorted by path
        uint64_t total_bytes{};
        int64_t newest_mtime{};
        std::string signature;    // SHA-256 over "path<TAB>size<TAB>mtime" lines; changes whenever a file is added, removed, resized or touched

        bool empty() const { return files.empty(); }
        /// SHA-256 over "path<TAB>sha256<NEWLINE>" lines in sorted order. Empty snapshot gives "".
        std::string fingerprint() const;
    };

    /// Lists the root through the file adapter and hashes every file that matches include and not exclude.
    bool take_snapshot(FileAccess &files, const std::string &root, const std::vector<std::string> &include,
                       const std::vector<std::string> &exclude, Snapshot &out, std::string &error);

    /// The signature of the in-scope files from a directory listing alone: no file contents are read.
    /// Empty string when there are no files. Used to notice local changes cheaply.
    bool local_signature(FileAccess &files, const std::string &root, const std::vector<std::string> &include,
                         const std::vector<std::string> &exclude, std::string &out, std::string &error);
} // namespace gss

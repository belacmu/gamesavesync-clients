#include "gss/snapshot.hpp"

#include "gss/fileio.hpp"

#include "gss/sha256.hpp"
#include "gss/util.hpp"

#include <algorithm>

namespace gss
{
    namespace
    {
        // Files that appear when a card or folder passes through a Mac or an editor, never part of a save.
        bool is_junk(const std::string &path)
        {
            const size_t slash     = path.find_last_of('/');
            const std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
            if (name.compare(0, 2, "._") == 0 || name == ".DS_Store" || name == "Thumbs.db" || name == "desktop.ini") { return true; }
            return name.size() > 8 && name.compare(name.size() - 8, 8, ".gss-tmp") == 0;
        }
    } // namespace

    std::string Snapshot::fingerprint() const
    {
        if (files.empty()) { return {}; }
        std::string text;
        for (const auto &[path, hash] : files) { text += path + "\t" + hash + "\n"; }
        return sha256_hex(text);
    }

    namespace
    {
        bool in_scope(const FileEntry &entry, const std::vector<std::string> &include, const std::vector<std::string> &exclude)
        {
            if (!is_safe_relative_path(entry.path) || is_junk(entry.path)) { return false; }
            return matches_any(include, entry.path) && !matches_any(exclude, entry.path);
        }

        std::string make_signature(std::vector<const FileEntry *> entries)
        {
            if (entries.empty()) { return {}; }
            std::sort(entries.begin(), entries.end(), [](const FileEntry *a, const FileEntry *b) { return a->path < b->path; });
            std::string text;
            for (const FileEntry *e : entries) { text += e->path + "\t" + std::to_string(e->size) + "\t" + std::to_string(e->mtime) + "\n"; }
            return sha256_hex(text);
        }
    } // namespace

    bool local_signature(FileAccess &files, const std::string &root, const std::vector<std::string> &include,
                         const std::vector<std::string> &exclude, std::string &out, std::string &error)
    {
        out.clear();
        if (!files.exists(root)) { return true; }
        std::vector<FileEntry> entries;
        if (!files.list(root, entries)) { error = "could not read " + root; return false; }
        std::vector<const FileEntry *> scoped;
        for (const FileEntry &entry : entries) { if (in_scope(entry, include, exclude)) { scoped.push_back(&entry); } }
        out = make_signature(scoped);
        return true;
    }

    bool take_snapshot(FileAccess &files, const std::string &root, const std::vector<std::string> &include,
                       const std::vector<std::string> &exclude, Snapshot &out, std::string &error)
    {
        Snapshot snapshot;
        std::vector<FileEntry> entries;
        if (!files.exists(root)) { out = snapshot; return true; } // a missing folder is simply "no saves yet"
        if (!files.list(root, entries)) { error = "could not read " + root; return false; }

        std::vector<const FileEntry *> scoped;
        for (const FileEntry &entry : entries) { if (in_scope(entry, include, exclude)) { scoped.push_back(&entry); } }
        // The signature is taken from the listing, before any file is read, so a file changing while it is hashed
        // can only make the next probe see a difference, never hide one.
        snapshot.signature = make_signature(scoped);
        for (const FileEntry *entry : scoped)
        {
            std::string hex;
            if (!hash_file(files, root, entry->path, hex)) { error = "could not read " + entry->path; return false; }
            snapshot.files[entry->path] = hex;
            snapshot.total_bytes += entry->size;
            if (entry->mtime > snapshot.newest_mtime) { snapshot.newest_mtime = entry->mtime; }
        }
        out = std::move(snapshot);
        return true;
    }
} // namespace gss

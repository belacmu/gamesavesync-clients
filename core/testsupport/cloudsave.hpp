#pragma once
#include "gss/zstd.hpp"
#include "memory.hpp"
#include <algorithm>
#include <cstring>

/// The contents of a save in a game's current/ folder, whichever form it is stored in ("<file>" or, compressed, "<file>.zst"). "" if there is none.
inline std::string read_cloud_save(gss::MemoryFiles &disk, const std::string &current, const std::string &key, bool *found = nullptr)
{
    struct Bytes : gss::FileReader
    {
        std::string s; size_t at{0};
        uint64_t size() const override { return s.size(); }
        size_t read(char *b, size_t n) override { n = std::min(n, s.size() - at); std::memcpy(b, s.data() + at, n); at += n; return n; }
    } in;
    std::string out, error;
    if (found) { *found = true; }
    if (disk.read(current, key, out)) { return out; }
    gss::zstd::Options options;
    options.memory = 8u << 20;
    options.max_output = 1u << 26;
    if (disk.read(current, key + ".zst", in.s) && gss::zstd::decompress(in, [&](const char *d, size_t n) { out.append(d, n); return true; }, options, error)) { return out; }
    if (found) { *found = false; }
    return "";
}

/// The same for a path under /cloud ("games/<id>/current/<file>"); false if it is not there.
inline bool saved_in_cloud(gss::MemoryFiles &disk, const std::string &path, std::string &out)
{
    bool found = false;
    out = read_cloud_save(disk, "/cloud", path, &found);
    return found;
}

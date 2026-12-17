// Our zstd decoder against the real library (Homebrew's, only on the Mac): every kind of content, size, level and window, in plenty of memory and in very
// little (so the scratch file is used), and damaged input, which must be refused and never crash (built with the sanitizers). `make zstddiff`
#include "gss/zstd.hpp"

#include <zstd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace
{
    struct StringIn : gss::FileReader
    {
        const std::string &s; size_t at{0}; size_t most;
        StringIn(const std::string &v, size_t m) : s(v), most(m) {}
        uint64_t size() const override { return s.size(); }
        size_t read(char *b, size_t n) override { n = std::min({n, s.size() - at, most}); std::memcpy(b, s.data() + at, n); at += n; return n; }
    };
    struct MemScratch : gss::Scratch
    {
        std::string data; size_t *reads; size_t *used;
        MemScratch(size_t *r, size_t *u) : reads(r), used(u) { ++*used; }
        bool append(const char *d, size_t n) override { data.append(d, n); return true; }
        bool read_at(uint64_t o, char *out, size_t n) override { ++*reads; if (o + n > data.size()) { return false; } std::memcpy(out, data.data() + o, n); return true; }
    };
    struct StringOut : gss::FileWriter
    {
        std::string *s; explicit StringOut(std::string *v) : s(v) {}
        bool write(const char *d, size_t n) override { s->append(d, n); return true; }
        bool commit() override { return true; }
        void abort() override { s->clear(); }
    };

    size_t g_reads = 0, g_scratches = 0;
    int g_checks = 0, g_failed = 0;

    bool ours(const std::string &packed, std::string &out, size_t memory, std::string &error, size_t chunk = 1u << 20, uint64_t most = 1ull << 27)
    {
        gss::zstd::Options o;
        o.memory = memory;
        o.max_output = most;
        o.scratch = []() { return std::unique_ptr<gss::Scratch>(new MemScratch(&g_reads, &g_scratches)); };
        StringIn in(packed, chunk);
        out.clear();
        return gss::zstd::decompress(in, [&](const char *d, size_t n) { out.append(d, n); return true; }, o, error);
    }

    std::string theirs(const std::string &data, int level, bool stream, int windowLog, bool checksum)
    {
        ZSTD_CCtx *c = ZSTD_createCCtx();
        ZSTD_CCtx_setParameter(c, ZSTD_c_compressionLevel, level);
        ZSTD_CCtx_setParameter(c, ZSTD_c_checksumFlag, checksum ? 1 : 0);
        if (windowLog) { ZSTD_CCtx_setParameter(c, ZSTD_c_windowLog, windowLog); }
        std::string out;
        if (!stream)
        {
            out.resize(ZSTD_compressBound(data.size()));
            const size_t n = ZSTD_compress2(c, &out[0], out.size(), data.data(), data.size());
            out.resize(ZSTD_isError(n) ? 0 : n);
        }
        else   // the size not known in advance, fed in pieces: how Carryover writes
        {
            std::vector<char> buf(1u << 17);
            size_t at = 0;
            for (;;)
            {
                const size_t n = std::min<size_t>(32768, data.size() - at);
                ZSTD_inBuffer in{data.data() + at, n, 0};
                const bool end = at + n == data.size();
                size_t left;
                do { ZSTD_outBuffer o{buf.data(), buf.size(), 0}; left = ZSTD_compressStream2(c, &o, &in, end ? ZSTD_e_end : ZSTD_e_continue); out.append(buf.data(), o.pos); } while (end ? left != 0 : in.pos < in.size);
                at += n;
                if (end) { break; }
            }
        }
        ZSTD_freeCCtx(c);
        return out;
    }

    std::string make(int kind, size_t size, unsigned seed)
    {
        std::mt19937 r(seed);
        std::string s;
        s.reserve(size + 200);
        while (s.size() < size)
        {
            if (kind == 0) { s += static_cast<char>(r()); }                                            // noise
            else if (kind == 1) { s += '\0'; }                                                          // one byte
            else if (kind == 2) { s += "<Item><id>" + std::to_string(r() % 5000) + "</id><name>Parsnip " + std::to_string(r() % 40) + "</name></Item>"; }
            else if (kind == 3) { s += "abcabcabd"; if (r() % 50 == 0) { s += static_cast<char>(r()); } }
            else if (kind == 4) { if (r() % 3 == 0 && s.size() > 70000) { const size_t from = r() % (s.size() - 60000); s += s.substr(from, 20 + r() % 3000); } else { for (int i = 0, n = 1 + r() % 200; i < n; ++i) { s += static_cast<char>('a' + r() % (2 + r() % 24)); } } }   // far references
            else { if (r() % 400 == 0) { s.append(r() % 90000, static_cast<char>(r())); } s += static_cast<char>("AAAAAABBBCCD "[r() % 13]); }   // skewed, with runs
        }
        s.resize(size);
        return s;
    }

    void check(const std::string &name, const std::string &data, const std::string &packed, size_t memory, size_t chunk = 1u << 20)
    {
        std::string out, error;
        ++g_checks;
        if (!ours(packed, out, memory, error, chunk) || out != data) { ++g_failed; if (g_failed < 20) { std::printf("  FAIL %s (%zu -> %zu, memory %zu): %s, got %zu\n", name.c_str(), data.size(), packed.size(), memory, error.c_str(), out.size()); } }
    }
}

int main(int argc, char **argv)
{
    const size_t sizes[] = {0, 1, 2, 3, 7, 63, 255, 256, 257, 1000, 4096, 65535, 131071, 131072, 131073, 300000, 700000, 1500000, 3500000};
    const int levels[] = {1, 3, 6, 19};
    unsigned seed = 1;
    for (int kind = 0; kind < 6; ++kind)
    {
        for (size_t size : sizes)
        {
            for (int level : levels)
            {
                if (level == 19 && size > 700000) { continue; }
                const std::string data = make(kind, size, ++seed);
                for (int stream = 0; stream < 2; ++stream)
                {
                    const std::string packed = theirs(data, level, stream, stream ? 23 : 0, seed % 2);
                    const std::string name = "kind " + std::to_string(kind) + " level " + std::to_string(level) + (stream ? " streamed" : "");
                    check(name, data, packed, 8u << 20);
                    if (size > 200000) { check(name + " little memory", data, packed, 256u << 10); }
                    if (size < 5000) { check(name + " byte by byte", data, packed, 8u << 20, 1); }
                }
            }
        }
    }
    // longer than the 8 MiB window
    for (int kind : {2, 4, 5})
    {
        const std::string data = make(kind, 20u << 20, ++seed);
        const std::string packed = theirs(data, 3, true, 23, true);
        check("20 MiB", data, packed, 8u << 20);
        check("20 MiB little memory", data, packed, 512u << 10);
    }
    // two frames and a frame to skip, one after the other
    {
        const std::string a = make(2, 5000, 7), b = make(4, 200000, 8);
        std::string packed = theirs(a, 3, false, 0, true);
        packed += std::string("\x50\x2a\x4d\x18\x03\x00\x00\x00xyz", 11);
        packed += theirs(b, 3, true, 23, false);
        check("several frames", a + b, packed, 8u << 20);
    }
    // our writer, read by the real library and by us
    for (size_t size : sizes)
    {
        const std::string data = make(2, size, ++seed);
        std::string packed;
        gss::zstd::StoreWriter w(std::make_unique<StringOut>(&packed));
        for (size_t at = 0; at < data.size(); at += 7777) { w.write(data.data() + at, std::min<size_t>(7777, data.size() - at)); }
        ++g_checks;
        bool ok = w.commit() && packed.size() == w.stored() && w.stored() == gss::zstd::StoreWriter::stored_size(size);
        ZSTD_DStream *d = ZSTD_createDStream();
        std::string back; std::vector<char> buf(1u << 17);
        ZSTD_inBuffer in{packed.data(), packed.size(), 0};
        size_t left = 1;
        while (ok && (in.pos < in.size || left > 0)) { ZSTD_outBuffer o{buf.data(), buf.size(), 0}; left = ZSTD_decompressStream(d, &o, &in); if (ZSTD_isError(left)) { ok = false; break; } back.append(buf.data(), o.pos); if (in.pos == in.size && o.pos == 0) { break; } }
        ZSTD_freeDStream(d);
        if (!ok || left != 0 || back != data) { ++g_failed; std::printf("  FAIL our writer, %zu bytes\n", size); }
        check("our writer read back", data, packed, 8u << 20);
    }
    // real files given on the command line
    for (int i = 1; i < argc; ++i)
    {
        std::ifstream f(argv[i], std::ios::binary);
        const std::string data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (data.empty()) { continue; }
        const std::string packed = theirs(data, 3, true, 23, true);
        for (size_t memory : {size_t(8u << 20), size_t(1u << 20), size_t(384u << 10)})
        {
            g_reads = 0; g_scratches = 0;
            const auto t0 = std::chrono::steady_clock::now();
            check("real file", data, packed, memory);
            std::printf("real file: %zu bytes (%zu packed), memory %zu KiB: %.0f ms, scratch %s, %zu reads back\n", data.size(), packed.size(), memory >> 10,
                        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), g_scratches ? "used" : "not used", g_reads);
        }
    }
    // damaged input: refused or (a harmless change) accepted, never a crash and never more than allowed
    {
        std::mt19937 r(99);
        std::vector<std::string> seeds;
        for (int kind : {1, 2, 3, 4, 5}) { seeds.push_back(theirs(make(kind, 3000, kind), 19, false, 0, false)); seeds.push_back(theirs(make(kind, 200000, kind), 3, true, 23, false)); seeds.push_back(theirs(make(kind, 400, kind), 3, false, 0, true)); }
        int accepted = 0;
        for (int i = 0; i < 60000; ++i)
        {
            std::string p = seeds[r() % seeds.size()];
            const int how = r() % 10;
            if (how == 0) { p.resize(r() % (p.size() + 1)); }
            else if (how == 1) { p.clear(); for (int k = r() % 300; k > 0; --k) { p += static_cast<char>(r()); } if (r() % 2) { p = std::string("\x28\xb5\x2f\xfd", 4) + p; } }
            else { for (int k = 1 + r() % (how < 6 ? 1 : 12); k > 0; --k) { const size_t at = r() % std::min<size_t>(p.size(), r() % 2 ? 80 : p.size()); p[at] = static_cast<char>(r() % 3 ? p[at] ^ (1 << (r() % 8)) : r()); } }
            std::string out, error;
            if (ours(p, out, 256u << 10, error, 1u << 20, 1u << 21)) { ++accepted; }
            ++g_checks;
            if (out.size() > (1u << 21)) { ++g_failed; std::printf("  FAIL damaged input wrote too much\n"); }
        }
        std::printf("damaged inputs: 60000 tried, %d still unpacked (the manifest's SHA-256 catches those), no crash\n", accepted);
    }
    std::printf("%d zstd checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}

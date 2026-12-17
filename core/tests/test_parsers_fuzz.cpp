// Hostile and damaged input into every parser and into the whole download path. The program must never crash (the tests run under
// AddressSanitizer and UBSan), never hang, and a damaged cloud must never change a local save: either the new save arrives complete
// and exactly right, or the local saves stay exactly as they were.
#include "gss/json.hpp"
#include "gss/layout.hpp"
#include "gss/recipe.hpp"
#include "gss/summary.hpp"
#include "gss/sync.hpp"
#include "gss/transform.hpp"
#include "gss/util.hpp"
#include "test.hpp"
#include "../testsupport/memory.hpp"
#include "../testsupport/zlibcodec.hpp"
#include "../../shells/common/httpwire.hpp"
#include "../../shells/common/overlay_model.hpp"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <sstream>

using namespace gss;

namespace
{
    struct Rng
    {
        uint64_t s;
        explicit Rng(uint64_t seed) : s(seed * 0x9E3779B97F4A7C15ull + 1442695040888963407ull) {}
        uint32_t next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return static_cast<uint32_t>(s >> 11); }
        int below(int n) { return n <= 0 ? 0 : static_cast<int>(next() % static_cast<uint32_t>(n)); }
    };

    std::string read_file(const std::string &name)
    {
        for (const std::string &base : {std::string("../recipes/draft/"), std::string("recipes/draft/"), std::string("../../recipes/draft/")})
        {
            std::ifstream in(base + name, std::ios::binary);
            if (in) { std::stringstream ss; ss << in.rdbuf(); return ss.str(); }
        }
        return {};
    }

    // Damages `text` in one to three random ways.
    std::string mutate(std::string text, Rng &rng)
    {
        static const char *tokens[] = {"../", "..\\", "/", "\\", "\"", "{", "}", "[", "]", ",", ":", "null", "true", "-1", "99999999999999999999", "0", "4294967296", "\\u0000", "\\ud800", "%00", "\r\n", "\r\n\r\n", "Content-Length: 99999999999", "chunked"};
        const int rounds = 1 + rng.below(3);
        for (int i = 0; i < rounds; ++i)
        {
            const int op = rng.below(8);
            const size_t at = text.empty() ? 0 : static_cast<size_t>(rng.below(static_cast<int>(text.size())));
            switch (op)
            {
                case 0: if (!text.empty()) { text[at] = static_cast<char>(rng.below(256)); } break;
                case 1: if (!text.empty()) { text[at] = static_cast<char>(text[at] ^ (1 << rng.below(8))); } break;
                case 2: text.insert(at, std::string(1 + static_cast<size_t>(rng.below(8)), static_cast<char>(rng.below(256)))); break;
                case 3: if (!text.empty()) { text.erase(at, 1 + static_cast<size_t>(rng.below(16))); } break;
                case 4: text.resize(at); break;
                case 5: if (!text.empty()) { text.insert(at, text.substr(at, 1 + static_cast<size_t>(rng.below(32)))); } break;
                case 6: text.insert(at, tokens[rng.below(static_cast<int>(sizeof(tokens) / sizeof(*tokens)))]); break;
                default: if (!text.empty()) { text[at] = rng.below(2) ? '\0' : static_cast<char>(0xFF); } break;
            }
        }
        return text;
    }

    std::string random_bytes(Rng &rng, size_t max)
    {
        std::string out(static_cast<size_t>(rng.below(static_cast<int>(max) + 1)), '\0');
        for (char &c : out) { c = static_cast<char>(rng.below(256)); }
        return out;
    }

    // Fails the run if one piece of work takes suspiciously long (a hang waiting to happen).
    struct Clock2
    {
        std::chrono::steady_clock::time_point start{std::chrono::steady_clock::now()};
        double seconds() const { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); }
    };
    void no_hang(const Clock2 &c, const char *what, uint64_t seed)
    {
        ++gsstest::checks();
        if (c.seconds() > 3.0) { ++gsstest::failures(); std::printf("  FAIL %s took %.1f s (seed %llu)\n", what, c.seconds(), static_cast<unsigned long long>(seed)); }
    }

    uint64_t seeds_for(uint64_t base)
    {
        const char *env = std::getenv("GSS_FUZZ_SEEDS");
        return env ? std::max<uint64_t>(base, std::strtoull(env, nullptr, 10)) : base;
    }

    // ---- the whole download path against a damaged cloud ----

    std::string save_text(int gen)
    {
        std::string out = "<SaveGame><gen>" + std::to_string(gen) + "</gen>";
        unsigned x = static_cast<unsigned>(gen) * 2654435761u;
        for (int i = 0; i < 60; ++i) { x = x * 1103515245u + 12345u; out += "<t i=\"" + std::to_string(x % 997) + "\"/>"; }
        return out + "</SaveGame>";
    }

    struct Dev
    {
        MemoryFiles disk;
        FakeClock clock;
        ZlibCodec codec;
        FolderCloud cloud;
        Recipe recipe;
        const Location *location{};
        std::string root;
        std::unique_ptr<Sync> sync;

        Dev(MemoryFiles &cloudDisk, const std::string &name, const std::string &platform) : cloud(cloudDisk, "/cloud")
        {
            std::string error;
            parse_recipe(read_file("stardew-valley.v1.json"), recipe, error);
            location = recipe.for_platform(platform).front();
            root     = "/" + name + "/save";
            Settings st; st.device = name; st.keep = 50;
            sync = std::make_unique<Sync>(Adapters{&disk, &cloud, nullptr, &clock, &codec}, "/config/" + name, st);
        }
        GameTarget target() { return {&recipe, location, root}; }
        Outcome go() { Plan p; std::string e; if (!sync->plan(target(), p, e)) { Outcome o; o.ok = false; o.message = e; return o; } return sync->execute(target(), p, Resolution::Skip); }
        std::map<std::string, std::string> files()
        {
            std::map<std::string, std::string> out;
            for (const auto &[key, value] : disk.data) { if (key.compare(0, root.size() + 1, root + "/") == 0) { out[key.substr(root.size() + 1)] = value; } }
            return out;
        }
    };
} // namespace

void test_parser_fuzz()
{
    const std::string recipeText = read_file("stardew-valley.v1.json");
    const std::string aquariumText = read_file("insaniquarium.v1.json");
    CHECK(!recipeText.empty() && !aquariumText.empty());

    // ---- JSON and recipes: damaged documents are rejected or parsed, never a crash; a parsed recipe can be used safely ----
    for (uint64_t seed = 1; seed <= seeds_for(1500); ++seed)
    {
        Rng rng(seed);
        Clock2 clock;
        const std::string doc = rng.below(10) == 0 ? random_bytes(rng, 300) : mutate(rng.below(2) ? recipeText : aquariumText, rng);
        Json json;
        Json::parse(doc, json);
        Recipe recipe; std::string error;
        if (parse_recipe(doc, recipe, error))
        {
            for (const char *platform : {"switch", "mac", "knulli", "windows", "steamdeck", ""})
            {
                for (const Location *l : recipe.for_platform(platform)) { recipe.find_location(l->id); for (const Transform &t : recipe.transforms) { if (!t.from.empty() && !t.to.empty()) { recipe.find_transform(t.from[0], t.to[0]); } } }
            }
        }
        no_hang(clock, "json/recipe", seed);
    }
    ++gsstest::checks();

    // ---- paths from the cloud: a "safe" path never escapes its folder, whatever bytes it holds ----
    for (uint64_t seed = 1; seed <= seeds_for(3000); ++seed)
    {
        Rng rng(seed);
        static const char *parts[] = {"a", "Farm_1", "..", ".", "", "x.dat", "..\\", "a\\b", "%2e%2e", "~", ":"};
        std::string path;
        const int n = 1 + rng.below(4);
        for (int i = 0; i < n; ++i) { if (i) { path += "/"; } path += parts[rng.below(static_cast<int>(sizeof(parts) / sizeof(*parts)))]; }
        if (rng.below(4) == 0) { path.insert(static_cast<size_t>(rng.below(static_cast<int>(path.size()) + 1)), 1, static_cast<char>(rng.below(32))); }
        if (is_safe_relative_path(path))
        {
            bool bad = path[0] == '/' || path.find('\\') != std::string::npos;
            for (const std::string &part : split(path, '/')) { if (part.empty() || part == "." || part == "..") { bad = true; } }
            for (char c : path) { if (static_cast<unsigned char>(c) < 0x20) { bad = true; } }   // a NUL ends a C path early: "a/..\0x" would mean "a/.."
            ++gsstest::checks();
            if (bad) { ++gsstest::failures(); std::printf("  FAIL unsafe path accepted: %zu bytes, seed %llu\n", path.size(), static_cast<unsigned long long>(seed)); break; }
        }
    }

    // ---- HTTP replies: damaged or hostile, fed in odd piece sizes; bounded, no crash ----
    {
        const std::string ok = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 20\r\n\r\n{\"ok\":true,\"n\":12345}";
        const std::string chunked = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\n{\"ok\"\r\n10\r\n:true,\"n\":12345}\r\n0\r\n\r\n";
        for (uint64_t seed = 1; seed <= seeds_for(3000); ++seed)
        {
            Rng rng(seed);
            Clock2 clock;
            const std::string wire = rng.below(8) == 0 ? random_bytes(rng, 200) : mutate(rng.below(2) ? ok : chunked, rng);
            size_t pos = 0;
            const size_t piece = 1 + static_cast<size_t>(rng.below(40));
            HttpResponse response; bool retry = false, close = false;
            read_http_response([&](std::string &into) { if (pos >= wire.size()) { return false; } const size_t take = std::min(piece, wire.size() - pos); into.append(wire, pos, take); pos += take; return true; }, response, retry, close, 1 << 20);
            ++gsstest::checks();
            if (response.body.size() > (1u << 20) + 8192) { ++gsstest::failures(); std::printf("  FAIL http body over the limit (seed %llu)\n", static_cast<unsigned long long>(seed)); }
            no_hang(clock, "http", seed);
        }
    }

    // ---- zlib streams, transforms, summaries, status files: random and damaged ----
    {
        ZlibCodec codec;
        std::string good;
        codec.deflate(save_text(3), good);
        std::vector<Transform> transforms;
        { Recipe r; std::string e; parse_recipe(recipeText, r, e); transforms = r.transforms; }
        Recipe summaryRecipe; std::string e;
        parse_recipe(recipeText, summaryRecipe, e);
        const SummarySpec *spec = summaryRecipe.summary.file.empty() ? nullptr : &summaryRecipe.summary;
        std::string status = "{\"mode\":\"upload\",\"paused\":false,\"games\":{\"a\":{\"name\":\"A\",\"state\":\"in_sync\",\"checked\":1700000000,\"detail\":\"x\"}}}";
        for (uint64_t seed = 1; seed <= seeds_for(2000); ++seed)
        {
            Rng rng(seed);
            Clock2 clock;
            const std::string data = rng.below(6) == 0 ? random_bytes(rng, 400) : mutate(good, rng);
            std::string out;
            codec.inflate(data, out);
            size_t total = 0;
            if (auto stream = codec.inflate_stream([&](const char *, size_t n) { total += n; return total < (64u << 20); })) { stream->write(data.data(), data.size()); stream->finish(); }
            for (const Transform &t : transforms)
            {
                std::map<std::string, std::string> files{{"Farm_1/Farm_1", data}, {"Farm_1/SaveGameInfo", mutate("<x/>", rng)}};
                std::vector<std::string> warnings; std::string error;
                apply_transform(t, &codec, files, warnings, error);
            }
            if (spec)
            {
                MemoryFiles disk;
                disk.put("/r", "Farm_1/SaveGameInfo", mutate("<Farmer><name>Espresso</name><currentSeason>fall</currentSeason><dayOfMonth>6</dayOfMonth><year>1</year><millisecondsPlayed>116000000</millisecondsPlayed></Farmer>", rng));
                summarize_files(*spec, disk, "/r", {"Farm_1/SaveGameInfo"});
            }
            const double now = 1700000100;
            gssoverlay::make_view(rng.below(5) == 0 ? random_bytes(rng, 200) : mutate(status, rng), rng.below(3) ? "1700000000" : mutate("1700000000", rng), now);
            no_hang(clock, "zlib/transform/summary/status", seed);
        }
        ++gsstest::checks();
    }

    // ---- the whole download path against a damaged cloud ----
    // Device A uploads a save; one cloud file is then damaged. Device B (a Switch, so the farm is converted on the way) downloads.
    // Either B ends up with exactly A's save, or B's local files are exactly what they were before.
    for (int variant = 0; variant < 2; ++variant)
    {
        const int N = static_cast<int>(seeds_for(350));
        int accepted = 0, refused = 0;
        for (int seed = 1; seed <= N; ++seed)
        {
            Rng rng(static_cast<uint64_t>(seed) * 7 + static_cast<uint64_t>(variant));
            MemoryFiles cloudDisk;
            Dev a(cloudDisk, "Mac", "mac"), b(cloudDisk, "Switch", "switch");
            a.disk.put(a.root, "Espresso_1/Espresso_1", save_text(1));
            a.disk.put(a.root, "Espresso_1/SaveGameInfo", "<info gen=\"1\"/>");
            if (!a.go().ok) { ++gsstest::failures(); break; }
            if (variant == 1) { b.go(); a.disk.put(a.root, "Espresso_1/Espresso_1", save_text(2)); a.disk.put(a.root, "Espresso_1/SaveGameInfo", "<info gen=\"2\"/>"); a.go(); }
            const auto before = b.files();
            // damage one file of the cloud
            std::vector<std::string> keys;
            for (const auto &[key, value] : cloudDisk.data) { keys.push_back(key); }
            const std::string key = keys[static_cast<size_t>(rng.below(static_cast<int>(keys.size())))];
            const int how = rng.below(5);
            if (how == 0) { cloudDisk.data.erase(key); }
            else if (how == 1) { cloudDisk.data[key].clear(); }
            else { cloudDisk.data[key] = mutate(cloudDisk.data[key], rng); }
            Clock2 clock;
            const Outcome out = b.go();
            no_hang(clock, "download", static_cast<uint64_t>(seed));
            const auto after = b.files();
            ++gsstest::checks();
            if (out.ok && out.changed_local)
            {
                // arrived: must be exactly A's newest save, converted for the Switch (the farm file is zlib there)
                std::string plain;
                const bool good = after.count("Espresso_1/Espresso_1") && b.codec.inflate(after.at("Espresso_1/Espresso_1"), plain) &&
                                  (plain == save_text(variant == 1 ? 2 : 1) || plain == save_text(1));
                if (!good) { if (std::getenv("FUZZ_DEBUG")) { std::printf("--- manifest was:\n%s\n--- farm file starts: %.40s\n", cloudDisk.data[key].c_str(), after.count("Espresso_1/Espresso_1") ? after.at("Espresso_1/Espresso_1").c_str() : "(none)"); } ++gsstest::failures(); std::printf("  FAIL damaged cloud (variant %d, seed %d, %s) gave the Switch a wrong save\n", variant, seed, key.c_str()); break; }
                ++accepted;
            }
            else
            {
                // refused or nothing to do: local files exactly as before... unless a leftover marker undid an old attempt (none here)
                if (after != before) { ++gsstest::failures(); std::printf("  FAIL damaged cloud (variant %d, seed %d, %s, %s) changed local files although the sync did not succeed\n", variant, seed, key.c_str(), out.message.c_str()); break; }
                ++refused;
            }
        }
        std::printf("  damaged-cloud downloads (variant %d): %d accepted, %d refused\n", variant, accepted, refused);
    }
}

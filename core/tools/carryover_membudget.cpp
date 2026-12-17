// How much memory the Carryover adapter needs on a Switch-format device with a real-size Stardew farm (3.4 MB of XML, which packs to about 140 KB), measured
// with a counting allocator (macOS: malloc_size). The Switch job has 2 MiB in all, of which the rest of the program takes most; this must stay well under 1 MiB.
// Run from core/:  make membudget-carryover
#include "gss/carryover.hpp"
#include "gss/json.hpp"
#include "gss/recipe.hpp"
#include "../testsupport/zlibcodec.hpp"
#include "../../shells/desktop/platform.hpp"

#include <malloc/malloc.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <new>
#include <sstream>
#include <sys/stat.h>

static size_t g_now = 0, g_peak = 0;
void *operator new(size_t n) { void *p = std::malloc(n); if (!p) { throw std::bad_alloc(); } g_now += malloc_size(p); if (g_now > g_peak) { g_peak = g_now; } return p; }
void operator delete(void *p) noexcept { if (p) { g_now -= malloc_size(p); std::free(p); } }
void operator delete(void *p, size_t) noexcept { operator delete(p); }

using namespace gss;

static std::string slurp(const std::string &path) { std::ifstream in(path, std::ios::binary); std::stringstream ss; ss << in.rdbuf(); return ss.str(); }
static void spit(const std::string &path, const std::string &data) { std::ofstream out(path, std::ios::binary); out << data; }

static std::string farm(int day)
{
    std::string out = "<?xml version=\"1.0\"?><SaveGame><dayOfMonth>" + std::to_string(day) + "</dayOfMonth>";
    unsigned x = static_cast<unsigned>(day) * 2654435761u + 17;
    while (out.size() < 3400 * 1024)
    {
        x = x * 1103515245u + 12345u;
        out += "<Item><name>Parsnip</name><stack>" + std::to_string((x >> 16) % 50) + "</stack><quality>" + std::to_string((x >> 8) % 4) + "</quality></Item>\n";
    }
    return out + "</SaveGame>";
}

int main(int argc, char **argv)
{
    const std::string recipePath = argc > 1 ? argv[1] : "../recipes/draft/stardew-valley.v1.json";
    Recipe recipe;
    std::string error;
    if (!parse_recipe(slurp(recipePath), recipe, error)) { std::printf("recipe: %s\n", error.c_str()); return 2; }

    const std::string base = "/tmp/gss-carryover-membudget";
    std::system(("rm -rf " + base + " && mkdir -p " + base + "/cloud " + base + "/pc/Farm_1 " + base + "/sw/Farm_1 " + base + "/state").c_str());

    gssdesktop::PosixFiles files;
    gssdesktop::SystemClock clock;
    ZlibCodec codec;
    FolderCloud cloud(files, base + "/cloud");
    carryover::Syncer pc(cloud, files, clock, carryover::Device{"pc", "Desktop"}, base + "/state-pc", 3);
    carryover::Syncer sw(cloud, files, clock, carryover::Device{"sw", "Switch"}, base + "/state-sw", 3, &codec);
    carryover::Slot pcSlot{"saves", base + "/pc", {}, {"*_old"}};
    carryover::Slot swSlot{"saves", base + "/sw", {}, {"*_old"}};
    swSlot.to_cloud = recipe.find_transform("switch-save", "mac-steam");
    swSlot.from_cloud = recipe.find_transform("mac-steam", "switch-save");
    if (!swSlot.to_cloud || !swSlot.from_cloud) { std::printf("the recipe has no conversion\n"); return 2; }

    auto run = [&](carryover::Syncer &who, const carryover::Slot &slot, const char *what, size_t &peak) -> bool
    {
        const size_t before = g_now;
        g_peak = g_now;
        carryover::Plan plan;
        std::string e;
        bool ok = who.plan("stardew", {slot}, plan, e);
        carryover::Outcome out;
        if (ok) { out = who.apply("stardew", {slot}, plan); ok = out.ok; }
        peak = g_peak - before;
        std::printf("  %-34s %s  peak %6zu KiB   (%s)\n", what, ok ? "ok  " : "FAIL", peak / 1024, ok ? out.message.c_str() : e.empty() ? out.message.c_str() : e.c_str());
        return ok;
    };

    size_t worst = 0, peak = 0;
    bool ok = true;
    { const std::string plain = farm(6); spit(base + "/pc/Farm_1/Farm_1", plain); spit(base + "/pc/Farm_1/SaveGameInfo", "<Farmer>6</Farmer>"); }
    std::printf("farm: 3.4 MB of XML on the PC, packed to about %zu KB on the Switch\n", [&] { std::string z; codec.deflate(farm(6), z); return z.size() / 1024; }());
    ok = run(pc, pcSlot, "PC uploads (not the Switch)", peak) && ok;
    ok = run(sw, swSlot, "Switch downloads and converts", peak) && ok;  worst = std::max(worst, peak);
    ok = run(sw, swSlot, "Switch checks: nothing to do", peak) && ok;    worst = std::max(worst, peak);
    { std::string z; codec.deflate(farm(8), z); spit(base + "/sw/Farm_1/Farm_1", z); }
    ok = run(sw, swSlot, "Switch plays, uploads (+ backup)", peak) && ok; worst = std::max(worst, peak);
    ok = run(pc, pcSlot, "PC downloads", peak) && ok;
    { std::string z; codec.deflate(farm(9), z); spit(base + "/sw/Farm_1/Farm_1", z); }
    spit(base + "/pc/Farm_1/Farm_1", farm(10));
    ok = run(pc, pcSlot, "PC uploads day 10", peak) && ok;
    ok = run(sw, swSlot, "Switch: conflict, left alone", peak) && ok;    worst = std::max(worst, peak);
    {
        carryover::Plan plan; std::string e;
        const size_t before = g_now; g_peak = g_now;
        sw.plan("stardew", {swSlot}, plan, e);
        const carryover::Outcome out = sw.apply("stardew", {swSlot}, plan, carryover::Resolution::KeepCloud);
        peak = g_peak - before; worst = std::max(worst, peak);
        std::printf("  %-34s %s  peak %6zu KiB   (%s)\n", "Switch takes the PC's (converted)", out.ok ? "ok  " : "FAIL", peak / 1024, out.message.c_str());
        ok = out.ok && ok;
    }
    // The same download from a folder Carryover 0.8 compressed (made with the real zstd tool, an 8 MiB window), unpacked in the little memory the job allows.
    if (std::system("command -v zstd >/dev/null") == 0)
    {
        spit(base + "/pc/Farm_1/Farm_1", farm(11));
        carryover::Plan plan; std::string e;
        pc.plan("stardew", {pcSlot}, plan, e);
        ok = pc.apply("stardew", {pcSlot}, plan, carryover::Resolution::KeepLocal).ok && ok;
        const std::string game = base + "/cloud/games/stardew";
        Json manifest;
        Json::parse(slurp(game + "/manifest.json"), manifest);
        Json listed = Json::object();
        for (const auto &[key, entry] : manifest.get("files").members())
        {
            const std::string object = game + "/current/" + key;
            std::system(("zstd -q -f -3 --zstd=wlog=23 < '" + object + "' > '" + object + ".zst' && rm '" + object + "'").c_str());
            Json changed = entry;
            changed.set("storedSize", static_cast<long long>(slurp(object + ".zst").size()));
            listed.set(key, changed);
        }
        manifest.set("files", listed).set("format", 1LL).set("revision", std::string("99999999-9999-4999-8999-999999999999"));
        spit(game + "/manifest.json", manifest.dump(true));
        struct Little : gssdesktop::PosixFiles { size_t unpack_memory() const override { return 256u << 10; } } little;
        carryover::Syncer job(cloud, little, clock, carryover::Device{"sw", "Switch"}, base + "/state-sw", 3, &codec);
        carryover::Slot slot = swSlot;
        const size_t before = g_now; g_peak = g_now;
        carryover::Plan p2; job.plan("stardew", {slot}, p2, e);
        const carryover::Outcome out = job.apply("stardew", {slot}, p2, carryover::Resolution::KeepCloud);
        peak = g_peak - before; worst = std::max(worst, peak);
        std::printf("  %-34s %s  peak %6zu KiB   (%s)\n", "Switch downloads a compressed farm", out.ok ? "ok  " : "FAIL", peak / 1024, out.message.c_str());
        ok = out.ok && ok;
    }
    std::printf("worst for the Switch side: %zu KiB counted here (the budget for this part is 1024 KiB)\n", worst / 1024);
    std::printf("not counted: zlib's own buffers (about 270 KiB to deflate, 40 KiB to inflate; never both at once for one file), the stack and the HTTP stack\n");
    return ok && worst < 1024 * 1024 ? 0 : 1;
}

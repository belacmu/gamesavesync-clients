// Measures the core's peak heap use for the saves we care about, with a counting allocator (macOS: malloc_size).
// Build and run: make membudget. Numbers are what a memory-starved shell (the Switch sysmodule) must fit into.
#include "gss/recipe.hpp"
#include "gss/sync.hpp"
#include "../testsupport/memory.hpp"
#include "../testsupport/zlibcodec.hpp"

#include "../../shells/desktop/platform.hpp"

#include <malloc/malloc.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <new>
#include <sstream>

static size_t g_now = 0, g_peak = 0;
void *operator new(size_t n) { void *p = std::malloc(n); if (!p) { throw std::bad_alloc(); } g_now += malloc_size(p); if (g_now > g_peak) { g_peak = g_now; } return p; }
void operator delete(void *p) noexcept { if (p) { g_now -= malloc_size(p); std::free(p); } }
void operator delete(void *p, size_t) noexcept { operator delete(p); }

using namespace gss;

static std::string slurp(const char *path) { std::ifstream in(path, std::ios::binary); std::stringstream ss; ss << in.rdbuf(); return ss.str(); }

static const char *RECIPE = R"({"schema":1,"id":"farm","name":"Farm Game","locations":[
    {"id":"switch-dump","platform":"switch","paths":["/dump"],"include":["*/*"],"exclude":["*_old"]},
    {"id":"mac","platform":"mac","paths":["/saves"],"include":["*/*"],"exclude":["*_old"]}],
  "transforms":[
    {"from":"switch-dump","to":["mac"],"steps":[{"op":"zlib_inflate","match":["*/*"],"skip":["*/SaveGameInfo*"]}]},
    {"from":["mac"],"to":"switch-dump","steps":[{"op":"zlib_deflate","match":["*/*"],"skip":["*/SaveGameInfo*"]}]}]})";

struct Dev
{
    MemoryFiles memDisk;
    gssdesktop::PosixFiles posixDisk;
    FileAccess *disk{&memDisk};
    FakeClock clock;
    ZlibCodec codec;
    Recipe recipe;
    GameTarget target;
    std::unique_ptr<Sync> sync;
    std::unique_ptr<FolderCloud> cloud;
    Dev(MemoryFiles &cloudDisk, const std::string &name, const std::string &loc, bool realDisk = false)
    {
        if (realDisk) { disk = &posixDisk; }
        std::string e;
        parse_recipe(RECIPE, recipe, e);
        target = {&recipe, recipe.find_location(loc), realDisk ? std::string("/tmp/gss-membudget/") + (loc == "switch-dump" ? "dump" : "saves") : (loc == "switch-dump" ? "/dump" : "/saves")};
        Settings st; st.device = name;
        cloud = std::make_unique<FolderCloud>(cloudDisk, "/cloud");
        sync = std::make_unique<Sync>(Adapters{disk, cloud.get(), nullptr, &clock, &codec}, "/config", st);
    }
    // Returns the extra peak (above what was already held) while running one plan + execute.
    size_t run(const char *label, Resolution r = Resolution::Skip)
    {
        const size_t base = g_now;
        g_peak = g_now;
        Plan p; std::string e;
        sync->plan(target, p, e);
        Outcome o = sync->execute(target, p, r);
        std::printf("  %-44s %s  peak +%.2f MB\n", label, o.ok ? "ok " : "FAIL", (g_peak - base) / 1048576.0);
        return g_peak - base;
    }
};

int main(int argc, char **argv)
{
    const char *farmDir = argc > 1 ? argv[1] : "/Users/crab/Downloads/stardew-switch-jksv-copy/extracted/Espresso_392644498";
    const std::string switchFarm = slurp((std::string(farmDir) + "/Espresso_392644498").c_str());
    const std::string info = slurp((std::string(farmDir) + "/SaveGameInfo").c_str());
    if (switchFarm.empty()) { std::printf("farm file not found in %s\n", farmDir); return 1; }
    ZlibCodec codec; std::string xml; codec.inflate(switchFarm, xml);
    std::printf("farm: %.0f KB compressed (Switch), %.2f MB plain (PC)\n", switchFarm.size() / 1024.0, xml.size() / 1048576.0);

    MemoryFiles cloud;
    Dev sw(cloud, "Switch", "switch-dump", true), mac(cloud, "Mac", "mac");   // the Switch uses a real folder, so its saves are not counted as heap
    std::printf("Switch-side costs (what a sysmodule would carry):\n");
    sw.disk->write(sw.target.root, "Farm_1/Farm_1", switchFarm);
    sw.disk->write(sw.target.root, "Farm_1/SaveGameInfo", info);
    sw.run("first upload of its own save");
    sw.run("nothing changed (full plan)");
    mac.run("(Mac downloads Switch's save)");
    mac.memDisk.put("/saves", "Farm_1/Farm_1", xml + "<day2/>");
    mac.run("(Mac uploads a plain XML save)");
    const size_t peak = sw.run("download of the Mac's save + convert to Switch");
    const size_t ceiling = 1536 * 1024;
    std::printf("ceiling for the Switch-side conversion download: %.2f MB -> %s\n", ceiling / 1048576.0, peak <= ceiling ? "within" : "OVER");
    return peak <= ceiling ? 0 : 1;
}

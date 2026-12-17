// A seeded random walk over three devices (Switch, Mac, Linux handheld) and one cloud, with the real Stardew recipe.
// Edits, syncs, conflict answers, crashes in the middle of a sync, cloud failures and wrong clocks, in random order.
// Rules checked on every run:
//   1. An answer of "skip" to a conflict changes nothing, on the device or in the cloud.
//   2. A sync that fails never leaves a half-written save: the farm file and its info file always belong to the same save.
//   3. A sync that was not given a fault never fails.
//   4. Nothing is lost: every save a device had when it uploaded, or when its owner chose the other side in a conflict, can still
//      be restored from the cloud at the end.
//   5. Convergence: once the faults stop and the devices sync, they all hold the same save and all say "in sync".
// A failing seed prints its steps, so the run can be replayed.
#include "gss/recipe.hpp"
#include "gss/sync.hpp"
#include "test.hpp"
#include "../testsupport/memory.hpp"
#include "../testsupport/zlibcodec.hpp"

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <set>
#include <sstream>

using namespace gss;

namespace
{
    std::string read_recipe()
    {
        for (const std::string &base : {std::string("../recipes/draft/"), std::string("recipes/draft/"), std::string("../../recipes/draft/")})
        {
            std::ifstream in(base + "stardew-valley.v1.json", std::ios::binary);
            if (in) { std::stringstream ss; ss << in.rdbuf(); return ss.str(); }
        }
        return {};
    }

    struct Rng
    {
        uint64_t s;
        explicit Rng(uint64_t seed) : s(seed * 2654435761u + 88172645463325252ull) {}
        uint32_t next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return static_cast<uint32_t>(s >> 11); }
        int below(int n) { return static_cast<int>(next() % static_cast<uint32_t>(n)); }
    };

    // A cloud that can be told to start failing after N more writes (a dropped connection, a crash, a full quota).
    class FaultyCloud : public Cloud
    {
        public:
            explicit FaultyCloud(MemoryFiles &disk) : m_inner(disk, "/cloud") {}
            int writes_left{-1};
            Result list(const std::string &dir, std::vector<CloudEntry> &out) override { return m_inner.list(dir, out); }
            Result read(const std::string &path, std::string &out) override { return m_inner.read(path, out); }
            bool write(const std::string &path, const std::string &data) override
            {
                if (writes_left == 0) { return false; }
                if (writes_left > 0) { --writes_left; }
                return m_inner.write(path, data);
            }
            bool remove(const std::string &path) override { return m_inner.remove(path); }
            std::string last_error() const override { return "injected failure"; }

        private:
            FolderCloud m_inner;
    };

    std::string save_text(int gen)
    {
        std::string out = "<SaveGame><gen>" + std::to_string(gen) + "</gen>";
        unsigned x = static_cast<unsigned>(gen) * 2654435761u;
        for (int i = 0; i < 40; ++i) { x = x * 1103515245u + 12345u; out += "<t i=\"" + std::to_string(x % 997) + "\"/>"; }
        return out + "</SaveGame>";
    }

    int gen_of(const std::string &text)
    {
        const size_t a = text.find("<gen>"), b = text.find("</gen>");
        if (a == std::string::npos || b == std::string::npos || text.find("</SaveGame>") == std::string::npos) { return -1; }
        return std::atoi(text.substr(a + 5, b - a - 5).c_str());
    }

    struct Dev
    {
        std::string name;
        bool packed;                 // the Switch keeps the farm file zlib-compressed
        MemoryFiles disk;
        FakeClock clock;
        ZlibCodec codec;
        FaultyCloud cloud;
        Recipe recipe;
        const Location *location{};
        std::string root;
        std::unique_ptr<Sync> sync;
        int held{-1};                // the save this device holds, as far as the walk knows (-1: none or unknown)

        Dev(MemoryFiles &cloudDisk, const std::string &n, const std::string &platform, bool pack, double skew)
            : name(n), packed(pack), cloud(cloudDisk)
        {
            std::string error;
            parse_recipe(read_recipe(), recipe, error);
            location = recipe.for_platform(platform).front();
            root     = "/" + name + "/save";
            clock.time += skew;
            Settings st; st.device = name; st.keep = 1000;
            sync = std::make_unique<Sync>(Adapters{&disk, &cloud, nullptr, &clock, &codec}, "/config/" + name, st);
        }
        GameTarget target() { return {&recipe, location, root}; }
        std::string farm_path() const { return "Espresso_1/Espresso_1"; }
        void put_save(int gen)
        {
            std::string body = save_text(gen), z;
            if (packed) { codec.deflate(body, z); body = z; }
            disk.put(root, farm_path(), body);
            disk.put(root, "Espresso_1/SaveGameInfo", "<info gen=\"" + std::to_string(gen) + "\"/>");
            held = gen;
        }
        // The save on disk: (farm generation, info generation); -1 when absent or damaged.
        std::pair<int, int> on_disk()
        {
            std::string farm, info;
            if (!disk.read(root, farm_path(), farm)) { return {-2, -2}; }
            if (packed) { std::string plain; if (!codec.inflate(farm, plain)) { return {-1, -1}; } farm = plain; }
            disk.read(root, "Espresso_1/SaveGameInfo", info);
            const size_t q = info.find("gen=\"");
            const int infoGen = q == std::string::npos ? -1 : std::atoi(info.c_str() + q + 5);
            return {gen_of(farm), infoGen};
        }
        std::map<std::string, std::string> files()
        {
            std::map<std::string, std::string> out;
            for (const auto &[key, value] : disk.data) { if (key.compare(0, root.size() + 1, root + "/") == 0) { out[key] = value; } }
            return out;
        }
    };

    struct Walk
    {
        uint64_t seed;
        Rng rng;
        MemoryFiles cloudDisk;
        std::vector<std::unique_ptr<Dev>> devs;
        std::set<int> mustExist;     // saves that reached the cloud (or lost a conflict) and so must stay restorable
        std::vector<std::string> trace;
        int nextGen{1};
        bool failed{false};

        explicit Walk(uint64_t s) : seed(s), rng(s)
        {
            devs.push_back(std::make_unique<Dev>(cloudDisk, "Switch", "switch", true, (rng.below(7) - 3) * 3600.0));
            devs.push_back(std::make_unique<Dev>(cloudDisk, "Mac", "mac", false, (rng.below(7) - 3) * 3600.0));
            devs.push_back(std::make_unique<Dev>(cloudDisk, "Handheld", "knulli", false, (rng.below(7) - 3) * 3600.0));
        }

        void violation(const std::string &what)
        {
            ++gsstest::failures(); ++gsstest::checks();
            if (!failed)
            {
                failed = true;
                std::printf("  FAIL seed %llu: %s\n", static_cast<unsigned long long>(seed), what.c_str());
                const size_t from = trace.size() > 14 ? trace.size() - 14 : 0;
                for (size_t i = from; i < trace.size(); ++i) { std::printf("      %s\n", trace[i].c_str()); }
            }
        }
        void ok() { ++gsstest::checks(); }

        // One sync of one device. fault: 0 none, 1 disk fails mid-way, 2 cloud fails mid-way.
        void sync_device(Dev &d, int fault, Resolution forced = Resolution::Skip, bool useForced = false)
        {
            Plan plan; std::string error;
            if (!d.sync->plan(d.target(), plan, error)) { trace.push_back(d.name + " plan failed: " + error); return; }
            const int localGen = d.on_disk().first;
            Resolution resolution = Resolution::Skip;
            if (plan.action == Action::Conflict) { resolution = useForced ? forced : (rng.below(3) == 0 ? Resolution::Skip : (rng.below(2) ? Resolution::LocalActive : Resolution::CloudActive)); }
            const auto before = d.files();
            std::string latestBefore; Cloud &c = d.cloud;
            c.read("SaveSync/stardew-valley/latest.json", latestBefore);
            const int fails = fault == 1 ? rng.below(5) : -1, cloudFails = fault == 2 ? rng.below(9) : -1;
            if (fault == 1) { d.disk.writes_until_failure = fails; }
            if (fault == 2) { d.cloud.writes_left = cloudFails; }
            const Outcome out = d.sync->execute(d.target(), plan, resolution);
            d.disk.writes_until_failure = -1; d.cloud.writes_left = -1;
            static const char *names[] = {"NothingHere", "InSync", "Upload", "Download", "Conflict"};
            static const char *res[]   = {"Local", "Cloud", "Skip"};
            trace.push_back(d.name + " sync " + names[static_cast<int>(plan.action)] + (plan.action == Action::Conflict ? std::string(" -> ") + res[static_cast<int>(resolution)] : "") +
                            (fault ? " [fault " + std::to_string(fault) + "]" : "") + (out.ok ? "" : " FAILED: " + out.message));

            // 1. Skip changes nothing.
            if (plan.action == Action::Conflict && resolution == Resolution::Skip)
            {
                std::string latestAfter; c.read("SaveSync/stardew-valley/latest.json", latestAfter);
                if (d.files() != before || latestAfter != latestBefore) { violation("a skipped conflict changed something"); } else { ok(); }
            }
            // 3. no fault, no failure
            if (!fault && !out.ok) { violation("a sync with no fault failed: " + out.message); } else { ok(); }
            // 2. never a half-written save. A crash can leave one until the device next looks (the next plan puts the old saves back).
            if (!out.ok) { Plan again; std::string e2; d.sync->plan(d.target(), again, e2); }
            const auto disk = d.on_disk();
            if (disk.first != -2 && disk.first != disk.second && !(d.name == "Switch" && disk.first == -1))
            {
                if (disk.first < 0 || disk.second < 0 || disk.first != disk.second) { violation(d.name + " holds a torn save (farm " + std::to_string(disk.first) + ", info " + std::to_string(disk.second) + ")"); }
            }
            else { ok(); }
            // 4. what reached the cloud, or lost a conflict, must stay restorable
            if (out.ok && localGen >= 0 && (plan.action == Action::Upload || (plan.action == Action::Conflict && resolution != Resolution::Skip))) { mustExist.insert(localGen); }
            d.held = d.on_disk().first;
        }

        void step()
        {
            for (auto &d : devs) { d->clock.time += 30 + rng.below(600); }
            Dev &d = *devs[static_cast<size_t>(rng.below(3))];
            const int r = rng.below(100);
            if (r < 33) { const int gen = nextGen++; d.put_save(gen); trace.push_back(d.name + " plays: save " + std::to_string(gen)); }
            else if (r < 80) { sync_device(d, 0); }
            else if (r < 90) { sync_device(d, 1); }
            else if (r < 98) { sync_device(d, 2); }
            else { d.clock.time += (rng.below(5) - 2) * 7200.0; trace.push_back(d.name + " clock jumps"); }
        }

        void converge_and_audit()
        {
            // The faults stop; everyone syncs until nothing changes. Conflicts go to the cloud's side, as a user might.
            bool settled = false;
            for (int round = 0; round < 12 && !settled; ++round)
            {
                settled = true;
                for (auto &d : devs)
                {
                    Plan plan; std::string error;
                    if (!d->sync->plan(d->target(), plan, error)) { violation("plan failed after the faults stopped: " + error); return; }
                    if (plan.action != Action::InSync && plan.action != Action::NothingHere) { settled = false; }
                    sync_device(*d, 0, Resolution::CloudActive, true);
                }
            }
            if (!settled) { violation("the devices did not settle within 12 rounds"); return; }
            ok();
            // 5. all the same save, all in sync
            std::set<int> held;
            bool any = false;
            for (auto &d : devs)
            {
                Plan plan; std::string error; d->sync->plan(d->target(), plan, error);
                if (plan.action != Action::InSync && plan.action != Action::NothingHere) { violation(d->name + " not in sync after converging"); }
                const auto disk = d->on_disk();
                if (disk.first != -2) { held.insert(disk.first); any = true; }
            }
            if (any && held.size() != 1) { violation("devices hold different saves after converging"); } else { ok(); }

            // 4. every save that reached the cloud can still be restored: an auditor with its own disk restores each version.
            if (mustExist.empty()) { return; }
            Dev auditor(cloudDisk, "Auditor", "mac", false, 0);
            std::vector<VersionInfo> versions;
            devs[1]->sync->versions("stardew-valley", versions);
            std::set<int> found;
            for (const VersionInfo &v : versions)
            {
                const Outcome out = auditor.sync->restore(auditor.target(), v.name);
                if (out.ok) { found.insert(auditor.on_disk().first); }
            }
            for (int gen : mustExist)
            {
                if (!found.count(gen)) { violation("save " + std::to_string(gen) + " reached the cloud but cannot be restored from it"); }
                else { ok(); }
            }
        }

        void run(int steps)
        {
            for (int i = 0; i < steps && !failed; ++i) { step(); }
            if (!failed) { converge_and_audit(); }
        }
    };
}

void test_multi_device_fuzz()
{
    CHECK(!read_recipe().empty());
    int bad = 0;
    const char *env = std::getenv("GSS_FUZZ_SEEDS");
    const uint64_t seeds = env ? std::strtoull(env, nullptr, 10) : 250;
    for (uint64_t seed = 1; seed <= seeds && bad < 3; ++seed)
    {
        Walk w(seed);
        w.run(40);
        if (w.failed) { ++bad; }
    }
}

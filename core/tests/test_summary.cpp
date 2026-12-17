#include "gss/recipe.hpp"
#include "gss/summary.hpp"
#include "gss/sync.hpp"
#include "test.hpp"
#include "../testsupport/memory.hpp"
#include "../testsupport/zlibcodec.hpp"

using namespace gss;

namespace
{
    std::string info(const std::string &farm, int season, int day, int year, long long ms)
    {
        return "\xEF\xBB\xBF<?xml version=\"1.0\"?><Farmer><name>Crab</name><farmName>" + farm + "</farmName><millisecondsPlayed>" + std::to_string(ms) +
               "</millisecondsPlayed><dayOfMonthForSaveGame>" + std::to_string(day) + "</dayOfMonthForSaveGame><seasonForSaveGame>" + std::to_string(season) +
               "</seasonForSaveGame><yearForSaveGame>" + std::to_string(year) + "</yearForSaveGame></Farmer>";
    }

    const char *RECIPE = R"({"schema":1,"id":"farm","name":"Farm","locations":[
        {"id":"mac","platform":"mac","paths":["/s"],"include":["*/*"]},
        {"id":"pc","platform":"linux","paths":["/s"],"include":["*/*"]}],
      "summary":{"file":"*/SaveGameInfo","progress":"millisecondsPlayed","fields":[
        {"tag":"farmName"},{"tag":"seasonForSaveGame","kind":"season"},{"label":"day","tag":"dayOfMonthForSaveGame","kind":"number"},
        {"label":"year","tag":"yearForSaveGame","kind":"number"},{"tag":"millisecondsPlayed","kind":"hours"}]}})";
}

void test_summary()
{
    Recipe recipe;
    std::string error;
    CHECK(parse_recipe(RECIPE, recipe, error));
    CHECK_EQ(recipe.summary.fields.size(), size_t(5));
    CHECK_EQ(recipe.summary.progress, std::string("millisecondsPlayed"));

    MemoryFiles disk;
    disk.put("/s", "Farm_A/SaveGameInfo", info("Espresso", 3, 6, 1, 116'407'952));
    disk.put("/s", "Farm_A/Farm_A", "big file the summary never reads");
    disk.put("/s", "Farm_B/SaveGameInfo", info("Side farm", 0, 2, 1, 3'600'000));
    const std::vector<std::string> paths{"Farm_A/SaveGameInfo", "Farm_A/Farm_A", "Farm_B/SaveGameInfo"};
    const Summary s = summarize_files(recipe.summary, disk, "/s", paths);
    CHECK_EQ(s.text, std::string("Espresso, Winter, day 6, year 1, 32.3 h"));    // the farm played longest, BOM and all
    CHECK(s.progress > 116'000'000);

    // No file, no spec, damaged file: empty, never an error.
    CHECK(summarize_files(recipe.summary, disk, "/s", {"Farm_A/Farm_A"}).empty());
    CHECK(summarize_files(SummarySpec(), disk, "/s", paths).empty());
    disk.put("/s", "Farm_C/SaveGameInfo", "<Farmer><farmName>Half");
    CHECK(summarize_files(recipe.summary, disk, "/s", {"Farm_C/SaveGameInfo"}).empty());

    CHECK(clearly_ahead(116'000'000, 100'000'000));
    CHECK(!clearly_ahead(100'000'000, 116'000'000));
    CHECK(!clearly_ahead(100'000'000, 100'000'000 + 1000));
    CHECK(!clearly_ahead(-1, 5));
    CHECK(!clearly_ahead(5e9, -1));
    CHECK(clearly_later(1'700'000'300, 1'700'000'000));        // five minutes apart: said
    CHECK(!clearly_later(1'700'000'299, 1'700'000'000));       // less: clocks may simply differ
    CHECK(!clearly_later(1'700'000'000, 1'700'009'000));       // the earlier one is never "later"
    CHECK(!clearly_later(0, 1'700'000'000) && !clearly_later(1'700'000'000, -1));   // an unknown time says nothing

    // The summary travels with an upload (pointer and manifest) and shows in the plan on the other side.
    MemoryFiles cloud;
    ZlibCodec codec;
    FakeClock clockA, clockB;
    FolderCloud cloudA(cloud, "/cloud"), cloudB(cloud, "/cloud");
    MemoryFiles diskA, diskB;
    Settings sa, sb; sa.device = "Mac"; sb.device = "Handheld";
    Sync a(Adapters{&diskA, &cloudA, nullptr, &clockA, &codec}, "/ca", sa), b(Adapters{&diskB, &cloudB, nullptr, &clockB, &codec}, "/cb", sb);
    GameTarget ta{&recipe, recipe.find_location("mac"), "/s"}, tb{&recipe, recipe.find_location("pc"), "/s"};
    diskA.put("/s", "F/SaveGameInfo", info("Espresso", 3, 6, 1, 116'407'952));
    diskA.put("/s", "F/F", "x");
    Plan p; std::string e;
    CHECK(a.plan(ta, p, e));
    CHECK_EQ(p.local_summary.text, std::string("Espresso, Winter, day 6, year 1, 32.3 h"));
    CHECK(a.execute(ta, p).ok);
    diskB.put("/s", "F/SaveGameInfo", info("Espresso", 1, 20, 1, 50'000'000));
    diskB.put("/s", "F/F", "y");
    Plan q;
    CHECK(b.plan(tb, q, e));
    CHECK(q.action == Action::Conflict);                                          // never synced, both different
    CHECK_EQ(q.latest.summary_text, std::string("Espresso, Winter, day 6, year 1, 32.3 h"));
    CHECK_EQ(q.local_summary.text, std::string("Espresso, Summer, day 20, year 1, 13.9 h"));
    CHECK(clearly_ahead(q.latest.summary_progress, q.local_summary.progress));   // the cloud save is further along
    CHECK(!clearly_ahead(q.local_summary.progress, q.latest.summary_progress));
}

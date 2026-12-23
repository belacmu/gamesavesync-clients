// The game database: finding games by id or name, searching, streaming lookups, and the places a game's saves could be.
#include "gss/gamedb.hpp"
#include "test.hpp"
#include "../testsupport/memory.hpp"

#include <fstream>
#include <sstream>

using namespace gss;

namespace
{
    const char *FIXTURE =
        "# gss-gamedb 1: a test file\n"
        "Celeste\t504230\t<xdgData>/Celeste/Saves/*.celeste\n"
        "DARK SOULS\xE2\x84\xA2 III\t374320\t<winAppData>/x|<home>/.dsiii/saves\n"
        "Hollow Knight\t367520\t<xdgConfig>/unity3d/Team Cherry/Hollow Knight/*.dat|<base>/saves\n"
        "Hollow Knight: Silksong\t1030300\t\n"
        "Stardew Valley\t413150\t<xdgConfig>/StardewValley/Saves\n"
        "Stardew Valley Fair\t\t<home>/.fair/saves\n"
        "this line is damaged and has no tabs\n"
        "No Steam Id Game\t\t<home>/.nosteam/data\n";
}

void test_gamedb()
{
    MemoryFiles disk;
    disk.put("/recipes", "games.tsv", FIXTURE);
    GameDb db;
    std::string error;
    CHECK(!db.load(disk, "/nowhere", "games.tsv", error) && !db.available());                         // not there: refused, not a crash
    CHECK(db.load(disk, "/recipes", "games.tsv", error));
    CHECK_EQ(db.size(), size_t(7));                                                                       // the comment and the damaged line are skipped

    // titles are compared without case, spacing, punctuation or trademark marks
    CHECK_EQ(normalize_title("DARK SOULS\xE2\x84\xA2 III"), std::string("darksoulsiii"));
    CHECK_EQ(normalize_title("Dark  Souls: III"), std::string("darksoulsiii"));
    CHECK_EQ(normalize_title("Caf\xC3\xA9 (R)\xC2\xAE"), std::string("caf\xC3\xA9r"));                  // letters beyond ASCII stay, the (R) mark goes
    const DbGame *g = db.find("413150", "anything");
    CHECK(g && g->name == "Stardew Valley" && g->paths.size() == 1);                                      // by Steam id first
    CHECK(db.find("", "stardew  VALLEY") && db.find("", "stardew  VALLEY")->steam_id == "413150");        // then by title
    CHECK(db.find("", "Dark Souls 3") == nullptr && db.find("", "dark souls iii") && db.find("", "dark souls iii")->steam_id == "374320");
    CHECK(db.find("", "") == nullptr && db.find("999", "Nothing here") == nullptr);
    CHECK(db.find("999", "Hollow Knight") != nullptr);                                                    // a wrong id still finds the title

    // search: every word, the titles that start with the query first, shorter before longer
    std::vector<const DbGame *> hits = db.search("stardew", 10);
    CHECK_EQ(hits.size(), size_t(2));
    CHECK(hits[0]->name == "Stardew Valley" && hits[1]->name == "Stardew Valley Fair");
    CHECK_EQ(db.search("knight hollow", 10).size(), size_t(2));                                           // word order does not matter
    CHECK(db.search("hollow knight", 10)[0]->name == "Hollow Knight");
    CHECK(db.search("silk", 10).size() == 1 && db.search("zzzz", 10).empty() && db.search("", 10).empty() && db.search("stardew", 0).empty());
    CHECK_EQ(db.search("a", 3).size(), size_t(3));                                                        // capped
    CHECK(db.search("souls", 5).size() == 1 && db.search("SOULS\xE2\x84\xA2", 5).size() == 1);

    // the lookup that holds nothing: the same answers, reading in pieces
    DbGame found;
    CHECK(find_in_file(disk, "/recipes", "games.tsv", "413150", "", found) && found.name == "Stardew Valley");
    CHECK(find_in_file(disk, "/recipes", "games.tsv", "", "no steam id game", found) && found.steam_id.empty() && found.paths.size() == 1);
    CHECK(find_in_file(disk, "/recipes", "games.tsv", "0", "celeste", found) && found.steam_id == "504230");   // a wrong id falls back to the title
    CHECK(!find_in_file(disk, "/recipes", "games.tsv", "", "nothing", found) && !find_in_file(disk, "/recipes", "games.tsv", "", "", found));
    CHECK(!find_in_file(disk, "/elsewhere", "games.tsv", "413150", "", found));
    {   // a big file: the match is found at the very end, across piece boundaries
        std::string big = "# big\n";
        for (int i = 0; i < 30000; ++i) { big += "Filler Game " + std::to_string(i) + "\t" + std::to_string(100000 + i) + "\t<home>/.f" + std::to_string(i) + "/saves\n"; }
        big += "The Last One\t424242\t<home>/.last/saves";   // no newline at the end
        MemoryFiles bigDisk;
        bigDisk.put("/r", "games.tsv", big);
        CHECK(find_in_file(bigDisk, "/r", "games.tsv", "424242", "", found) && found.name == "The Last One" && found.paths.size() == 1);
        CHECK(find_in_file(bigDisk, "/r", "games.tsv", "", "filler game 29999", found) && found.steam_id == "129999");
    }

    // where a game's saves could be on this device
    MemoryFiles dev;
    dev.put("/home/deck/.config/StardewValley/Saves", "Farm_1/Farm_1", "x");
    dev.put("/ports/.ports/stardew/savedata/StardewValley/Saves", "Farm_2/Farm_2", "x");
    dev.put("/ports/.ports/other/savedata/Elsewhere/Saves", "a", "x");
    DbEnv env;
    env.home = "/home/deck";
    env.search_roots = {"/ports/.ports"};
    std::vector<SaveSpot> spots = save_spots(dev, *db.find("413150", ""), env);
    CHECK_EQ(spots.size(), size_t(2));
    CHECK(spots.size() == 2 && spots[0].exists && spots[1].exists);
    bool standard = false, port = false;
    for (const SaveSpot &s : spots) { if (s.folder == "/home/deck/.config/StardewValley/Saves") { standard = true; } if (s.folder == "/ports/.ports/stardew/savedata/StardewValley/Saves") { port = true; } }
    CHECK(standard && port);
    // a file pattern becomes the include; a standard folder that is not there is still offered, after the ones that are
    spots = save_spots(dev, *db.find("504230", ""), env);
    CHECK(spots.size() == 1 && spots[0].folder == "/home/deck/.local/share/Celeste/Saves" && !spots[0].exists && spots[0].include == std::vector<std::string>{"*.celeste"});
    // the install folder and the store are not guessed at (<base>), and a Windows folder never appears
    spots = save_spots(dev, *db.find("367520", ""), env);
    CHECK(spots.size() == 1 && spots[0].folder == "/home/deck/.config/unity3d/Team Cherry/Hollow Knight");
    spots = save_spots(dev, *db.find("374320", ""), env);
    CHECK(spots.size() == 1 && spots[0].folder == "/home/deck/.dsiii/saves");
    // no home, no roots: nothing to offer, and no crash
    CHECK(save_spots(dev, *db.find("413150", ""), DbEnv{}).empty());
    {   // a file named in the manifest is its folder and a filter; two entries for one folder are one place
        DbGame game; game.name = "Files"; game.paths = {"<home>/Files/save.dat", "<home>/Files/*.cfg", "<home>/Whole", "<home>/Whole/x.sav"};
        DbEnv home; home.home = "/h";
        const std::vector<SaveSpot> made = save_spots(dev, game, home);
        CHECK(made.size() == 2);
        CHECK(made.size() == 2 && made[0].folder == "/h/Files" && made[0].include == (std::vector<std::string>{"save.dat", "*.cfg"}));
        CHECK(made.size() == 2 && made[1].folder == "/h/Whole" && made[1].include.empty());
    }
    // a one-word folder is not searched for in the roots (it would match anything)
    DbGame generic{"G", "1", {"<home>/saves"}};
    DbEnv roots; roots.search_roots = {"/ports/.ports"};
    CHECK(save_spots(dev, generic, roots).empty());

    // the real file, when it has been built: the facts the screens rely on
    std::ifstream in("../recipes/gamedb/games.tsv", std::ios::binary);
    if (in)
    {
        std::stringstream text; text << in.rdbuf();
        MemoryFiles real; real.put("/r", "games.tsv", text.str());
        GameDb all;
        CHECK(all.load(real, "/r", "games.tsv", error));
        CHECK(all.size() > 20000);
        const DbGame *stardew = all.find("413150", "");
        CHECK(stardew && stardew->name == "Stardew Valley" && !stardew->paths.empty());
        CHECK(all.find("", "stardew valley") == stardew);
        CHECK(!all.search("hollow knight", 20).empty());
        CHECK(find_in_file(real, "/r", "games.tsv", "413150", "", found) && found.name == "Stardew Valley");
    }
}

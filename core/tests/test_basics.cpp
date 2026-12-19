#include "gss/json.hpp"
#include "gss/recipe.hpp"
#include "gss/sha256.hpp"
#include "gss/snapshot.hpp"
#include "gss/util.hpp"
#include "test.hpp"
#include "../testsupport/memory.hpp"

#include <algorithm>

using namespace gss;

void test_sha256()
{
    CHECK_EQ(sha256_hex(""), std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    CHECK_EQ(sha256_hex("abc"), std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    // 56 bytes forces the two-block padding path.
    CHECK_EQ(sha256_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
             std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
    CHECK_EQ(sha256_hex(std::string(1000000, 'a')), std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
}

void test_json()
{
    Json value;
    std::string error;
    CHECK(Json::parse(R"({"a":[1,2.5,"x\né😀"],"b":{"c":null,"d":true}})", value, &error));
    CHECK_EQ(value.get("a").items().size(), size_t(3));
    CHECK_EQ(value.get("a").items()[1].num(), 2.5);
    CHECK_EQ(value.get("a").items()[2].str(), std::string("x\n\xc3\xa9\xf0\x9f\x98\x80"));
    CHECK(value.get("b").get("c").is_null());
    CHECK(value.get("b").get("d").boolean());
    CHECK(value.get("missing").is_null());
    CHECK_EQ(value.get("a").str("fallback"), std::string("fallback"));   // wrong type gives the fallback

    Json again;
    CHECK(Json::parse(value.dump(), again, &error));
    CHECK_EQ(again.dump(), value.dump());
    CHECK(Json::parse(value.dump(true), again, &error));
    CHECK_EQ(again.dump(), value.dump());

    CHECK(!Json::parse("{\"a\":1,}", value, &error));
    CHECK(!Json::parse("[1,2", value, &error));
    CHECK(!Json::parse("{} extra", value, &error));
    CHECK(!Json::parse(std::string(200, '['), value, &error));      // nesting limit, no stack blow-up
    Json built = Json::object();
    built.set("n", 1700000000).set("s", "a\"b");
    CHECK_EQ(built.dump(), std::string("{\"n\":1700000000,\"s\":\"a\\\"b\"}"));
}

void test_util()
{
    // names a person reads: case does not split the list into capitals first and the rest after
    {
        std::vector<std::string> names = {"banana", "Zebra", "apple", "Almond", "_hidden", "Banana", "10", "Apple", "cherry"};
        std::sort(names.begin(), names.end(), name_less);
        const std::vector<std::string> want = {"10", "_hidden", "Almond", "Apple", "apple", "Banana", "banana", "cherry", "Zebra"};
        CHECK(names == want);
        CHECK(!name_less("apple", "apple") && name_less("Apple", "apple") && !name_less("apple", "Apple"));
        CHECK(name_less("ab", "abc") && !name_less("abc", "ab"));
    }
    CHECK(glob_match("*.dat", "user1.dat"));
    CHECK(glob_match("*", "Farm_123/SaveGameInfo"));           // '*' crosses '/', like Python's fnmatch
    CHECK(glob_match("*_old", "Farm_123/Farm_123_old"));
    CHECK(!glob_match("*.dat", "user1.dat.bak"));
    CHECK(glob_match("user?.dat", "user1.dat"));
    CHECK_EQ(slug("Switch (Crab's)"), std::string("switch-crab-s"));
    CHECK_EQ(slug("!!!"), std::string("device"));
    CHECK(is_safe_relative_path("a/b.dat"));
    CHECK(!is_safe_relative_path("../x"));
    CHECK(!is_safe_relative_path("a/../x"));
    CHECK(!is_safe_relative_path("/etc/passwd"));
    CHECK(!is_safe_relative_path("a\\b"));
    CHECK(!is_safe_relative_path("a//b"));
}

void test_snapshot_and_fingerprint()
{
    MemoryFiles files;
    files.put("/saves", "users.dat", "u");
    files.put("/saves", "user1.dat", "1");
    files.put("/saves", "notes.txt", "ignored");
    files.put("/saves", "sub/deep.dat", "d");

    Snapshot snapshot;
    std::string error;
    CHECK(take_snapshot(files, "/saves", {"*.dat"}, {}, snapshot, error));
    CHECK_EQ(snapshot.files.size(), size_t(3));
    CHECK(snapshot.files.count("sub/deep.dat") == 1);
    CHECK(snapshot.files.count("notes.txt") == 0);

    CHECK(take_snapshot(files, "/saves", {"*.dat"}, {"sub/*"}, snapshot, error));
    CHECK_EQ(snapshot.files.size(), size_t(2));

    // The Mac tool and the Switch prototype agree on this exact value for these two files.
    Snapshot sample;
    sample.files = {{"b.dat", "y"}, {"a.dat", "x"}};
    CHECK_EQ(sample.fingerprint(), std::string("01f07b38b5ff7876e8c443c1ba6d4fd8b52e68d86dbb721c7be7108c36d1ccea"));

    files.put("/saves", "._user1.dat", "macOS copy artifact");
    files.put("/saves", ".DS_Store", "x");
    files.put("/saves", "sub/._deep.dat", "x");
    files.put("/saves", "user9.dat.gss-tmp", "half written");
    CHECK(take_snapshot(files, "/saves", {"*"}, {}, snapshot, error));
    CHECK(snapshot.files.count("._user1.dat") == 0 && snapshot.files.count(".DS_Store") == 0);   // junk never counts as a save
    CHECK(snapshot.files.count("sub/._deep.dat") == 0 && snapshot.files.count("user9.dat.gss-tmp") == 0);
    CHECK(snapshot.files.count("user1.dat") == 1);

    CHECK(take_snapshot(files, "/nowhere", {"*"}, {}, snapshot, error));      // missing root is "no saves yet"
    CHECK(snapshot.empty());
    CHECK_EQ(snapshot.fingerprint(), std::string(""));
}

void test_recipe()
{
    const char *text = R"({"schema":1,"id":"insaniquarium","name":"Insaniquarium Deluxe","locations":[
        {"id":"switch-nx","platform":"switch","paths":["sdmc:/switch/insaniquarium/userdata"],"include":["*.dat"]},
        {"id":"mac-portable","platform":"mac","paths":["~/x"]}]})";
    Recipe recipe;
    std::string error;
    CHECK(parse_recipe(text, recipe, error));
    CHECK_EQ(recipe.locations.size(), size_t(2));
    CHECK_EQ(recipe.for_platform("mac").size(), size_t(1));
    CHECK_EQ(recipe.find_location("mac-portable")->include[0], std::string("*"));   // default include
    CHECK_EQ(recipe.find_location("switch-nx")->kind, std::string("folder"));
    CHECK(!parse_recipe("{}", recipe, error));
    CHECK(!parse_recipe(R"({"id":"Bad Id","locations":[]})", recipe, error));
    CHECK(!parse_recipe(R"({"id":"ok","locations":[{"platform":"mac"}]})", recipe, error));
    CHECK(!parse_recipe("nope", recipe, error));
}

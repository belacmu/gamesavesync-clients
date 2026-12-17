// The real DriveCloud and the real curl adapter, talking over real sockets to a fake Google. Run with `make wire`.
#include "../tests/test.hpp"
#include "../../shells/desktop/platform.hpp"
#include "../testsupport/memory.hpp"
#include "gss/drive.hpp"
#include "httpserver.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sys/stat.h>
#include <memory>

using namespace gss;

namespace
{
    struct SleepyClock : FakeClock
    {
        int sleeps{0};
        void sleep(double) override { ++sleeps; }   // back-off is counted, not waited for
    };

    struct Rig
    {
        FakeDriveServer server;
        gssdesktop::CurlHttp http;
        MemorySecrets secrets;
        SleepyClock clock;
        DriveConfig config{"client-id", "client-secret", "SaveSync"};
        std::unique_ptr<DriveCloud> drive;

        Rig()
        {
            server.drive.valid_access.clear();
            CHECK(server.start());
            setenv("GSS_GOOGLE_BASE", server.base().c_str(), 1);
            fresh();
        }
        void fresh() { drive = std::make_unique<DriveCloud>(http, secrets, clock, config); }
        void sign_in()
        {
            DeviceCode code; std::string error;
            CHECK(drive->begin_sign_in(code, error));
            while (drive->poll_sign_in(code, error) != SignInStatus::Done) {}
        }
    };

    std::string blob(size_t size)
    {
        std::string out(size, '\0');
        uint32_t x = 12345;
        for (char &c : out) { x = x * 1664525u + 1013904223u; c = static_cast<char>(x >> 24); }
        return out;
    }
}

int main()
{
    {   // streaming over real HTTP: a resumable upload in chunks, and a download in ranges (the answer headers must survive real sockets and curl)
        Rig rig;
        rig.server.drive.pending_polls = 0;
        rig.sign_in();
        const std::string data = blob(900 * 1024 + 321);                      // three full chunks and a bit
        std::unique_ptr<FileWriter> writer = rig.drive->begin_write("g/streamed.bin");
        CHECK(writer != nullptr);
        for (size_t at = 0; at < data.size(); at += 30011) { CHECK(writer->write(data.data() + at, std::min<size_t>(30011, data.size() - at))); }
        CHECK(writer->commit());
        CHECK(rig.server.drive.resumable_sessions == 1);
        rig.fresh();
        std::unique_ptr<FileReader> reader;
        CHECK(rig.drive->open_read("g/streamed.bin", reader) == Result::Ok && reader != nullptr);
        CHECK(reader && reader->size() == data.size());
        std::string back;
        char piece[9001];
        while (reader) { const size_t got = reader->read(piece, sizeof(piece)); if (!got) { break; } back.append(piece, got); }
        CHECK(back == data);
        CHECK(rig.server.drive.range_reads >= 4);
        CHECK(rig.server.drive.largest_response_body <= 256 * 1024);
        std::string whole;
        CHECK(rig.drive->read("g/streamed.bin", whole) == Result::Ok && whole == data);
    }

    {   // sign-in and plain files over real HTTP
        Rig rig;
        rig.server.drive.pending_polls = 1;
        DeviceCode code; std::string error;
        CHECK(rig.drive->begin_sign_in(code, error));
        CHECK_EQ(code.user_code, std::string("ABC-DEF"));
        CHECK(rig.drive->poll_sign_in(code, error) == SignInStatus::Waiting);
        CHECK(rig.drive->poll_sign_in(code, error) == SignInStatus::Done);

        std::string data;
        CHECK(rig.drive->read("g/latest.json", data) == Result::NotFound);
        const std::string big = blob(3 * 1024 * 1024) + "\r\n--boundary--\r\n";   // binary, 3 MB, with multipart look-alikes
        CHECK(rig.drive->write("g/versions/a/bundle.zlib", big));
        CHECK(rig.drive->write("g/latest.json", "{\"v\":1}"));
        CHECK(rig.drive->write("g/latest.json", "{\"v\":2}"));
        rig.fresh();
        CHECK(rig.drive->read("g/versions/a/bundle.zlib", data) == Result::Ok);
        CHECK(data == big);
        CHECK(rig.drive->read("g/latest.json", data) == Result::Ok);
        CHECK_EQ(data, std::string("{\"v\":2}"));
        std::vector<CloudEntry> entries;
        CHECK(rig.drive->list("g", entries) == Result::Ok);
        CHECK_EQ(entries.size(), size_t(2));
        std::printf("  wire: files ok (%d requests)\n", rig.server.requests.load());
    }
    {   // token expiry, rate limits, server errors
        Rig rig;
        rig.sign_in();
        CHECK(rig.drive->write("g/a.txt", "x"));
        rig.server.drive.expire_access();
        std::string data;
        CHECK(rig.drive->read("g/a.txt", data) == Result::Ok);
        rig.server.drive.fail_status = 429; rig.server.drive.fail_count = 2;
        CHECK(rig.drive->write("g/b.txt", "y"));
        CHECK(rig.clock.sleeps >= 2);
        rig.server.drive.fail_status = 503; rig.server.drive.fail_count = 1;
        CHECK(rig.drive->read("g/b.txt", data) == Result::Ok);
        CHECK_EQ(data, std::string("y"));
    }
    {   // the connection itself misbehaves
        Rig rig;
        rig.sign_in();
        CHECK(rig.drive->write("g/a.txt", "payload"));
        std::string data;
        rig.server.drop_next = 1;                     // curl's own retry on a fresh connection covers this
        CHECK(rig.drive->read("g/a.txt", data) == Result::Ok);
        rig.clock.sleeps = 0;
        rig.server.drop_next = 4;                     // both curl tries fail, so the core backs off and retries
        CHECK(rig.drive->read("g/a.txt", data) == Result::Ok);
        CHECK_EQ(data, std::string("payload"));
        CHECK(rig.clock.sleeps >= 1);
        rig.server.truncate_next = 1;                 // the reply is cut off half way: must never be taken as the file
        data.clear();
        const Result r = rig.drive->read("g/a.txt", data);
        CHECK(r == Result::Ok);
        CHECK_EQ(data, std::string("payload"));       // the retry brought the whole file
        // The server goes away altogether: an error, not a hang or a crash, and nothing half-written is reported.
        rig.server.stop();
        CHECK(rig.drive->read("g/a.txt", data) == Result::Error);
        CHECK(!rig.drive->last_error().empty());
    }
    {   // the change feed over the wire: one device writes, another is told which game changed
        Rig a;
        a.sign_in();
        CHECK(a.drive->write("game1/latest.json", "1"));
        CHECK(a.drive->write("game2/latest.json", "1"));
        std::string token;
        std::vector<std::string> games;
        CHECK(a.drive->changes_since(token, games));          // first call: a starting point
        CHECK(!token.empty() && games.empty());
        DriveCloud other(a.http, a.secrets, a.clock, a.config);
        CHECK(other.write("game2/latest.json", "2"));
        CHECK(a.drive->changes_since(token, games));
        CHECK_EQ(games.size(), size_t(1));
        if (!games.empty()) { CHECK_EQ(games[0], std::string("game2")); }
        CHECK(a.drive->changes_since(token, games));
        CHECK(games.empty());                                  // nothing new since
    }

    {   // installing an update's files: permissions kept, the program swapped last, nothing escapes, a failure changes nothing
        namespace fs = std::filesystem;
        const std::string root = "/tmp/gss-install-test";
        fs::remove_all(root); fs::create_directories(root + "/lib");
        { std::ofstream(root + "/program") << "OLD"; std::ofstream(root + "/lib/one") << "OLD1"; }
        std::string message;
        std::vector<gss::PackFile> files{{"program", 0755, "NEW PROGRAM"}, {"lib/one", 0644, "NEW1"}, {"lib/two", 0600, "NEW2"}, {"deep/er/file", 0644, "X"}};
        CHECK(gssdesktop::install_files(root, files, "program", message));
        auto slurp = [](const std::string &p) { std::ifstream in(p, std::ios::binary); return std::string(std::istreambuf_iterator<char>(in), {}); };
        CHECK_EQ(slurp(root + "/program"), std::string("NEW PROGRAM"));
        CHECK_EQ(slurp(root + "/lib/one"), std::string("NEW1"));
        CHECK_EQ(slurp(root + "/deep/er/file"), std::string("X"));
        CHECK_EQ(slurp(root + "/program.prev"), std::string("OLD"));
        struct stat st{};
        CHECK(stat((root + "/program").c_str(), &st) == 0 && (st.st_mode & 0777) == 0755);
        CHECK(stat((root + "/lib/two").c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
        CHECK(!fs::exists(root + "/program.gss-new"));
        // a path that escapes is refused before anything is written
        CHECK(!gssdesktop::install_files(root, {{"program", 0755, "EVIL"}, {"../outside", 0644, "x"}}, "program", message));
        CHECK_EQ(slurp(root + "/program"), std::string("NEW PROGRAM"));
        CHECK(!fs::exists("/tmp/outside"));
        // a file that cannot be written (its folder is a file) leaves everything as it was
        { std::ofstream(root + "/blocked") << "i am a file"; }
        CHECK(!gssdesktop::install_files(root, {{"program", 0755, "NEWER"}, {"blocked/x", 0644, "y"}}, "program", message));
        CHECK_EQ(slurp(root + "/program"), std::string("NEW PROGRAM"));
        CHECK(!fs::exists(root + "/program.gss-new"));
        fs::remove_all(root);
    }
    std::printf("\n%d checks, %d failed\n", gsstest::checks(), gsstest::failures());
    return gsstest::failures() == 0 ? 0 : 1;
}

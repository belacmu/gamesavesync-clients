#include "test.hpp"
#include "../../shells/common/overlay_model.hpp"

using namespace gssoverlay;

void test_overlay_model()
{
    const double now = 1'761'500'000;
    const std::string alive = std::to_string(static_cast<long long>(now - 20));

    // No files yet.
    View none = make_view("", "", now);
    CHECK(!none.job_running);
    CHECK(none.job_line.find("not running") != std::string::npos);
    CHECK_EQ(none.mode_line, std::string("No status yet"));
    CHECK(none.rows.empty());

    // A normal observe-mode status with two games.
    const std::string status = R"({"version":1,"mode":"observe","paused":false,"paused_reason":"","games":{
        "stardew-valley":{"name":"Stardew Valley","state":"upload_ready","detail":"Observe mode: this device's save would be uploaded.","checked":1761499900},
        "insaniquarium":{"name":"Insaniquarium Deluxe","state":"in_sync","detail":"In sync.","checked":1761499700}}})";
    View v = make_view(status, alive, now);
    CHECK(v.job_running);
    CHECK_EQ(v.job_line, std::string("Background job: running"));
    CHECK(v.mode_line.find("observe") != std::string::npos);
    CHECK_EQ(v.rows.size(), size_t(2));
    CHECK_EQ(v.rows[1].name, std::string("Stardew Valley"));
    CHECK_EQ(v.rows[1].state, std::string("Would upload (observe mode)"));
    CHECK_EQ(v.rows[0].state, std::string("In sync"));
    CHECK(v.rows[0].detail.find("checked 5 min ago") != std::string::npos);
    CHECK(v.banner.empty());

    // A conflict and a pause put a message at the top.
    View c = make_view(R"({"mode":"full","paused":false,"games":{"g":{"name":"Game","state":"needs_decision","detail":"Both changed"}}})", alive, now);
    CHECK(c.rows[0].attention);
    CHECK(c.banner.find("open the app") != std::string::npos);
    View p = make_view(R"({"mode":"full","paused":true,"paused_reason":"Paused after a crash while syncing g.","games":{}})", alive, now);
    CHECK(p.paused);
    CHECK_EQ(p.banner, std::string("Paused after a crash while syncing g."));

    // A stale heartbeat means the job is not running; a game with no name falls back to its id; garbage is survivable.
    View stale = make_view(status, std::to_string(static_cast<long long>(now - 3 * 3600)), now);
    CHECK(!stale.job_running);
    CHECK(stale.job_line.find("3 h ago") != std::string::npos);
    View noName = make_view(R"({"mode":"full","games":{"abc":{"state":"waiting_for_game"}}})", alive, now);
    CHECK_EQ(noName.rows[0].name, std::string("abc"));
    CHECK_EQ(noName.rows[0].state, std::string("Waiting for the game to close"));
    View bad = make_view("{not json", alive, now);
    CHECK(bad.rows.empty());

    CHECK_EQ(ago(10), std::string("just now"));
    CHECK_EQ(ago(600), std::string("10 min ago"));
    CHECK_EQ(ago(2 * 86400), std::string("2 days ago"));
    CHECK_EQ(request_sync_now(), std::string("{\"cmd\":\"sync_now\"}"));
    CHECK_EQ(request_diagnostics(), std::string("{\"cmd\":\"diagnostics\"}"));
}

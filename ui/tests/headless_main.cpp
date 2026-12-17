// Links the headless App (no screens, no drawing) and runs it once, to prove the background job's source list is complete.
#include "gssui/app.hpp"
#include "../../core/testsupport/memory.hpp"
#include "../../shells/common/zlibcodec.hpp"

#include <cstdio>

using namespace gssui;

namespace
{
    class NoCloud : public CloudService
    {
        public:
            bool ready(std::string &p) override { p = "no cloud in this check"; return false; }
            bool signed_in() override { return false; }
            std::unique_ptr<gss::Cloud> open(std::string &) override { return nullptr; }
            bool begin_sign_in(gss::DeviceCode &, std::string &) override { return false; }
            gss::SignInStatus poll_sign_in(const gss::DeviceCode &, std::string &) override { return gss::SignInStatus::Error; }
            void sign_out() override {}
            std::string name() const override { return "none"; }
    };
}

int main()
{
    gss::MemoryFiles disk;
    gss::FakeClock clock;
    gss::ZlibCodec codec;
    NoCloud cloud;
    Platform p;
    p.id = "t"; p.data_dir = "/data"; p.files = &disk; p.clock = &clock; p.codec = &codec; p.cloud = &cloud;
    p.worker_stack_bytes = 128 * 1024;
    p.default_mode = "observe";
    int statuses = 0;
    p.on_status = [&statuses](const std::string &) { ++statuses; };
    App app(p);
    for (int i = 0; i < 10; ++i) { app.update(0.1f); }
    app.sync_now();
    app.request("{\"cmd\":\"pause\"}");
    std::printf("headless app ran: %d status documents, mode in status: %s\n", statuses, app.status_json().find("observe") != std::string::npos ? "observe" : "?");
    return statuses > 0 ? 0 : 1;
}

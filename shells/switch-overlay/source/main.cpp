// GameSaveSync overlay (Tesla): status of the background job and a manual "Sync now".
// All the wording and decisions are in shells/common/overlay_model.hpp (tested on a Mac). This file only draws the rows
// with libtesla and talks to the job through two small files on the SD card.
//
// NOT COMPILED YET: libtesla is not on the build machine. Written against the libtesla Tesla-Template API
// (tsl::Gui, tsl::elm::OverlayFrame, List, ListItem, CategoryHeader, tsl::Overlay, tsl::loop). Names and signatures
// must be checked against the libtesla version that gets fetched (see README.txt in this folder).
#define TESLA_INIT_IMPL
#include <tesla.hpp>

#include "overlay_model.hpp"

#include <cstdio>
#include <ctime>
#include <string>
#include <vector>

namespace
{
    constexpr const char *DATA = "sdmc:/config/GameSaveSync";

    std::string read_file(const std::string &path)
    {
        std::string out;
        if (FILE *file = std::fopen(path.c_str(), "rb"))
        {
            char buffer[2048];
            size_t got;
            while ((got = std::fread(buffer, 1, sizeof(buffer), file)) > 0) { out.append(buffer, got); }
            std::fclose(file);
        }
        return out;
    }

    // The job reads and deletes this file within a couple of seconds.
    bool send_request(const std::string &json)
    {
        FILE *file = std::fopen((std::string(DATA) + "/request.json").c_str(), "wb");
        if (!file) { return false; }
        const bool ok = std::fwrite(json.data(), 1, json.size(), file) == json.size();
        std::fclose(file);
        return ok;
    }

    gssoverlay::View read_view()
    {
        return gssoverlay::make_view(read_file(std::string(DATA) + "/status.json"), read_file(std::string(DATA) + "/alive.txt"), static_cast<double>(std::time(nullptr)));
    }
} // namespace

static std::string row_value(const gssoverlay::Row &row)
{
    // A problem is said first; otherwise who made the last save and how long ago.
    if (!row.flag.empty()) { return row.flag + (row.last.empty() ? "" : "  |  " + row.last); }
    return row.last.empty() ? std::string("no save seen yet") : row.last;
}

class MainGui : public tsl::Gui
{
    public:
        tsl::elm::Element *createUI() override
        {
            auto frame = new tsl::elm::OverlayFrame("GameSaveSync", "Background sync");
            auto list  = new tsl::elm::List();
            const gssoverlay::View view = read_view();

            // A small version of the app's home screen: the facts first (where and when each game's last save was made), then what happened lately,
            // then anything that needs the player, then the background job. "In sync" is not announced; only exceptions are.
            list->addItem(new tsl::elm::CategoryHeader("Last save"));
            for (const gssoverlay::Row &row : view.rows)
            {
                auto *item = new tsl::elm::ListItem(row.name, row_value(row));
                auto *when = new tsl::elm::ListItem(row.when.empty() ? "  no save seen yet" : "  " + row.when);
                m_games.push_back(item); m_whens.push_back(when);
                list->addItem(item);
                list->addItem(when);
            }
            if (view.rows.empty()) { list->addItem(new tsl::elm::ListItem("No games yet", "add them in the app")); }

            // This slot is always in the list (an element cannot be added later), and says "nothing" until something needs the player.
            list->addItem(new tsl::elm::CategoryHeader("Needs you"));
            m_banner = new tsl::elm::ListItem(view.banner.empty() ? "  nothing right now" : view.banner);
            list->addItem(m_banner);

            list->addItem(new tsl::elm::CategoryHeader("Recent activity"));
            const auto lines = gssoverlay::activity_view(read_file(std::string(DATA) + "/activity.txt"), static_cast<double>(std::time(nullptr)), 6);
            if (lines.empty()) { list->addItem(new tsl::elm::ListItem("  nothing yet")); }
            for (const std::string &line : lines) { list->addItem(new tsl::elm::ListItem("  " + line)); }

            m_job = new tsl::elm::ListItem(view.job_line);
            m_mode = new tsl::elm::ListItem(view.mode_line);
            list->addItem(new tsl::elm::CategoryHeader("Background sync"));
            list->addItem(m_job);
            list->addItem(m_mode);

            list->addItem(new tsl::elm::CategoryHeader("Actions"));
            m_sync = new tsl::elm::ListItem("Sync now");
            m_sync->setClickListener([this](u64 keys)
            {
                if (!(keys & HidNpadButton_A)) { return false; }
                m_sync->setValue(send_request(gssoverlay::request_sync_now()) ? "requested" : "could not write request");
                return true;
            });
            list->addItem(m_sync);

            m_pause = new tsl::elm::ListItem(view.paused ? "Resume automatic syncing" : "Pause automatic syncing");
            m_pause->setClickListener([this](u64 keys)
            {
                if (!(keys & HidNpadButton_A)) { return false; }
                const bool wasPaused = m_paused;
                m_pause->setValue(send_request(wasPaused ? gssoverlay::request_resume() : gssoverlay::request_pause()) ? "requested" : "could not write request");
                return true;
            });
            list->addItem(m_pause);
            m_paused = view.paused;

            auto *check = new tsl::elm::ListItem("Run a self-check");
            check->setClickListener([check](u64 keys)
            {
                if (!(keys & HidNpadButton_A)) { return false; }
                check->setValue(send_request(gssoverlay::request_selftest()) ? "requested (selftest.txt)" : "could not write request");
                return true;
            });
            list->addItem(check);

            auto *diag = new tsl::elm::ListItem("Save a diagnostics report");
            diag->setClickListener([diag](u64 keys)
            {
                if (!(keys & HidNpadButton_A)) { return false; }
                diag->setValue(send_request(gssoverlay::request_diagnostics()) ? "requested (diagnostics.txt)" : "could not write request");
                return true;
            });
            list->addItem(diag);

            frame->setContent(list);
            return frame;
        }

        void update() override
        {
            // Look at the files about every two seconds while the overlay is open.
            const std::time_t now = std::time(nullptr);
            if (now - m_lastRead < 2) { return; }
            m_lastRead = now;
            const gssoverlay::View view = read_view();
            m_job->setText(view.job_line);
            m_mode->setText(view.mode_line);
            m_banner->setText(view.banner.empty() ? "  nothing right now" : view.banner);
            for (size_t i = 0; i < m_games.size() && i < view.rows.size(); ++i)
            {
                m_games[i]->setValue(row_value(view.rows[i]));
                m_whens[i]->setText(view.rows[i].when.empty() ? "  no save seen yet" : "  " + view.rows[i].when);
            }
            m_paused = view.paused;
            m_pause->setText(view.paused ? "Resume automatic syncing" : "Pause automatic syncing");
        }

    private:
        tsl::elm::ListItem *m_job{}, *m_mode{}, *m_banner{}, *m_sync{}, *m_pause{};
        std::vector<tsl::elm::ListItem *> m_games, m_whens;
        bool m_paused{false};
        std::time_t m_lastRead{0};
};

class GssOverlay : public tsl::Overlay
{
    public:
        void initServices(void) override { fsdevMountSdmc(); }
        void exitServices(void) override { fsdevUnmountAll(); }
        std::unique_ptr<tsl::Gui> loadInitialGui() override { return initially<MainGui>(); }
};

int main(int argc, char **argv) { return tsl::loop<GssOverlay>(argc, argv); }

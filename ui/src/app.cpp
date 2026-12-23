#include "gssui/app.hpp"

#include "carryover_ui.hpp"
#include "nav.hpp"
#include "play.hpp"
#include "updater.hpp"

#include <chrono>
#include <cstdio>
#include <ctime>

#include <algorithm>

namespace gssui
{
    // ---- navigation ---------------------------------------------------------------------------------------------

    void Nav::push(std::unique_ptr<Screen> screen)
    {
        std::shared_ptr<Screen> shared(std::move(screen));
        pending.push_back([this, shared]() { stack.push_back(shared); });
    }

    void Nav::pop() { pending.push_back([this]() { if (stack.size() > 1) { stack.pop_back(); } }); }

    void Nav::replace(std::unique_ptr<Screen> screen)
    {
        std::shared_ptr<Screen> shared(std::move(screen));
        pending.push_back([this, shared]() { if (!stack.empty()) { stack.pop_back(); } stack.push_back(shared); });
    }

    void Nav::pop_to_root() { pending.push_back([this]() { while (stack.size() > 1) { stack.pop_back(); } }); }

    void Nav::apply_pending()
    {
        // A step may queue more steps; run until quiet.
        for (int guard = 0; !pending.empty() && guard < 16; ++guard)
        {
            std::vector<std::function<void()>> steps;
            steps.swap(pending);
            for (auto &step : steps) { step(); }
        }
    }

    std::string button_name(const Model &m, Key key)
    {
        if (m.plat.controller_style)
        {
            switch (key)
            {
                case Key::Accept: return "A";
                case Key::Back: return "B";
                case Key::Alt1: return "X";
                case Key::Alt2: return "Y";
                case Key::Menu: return m.plat.menu_button;
                case Key::PageUp: return "L";
                case Key::PageDown: return "R";
                default: return "";
            }
        }
        switch (key)
        {
            case Key::Accept: return "Enter";
            case Key::Back: return "Esc";
            case Key::Alt1: return "X";
            case Key::Alt2: return "Y";
            case Key::Menu: return "Tab";
            case Key::PageUp: return "PgUp";
            case Key::PageDown: return "PgDn";
            default: return "";
        }
    }

    Hint hint(const Model &m, Key key, const std::string &action) { return {button_name(m, key), action}; }

    Layout Layout::make(const Canvas &c, const Metrics &m, int headerH)
    {
        Layout l;
        const int footerH = m.u(56);
        l.header  = {0, 0, c.width(), headerH};
        l.footer  = {0, c.height() - footerH, c.width(), footerH};
        l.content = {0, headerH, c.width(), c.height() - headerH - footerH};
        return l;
    }

    void Screen::draw_header(Frame &f, Rect header, Ctx &ctx)
    {
#ifdef GSS_HEADLESS
        (void)f; (void)header; (void)ctx;   // the background job has no screen
#else
        Canvas &canvas = f.canvas;
        const Metrics &m = f.m;
        Model &model = ctx.model;
        canvas.fill(header, f.theme.header);
        canvas.hline(0, header.bottom() - 1, canvas.width(), f.theme.line);
        int badgesLeft = canvas.width() - m.u(32);
        // right side: where the saves go, and which device this is
        {
            std::string problem;
            const bool ready = model.plat.cloud->ready(problem);
            const bool expired  = ready && model.plat.cloud->signed_in() && sign_in_expired(model);
            const bool signedIn = ready && model.plat.cloud->signed_in() && !expired;
            const std::string cloudText = !ready ? "Setup needed" : expired ? model.plat.cloud->name() + ": sign in again" : signedIn ? model.plat.cloud->name() + ": signed in" : model.plat.cloud->name() + ": not signed in";
            const Tone tone = signedIn ? Tone::Good : Tone::Warn;
            const int cy = header.y + header.h / 2;
            int right = canvas.width() - m.u(32);
            right -= draw_badge(f, right, cy, model.device(), Tone::Neutral) + m.u(14);
            right -= draw_badge(f, right, cy, cloudText, tone);
            badgesLeft = right;
        }
        // The title gets what the badges leave, shortened with "..." rather than drawn under them.
        canvas.text(m.u(32), header.y + (header.h - canvas.line_height(m.title())) / 2, canvas.fit(title(model), m.title(), badgesLeft - m.u(32) - m.u(20)), m.title(), f.theme.text);
#endif
    }

    // ---- shared job helpers -------------------------------------------------------------------------------------

    GameJob make_game_job(Model &model, const GameEntry &game)
    {
        GameJob job;
        job.recipe     = game.recipe;
        job.locationId = game.location ? game.location->id : "";
        job.root       = game.root;
        job.settings   = model.settings();
        job.dataDir    = model.plat.data_dir;
        return job;
    }

    CheckResult run_check(Model &model, const GameJob &job)
    {
        CheckResult r;
        const Platform &p = model.plat;
        std::string problem;
        const auto t0 = std::chrono::steady_clock::now();
        auto since = [](std::chrono::steady_clock::time_point from) { return std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count(); };
        double tOpen = 0, tPrepare = 0;
        if (!p.cloud->ready(problem)) { r.kind = StatusKind::Error; r.problem = problem; r.detail = problem; return r; }
        if (!p.cloud->signed_in()) { r.kind = StatusKind::NeedsSignIn; r.detail = "Sign in to " + p.cloud->name() + " to check this game."; return r; }
        auto cloud = model.open_cloud(problem);
        tOpen = since(t0);
        if (!cloud) { r.kind = StatusKind::Error; r.problem = problem; r.detail = problem; return r; }

        GameJob prepared = job;
        std::string error;
        const bool preparedOk = carryover_prepare(model, prepared, cloud.get(), error);
        tPrepare = since(t0) - tOpen;
        if (!preparedOk)
        {
            r.kind = StatusKind::Error; r.problem = error; r.detail = error;
            if (p.cloud->needs_sign_in(*cloud)) { r.kind = StatusKind::NeedsSignIn; r.detail = "Your Google sign-in has expired. Sign in again."; }
            return r;
        }
        gss::Sync sync(gss::Adapters{p.files, cloud.get(), nullptr, p.clock, p.codec}, prepared.dataDir, prepared.settings);
        const gss::Location *location = prepared.recipe.find_location(prepared.locationId);
        gss::GameTarget target{&prepared.recipe, location, prepared.root, prepared.binding.get()};
        if (!location || !sync.plan(target, r.plan, error))
        {
            if (p.cloud->needs_sign_in(*cloud)) { r.kind = StatusKind::NeedsSignIn; r.detail = "Your Google sign-in has expired. Sign in again."; return r; }
            r.kind    = StatusKind::Error;
            r.problem = error.empty() ? "This game's folder is not set up." : error;
            if (!cloud->last_error().empty()) { r.problem += " (" + cloud->last_error() + ")"; }
            r.detail = r.problem;
            return r;
        }
        {
            char text[96];
            std::snprintf(text, sizeof(text), "[%.1f s: open %.1f s, prepare %.1f s, plan %.1f s]", since(t0), tOpen, tPrepare, since(t0) - tOpen - tPrepare);
            r.timing = text;
        }
        r.ok         = true;
        r.has_latest = r.plan.has_latest;
        r.latest     = r.plan.latest;
        r.local_files  = static_cast<int>(r.plan.local.files.size());
        r.local_newest = r.plan.local.newest_mtime;
        r.detail     = r.plan.summary;
        switch (r.plan.action)
        {
            case gss::Action::InSync: r.kind = StatusKind::InSync; break;
            case gss::Action::Upload: r.kind = StatusKind::Upload; break;
            case gss::Action::Download: r.kind = StatusKind::Download; break;
            case gss::Action::Conflict: r.kind = StatusKind::Conflict; break;
            case gss::Action::NothingHere: r.kind = StatusKind::Nothing; break;
        }
        r.cloud_line = r.has_latest ? "Drive has a save from " + r.latest.device + ", " + format_time(r.latest.time) + ", " + std::to_string(r.latest.count) + " files" +
                                      (r.latest.summary_text.empty() ? "" : " (" + r.latest.summary_text + ")")
                                    : "Nothing on Drive yet";
        return r;
    }

    void apply_check(Model &model, const std::string &gameId, const CheckResult &result)
    {
        GameStatus &s = model.status_of(gameId);
        s.stale       = false;
        s.kind        = result.kind;
        s.detail      = result.detail;
        s.cloud_line  = result.cloud_line;
        s.local_line  = !result.ok ? "" : result.local_files == 0 ? "No saves in this folder yet" : std::to_string(result.local_files) + " files, changed " + format_time(static_cast<double>(result.local_newest));
        model.dirty   = true;
    }

    // ---- the app ------------------------------------------------------------------------------------------------

    struct App::Impl
    {
        Model model;
        Nav nav;
        Worker worker;
        AutoSync autoSync;
        Updater updater;
        Theme theme;
        std::vector<Frame::Hit> hits;
        float time{0};
        bool redraw{true};

        std::string lastStatus;

        explicit Impl(Platform p) : model(std::move(p)), autoSync(model, worker), updater(model, worker)
        {
            worker.set_stack_bytes(model.plat.worker_stack_bytes);
            model.load();
            model.remember_status();
            model.update_wanted = !model.plat.update_key.empty() && model.plat.files && model.plat.codec && model.plat.cloud;
            if (model.plat.choose_user) { model.plat.choose_user(model.config.get("switch_user").str()); }
            autoSync.check_crash();
            {
                // A wrong date makes every secure connection fail ("certificate not valid yet"); say so instead of failing mysteriously.
                const time_t now = static_cast<time_t>(model.plat.clock ? model.plat.clock->now() : 0);
                tm utc{};
                gmtime_r(&now, &utc);
                const int year = utc.tm_year + 1900;
                if (year < 2025 || year > 2035) { model.clock_warning = "The console's clock says the year is " + std::to_string(year) + ", so secure connections will fail. Fix the date and time in the system settings."; model.add_log(model.clock_warning); }
            }
            {
                std::string names;
                for (const GameEntry &g : model.games) { if (g.added) { names += (names.empty() ? "" : ", ") + g.recipe.id; } }
                model.add_log("started: GameSaveSync " + model.plat.version + " on " + model.plat.id + ", device \"" + model.device() + "\", mode " + autoSync.mode() +
                              ", automatic sync " + (autoSync.enabled() ? "on" : "off") + ", games: " + (names.empty() ? "none" : names) + ", data in " + model.plat.data_dir);
            }
#ifndef GSS_HEADLESS
            nav.push(make_home());
            // The console starts a game when this app ends and starts this app again when the game closes. The session this app began is still open then: it is finished on
            // its own screen ("Saving to Drive"), as when the app waited for the game, not quietly behind the home screen.
            if (model.plat.launch_detached)
            {
                for (const GameEntry &g : model.games)
                {
                    PlayMarker marker;
                    if (!g.added || !g.supported || !play_marker_read(model, g.recipe.id, marker) || !marker.detached || !marker.by_app || marker.ended) { continue; }
                    if (model.plat.any_running && model.plat.any_running(play_programs(model, g))) { continue; }   // still being played: not over
                    marker.heartbeat = model.plat.clock ? model.plat.clock->now() : 0;   // the background sync leaves the game's saves to this screen
                    play_marker_write(model, marker);
                    nav.push(make_play_finish(g.recipe.id));
                    break;
                }
            }
            nav.apply_pending();
#endif
        }

        Ctx ctx() { return Ctx{model, nav, worker, autoSync, updater}; }
    };

    App::App(Platform platform) : m_impl(std::make_unique<Impl>(std::move(platform))) {}
    App::~App() { m_impl->worker.join(); }

    bool App::auto_enabled() const { return m_impl->autoSync.enabled(); }

    void App::game_closed(const std::string &titleId) { m_impl->autoSync.game_closed(titleId); }
    void App::home_pressed() { m_impl->autoSync.home_pressed(); }
    void App::sync_now() { m_impl->autoSync.sync_now(); }

    void App::request(const std::string &json)
    {
        gss::Json doc;
        if (!gss::Json::parse(json, doc) || !doc.is_object()) { return; }
        const std::string cmd = doc.get("cmd").str();
        if (cmd == "sync_now") { m_impl->autoSync.release_holds(); sync_now(); }   // the player asked (the overlay's button)
        else if (cmd == "pause") { set_auto_enabled(false); }
        else if (cmd == "resume") { set_auto_enabled(true); }
        else if (cmd == "sync_game") { m_impl->autoSync.sync_game_now(doc.get("game").str()); }
        else if (cmd == "check_update") { m_impl->updater.check_now(); }
        else if (cmd == "install_update") { m_impl->updater.install(doc.get("key").str()); }
        else if (cmd == "selftest")
        {
            Impl &i = *m_impl;
            run_selftest(i.model, i.autoSync.last_checked());
            i.model.add_log("Self-check written to " + i.model.plat.data_dir + "/selftest.txt");
        }
        else if (cmd == "diagnostics")
        {
            Impl &i = *m_impl;
            if (i.model.plat.files && i.model.plat.files->write(i.model.plat.data_dir, "diagnostics.txt", make_diagnostics(i.model, i.autoSync.mode(), i.autoSync.last_checked(), i.autoSync.other_busy()))) { i.model.add_log("Diagnostics report saved to " + i.model.plat.data_dir + "/diagnostics.txt"); }
        }
    }

    namespace
    {
        const char *state_word(StatusKind kind)
        {
            switch (kind)
            {
                case StatusKind::Unknown: return "unknown";
                case StatusKind::Checking: return "checking";
                case StatusKind::Syncing: return "syncing";
                case StatusKind::InSync: return "in_sync";
                case StatusKind::Upload: return "upload_ready";
                case StatusKind::Download: return "download_ready";
                case StatusKind::Conflict: return "needs_decision";
                case StatusKind::NotAdded: return "not_added";
                case StatusKind::NeedsSignIn: return "needs_sign_in";
                case StatusKind::Unsupported: return "unsupported";
                case StatusKind::Error: return "error";
                case StatusKind::Nothing: return "no_saves";
                case StatusKind::Waiting: return "waiting_for_game";
                case StatusKind::Offline: return "offline";
            }
            return "unknown";
        }
    } // namespace

    std::string App::status_json() const
    {
        const Model &m = m_impl->model;
        gss::Json games = gss::Json::object();
        for (const GameEntry &g : m.games)
        {
            if (!g.added || !g.supported) { continue; }
            auto it = m.status.find(g.recipe.id);
            gss::Json entry = gss::Json::object();
            entry.set("name", g.recipe.name);
            entry.set("state", it == m.status.end() ? "unknown" : state_word(it->second.kind));
            if (it != m.status.end())
            {
                entry.set("detail", it->second.detail).set("checked", it->second.checked_at);
                if (!it->second.cloud_line.empty()) { entry.set("cloud", it->second.cloud_line); }
                if (!it->second.cloud_device.empty() && it->second.cloud_time > 0)
                {
                    entry.set("last_save_device", it->second.cloud_device).set("last_save_time", it->second.cloud_time).set("last_save_by_this", it->second.cloud_by_this_device);
                }
            }
            games.set(g.recipe.id, entry);
        }
        gss::Json doc = gss::Json::object();
        doc.set("version", 1).set("mode", m_impl->autoSync.mode()).set("paused", !m_impl->autoSync.enabled())
           .set("paused_reason", m.config.get("paused_reason").str()).set("games", games);
        if (!m.clock_warning.empty()) { doc.set("warning", m.clock_warning); }
        if (m.plat.heap_peak) { doc.set("heap_peak", static_cast<double>(m.plat.heap_peak())); }
        return doc.dump(true);
    }

    void App::set_auto_enabled(bool on)
    {
        m_impl->model.refresh_config();   // the app may have changed other settings since this process loaded them
        if (on) { m_impl->model.config.set("paused_reason", ""); }
        m_impl->model.config.set("auto", on);
        m_impl->model.save_config();
        if (on) { m_impl->autoSync.release_holds(); m_impl->autoSync.sync_now(); }
        m_impl->model.dirty = true;
    }

    App::Summary App::summary() const
    {
        Summary s;
        const Model &m = m_impl->model;
        int total = 0, inSync = 0;
        std::string attention;
        bool offline = false;
        for (const GameEntry &g : m.games)
        {
            if (!g.added || !g.supported) { continue; }
            ++total;
            auto it = m.status.find(g.recipe.id);
            const StatusKind kind = it == m.status.end() ? StatusKind::Unknown : it->second.kind;
            if (kind == StatusKind::InSync || kind == StatusKind::Nothing) { ++inSync; }
            else if (kind == StatusKind::Syncing || kind == StatusKind::Checking) { s.syncing = true; }
            else if (kind == StatusKind::Conflict && attention.empty()) { attention = g.recipe.name + " needs your decision"; }
            else if (kind == StatusKind::NeedsSignIn) { s.signed_out = true; }
            else if (kind == StatusKind::Offline && attention.empty()) { offline = true; }
        }
        if (!m_impl->autoSync.enabled()) { s.text = "Automatic syncing is paused"; }
        else if (!attention.empty()) { s.text = attention; s.needs_attention = true; }
        else if (s.signed_out) { s.text = "Sign in to sync"; s.needs_attention = true; }
        else if (offline) { s.text = "Can't reach Google Drive"; }
        else if (s.syncing) { s.text = "Syncing..."; }
        else if (total == 0) { s.text = "No games added yet"; }
        else if (inSync == total) { s.text = total == 1 ? "1 game in sync" : "All " + std::to_string(total) + " games in sync"; }
        else { s.text = "Checking..."; }
        return s;
    }

    bool App::wants_quit() const { return m_impl->model.quit; }
    Model &App::model() { return m_impl->model; }
    int App::screen_depth() const { return static_cast<int>(m_impl->nav.stack.size()); }
    std::string App::screen_title() const { return m_impl->nav.stack.empty() ? std::string() : m_impl->nav.stack.back()->title(m_impl->model); }
    bool App::busy() const { return m_impl->worker.busy(); }
    bool App::quiet() const { return !m_impl->worker.busy() && !m_impl->autoSync.pending(); }
    double App::next_wake_seconds() const
    {
        Impl &d = *m_impl;
        if (needs_redraw()) { return 0; }
        return d.autoSync.next_wake_seconds();
    }

    bool App::needs_redraw() const
    {
        Impl &d = *m_impl;
        if (d.redraw || d.model.dirty || d.worker.busy()) { return true; }
        const Screen *top = d.nav.stack.empty() ? nullptr : d.nav.stack.back().get();
        return top && top->animated();
    }

    void App::handle(const Event &event)
    {
        Impl &d = *m_impl;
        d.autoSync.note_input();
        Screen *top = d.nav.top();
        if (!top) { return; }
        // + (Start on a handheld) leaves, from any screen, the way homebrew does. The desktop build has a window to close instead.
        if (event.type == Event::Type::Key && event.key == Key::Menu && d.model.plat.controller_style && !top->uses_menu())
        {
#ifdef GSS_HEADLESS
            d.model.quit = true;
#else
            Ctx ctx = d.ctx();
            ask_quit(ctx);
            d.nav.apply_pending();
#endif
            d.redraw = true;
            return;
        }
        Ctx ctx = d.ctx();
        switch (event.type)
        {
            case Event::Type::Key: top->key(ctx, event.key); break;
            case Event::Type::Text: top->text(ctx, event.ch); break;
            case Event::Type::Scroll: top->scroll(ctx, event.dy); break;
            case Event::Type::PointerDown:
                for (auto it = d.hits.rbegin(); it != d.hits.rend(); ++it)
                {
                    if (it->rect.contains(event.x, event.y)) { top->hit(ctx, it->id); break; }
                }
                break;
            case Event::Type::PointerUp:
            case Event::Type::PointerMove: break;
        }
        d.nav.apply_pending();
        d.redraw = true;
    }

    void App::update(float seconds)
    {
        Impl &d = *m_impl;
        d.time += seconds;
        d.autoSync.set_foreground(std::any_of(d.nav.stack.begin(), d.nav.stack.end(), [](const std::shared_ptr<Screen> &s) { return s->acting_on_saves(); }));   // also under a question
        d.autoSync.update();
        d.updater.tick(d.model.plat.clock ? d.model.plat.clock->now() : 0);
        if (d.model.plat.on_status)
        {
            const std::string status = status_json();   // only when something changed (the document holds no clock, so equal means unchanged)
            if (status != d.lastStatus) { d.lastStatus = status; d.model.plat.on_status(status); }
        }
        if (Screen *top = d.nav.top())
        {
            Ctx ctx = d.ctx();
            top->update(ctx, seconds);
            d.nav.apply_pending();
        }
    }

    void App::draw(Canvas &canvas)
    {
#ifdef GSS_HEADLESS
        (void)canvas;   // the background job has no screen
        return;
#else
        Impl &d = *m_impl;
        const Metrics m(canvas.height());
        d.hits.clear();
        Frame f{canvas, d.theme, m, d.time, &d.hits};
        Ctx ctx = d.ctx();

        canvas.clear(d.theme.background);
        // Draw from the lowest screen that is not a dialog, up to the top.
        size_t base = d.nav.stack.empty() ? 0 : d.nav.stack.size() - 1;
        while (base > 0 && d.nav.stack[base]->modal()) { --base; }
        for (size_t i = base; i < d.nav.stack.size(); ++i)
        {
            Screen &screen = *d.nav.stack[i];
            if (screen.modal())
            {
                canvas.fill({0, 0, canvas.width(), canvas.height()}, Color(0, 0, 0, 170));
                screen.draw(f, {0, 0, canvas.width(), canvas.height()}, ctx);
                continue;
            }
            const Layout layout = Layout::make(canvas, m, screen.header_height(m));
            if (layout.header.h > 0) { screen.draw_header(f, layout.header, ctx); }
            canvas.push_clip(layout.content);
            screen.draw(f, layout.content, ctx);
            canvas.pop_clip();
            draw_footer(f, layout.footer, screen.hints(d.model));
        }
        d.model.dirty = false;
        d.redraw      = false;
#endif
    }
} // namespace gssui

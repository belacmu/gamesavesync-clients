#include "carryover_ui.hpp"
#include "covers.hpp"
#include "nav.hpp"
#include "updater.hpp"

#include "gss/layout.hpp"
#include "gss/util.hpp"

#include <algorithm>
#include <cctype>
#include <memory>
#include <mutex>

namespace gssui
{
    namespace
    {
        // ---- folder picker ----------------------------------------------------------------------------------------
        class FolderPicker : public Screen
        {
            public:
                FolderPicker(std::string title, std::string start, std::function<void(Ctx &, const std::string &)> chosen, bool files = false, std::vector<std::string> extensions = {})
                    : m_title(std::move(title)), m_path(std::move(start)), m_chosen(std::move(chosen)), m_files(files), m_extensions(std::move(extensions)) {}
                /// Where other devices keep the game being added: shown above the list, and folders of the same name are marked.
                std::vector<gss::carryover::Elsewhere> elsewhere;
                std::string title(const Model &) const override { return m_title; }
                std::vector<Hint> hints(const Model &m) const override { return {hint(m, Key::Accept, "Open / choose"), hint(m, Key::Back, "Cancel")}; }

                struct Row { enum Kind { Choose, Up, Place, Folder, File } kind; std::string label; std::string path; };

                std::vector<Row> rows(Ctx &ctx)
                {
                    if (!m_loaded || m_loadedPath != m_path)
                    {
                        m_entries.clear();
                        m_fileNames.clear();
                        std::vector<gss::DirEntry> kids;
                        m_error.clear();
                        if (!ctx.model.plat.files->children(m_path, kids)) { m_error = "This folder cannot be opened."; }
                        for (const gss::DirEntry &k : kids)
                        {
                            if (k.is_dir) { m_entries.push_back(k.name); }
                            else if (m_files && extension_ok(k.name)) { m_fileNames.push_back(k.name); }
                        }
                        std::sort(m_fileNames.begin(), m_fileNames.end(), gss::name_less);
                        if (m_fileNames.size() > 400) { m_fileNames.resize(400); }
                        std::sort(m_entries.begin(), m_entries.end(), [](const std::string &a, const std::string &b)
                        {
                            const bool ad = !a.empty() && a[0] == '.', bd = !b.empty() && b[0] == '.';
                            return ad != bd ? bd : gss::name_less(a, b);
                        });
                        if (m_entries.size() > 400) { m_entries.resize(400); }
                        m_loaded = true;
                        m_loadedPath = m_path;
                        m_refocus = true;
                    }
                    std::vector<Row> out;
                    if (!m_files) { out.push_back({Row::Choose, "Choose this folder", m_path}); }
                    if (parent_of(m_path) != m_path) { out.push_back({Row::Up, ".. up one level", parent_of(m_path)}); }
                    // When the kind of file wanted is known (a .nro program, a .sh script) and this folder holds some, they come first, right after "up one level",
                    // and the cursor starts on the first one: the way ahead is the file, not another folder to dig through. With no kind known (any game file) a folder
                    // can hold hundreds of files, so folders stay first.
                    const bool filesFirst = m_files && !m_extensions.empty() && !m_fileNames.empty();
                    const auto add_files = [&]() { for (const std::string &name : m_fileNames) { out.push_back({Row::File, name, join(m_path, name)}); } };
                    if (filesFirst) { add_files(); }
                    for (const std::string &place : browse_places(ctx.model)) { out.push_back({Row::Place, "Go to " + place, place}); }
                    for (const std::string &name : m_entries) { out.push_back({Row::Folder, name, join(m_path, name)}); }
                    if (!filesFirst) { add_files(); }
                    if (m_refocus)
                    {
                        m_refocus = false;
                        m_focus = 0;
                        m_scroll = 0;
                        if (filesFirst) { for (size_t i = 0; i < out.size(); ++i) { if (out[i].kind == Row::File) { m_focus = static_cast<int>(i); break; } } }
                    }
                    return out;
                }

                void draw(Frame &f, Rect content, Ctx &ctx) override
                {
                    Canvas &c = f.canvas;
                    const int pad = f.m.u(32);
                    const auto list = rows(ctx);
                    m_focus = std::max(0, std::min(m_focus, static_cast<int>(list.size()) - 1));
                    const Rect bar{pad, content.y + f.m.u(14), content.w - pad * 2, f.m.u(54)};
                    c.fill_round(bar, f.m.u(10), f.theme.panel);
                    draw_icon(f, Icon::Folder, bar.x + f.m.u(34), bar.y + bar.h / 2, f.m.u(34), f.theme.text_dim);
                    c.text(bar.x + f.m.u(64), bar.y + (bar.h - c.line_height(f.m.body())) / 2, fit_end(c, m_path, f.m.body(), bar.w - f.m.u(90)), f.m.body(), f.theme.text);

                    const int rowH = f.m.u(60), gap = f.m.u(8);
                    int top = bar.bottom() + f.m.u(14);
                    if (!elsewhere.empty()) { top = draw_elsewhere(f, elsewhere, pad, bar.bottom() + f.m.u(8), content.w - pad * 2, 2) + f.m.u(8); }
                    const int viewH = content.bottom() - top;
                    const int focusTop = m_focus * (rowH + gap);
                    if (focusTop < m_scroll) { m_scroll = focusTop; }
                    if (focusTop + rowH > m_scroll + viewH) { m_scroll = focusTop + rowH - viewH; }
                    c.push_clip({0, top, content.w, viewH});
                    for (size_t i = 0; i < list.size(); ++i)
                    {
                        const Rect r{pad, top + static_cast<int>(i) * (rowH + gap) - m_scroll, content.w - pad * 2 - f.m.u(16), rowH};
                        if (r.bottom() < top || r.y > content.bottom()) { continue; }
                        const bool focused = static_cast<int>(i) == m_focus;
                        draw_card(f, r, focused);
                        f.hit(r, static_cast<int>(i));
                        const Row &row = list[i];
                        if (row.kind == Row::Choose)
                        {
                            draw_icon(f, Icon::Tick, r.x + f.m.u(34), r.y + rowH / 2, f.m.u(32), f.theme.good);
                            c.text(r.x + f.m.u(70), r.y + (rowH - c.line_height(f.m.bold())) / 2, "Choose this folder", f.m.bold(), f.theme.good);
                        }
                        else
                        {
                            draw_icon(f, row.kind == Row::Up ? Icon::Arrow : row.kind == Row::File ? Icon::Tick : Icon::Folder, r.x + f.m.u(34), r.y + rowH / 2, f.m.u(32), f.theme.text_dim);
                            const bool likely = row.kind == Row::Folder && !same_folder_as(elsewhere, row.path).empty();
                            if (likely) { draw_badge(f, r.right() - f.m.u(22), r.y + rowH / 2, "Same name", Tone::Good); }
                            c.text(r.x + f.m.u(70), r.y + (rowH - c.line_height(f.m.body())) / 2, c.fit(row.label, f.m.body(), r.w - f.m.u(likely ? 260 : 100)), f.m.body(), row.kind == Row::Place ? f.theme.accent : f.theme.text);
                        }
                    }
                    c.pop_clip();
                    if (!m_error.empty()) { c.text(pad, top + f.m.u(8), m_error, f.m.body(), f.theme.warn); }
                    draw_scrollbar(f, {content.right() - f.m.u(20), top, f.m.u(8), viewH}, static_cast<int>(list.size()) * (rowH + gap), viewH, m_scroll);
                }

                void key(Ctx &ctx, Key k) override
                {
                    const auto list = rows(ctx);
                    const int n = static_cast<int>(list.size());
                    if (k == Key::Up) { m_focus = std::max(0, m_focus - 1); }
                    else if (k == Key::Down) { m_focus = std::min(n - 1, m_focus + 1); }
                    else if (k == Key::PageUp) { m_focus = std::max(0, m_focus - 6); }
                    else if (k == Key::PageDown) { m_focus = std::min(n - 1, m_focus + 6); }
                    else if (k == Key::Accept) { activate(ctx, list, m_focus); }
                    else if (k == Key::Alt1 && !m_files) { finish(ctx, m_path, m_path); }
                    else if (k == Key::Back) { ctx.nav.pop(); }
                }
                void hit(Ctx &ctx, int id) override { const auto list = rows(ctx); if (id >= 0 && id < static_cast<int>(list.size())) { m_focus = id; activate(ctx, list, id); } }
                void scroll(Ctx &, int dy) override { m_scroll = std::max(0, m_scroll + dy * 40); }

            private:
                static std::string join(const std::string &a, const std::string &b) { return a.empty() || a.back() == '/' ? a + b : a + "/" + b; }
                static std::string parent_of(const std::string &path)
                {
                    std::string p = path;
                    while (p.size() > 1 && p.back() == '/') { p.pop_back(); }
                    const size_t slash = p.find_last_of('/');
                    if (slash == std::string::npos) { return path; }
                    if (slash == 0) { return "/"; }
                    // "sdmc:/switch" -> "sdmc:/" ; "sdmc:/" has no parent
                    const std::string up = p.substr(0, slash);
                    if (!up.empty() && up.back() == ':') { return p.size() > slash + 1 ? up + "/" : path; }
                    return up;
                }
                void activate(Ctx &ctx, const std::vector<Row> &list, int index)
                {
                    const Row &row = list[static_cast<size_t>(index)];
                    if (row.kind == Row::Choose) { finish(ctx, m_path, m_path); return; }
                    if (row.kind == Row::File) { finish(ctx, row.path, m_path); return; }
                    m_path  = row.path;
                    m_focus = 0;
                    m_scroll = 0;
                }
                bool extension_ok(const std::string &name) const
                {
                    if (m_extensions.empty()) { return true; }
                    const size_t dot = name.find_last_of('.');
                    if (dot == std::string::npos) { return false; }
                    std::string ext = name.substr(dot + 1);
                    for (char &c : ext) { c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }
                    return std::find(m_extensions.begin(), m_extensions.end(), ext) != m_extensions.end();
                }
                void finish(Ctx &ctx, const std::string &path, const std::string &folder)
                {
                    ctx.model.config.set("last_folder", folder);
                    ctx.model.save_config();
                    ctx.nav.pop();
                    if (m_chosen) { m_chosen(ctx, path); }
                }

                std::string m_title, m_path;
                std::function<void(Ctx &, const std::string &)> m_chosen;
                bool m_files{false};
                std::vector<std::string> m_extensions;   // lower case, without the dot; empty = every file
                std::vector<std::string> m_entries, m_fileNames;
                bool m_loaded{false};
                std::string m_loadedPath, m_error;
                int m_focus{0}, m_scroll{0};
                bool m_refocus{true};   // a folder was just read: put the cursor where it is most likely wanted
        };

        // ---- sign in ----------------------------------------------------------------------------------------------
        struct SignInShared
        {
            std::mutex mutex;
            std::atomic<bool> cancel{false};
            bool haveCode{false};
            gss::DeviceCode code;
            bool finished{false};
            bool ok{false};
            std::string message;
            double startedAt{0};
        };

        class SignIn : public Screen
        {
            public:
                std::string title(const Model &) const override { return "Sign in"; }
                bool animated() const override { return true; }
                std::vector<Hint> hints(const Model &m) const override { return {hint(m, Key::Back, "Cancel")}; }

                void draw(Frame &f, Rect content, Ctx &ctx) override
                {
                    Canvas &c = f.canvas;
                    const int cx = content.w / 2;
                    int y = content.y + f.m.u(36);
                    gss::DeviceCode code;
                    bool have = false, finished = false;
                    std::string message;
                    double started = 0;
                    if (m_shared)
                    {
                        std::lock_guard<std::mutex> lock(m_shared->mutex);
                        have = m_shared->haveCode; code = m_shared->code; finished = m_shared->finished; message = m_shared->message; started = m_shared->startedAt;
                    }
                    if (!have && !finished)
                    {
                        draw_spinner(f, cx, content.y + content.h / 2 - f.m.u(20), f.m.u(80));
                        const std::string t = "Asking Google for a sign-in code...";
                        c.text(cx - c.text_width(t, f.m.large()) / 2, content.y + content.h / 2 + f.m.u(40), t, f.m.large(), f.theme.text);
                        return;
                    }
                    if (!have)
                    {
                        c.text_wrapped({f.m.u(60), y, content.w - f.m.u(120), content.h}, message, f.m.large(), f.theme.warn);
                        return;
                    }
                    auto centered = [&](const std::string &text, TextStyle style, Color color) { c.text(cx - c.text_width(text, style) / 2, y, text, style, color); y += c.line_height(style) + f.m.u(14); };
                    centered("On your phone or computer, open", f.m.large(), f.theme.text_dim);
                    centered(code.url, f.m.title(), f.theme.accent);
                    centered("and enter this code", f.m.large(), f.theme.text_dim);
                    const int w = c.text_width(code.user_code, f.m.huge()) + f.m.u(80);
                    const Rect box{cx - w / 2, y, w, c.line_height(f.m.huge()) + f.m.u(36)};
                    c.fill_round(box, f.m.u(18), f.theme.panel);
                    c.stroke_round(box, f.m.u(18), f.m.u(3), f.theme.accent);
                    c.text(box.x + f.m.u(40), box.y + f.m.u(18), code.user_code, f.m.huge(), f.theme.text);
                    y = box.bottom() + f.m.u(24);
                    const double left = std::max(0.0, started + code.expires_in - ctx.model.plat.clock->now());
                    char buffer[64];
                    std::snprintf(buffer, sizeof(buffer), "Waiting for you to approve...  the code works for %d:%02d", static_cast<int>(left) / 60, static_cast<int>(left) % 60);
                    centered(buffer, f.m.body(), f.theme.text_dim);
                    draw_spinner(f, cx, y + f.m.u(20), f.m.u(40));
                }

                bool uses_menu() const override { return true; }
                void key(Ctx &ctx, Key k) override
                {
                    if (k == Key::Menu) { if (m_shared) { m_shared->cancel = true; } ctx.model.quit = true; return; }   // quitting waits for background work: stop the waiting first
                    if (k == Key::Back || k == Key::Accept)
                    {
                        if (m_shared) { m_shared->cancel = true; }
                        ctx.nav.pop();
                    }
                }

                void update(Ctx &ctx, float) override
                {
                    if (!m_started && !ctx.worker.busy()) { start(ctx); }
                    if (m_shared && m_started)
                    {
                        std::lock_guard<std::mutex> lock(m_shared->mutex);
                        if (m_shared->finished && m_shared->ok && !m_done)
                        {
                            m_done = true;
                            ctx.model.revision++;
                            ctx.model.add_log("Signed in to " + ctx.model.plat.cloud->name());
                            ctx.nav.pop();
                            ctx.nav.push(make_message("Signed in", "You are signed in to " + ctx.model.plat.cloud->name() + ". Your saves will be kept there.", Tone::Good));
                        }
                    }
                }

            private:
                void start(Ctx &ctx)
                {
                    m_started = true;
                    m_shared  = std::make_shared<SignInShared>();
                    Model *model = &ctx.model;
                    auto shared  = m_shared;
                    ctx.worker.start([model, shared]()
                    {
                        CloudService &cloud = *model->plat.cloud;
                        std::string error;
                        gss::DeviceCode code;
                        if (!cloud.begin_sign_in(code, error))
                        {
                            std::lock_guard<std::mutex> lock(shared->mutex);
                            shared->finished = true; shared->message = "Could not start sign-in. " + error;
                            return;
                        }
                        {
                            std::lock_guard<std::mutex> lock(shared->mutex);
                            shared->code = code; shared->haveCode = true; shared->startedAt = model->plat.clock->now();
                        }
                        int wait = std::max(1, code.interval);
                        double elapsed = 0;
                        while (!shared->cancel && elapsed < code.expires_in)
                        {
                            for (int i = 0; i < wait && !shared->cancel; ++i) { model->plat.clock->sleep(1.0); }
                            elapsed += wait;
                            if (shared->cancel) { break; }
                            const gss::SignInStatus status = cloud.poll_sign_in(code, error);
                            if (status == gss::SignInStatus::Done) { std::lock_guard<std::mutex> lock(shared->mutex); shared->ok = true; shared->finished = true; return; }
                            if (status == gss::SignInStatus::SlowDown) { wait += 5; }
                            else if (status != gss::SignInStatus::Waiting)
                            {
                                std::lock_guard<std::mutex> lock(shared->mutex);
                                shared->finished = true;
                                shared->haveCode = false;
                                shared->message  = status == gss::SignInStatus::Expired ? "The code expired. Go back and try again." : status == gss::SignInStatus::Denied ? "Access was denied." : "Sign-in failed. " + error;
                                return;
                            }
                        }
                        std::lock_guard<std::mutex> lock(shared->mutex);
                        shared->finished = true;
                        if (!shared->cancel) { shared->haveCode = false; shared->message = "The code expired. Go back and try again."; }
                    });
                }
                bool m_started{false}, m_done{false};
                std::shared_ptr<SignInShared> m_shared;
        };

        class ChoiceList : public Screen
        {
            public:
                ChoiceList(std::string title, std::string intro, std::vector<std::string> items, int current, std::function<void(Ctx &, int)> chosen)
                    : m_title(std::move(title)), m_intro(std::move(intro)), m_items(std::move(items)), m_current(current), m_chosen(std::move(chosen)) { m_focus = std::max(0, current); }
                std::string title(const Model &) const override { return m_title; }
                std::vector<Hint> hints(const Model &m) const override { return {hint(m, Key::Accept, "Choose"), hint(m, Key::Back, "Back")}; }
                void draw(Frame &f, Rect content, Ctx &) override
                {
                    Canvas &c = f.canvas;
                    const int pad = f.m.u(32), rowH = f.m.u(66), gap = f.m.u(10);
                    int top = content.y + f.m.u(14);
                    if (!m_intro.empty()) { top += c.text_wrapped({pad, top, content.w - pad * 2, f.m.u(120)}, m_intro, f.m.body(), f.theme.text_dim, 3) + f.m.u(12); }
                    const int viewH = content.bottom() - top;
                    const int focusTop = m_focus * (rowH + gap);
                    if (focusTop < m_scroll) { m_scroll = focusTop; }
                    if (focusTop + rowH > m_scroll + viewH) { m_scroll = focusTop + rowH - viewH; }
                    m_scroll = std::max(0, m_scroll);
                    c.push_clip({0, top, content.w, std::max(0, viewH)});
                    for (size_t i = 0; i < m_items.size(); ++i)
                    {
                        const Rect r{pad, top + static_cast<int>(i) * (rowH + gap) - m_scroll, content.w - pad * 2 - f.m.u(16), rowH};
                        if (r.bottom() < top || r.y > content.bottom()) { continue; }
                        draw_card(f, r, static_cast<int>(i) == m_focus);
                        f.hit(r, static_cast<int>(i));
                        c.text(r.x + f.m.u(24), r.y + (rowH - c.line_height(f.m.large())) / 2, c.fit(m_items[i], f.m.large(), r.w - f.m.u(150)), f.m.large(), f.theme.text);
                        if (static_cast<int>(i) == m_current) { draw_badge(f, r.right() - f.m.u(22), r.y + rowH / 2, "Current", Tone::Good); }
                    }
                    c.pop_clip();
                }
                void key(Ctx &ctx, Key k) override
                {
                    const int n = static_cast<int>(m_items.size());
                    if (k == Key::Up) { m_focus = std::max(0, m_focus - 1); }
                    else if (k == Key::Down) { m_focus = std::min(n - 1, m_focus + 1); }
                    else if (k == Key::Accept) { pick(ctx, m_focus); }
                    else if (k == Key::Back) { ctx.nav.pop(); }
                }
                void hit(Ctx &ctx, int id) override { m_focus = id; pick(ctx, id); }

            private:
                void pick(Ctx &ctx, int index)
                {
                    if (index < 0 || index >= static_cast<int>(m_items.size())) { return; }
                    ctx.nav.pop();
                    m_chosen(ctx, index);
                }
                std::string m_title, m_intro;
                std::vector<std::string> m_items;
                int m_current;
                std::function<void(Ctx &, int)> m_chosen;
                int m_focus{0}, m_scroll{0};
        };

        // ---- settings and log -------------------------------------------------------------------------------------
        class Settings : public Screen
        {
            public:
                explicit Settings(bool advanced = false) : m_advanced(advanced) {}
                Settings(std::string title, std::function<std::vector<RowSpec>(Ctx &)> provider) : m_advanced(false), m_title(std::move(title)), m_provider(std::move(provider)) {}
                std::string title(const Model &) const override { return m_provider ? m_title : m_advanced ? "More settings" : "Settings"; }
                std::vector<Hint> hints(const Model &m) const override { return {hint(m, Key::Accept, "Change"), hint(m, Key::Back, "Back")}; }

                struct Row
                {
                    std::string label, value;
                    bool actionable{true};
                    std::function<void(Ctx &)> act;
                    std::function<void(Ctx &, int)> step;   // left / right
                };

                static std::string mode_value(const std::string &mode)
                {
                    return mode == "observe" ? "just watch" : mode == "upload" ? "only back up this device" : "put it here automatically";
                }

                std::vector<Row> rows(Ctx &ctx)
                {
                    std::vector<Row> out;
                    if (m_provider)
                    {
                        for (RowSpec &spec : m_provider(ctx)) { out.push_back({spec.label, spec.value, spec.actionable, spec.act, nullptr}); }
                        return out;
                    }
                    if (m_advanced)
                    {
                        // In Carryover's layout these are Carryover's "Backups" settings: cloud backups on or off (off is stored as 0), then how many, 1 to 100.
                        if (carryover_enabled(ctx.model))
                        {
                            out.push_back({"Back up saves to the cloud", ctx.model.keep() > 0 ? "on" : "off", true, [](Ctx &c) { open_backups(c); }, nullptr});
                            if (ctx.model.keep() > 0) { out.push_back({"Backups to keep per game", std::to_string(ctx.model.keep()), true, [](Ctx &c) { open_backup_count(c); }, [](Ctx &c, int d) { step_backups(c, d); }}); }
                        }
                        else { out.push_back({"Versions kept per device", std::to_string(ctx.model.keep()), true, [](Ctx &c) { step_keep(c, 1); }, [](Ctx &c, int d) { step_keep(c, d); }}); }
                        // Carryover's layout also has Carryover's own second setting (0.8.2): the copies of this device's saves kept on it before a download replaces them, when cloud
                        // backups are off (on, those backups go to the cloud and there are no copies here).
                        if (carryover_enabled(ctx.model) && ctx.model.keep() <= 0) { out.push_back({"Copies of saves kept on this device", std::to_string(ctx.model.safety_copies()), true, [](Ctx &c) { step_safety(c, 1); }, [](Ctx &c, int d) { step_safety(c, d); }}); }
                        out.push_back({"Share saves with Carryover", carryover_enabled(ctx.model) ? "on" : "off", true, [](Ctx &c) { open_carryover(c); }, nullptr});
                        if (carryover_enabled(ctx.model)) { out.push_back({"Library sharing", ctx.model.share_library() ? "on" : "off", true, [](Ctx &c) { open_library_sharing(c); }, nullptr}); }
                        if (carryover_enabled(ctx.model) && ctx.model.share_library()) { out.push_back({"Upload cover art", ctx.model.share_covers() ? "on" : "off", true, [](Ctx &c) { open_cover_sharing(c); }, nullptr}); }
                        if (ctx.model.plat.http) { out.push_back({"SteamGridDB API key", ctx.model.grid_key().empty() ? "not set" : "set", true, [](Ctx &c) { open_grid_key(c, nullptr); }, nullptr}); }
                        out.push_back({"Files are kept in", short_path(ctx.model.plat.data_dir, 44), false, nullptr, nullptr});
                        out.push_back({"View the log", "", true, [](Ctx &c) { c.nav.push(make_log()); }, nullptr});
                        out.push_back({"Run a self-check", "", true, [](Ctx &c)
                            {
                                const std::string text = run_selftest(c.model, c.auto_sync.last_checked());
                                c.nav.push(make_message("Self-check", text + "\nSaved to " + c.model.plat.data_dir + "/selftest.txt", text.find("FAIL ") == std::string::npos ? Tone::Good : Tone::Warn));
                            }, nullptr});
                        out.push_back({"Save a diagnostics report", "", true, [](Ctx &c) { save_diagnostics(c); }, nullptr});
                        out.push_back({"About", "", true, [](Ctx &c)
                            {
                                c.nav.push(make_message("GameSaveSync " + c.model.plat.version,
                                    "Keeps your game saves up to date on all your devices through your own " + c.model.plat.cloud->name() + ", so the newest save is there when you sit down to play.\n\nSource code (GPL-3.0): github.com/belacmu/gamesavesync-clients\n\nFiles are kept in " + c.model.plat.data_dir + ".\n\nFont: Roboto (Apache License 2.0).", Tone::Neutral));
                            }, nullptr});
                        return out;
                    }
                    std::string problem;
                    const bool ready = ctx.model.plat.cloud->ready(problem);
                    const bool in    = ready && ctx.model.plat.cloud->signed_in();
                    out.push_back({"Recent activity", "", true, [](Ctx &c) { c.nav.push(make_activity()); }, nullptr});
                    out.push_back({"Device name", ctx.model.device(), true, [](Ctx &c)
                        {
                            c.nav.push(make_text_input("Name this device", c.model.device() == "This device" ? "" : c.model.device(), 24,
                                [](Ctx &cc, const std::string &name) { if (!name.empty()) { cc.model.config.set("device", name); cc.model.save_config(); cc.model.dirty = true; } }));
                        }, nullptr});
                    if (carryover_enabled(ctx.model)) { out.push_back({"Devices", "", true, [](Ctx &c) { c.nav.push(make_devices()); }, nullptr}); }
                    if (carryover_enabled(ctx.model)) { out.push_back({"Trash", "", true, [](Ctx &c) { c.nav.push(make_trash()); }, nullptr}); }
                    out.push_back({"Automatic sync", ctx.auto_sync.enabled() ? "on" : "paused", true, [](Ctx &c)
                        {
                            c.model.config.set("auto", !c.auto_sync.enabled());
                            c.model.save_config();
                            if (c.auto_sync.enabled()) { c.auto_sync.sync_now(); }
                            c.model.dirty = true;
                        }, nullptr});
                    out.push_back({"When a newer save is found", mode_value(ctx.auto_sync.mode()), true, [](Ctx &c) { open_mode_picker(c); }, nullptr});
                    if (ctx.model.plat.background_enabled)
                    {
                        out.push_back({"Sync in the background", ctx.model.plat.background_enabled() ? "on" : "off", true, [](Ctx &c) { open_background(c); }, nullptr});
                    }
                    out.push_back({"On battery", ctx.model.config.get("battery").str() == "pause" ? "pause syncing" : "check less often", true, [](Ctx &c)
                        {
                            c.model.config.set("battery", c.model.config.get("battery").str() == "pause" ? "less" : "pause");
                            c.model.save_config();
                            c.model.dirty = true;
                        }, nullptr});
                    out.push_back({ctx.model.plat.cloud->name(), !ready ? "setup needed" : in ? "signed in (sign out)" : "not signed in (sign in)", true, [](Ctx &c)
                        {
                            std::string pr;
                            if (c.model.plat.cloud->ready(pr) && c.model.plat.cloud->signed_in())
                            {
                                c.nav.push(make_dialog("Sign out of " + c.model.plat.cloud->name() + "?", "Your saves stay where they are, but nothing syncs until you sign in again.", {{"Cancel", Tone::Neutral}, {"Sign out", Tone::Warn}},
                                    [](Ctx &cc, int choice) { if (choice == 1) { cc.model.plat.cloud->sign_out(); cc.model.revision++; cc.model.dirty = true; } }, Tone::Warn));
                            }
                            else { c.nav.push(make_sign_in()); }
                        }, nullptr});
                    if (ctx.model.plat.list_users)
                    {
                        const std::string chosen = ctx.model.config.get("switch_user").str();
                        std::string shown = "automatic";
                        for (const UserChoice &u : ctx.model.plat.list_users()) { if (u.id == chosen) { shown = u.name; } }
                        out.push_back({"Switch profile", shown, true, [](Ctx &c) { open_profile_picker(c); }, nullptr});
                    }
                    if (ctx.updater.enabled())
                    {
                        const UpdateInfo &u = ctx.model.update;
                        const std::string value = u.state == UpdateInfo::State::Available ? "version " + u.version + " available" : u.state == UpdateInfo::State::Installed ? (u.needs_restart ? "restart to finish" : "installed") :
                                                  u.state == UpdateInfo::State::Working || u.state == UpdateInfo::State::Checking ? "working..." : u.state == UpdateInfo::State::Error ? "problem" : "up to date";
                        out.push_back({"Updates", value, true, [](Ctx &c) { open_updates(c); }, nullptr});
                    }
                    out.push_back({"More settings", "", true, [](Ctx &c) { c.nav.push(std::make_unique<Settings>(true)); }, nullptr});
                    out.push_back({"Quit GameSaveSync", "", true, [](Ctx &c) { ask_quit(c); }, nullptr});
                    return out;
                }

                void draw(Frame &f, Rect content, Ctx &ctx) override
                {
                    Canvas &c = f.canvas;
                    const int pad = f.m.u(32), rowH = f.m.u(66), gap = f.m.u(10);
                    const auto list = rows(ctx);
                    const int viewH = content.h - f.m.u(24);
                    const int focusTop = m_focus * (rowH + gap);
                    if (focusTop < m_scroll) { m_scroll = focusTop; }
                    if (focusTop + rowH > m_scroll + viewH) { m_scroll = focusTop + rowH - viewH; }
                    m_scroll = std::max(0, m_scroll);
                    c.push_clip(content);
                    for (size_t i = 0; i < list.size(); ++i)
                    {
                        const Rect r{pad, content.y + f.m.u(14) + static_cast<int>(i) * (rowH + gap) - m_scroll, content.w - pad * 2 - f.m.u(16), rowH};
                        if (r.bottom() < content.y || r.y > content.bottom()) { continue; }
                        draw_card(f, r, static_cast<int>(i) == m_focus);
                        f.hit(r, static_cast<int>(i));
                        const int labelW = c.text_width(list[i].label, list[i].actionable ? f.m.large() : f.m.body());
                        c.text(r.x + f.m.u(24), r.y + (rowH - c.line_height(f.m.large())) / 2, list[i].label, list[i].actionable ? f.m.large() : f.m.body(), list[i].actionable ? f.theme.text : f.theme.text_dim);
                        const std::string value = c.fit(list[i].value, f.m.body(), std::max(f.m.u(120), r.w - labelW - f.m.u(80)));
                        c.text(r.right() - f.m.u(24) - c.text_width(value, f.m.body()), r.y + (rowH - c.line_height(f.m.body())) / 2, value, f.m.body(), f.theme.accent);
                    }
                    c.pop_clip();
                    draw_scrollbar(f, {content.right() - f.m.u(20), content.y + f.m.u(14), f.m.u(8), content.h - f.m.u(28)}, static_cast<int>(list.size()) * (rowH + gap), viewH, m_scroll);
                }

                void key(Ctx &ctx, Key k) override
                {
                    const auto list = rows(ctx);
                    const int n = static_cast<int>(list.size());
                    if (k == Key::Up) { m_focus = std::max(0, m_focus - 1); }
                    else if (k == Key::Down) { m_focus = std::min(n - 1, m_focus + 1); }
                    else if (k == Key::Accept) { activate(ctx, list, m_focus); }
                    else if ((k == Key::Left || k == Key::Right) && m_focus < n && list[static_cast<size_t>(m_focus)].step) { list[static_cast<size_t>(m_focus)].step(ctx, k == Key::Left ? -1 : 1); }
                    else if (k == Key::Back) { ctx.nav.pop(); }
                }
                void hit(Ctx &ctx, int id) override { m_focus = id; activate(ctx, rows(ctx), id); }
                void scroll(Ctx &, int dy) override { m_scroll = std::max(0, m_scroll + dy * 40); }

            private:
                // Whether syncing keeps going when this app is closed (or the game is running): the thing that makes "newest save ready" true.
                static void open_background(Ctx &ctx)
                {
                    const bool on = ctx.model.plat.background_enabled();
                    const std::string help = ctx.model.plat.background_help.empty() ? "Saves keep syncing when this app is closed." : ctx.model.plat.background_help;
                    ctx.nav.push(make_dialog(on ? "Turn off background sync?" : "Sync in the background?",
                        on ? "Saves will only sync while this app is open." : help,
                        {{"Cancel", Tone::Neutral}, {on ? "Turn off" : "Turn on", on ? Tone::Warn : Tone::Good}},
                        [on](Ctx &c, int choice)
                        {
                            if (choice != 1 || !c.model.plat.background_set) { return; }
                            std::string message;
                            const bool ok = c.model.plat.background_set(!on, message);
                            c.nav.push(make_message(ok ? (on ? "Background sync is off" : "Background sync is on") : "That did not work", message, ok ? Tone::Good : Tone::Bad));
                            c.model.dirty = true;
                        }, on ? Tone::Warn : Tone::Good));
                }

                // Keep saves in the layout Carryover (a save sync program for PCs, the Steam Deck and Android) uses, so one game is one game on every device.
                // Carryover's card "Library sharing", in its words.
                static void open_library_sharing(Ctx &c)
                {
                    c.nav.push(make_choice_list("Library sharing",
                        "Share the game library between devices through the cloud. When enabled, games added on one device appear on the others; each device only needs to set its own paths. Off, this device keeps the list it has now for itself; its games' saves are still synced.",
                        {"On", "Off"}, c.model.share_library() ? 0 : 1, [](Ctx &c1, int index)
                        {
                            c1.model.config.set("share_library", index == 0);
                            c1.model.save_config();
                            c1.model.shared_wanted = true;
                            c1.model.revision++;
                            c1.model.dirty = true;
                        }));
                }

                static void open_cover_sharing(Ctx &c)
                {
                    c.nav.push(make_choice_list("Upload cover art",
                        "Covers always stay on this device. When this is on they are also uploaded to the cloud, so every device shows the same images; when off, this device neither uploads nor downloads them.",
                        {"On", "Off"}, c.model.share_covers() ? 0 : 1, [](Ctx &c1, int index)
                        {
                            c1.model.config.set("share_covers", index == 0);
                            c1.model.save_config();
                            c1.model.shared_wanted = true;
                            c1.model.dirty = true;
                        }));
                }

                static void open_carryover(Ctx &ctx)
                {
                    const bool on = carryover_enabled(ctx.model);
                    // Whose Google login this device has decides whether Carryover's own apps can see these saves (a login made by this app only sees what this app made).
                    std::string login = "Sharing with Carryover's own apps needs Carryover's Google login: copy rclone.conf and settings.json from Carryover's config folder to this device, then turn this on.";
                    if (ctx.model.plat.cloud && !ctx.model.plat.cloud->login_source().empty())
                    {
                        const bool all = ctx.model.plat.cloud->sees_all_files();
                        login = all ? "This device uses " + ctx.model.plat.cloud->login_source() + ", so these saves go in Carryover's own folder and Carryover's apps see them."
                                    : "This device uses " + ctx.model.plat.cloud->login_source() + ", which only sees what this app made. That works between your GameSaveSync devices. " + login;
                    }
                    if (ctx.model.plat.cloud && !ctx.model.plat.cloud->login_note().empty()) { login += "\n\nCarryover's login was not used: " + ctx.model.plat.cloud->login_note(); }
                    ctx.nav.push(make_dialog(on ? "Stop using Carryover's layout?" : "Keep saves the way Carryover does?",
                        on ? "Games go back to being kept the normal way. Nothing on Drive is deleted: what was saved in Carryover's layout stays where it is."
                           : "Saves are kept in the shared game list that Carryover uses, so a game is the same game on every device, and a Switch can share a PC save (converted on the Switch).\n\n" + login + "\n\nEach game starts over in the new layout: its saves are uploaded again, and the copies already on Drive are left alone.",
                        {{"Cancel", Tone::Neutral}, {on ? "Turn off" : "Turn on", on ? Tone::Warn : Tone::Good}},
                        [on](Ctx &c, int choice) { if (choice == 1) { set_carryover_enabled(c.model, !on); } }, on ? Tone::Warn : Tone::Good));
                }

                static void open_updates(Ctx &ctx)
                {
                    const UpdateInfo &u = ctx.model.update;
                    using S = UpdateInfo::State;
                    const std::string now = "GameSaveSync " + ctx.model.plat.version;
                    if (u.state == S::Installed)
                    {
                        if (u.needs_restart && ctx.model.plat.restart_app)
                        {
                            ctx.nav.push(make_dialog("Updated", u.message + " Restart to use the new version.", {{"Later", Tone::Neutral}, {"Restart now", Tone::Good}},
                                [](Ctx &c, int choice) { if (choice == 1 && c.model.plat.restart_app) { c.model.plat.restart_app(); } }, Tone::Good));
                        }
                        else { ctx.nav.push(make_message("Updated", u.message + (u.needs_restart ? " Close and open the app again to use the new version." : ""), Tone::Good)); }
                    }
                    else if (u.state == S::Available)
                    {
                        std::string body = "Version " + u.version + " is available (this is " + ctx.model.plat.version + ").";
                        if (!u.notes.empty()) { body += "\n\n" + u.notes; }
                        body += "\n\nIt is downloaded from your own Drive and checked against the owner's signature before anything is replaced. Your saves are not touched.";
                        if (!u.has_program) { ctx.nav.push(make_message("Update available", body + "\n\nThere is no package for this device in that release.", Tone::Warn)); return; }
                        std::vector<DialogButton> buttons{{"Later", Tone::Neutral}, {"Install", Tone::Good}};
                        if (u.has_job) { buttons.push_back({"Install + background job", Tone::Warn}); }
                        ctx.nav.push(make_dialog("Update available", body, buttons,
                            [](Ctx &c, int choice) { if (choice >= 1) { c.updater.install(); } if (choice == 2) { c.updater.install("switch-job"); } c.model.dirty = true; }, Tone::Good));
                    }
                    else if (u.state == S::Error) { ctx.nav.push(make_dialog("Update problem", u.message, {{"Close", Tone::Neutral}, {"Try again", Tone::Accent}}, [](Ctx &c, int choice) { if (choice == 1) { c.updater.check_now(); } }, Tone::Bad)); }
                    else if (u.state == S::Working || u.state == S::Checking) { ctx.nav.push(make_message("Updates", "Working on it... come back in a moment.", Tone::Neutral)); }
                    else
                    {
                        ctx.nav.push(make_dialog("Up to date", now + " is the newest version" + (u.checked_at > 0 ? " (checked " + ago_text(ctx.model.plat.clock ? ctx.model.plat.clock->now() : 0, u.checked_at) + ")." : "."), {{"Close", Tone::Neutral}, {"Check again", Tone::Accent}},
                            [](Ctx &c, int choice) { if (choice == 1) { c.updater.check_now(); } }, Tone::Good));
                    }
                }

                static void save_diagnostics(Ctx &ctx)
                {
                    const std::string text = make_diagnostics(ctx.model, ctx.auto_sync.mode(), ctx.auto_sync.last_checked(), ctx.auto_sync.other_busy());
                    const bool ok = ctx.model.plat.files && ctx.model.plat.files->write(ctx.model.plat.data_dir, "diagnostics.txt", text);
                    ctx.nav.push(make_message("Diagnostics report", ok ? "Saved to " + ctx.model.plat.data_dir + "/diagnostics.txt. It lists versions, settings, each game's state and the recent log, and contains no passwords or sign-in details. Send that file when something does not work." : "The report could not be saved.", ok ? Tone::Good : Tone::Bad));
                }

                static void set_mode(Ctx &c, const std::string &mode)
                {
                    c.model.config.set("mode", mode);
                    c.model.save_config();
                    c.model.revision++;
                    c.model.dirty = true;
                }

                // What happens when another device has a newer save: the setting that decides whether this device's saves can be replaced.
                static void open_mode_picker(Ctx &ctx)
                {
                    const std::string mode = ctx.auto_sync.mode();
                    const int current = mode == "full" ? 0 : mode == "upload" ? 1 : 2;
                    ctx.nav.push(make_choice_list("When a newer save is found", "Another device may have a newer save than this one. What should this device do about it? Whatever you choose, nothing is ever replaced without a backup first, and both saves are kept on Drive when two devices disagree.",
                        {"Put it here automatically", "Only back up this device's changes", "Just watch and write it in the log"}, current,
                        [](Ctx &c, int index)
                        {
                            if (index == 0)
                            {
                                const bool console = !c.model.plat.role.empty();
                                if (console)
                                {
                                    c.nav.push(make_dialog("Replace your real saves automatically?", "When another device has a newer save, it will be put into this console's real save data after you close the game, so it is ready next time. The save that was here is backed up first.",
                                        {{"Not now", Tone::Neutral}, {"Yes, put it here", Tone::Good}}, [](Ctx &cc, int choice) { if (choice == 1) { set_mode(cc, "full"); } }, Tone::Warn));
                                    return;
                                }
                                set_mode(c, "full");
                            }
                            else { set_mode(c, index == 1 ? "upload" : "observe"); }
                        }));
                }

                static void open_profile_picker(Ctx &ctx)
                {
                    const std::vector<UserChoice> users = ctx.model.plat.list_users();
                    std::vector<std::string> items{"Automatic: the first profile that has the save"};
                    std::vector<std::string> ids{""};
                    const std::string current = ctx.model.config.get("switch_user").str();
                    int currentIndex = 0;
                    for (const UserChoice &u : users) { if (u.id == current) { currentIndex = static_cast<int>(items.size()); } items.push_back(u.name); ids.push_back(u.id); }
                    ctx.nav.push(make_choice_list("Switch profile", "Which profile's save data should be synced? Games only ever sync the profile chosen here.", items, currentIndex,
                        [ids](Ctx &c, int index)
                        {
                            c.model.config.set("switch_user", ids[static_cast<size_t>(index)]);
                            c.model.save_config();
                            if (c.model.plat.choose_user) { c.model.plat.choose_user(ids[static_cast<size_t>(index)]); }
                            c.model.revision++;      // look at everything again with the new profile
                            c.model.dirty = true;
                        }));
                }
                static void step_safety(Ctx &ctx, int direction)
                {
                    static const int options[] = {1, 2, 3, 5, 10, 20, 50, 100};
                    int index = 3;
                    for (int i = 0; i < 8; ++i) { if (options[i] == ctx.model.safety_copies()) { index = i; } }
                    index = std::max(0, std::min(7, index + direction));
                    ctx.model.config.set("safety_copies", options[index]);
                    ctx.model.save_config();
                    ctx.model.dirty = true;
                }
                static void set_keep(Ctx &ctx, int count)
                {
                    ctx.model.config.set("keep", count);
                    ctx.model.save_config();
                    ctx.model.dirty = true;
                }
                static void open_backups(Ctx &ctx)
                {
                    ctx.nav.push(make_choice_list("Cloud backups",
                        "Keeps older versions of your saves in the cloud, so a sync that went wrong can be undone. Makes syncing a little slower.",   // Carryover's words
                        {"On", "Off"}, ctx.model.keep() > 0 ? 0 : 1,
                        [](Ctx &c, int index) { if ((index == 0) != (c.model.keep() > 0)) { set_keep(c, index == 0 ? 5 : 0); } }));   // 5 is Carryover's default count
                }
                static void step_backups(Ctx &ctx, int direction)
                {
                    static const int options[] = {1, 2, 3, 5, 10, 20, 50, 100};
                    int index = 3;
                    for (int i = 0; i < 8; ++i) { if (options[i] == ctx.model.keep()) { index = i; } }
                    set_keep(ctx, options[std::max(0, std::min(7, index + direction))]);
                }
                static void open_backup_count(Ctx &ctx)
                {
                    static const int options[] = {1, 2, 3, 5, 10, 20, 50, 100};
                    std::vector<std::string> items;
                    int current = -1;
                    for (int i = 0; i < 8; ++i) { items.push_back(std::to_string(options[i])); if (options[i] == ctx.model.keep()) { current = i; } }
                    ctx.nav.push(make_choice_list("Backups to keep per game", "Older backups are deleted once there are more than this; pinned backups are always kept.",   // Carryover's words
                        items, current, [](Ctx &c, int index) { set_keep(c, options[index]); }));
                }
                static void step_keep(Ctx &ctx, int direction)
                {
                    static const int options[] = {2, 3, 5, 10, 20};
                    int index = 2;
                    for (int i = 0; i < 5; ++i) { if (options[i] == ctx.model.keep()) { index = i; } }
                    index = std::max(0, std::min(4, index + direction));
                    ctx.model.config.set("keep", options[index]);
                    ctx.model.save_config();
                    ctx.model.dirty = true;
                }

                void activate(Ctx &ctx, const std::vector<Row> &list, int index)
                {
                    if (index >= 0 && index < static_cast<int>(list.size()) && list[static_cast<size_t>(index)].act) { list[static_cast<size_t>(index)].act(ctx); }
                }
                bool m_advanced;
                std::string m_title;
                std::function<std::vector<RowSpec>(Ctx &)> m_provider;
                int m_focus{0};
                int m_scroll{0};
        };

        class ActivityScreen : public Screen
        {
            public:
                std::string title(const Model &) const override { return "Recent activity"; }
                std::vector<Hint> hints(const Model &m) const override { return {hint(m, Key::Back, "Back")}; }
                void draw(Frame &f, Rect content, Ctx &ctx) override
                {
                    Canvas &c = f.canvas;
                    const auto lines = ctx.model.activity_lines();
                    const int pad = f.m.u(32), lh = c.line_height(f.m.body()) + f.m.u(10);
                    const int visible = std::max(1, (content.h - f.m.u(24)) / lh);
                    m_first = std::max(0, std::min(m_first, std::max(0, static_cast<int>(lines.size()) - visible)));
                    if (lines.empty()) { c.text_wrapped({pad, content.y + f.m.u(24), content.w - pad * 2, f.m.u(120)}, "Nothing yet. Each time a save is uploaded to Drive or updated from it, it shows up here, even when it happened in the background.", f.m.body(), f.theme.text_dim, 4); return; }
                    for (int i = 0; i < visible && m_first + i < static_cast<int>(lines.size()); ++i)
                    {
                        c.text(pad, content.y + f.m.u(12) + i * lh, c.fit(lines[static_cast<size_t>(m_first + i)], f.m.body(), content.w - pad * 2 - f.m.u(20)), f.m.body(), f.theme.text);
                    }
                    draw_scrollbar(f, {content.right() - f.m.u(20), content.y + f.m.u(12), f.m.u(8), content.h - f.m.u(24)}, static_cast<int>(lines.size()), visible, m_first);
                }
                void key(Ctx &ctx, Key k) override
                {
                    if (k == Key::Up) { m_first = std::max(0, m_first - 1); }
                    else if (k == Key::Down) { ++m_first; }
                    else if (k == Key::PageUp) { m_first = std::max(0, m_first - 10); }
                    else if (k == Key::PageDown) { m_first += 10; }
                    else if (k == Key::Back) { ctx.nav.pop(); }
                }
                void scroll(Ctx &, int dy) override { m_first = std::max(0, m_first + dy); }
            private:
                int m_first{0};
        };

        class LogScreen : public Screen
        {
            public:
                std::string title(const Model &) const override { return "Log"; }
                std::vector<Hint> hints(const Model &m) const override { return {hint(m, Key::Back, "Back")}; }
                void draw(Frame &f, Rect content, Ctx &ctx) override
                {
                    Canvas &c = f.canvas;
                    auto lines = ctx.model.log_copy();
                    std::reverse(lines.begin(), lines.end());
                    const int pad = f.m.u(32), lh = c.line_height(f.m.small()) + f.m.u(6);
                    const int visible = std::max(1, (content.h - f.m.u(24)) / lh);
                    m_first = std::max(0, std::min(m_first, std::max(0, static_cast<int>(lines.size()) - visible)));
                    if (lines.empty()) { c.text(pad, content.y + f.m.u(24), "Nothing has happened yet.", f.m.body(), f.theme.text_dim); return; }
                    for (int i = 0; i < visible && m_first + i < static_cast<int>(lines.size()); ++i)
                    {
                        c.text(pad, content.y + f.m.u(12) + i * lh, c.fit(lines[static_cast<size_t>(m_first + i)], f.m.small(), content.w - pad * 2 - f.m.u(20)), f.m.small(), f.theme.text);
                    }
                    draw_scrollbar(f, {content.right() - f.m.u(20), content.y + f.m.u(12), f.m.u(8), content.h - f.m.u(24)}, static_cast<int>(lines.size()), visible, m_first);
                }
                void key(Ctx &ctx, Key k) override
                {
                    if (k == Key::Up) { m_first = std::max(0, m_first - 1); }
                    else if (k == Key::Down) { ++m_first; }
                    else if (k == Key::PageUp) { m_first = std::max(0, m_first - 10); }
                    else if (k == Key::PageDown) { m_first += 10; }
                    else if (k == Key::Back) { ctx.nav.pop(); }
                }
                void scroll(Ctx &, int dy) override { m_first = std::max(0, m_first + dy); }
            private:
                int m_first{0};
        };
    } // namespace

    std::vector<std::string> browse_places(const Model &model)
    {
        std::vector<std::string> out;
        for (const std::string &place : model.plat.browse_shortcuts)
        {
            // only places this device has: a shortcut to a folder that is not there would just say it cannot be opened
            if (model.plat.files && model.plat.files->exists(place)) { out.push_back(place); }
        }
        return out;
    }

    std::unique_ptr<Screen> make_file_picker(const std::string &title, const std::string &start, const std::vector<std::string> &extensions, std::function<void(Ctx &, const std::string &)> chosen)
    {
        return std::make_unique<FolderPicker>(title, start, std::move(chosen), true, extensions);
    }

    std::string fit_end(Canvas &c, const std::string &path, const TextStyle &style, int width)
    {
        if (c.text_width(path, style) <= width) { return path; }
        std::string tail = path;
        while (!tail.empty() && c.text_width("..." + tail, style) > width)
        {
            tail.erase(0, 1);
            while (!tail.empty() && (static_cast<unsigned char>(tail[0]) & 0xC0) == 0x80) { tail.erase(0, 1); }
        }
        return "..." + tail;
    }

    int draw_elsewhere(Frame &f, const std::vector<gss::carryover::Elsewhere> &others, int x, int y, int width, int most)
    {
        Canvas &c = f.canvas;
        const TextStyle small = f.m.small();
        const int line = c.line_height(small) + f.m.u(2);
        const int shown = static_cast<int>(others.size()) <= most ? static_cast<int>(others.size()) : most;
        for (int i = 0; i < shown; ++i)
        {
            const gss::carryover::Elsewhere &other = others[static_cast<size_t>(i)];
            std::string who = c.fit(other.device, small, width / 3) + ":  ";
            if (i == shown - 1 && static_cast<int>(others.size()) > shown) { who = "+" + std::to_string(others.size() - static_cast<size_t>(shown) + 1) + " more, such as " + who; }
            c.text(x, y, who, small, f.theme.text_dim);
            const int used = c.text_width(who, small);
            c.text(x + used, y, fit_end(c, folder_tail(other.path), small, width - used), small, f.theme.text);
            y += line;
        }
        return y;
    }

    std::unique_ptr<Screen> make_folder_picker(const std::string &title, const std::string &start, std::function<void(Ctx &, const std::string &)> chosen, std::vector<gss::carryover::Elsewhere> elsewhere)
    {
        auto picker = std::make_unique<FolderPicker>(title, start, std::move(chosen));
        picker->elsewhere = std::move(elsewhere);
        return picker;
    }
    std::unique_ptr<Screen> make_sign_in() { return std::make_unique<SignIn>(); }
    std::unique_ptr<Screen> make_settings() { return std::make_unique<Settings>(); }
    std::unique_ptr<Screen> make_rows_screen(const std::string &title, std::function<std::vector<RowSpec>(Ctx &)> rows) { return std::make_unique<Settings>(title, std::move(rows)); }
    void ask_quit(Ctx &ctx)
    {
        static const std::string title = "Close GameSaveSync?";
        if (!ctx.nav.stack.empty() && ctx.nav.stack.back()->title(ctx.model) == title) { return; }   // already asking
        const bool screenBusy = std::any_of(ctx.nav.stack.begin(), ctx.nav.stack.end(), [](const std::shared_ptr<Screen> &s) { return s->busy_working(); });
        // With the background sync on, a sync that is not the player's own goes on without this app: nothing to ask about.
        const bool background = ctx.model.plat.background_enabled && ctx.model.plat.background_enabled();
        if (!screenBusy && (background || !ctx.auto_sync.syncing())) { ctx.model.quit = true; return; }
        ctx.nav.push(make_dialog(title, background ? "A game is still running or a sync is in progress. If you close GameSaveSync now, the background sync has to finish it later, and your other devices may keep showing the game as being played until then."
                                                   : "A game is still running or a sync is in progress. If you close GameSaveSync now, its saves won't be uploaded until the next sync, and your other devices may keep showing the game as being played.",
            {{"Keep open", Tone::Neutral}, {"Close anyway", Tone::Bad}}, [](Ctx &c, int choice) { if (choice == 1) { c.model.quit = true; } }, Tone::Warn, 0));
    }
    std::unique_ptr<Screen> make_log() { return std::make_unique<LogScreen>(); }
    std::unique_ptr<Screen> make_activity() { return std::make_unique<ActivityScreen>(); }
    std::unique_ptr<Screen> make_choice_list(const std::string &title, const std::string &intro, std::vector<std::string> items, int current, std::function<void(Ctx &, int)> chosen) { return std::make_unique<ChoiceList>(title, intro, std::move(items), current, std::move(chosen)); }
} // namespace gssui

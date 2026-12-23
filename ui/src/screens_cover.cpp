// Choosing a game's cover, as Carryover's editor does: an image file from this device, or a portrait cover from SteamGridDB with the player's own key.
#include "art.hpp"
#include "carryover_ui.hpp"
#include "chrome.hpp"
#include "covers.hpp"
#include "grid_art.hpp"
#include "nav.hpp"

#include <algorithm>
#include <map>
#include <memory>
#include <mutex>

namespace gssui
{
    namespace
    {
        const char *const TITLE = "Find artwork on SteamGridDB";

        std::string trimmed(const std::string &text)
        {
            const size_t first = text.find_first_not_of(" \t\r\n"), last = text.find_last_not_of(" \t\r\n");
            return first == std::string::npos ? std::string() : text.substr(first, last - first + 1);
        }

        void use_cover(Ctx &ctx, const std::string &id, std::function<bool(Model &, std::string &, std::string &)> get)
        {
            const std::string libraryId = carryover_enabled(ctx.model) ? carryover_library_id(ctx.model, id) : std::string();
            auto name = std::make_shared<std::string>();
            ctx.nav.push(make_working("Cover", "Saving...",
                [id, libraryId, name, get](Model &m, std::string &e) { std::string bytes; return get(m, bytes, e) && choose_cover(m, id, libraryId, bytes, *name, e); },
                [id, libraryId, name](Ctx &c, bool ok, const std::string &problem)
                {
                    if (!ok) { c.nav.push(make_message("Cover", problem, Tone::Warn)); return; }
                    cover_was_chosen(c.model, id, libraryId, *name);
                    if (const GameEntry *g = c.model.find(id)) { c.model.add_log("Cover chosen for " + g->recipe.name); }
                }));
        }

        void search_games(Ctx &ctx, const std::string &id, const std::string &term);

        /// The portrait covers of one SteamGridDB game, as pictures to pick from. The small pictures are fetched one by one, the ones on the screen first.
        class CoverPicker : public Screen
        {
            public:
                CoverPicker(std::string gameId, std::string from, std::vector<GridImage> images) : m_id(std::move(gameId)), m_from(std::move(from)), m_images(std::move(images)) { m_last = std::min(8, static_cast<int>(m_images.size())) - 1; }
                std::string title(const Model &) const override { return TITLE; }
                bool animated() const override { return static_cast<bool>(m_job); }
                std::vector<Hint> hints(const Model &m) const override
                {
                    if (m_images.empty()) { return {hint(m, Key::Alt1, "Change game"), hint(m, Key::Back, "Back")}; }
                    return {hint(m, Key::Accept, "Choose"), hint(m, Key::Alt1, "Change game"), hint(m, Key::Back, "Back")};
                }

                void draw(Frame &f, Rect content, Ctx &) override
                {
                    Canvas &c = f.canvas;
                    const int pad = f.m.u(32), gap = f.m.u(14);
                    int top = content.y + f.m.u(10);
                    c.text(pad, top, c.fit(m_from, f.m.bold(), content.w - 2 * pad), f.m.bold(), f.theme.text);
                    top += c.line_height(f.m.bold()) + f.m.u(4);
                    const char *note = m_images.empty() ? "No portrait covers for this game yet." : "Art by the SteamGridDB community.";
                    c.text(pad, top, c.fit(note, f.m.small(), content.w - 2 * pad), f.m.small(), f.theme.text_dim);
                    top += c.line_height(f.m.small()) + f.m.u(10);
                    const int width = content.w - 2 * pad, viewH = content.bottom() - top;
                    m_cols = std::clamp((width + gap) / (f.m.u(170) + gap), 2, 8);
                    int w = (width - gap * (m_cols - 1)) / m_cols;
                    if (w * 3 / 2 > viewH - 2 * f.m.u(6)) { w = std::max(f.m.u(60), (viewH - 2 * f.m.u(6)) * 2 / 3); }
                    const int h = w * 3 / 2, edge = f.m.u(5);
                    const int focusTop = (m_focus / m_cols) * (h + gap);
                    if (focusTop < m_scroll) { m_scroll = focusTop; }
                    if (focusTop + h + 2 * edge > m_scroll + viewH) { m_scroll = focusTop + h + 2 * edge - viewH; }
                    m_scroll = std::max(0, m_scroll);
                    m_first = static_cast<int>(m_images.size()); m_last = -1;
                    c.push_clip({0, top, content.w, std::max(0, viewH)});
                    for (int i = 0; i < static_cast<int>(m_images.size()); ++i)
                    {
                        const Rect r{pad + (i % m_cols) * (w + gap), top + edge + (i / m_cols) * (h + gap) - m_scroll, w, h};
                        if (r.bottom() < top || r.y > content.bottom()) { continue; }
                        m_first = std::min(m_first, i); m_last = std::max(m_last, i);
                        const auto it = m_pictures.find(i);
                        const bool ready = it != m_pictures.end() && !it->second.empty();
                        if (ready) { draw_poster(c, r, &it->second, "", f.m.large(), f.m.u(8)); }
                        else
                        {
                            c.fill_round(r, f.m.u(8), f.theme.panel);
                            const std::string text = it != m_pictures.end() ? "No preview" : "Loading...";
                            c.text(r.x + (r.w - c.text_width(text, f.m.small())) / 2, r.y + (r.h - c.line_height(f.m.small())) / 2, text, f.m.small(), f.theme.text_dim);
                        }
                        if (i == m_focus) { c.stroke_round({r.x - edge, r.y - edge, r.w + 2 * edge, r.h + 2 * edge}, f.m.u(12), f.m.u(3), f.theme.accent); }
                        f.hit(r, i);
                    }
                    c.pop_clip();
                }

                void key(Ctx &ctx, Key k) override
                {
                    const int n = static_cast<int>(m_images.size());
                    if (k == Key::Back) { ctx.nav.pop(); return; }
                    if (k == Key::Alt1)
                    {
                        const std::string id = m_id;
                        const GameEntry *g = ctx.model.find(id);
                        ctx.nav.push(make_text_input("Game name", g ? g->recipe.name : m_from, 80, [id](Ctx &c, const std::string &text)
                            { if (!trimmed(text).empty()) { c.nav.pop(); search_games(c, id, trimmed(text)); } }));
                        return;
                    }
                    if (n == 0) { return; }
                    if (k == Key::Left) { m_focus = std::max(0, m_focus - 1); }
                    else if (k == Key::Right) { m_focus = std::min(n - 1, m_focus + 1); }
                    else if (k == Key::Up) { if (m_focus >= m_cols) { m_focus -= m_cols; } }
                    else if (k == Key::Down) { if (m_focus / m_cols < (n - 1) / m_cols) { m_focus = std::min(n - 1, m_focus + m_cols); } }
                    else if (k == Key::Accept) { pick(ctx, m_focus); }
                }
                void hit(Ctx &ctx, int id) override { if (id >= 0 && id < static_cast<int>(m_images.size())) { m_focus = id; pick(ctx, id); } }

                void update(Ctx &ctx, float) override
                {
                    if (m_job)
                    {
                        std::lock_guard<std::mutex> lock(m_job->mutex);
                        if (!m_job->finished) { return; }
                        m_pictures[m_job->index] = std::move(m_job->image);
                        ctx.model.dirty = true;
                    }
                    m_job.reset();
                    if (ctx.worker.busy()) { return; }
                    for (int i = m_first; i <= m_last; ++i)
                    {
                        if (m_pictures.count(i)) { continue; }
                        auto job = std::make_shared<Job>();
                        job->index = i;
                        const GridImage image = m_images[static_cast<size_t>(i)];
                        gss::Http *http = ctx.model.plat.http;
                        if (ctx.worker.start([job, image, http]()
                        {
                            std::string bytes, ignored;
                            Image out;
                            const bool small = !image.thumb.empty() && grid_download(*http, image.thumb, bytes, ignored) && decode_image(bytes, COVER_MAX_W, COVER_MAX_H, out);
                            if (!small && grid_download(*http, image.url, bytes, ignored)) { decode_image(bytes, COVER_MAX_W, COVER_MAX_H, out); }
                            std::lock_guard<std::mutex> lock(job->mutex);
                            job->image = std::move(out); job->finished = true;
                        })) { m_job = job; }
                        return;
                    }
                }

            private:
                struct Job { std::mutex mutex; bool finished{false}; int index{0}; Image image; };
                void pick(Ctx &ctx, int index)
                {
                    const std::string url = m_images[static_cast<size_t>(index)].url, id = m_id;
                    ctx.nav.pop();
                    use_cover(ctx, id, [url](Model &m, std::string &bytes, std::string &e) { return grid_download(*m.plat.http, url, bytes, e); });
                }
                std::string m_id, m_from;
                std::vector<GridImage> m_images;
                std::map<int, Image> m_pictures;   // the small pictures there are; an empty one could not be shown
                std::shared_ptr<Job> m_job;
                int m_focus{0}, m_scroll{0}, m_cols{4}, m_first{0}, m_last{-1};   // first and last: the ones on the screen
        };

        void show_covers(Ctx &ctx, const std::string &id, long long gridGame, const std::string &steamId, const std::string &from)
        {
            auto images = std::make_shared<std::vector<GridImage>>();
            ctx.nav.push(make_working(TITLE, "Loading...",
                [images, gridGame, steamId](Model &m, std::string &e) { return grid_covers(*m.plat.http, m.grid_key(), gridGame, steamId, *images, e); },
                [images, id, from](Ctx &c, bool ok, const std::string &problem)
                {
                    if (!ok) { c.nav.push(make_message(TITLE, problem, Tone::Warn)); return; }
                    c.nav.push(std::make_unique<CoverPicker>(id, from, std::move(*images)));
                }));
        }

        void search_games(Ctx &ctx, const std::string &id, const std::string &term)
        {
            auto games = std::make_shared<std::vector<GridGame>>();
            ctx.nav.push(make_working(TITLE, "Searching...",
                [games, term](Model &m, std::string &e) { return grid_search(*m.plat.http, m.grid_key(), term, *games, e); },
                [games, id, term](Ctx &c, bool ok, const std::string &problem)
                {
                    if (!ok) { c.nav.push(make_message(TITLE, problem, Tone::Warn)); return; }
                    std::vector<std::string> items;
                    for (const GridGame &g : *games) { items.push_back(g.year > 0 ? g.name + "  (" + std::to_string(g.year) + ")" : g.name); }
                    items.push_back("Search for another name");
                    c.nav.push(make_choice_list(TITLE, games->empty() ? "No games found." : "Which game is it?", items, -1, [games, id, term](Ctx &c1, int index)
                        {
                            if (index < static_cast<int>(games->size())) { const GridGame &g = (*games)[static_cast<size_t>(index)]; show_covers(c1, id, g.id, "", g.name); return; }
                            c1.nav.push(make_text_input("Game name", term, 80, [id](Ctx &c2, const std::string &text) { if (!trimmed(text).empty()) { search_games(c2, id, trimmed(text)); } }));
                        }));
                }));
        }

        void find_cover(Ctx &ctx, const std::string &id)
        {
            const GameEntry *g = ctx.model.find(id);
            if (!g) { return; }
            const std::string steam = g->recipe.store_app_id;
            if (!steam.empty()) { show_covers(ctx, id, 0, steam, "Steam app " + steam); } else { search_games(ctx, id, g->recipe.name); }
        }
    } // namespace

    void open_grid_key(Ctx &ctx, std::function<void(Ctx &)> saved)
    {
        auto keep = [saved](Ctx &c, const std::string &key)
        {
            c.model.config.set("steamgriddb_key", key);
            c.model.save_config();
            c.model.dirty = true;
            if (saved && !key.empty()) { saved(c); }
            else { c.nav.push(make_message("SteamGridDB API key", key.empty() ? "The key was removed from this device." : "Key works. SteamGridDB key saved.", Tone::Good)); }
        };
        auto enter = [keep](Ctx &c0)
        {
            c0.nav.push(make_text_input("SteamGridDB API key", "", 64, [keep](Ctx &c, const std::string &text)
            {
                const std::string key = trimmed(text);
                if (key.empty()) { return; }
                c.nav.push(make_working("SteamGridDB API key", "Testing...", [key](Model &m, std::string &e) { return grid_test_key(*m.plat.http, key, e); },
                    [keep, key](Ctx &c1, bool ok, const std::string &problem)
                    {
                        if (ok) { keep(c1, key); return; }
                        c1.nav.push(make_dialog("The key could not be used", problem, {{"Cancel", Tone::Neutral}, {"Save anyway", Tone::Warn}}, [keep, key](Ctx &c2, int choice) { if (choice == 1) { keep(c2, key); } }, Tone::Warn, 0));
                    }));
            }));
        };
        std::vector<std::string> items{"Enter key"};
        if (!ctx.model.grid_key().empty()) { items.push_back("Remove key"); }
        ctx.nav.push(make_choice_list("SteamGridDB API key",
            "Lets you search community covers for any game, including ones not on Steam. Get a free key at steamgriddb.com/profile/preferences/api (log in with Steam). The key is stored only on this device.",
            items, -1, [keep, enter](Ctx &c, int index) { if (index == 0) { enter(c); } else { keep(c, ""); } }));
    }

    void open_cover_choice(Ctx &ctx, const std::string &id)
    {
        const bool key = !ctx.model.grid_key().empty();
        ctx.nav.push(make_choice_list("Cover", key ? "Portrait image (600x900 works well)." : "Portrait image (600x900 works well). Add a SteamGridDB API key to search community covers.",
            {"Choose file...", key ? "Find cover..." : "Add key..."}, -1, [id, key](Ctx &c, int index)
            {
                if (index == 1)
                {
                    if (key) { find_cover(c, id); } else { open_grid_key(c, [id](Ctx &c1) { find_cover(c1, id); }); }
                    return;
                }
                c.nav.push(make_file_picker("Choose cover image", c.model.plat.browse_root, {"png", "jpg", "jpeg"}, [id](Ctx &c1, const std::string &file)
                    {
                        const size_t slash = file.find_last_of('/');
                        const std::string dir = slash == std::string::npos ? std::string() : file.substr(0, slash), leaf = slash == std::string::npos ? file : file.substr(slash + 1);
                        use_cover(c1, id, [dir, leaf](Model &m, std::string &bytes, std::string &e)
                            { if (m.plat.files->read(dir, leaf, bytes)) { return true; } e = "The file could not be read."; return false; });
                    }));
            }));
    }
} // namespace gssui

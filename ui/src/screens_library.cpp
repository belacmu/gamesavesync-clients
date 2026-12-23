// The first screen: Carryover's library made small. Three sections (Library, Cloud, Settings; L and R switch them), and in the library a grid of covers, each with its own Play
// button. Opening a game is A on its cover; Play is one press down, so the A that opened the list can never start a game by accident.
#include "art.hpp"
#include "carryover_ui.hpp"
#include "chrome.hpp"
#include "covers.hpp"
#include "nav.hpp"
#include "play.hpp"
#include "shared_games.hpp"

#include <algorithm>
#include <memory>

namespace gssui
{
    namespace
    {
        enum class Tab { Library = 0, Cloud = 1, Settings = 2 };
        constexpr int HIT_TAB = 1000, HIT_HEADER = 10, HIT_CHIP = 20, HIT_TOOL = 30, HIT_TILE = 100;

        const char *tab_name(Tab t) { return t == Tab::Library ? "Library" : t == Tab::Cloud ? "Cloud" : "Settings"; }

        class Library : public Screen
        {
            public:
                Library() : m_settings(make_settings()) {}

                static const char *sort_name(int sort) { return sort == 1 ? "Last sync" : "Name"; }

                std::string title(const Model &) const override { return "Library"; }
                int header_height(const Metrics &m) const override { return m.u(64); }
                bool animated() const override { return m_animated || (m_tab == Tab::Settings && m_settings->animated()); }

                // ---- the bar at the top: the sections, and whether Drive is signed in ----------------------------------
                void draw_header(Frame &f, Rect header, Ctx &ctx) override
                {
                    Canvas &c = f.canvas;
                    c.fill(header, f.theme.header);
                    c.hline(0, header.bottom() - 1, c.width(), f.theme.line);
                    const Size size = size_class(c);
                    const int cy = header.y + header.h / 2;
                    int x = f.m.u(size == Size::Small ? 10 : 24);
                    const bool pad = ctx.model.plat.controller_style;
                    if (pad && size != Size::Small) { x += draw_keycap(f, x, cy, button_name(ctx.model, Key::PageUp)) + f.m.u(10); }
                    const TextStyle style = f.m.bold();
                    for (int i = 0; i < 3; ++i)
                    {
                        const Tab t = static_cast<Tab>(i);
                        const int w = c.text_width(tab_name(t), style) + f.m.u(size == Size::Small ? 18 : 28);
                        const int h = c.line_height(style) + f.m.u(10);
                        const Rect r{x, cy - h / 2, w, h};
                        if (t == m_tab) { c.fill_round(r, f.m.u(8), f.theme.panel_focus); }
                        c.text(r.x + (w - c.text_width(tab_name(t), style)) / 2, r.y + (h - c.line_height(style)) / 2, tab_name(t), style, t == m_tab ? f.theme.text : f.theme.text_dim);
                        f.hit(r, HIT_TAB + i);
                        x += w + f.m.u(4);
                    }
                    if (pad && size != Size::Small) { draw_keycap(f, x + f.m.u(6), cy, button_name(ctx.model, Key::PageDown)); }
                    // right: Drive, and (when there is room) which device this is
                    std::string problem;
                    const bool ready    = ctx.model.plat.cloud->ready(problem);
                    const bool expired  = ready && ctx.model.plat.cloud->signed_in() && sign_in_expired(ctx.model);
                    const bool signedIn = ready && ctx.model.plat.cloud->signed_in() && !expired;
                    const std::string cloud = !ready ? "Setup needed" : expired ? "Sign in again" : signedIn ? (size == Size::Small ? "Signed in" : ctx.model.plat.cloud->name()) : "Not signed in";
                    int right = c.width() - f.m.u(size == Size::Small ? 10 : 24);
                    right -= draw_badge(f, right, cy, cloud, signedIn ? Tone::Good : Tone::Warn) + f.m.u(8);
                    if (size == Size::Large) { draw_badge(f, right, cy, ctx.model.device(), Tone::Neutral); }
                }

                std::vector<Hint> hints(const Model &m) const override
                {
                    if (m_tab == Tab::Settings) { std::vector<Hint> h = m_settings->hints(m); h.pop_back(); h.push_back(sections_hint(m)); return with_quit(m, h); }
                    if (m_tab == Tab::Cloud) { return with_quit(m, {hint(m, Key::Accept, "Select"), sections_hint(m)}); }
                    if (m_zone == Zone::Grid && m_sub == 1) { return with_quit(m, {hint(m, Key::Accept, m_idx < static_cast<int>(m_geo.ids.size()) && is_shared(m_geo.ids[static_cast<size_t>(m_idx)]) ? "Set up" : "Play"), hint(m, Key::Back, "Up"), hint(m, Key::Alt2, m_syncing ? "Cancel sync" : "Sync all"), sections_hint(m)}); }
                    if (m_zone == Zone::Tools && m_tool == 0 && !m_query.empty()) { return with_quit(m, {hint(m, Key::Accept, "Search"), hint(m, Key::Alt1, "Clear"), hint(m, Key::Alt2, m_syncing ? "Cancel sync" : "Sync all"), sections_hint(m)}); }
                    return with_quit(m, {hint(m, Key::Accept, m_zone == Zone::Grid ? "Open" : "Select"), hint(m, Key::Alt2, m_syncing ? "Cancel sync" : "Sync all"), sections_hint(m)});
                }

                // The footer of the main screen names the button that leaves (see App::handle: it works on every screen).
                static std::vector<Hint> with_quit(const Model &m, std::vector<Hint> h)
                {
                    if (m.plat.controller_style) { h.push_back(hint(m, Key::Menu, "Quit")); }
                    return h;
                }

                void update(Ctx &ctx, float dt) override
                {
                    if (m_tab == Tab::Settings) { m_settings->update(ctx, dt); return; }
                    shared_poll(ctx);
                    follow(ctx);
                    covers_poll(ctx);
                }

                void draw(Frame &f, Rect content, Ctx &ctx) override
                {
                    m_animated = false;
                    if (m_tab == Tab::Settings) { m_settings->draw(f, content, ctx); return; }
                    if (m_tab == Tab::Cloud) { draw_cloud(f, content, ctx); return; }
                    draw_library(f, content, ctx);
                }

                void key(Ctx &ctx, Key k) override
                {
                    if (k == Key::PageUp) { switch_tab(ctx, static_cast<Tab>((static_cast<int>(m_tab) + 2) % 3)); return; }
                    if (k == Key::PageDown) { switch_tab(ctx, static_cast<Tab>((static_cast<int>(m_tab) + 1) % 3)); return; }
                    if (k == Key::Menu) { switch_tab(ctx, Tab::Settings); return; }
                    if (m_tab == Tab::Settings)
                    {
                        if (k == Key::Back) { switch_tab(ctx, Tab::Library); return; }   // the settings list would close this whole screen
                        m_settings->key(ctx, k);
                        return;
                    }
                    if (m_tab == Tab::Cloud) { cloud_key(ctx, k); return; }
                    library_key(ctx, k);
                }

                void text(Ctx &ctx, uint32_t ch) override { if (m_tab == Tab::Settings) { m_settings->text(ctx, ch); } }
                void scroll(Ctx &ctx, int dy) override
                {
                    if (m_tab == Tab::Settings) { m_settings->scroll(ctx, dy); return; }
                    m_scroll = std::max(0, m_scroll + dy * 40);
                }

                void hit(Ctx &ctx, int id) override
                {
                    if (id >= HIT_TAB) { switch_tab(ctx, static_cast<Tab>(id - HIT_TAB)); return; }
                    if (m_tab == Tab::Settings) { m_settings->hit(ctx, id); return; }
                    if (m_tab == Tab::Cloud) { m_cloudFocus = id; cloud_activate(ctx, id); return; }
                    if (id >= HIT_TILE) { m_zone = Zone::Grid; m_idx = (id - HIT_TILE) / 2; m_sub = (id - HIT_TILE) % 2; library_activate(ctx); return; }
                    if (id >= HIT_TOOL) { m_zone = Zone::Tools; m_tool = id - HIT_TOOL; library_activate(ctx); return; }
                    if (id >= HIT_CHIP) { m_zone = Zone::Chips; m_chip = id - HIT_CHIP; library_activate(ctx); return; }
                    m_zone = Zone::Header; m_head = id - HIT_HEADER; library_activate(ctx);
                }

            private:
                enum class Zone { Header, Tools, Chips, Grid };

                void switch_tab(Ctx &ctx, Tab tab)
                {
                    if (tab == m_tab) { return; }
                    m_tab = tab;
                    m_scroll = 0;
                    ctx.model.dirty = true;
                }

                // ---- the library --------------------------------------------------------------------------------------
                struct Geo
                {
                    int pad{}, gap{}, cols{4}, tileW{}, tileH{}, inner{}, coverW{}, coverH{}, nameH{}, badgeH{}, playH{}, actionH{}, chipH{}, toolH{};
                    std::vector<std::string> ids;     // the games shown
                    Rect headRect[2]{};               // the buttons at the top (Sign in / Sync all, Add game)
                    Rect chipRect[3]{};
                    Rect toolRect[2]{};               // Search and Sort
                    bool chips{false}, tools{false}, signIn{false}, syncing{false};
                    int syncDone{0}, syncTotal{0};
                    int count{0}, attention{0};       // the games there are, whatever the search and the filter say, and those that need attention
                    int gridTop{}, total{};
                };

                static bool is_shared(const std::string &id) { return id.compare(0, 7, "shared:") == 0; }
                static StatusKind kind_of(Ctx &ctx, const std::string &id) { return is_shared(id) ? StatusKind::NotAdded : ctx.model.status_of(id).kind; }

                bool wanted(const std::string &id, int filter, Ctx &ctx) const
                {
                    const bool attention = needs_attention(kind_of(ctx, id));
                    return filter == 0 || (filter == 1 && !attention) || (filter == 2 && attention);
                }

                static std::string lower(std::string text)
                {
                    for (char &ch : text) { if (ch >= 'A' && ch <= 'Z') { ch = static_cast<char>(ch - 'A' + 'a'); } }
                    return text;
                }

                // Which games are shown, whether the chips and the sign-in button are: from the model alone, so a key press does not wait for a draw.
                // The games are those the search and the filter let through, in the chosen order (as in Carryover's library).
                void refresh(Ctx &ctx, Geo &g) const
                {
                    g.ids.clear();
                    g.count = g.attention = 0;
                    struct Item { std::string id, key; double synced; };
                    std::vector<Item> items;
                    const std::string query = lower(m_query);
                    auto consider = [&](const std::string &id, const std::string &name, double synced)
                    {
                        ++g.count;
                        if (needs_attention(kind_of(ctx, id))) { ++g.attention; }
                        const std::string key = lower(name);
                        if (wanted(id, m_filter, ctx) && key.find(query) != std::string::npos) { items.push_back({id, key, synced}); }
                    };
                    for (const GameEntry &game : ctx.model.games) { if (game.added) { consider(game.recipe.id, game.recipe.name, ctx.model.status_of(game.recipe.id).cloud_time); } }
                    // The shared library's other games, as Carryover lists them: they need setting up here.
                    for (const SharedGame &game : shared_games(ctx.model)) { consider(game.key, game.name, 0); }
                    // Last sync: the newest first, games never synced last; the same time (or none) falls back to the name.
                    std::stable_sort(items.begin(), items.end(), [&](const Item &a, const Item &b)
                    {
                        if (m_sort == 1 && a.synced != b.synced) { return a.synced > b.synced; }
                        return a.key < b.key;
                    });
                    for (const Item &item : items) { g.ids.push_back(item.id); }
                    g.chips = g.attention > 0 || (m_filter != 0 && g.count > 0);
                    g.tools = g.count > 0;
                    std::string problem;
                    g.signIn = !ctx.model.plat.cloud->ready(problem) || !ctx.model.plat.cloud->signed_in() || sign_in_expired(ctx.model);
                    g.syncing = ctx.auto_sync.sync_all_progress(g.syncDone, g.syncTotal);
                    m_syncing = g.syncing;
                }

                Geo geometry(Frame &f, Rect content, Ctx &ctx) const
                {
                    Geo g;
                    Canvas &c = f.canvas;
                    const Size size = size_class(c);
                    g.pad = f.m.u(size == Size::Small ? 12 : 24);
                    g.gap = f.m.u(size == Size::Small ? 8 : 14);
                    refresh(ctx, g);
                    const TextStyle nameStyle = {true, f.m.u(20)};
                    g.inner   = std::max(3, f.m.u(7));
                    g.nameH   = c.line_height(nameStyle) * (size == Size::Small ? 1 : 2);
                    g.badgeH  = size == Size::Small ? 0 : c.line_height(TextStyle{true, f.m.u(18)}) + f.m.u(8);
                    g.playH   = control_height(f, f.m.u(40), f.m.bold());
                    g.actionH = control_height(f, f.m.u(46), f.m.bold());
                    g.chipH   = control_height(f, f.m.u(34), f.m.small());
                    g.toolH   = g.chipH;
                    // the buttons at the top, then the chips: they stay put, and what is left is the room for the grid
                    int y = content.y + g.pad / 2;
                    const TextStyle bold = f.m.bold();
                    const int w1 = c.text_width(g.signIn ? "Sign in" : g.syncing ? "Cancel sync" : "Sync all", bold) + f.m.u(36), w2 = c.text_width("Add game", bold) + f.m.u(36);
                    int right = content.right() - g.pad;
                    g.headRect[1] = {right - w2, y, w2, g.actionH};
                    right -= w2 + f.m.u(8);
                    g.headRect[0] = {right - w1, y, w1, g.actionH};
                    y += g.actionH + g.gap / 2;
                    if (g.tools)
                    {
                        // Search takes the room Sort leaves; as in Carryover they share one row, with the filters under it.
                        const int sortW = c.text_width(std::string("Sort: ") + sort_name(m_sort), bold) + f.m.u(28);
                        const int full = content.w - 2 * g.pad;
                        g.toolRect[0] = {content.x + g.pad, y, std::min(full - sortW - f.m.u(8), std::max(f.m.u(200), full / 2)), g.toolH};
                        g.toolRect[1] = {g.toolRect[0].right() + f.m.u(8), y, sortW, g.toolH};
                        y += g.toolH + g.gap / 2;
                    }
                    if (g.chips)
                    {
                        int x = content.x + g.pad;
                        const char *names[3] = {"All", "Ready to play", "Needs attention"};
                        const int counts[3] = {g.count, g.count - g.attention, g.attention};
                        for (int i = 0; i < 3; ++i)
                        {
                            const std::string text = std::string(names[i]) + " (" + std::to_string(counts[i]) + ")";
                            const int w = c.text_width(text, f.m.small()) + f.m.u(24);
                            g.chipRect[i] = {x, y, w, g.chipH};
                            x += w + f.m.u(8);
                        }
                        y += g.chipH + g.gap;
                    }
                    // As many columns as fit tiles of a good width; if a tile would then be taller than the room for the grid, more columns (narrower tiles) until one whole tile is in view.
                    const int room = content.bottom() - y;
                    const int small = f.m.u(5);
                    const int tileMin = f.m.u(230);
                    const int baseCols = std::max(2, (content.w - 2 * g.pad + g.gap) / (tileMin + g.gap));
                    for (int extra = 0; extra <= 3; ++extra)
                    {
                        g.cols   = baseCols + extra;
                        g.tileW  = (content.w - 2 * g.pad - g.gap * (g.cols - 1)) / g.cols;
                        g.coverW = g.tileW - 2 * g.inner;
                        g.coverH = g.coverW * 3 / 2;
                        g.tileH  = g.inner + g.coverH + small + g.nameH + (g.badgeH > 0 ? small + g.badgeH : 0) + small + g.playH + g.inner;
                        if (g.tileH + g.gap <= room) { break; }
                    }
                    g.gridTop = y;
                    const int n = static_cast<int>(g.ids.size()) + 1;   // the games and the "Add game" tile
                    const int rows = (n + g.cols - 1) / g.cols;
                    g.total = g.gridTop + rows * (g.tileH + g.gap) - content.y;
                    return g;
                }

                Rect tile_rect(const Geo &g, Rect content, int i) const
                {
                    const int col = i % g.cols, row = i / g.cols;
                    return {content.x + g.pad + col * (g.tileW + g.gap), g.gridTop + row * (g.tileH + g.gap), g.tileW, g.tileH};
                }

                Rect play_rect(const Geo &g, Rect tile) const { return {tile.x + g.inner, tile.bottom() - g.inner - g.playH, tile.w - 2 * g.inner, g.playH}; }

                static std::string play_label(Ctx &ctx, const std::string &id, bool &canPlay, Tone &tone)
                {
                    if (is_shared(id)) { canPlay = false; tone = Tone::Neutral; return "Set up"; }
                    const GameEntry *game = ctx.model.find(id);
                    const StatusKind kind = ctx.model.status_of(id).kind;
                    canPlay = game && play_can_launch(ctx.model, *game);
                    if (kind == StatusKind::Waiting) { tone = Tone::Neutral; return "Playing"; }
                    // Where the game can be started, Play stays Play: a conflict is settled in the play session, before the game starts.
                    if (canPlay && kind != StatusKind::NeedsSignIn) { tone = Tone::Accent; return "Play"; }
                    if (kind == StatusKind::Conflict) { tone = Tone::Warn; return "Resolve"; }
                    if (kind == StatusKind::NeedsSignIn) { tone = Tone::Warn; return "Sign in"; }
                    tone = Tone::Neutral;
                    return "Sync now";
                }

                // The order is kept in the settings file, so it is the same next time (as Carryover keeps "library.sort").
                void load_sort(Ctx &ctx)
                {
                    if (m_sortLoaded) { return; }
                    m_sortLoaded = true;
                    m_sort = ctx.model.config.get("library_sort").str() == "recent" ? 1 : 0;
                }

                void draw_library(Frame &f, Rect content, Ctx &ctx)
                {
                    load_sort(ctx);
                    Canvas &c = f.canvas;
                    m_geo = geometry(f, content, ctx);
                    Geo &g = m_geo;
                    const Size size = size_class(c);
                    const double now = ctx.model.plat.clock ? ctx.model.plat.clock->now() : 0;
                    clamp_focus(g);
                    // The buttons and chips stay where they are; only the grid scrolls, to keep what has the cursor in view.
                    const int viewTop = g.gridTop - g.gap / 2;
                    const int viewH = content.bottom() - viewTop;
                    const int gridH = g.total - (g.gridTop - content.y);
                    if (m_zone == Zone::Grid)
                    {
                        Rect focus = tile_rect(g, content, m_idx);
                        if (m_sub == 1 && m_idx < static_cast<int>(g.ids.size())) { focus = play_rect(g, focus); }
                        const int top = focus.y - g.gridTop - g.gap / 2, bottom = focus.bottom() - g.gridTop + g.gap / 2;
                        if (top < m_scroll) { m_scroll = top; }
                        if (bottom > m_scroll + viewH) { m_scroll = bottom - viewH; }
                    }
                    m_scroll = std::max(0, std::min(m_scroll, std::max(0, gridH - viewH)));
                    const int dy = -m_scroll;

                    auto shifted = [&](Rect r) { r.y += dy; return r; };
                    c.push_clip(content);
                    {
                        const Rect r0 = g.headRect[0], r1 = g.headRect[1];
                        draw_button(f, r0, g.signIn ? "Sign in" : g.syncing ? "Cancel sync" : "Sync all", m_zone == Zone::Header && m_head == 0, g.signIn ? Tone::Accent : Tone::Neutral);
                        draw_button(f, r1, "Add game", m_zone == Zone::Header && m_head == 1, g.signIn ? Tone::Neutral : Tone::Accent);
                        f.hit(r0, HIT_HEADER); f.hit(r1, HIT_HEADER + 1);
                        // the one line that says how it is going, where there is room for it; while a "Sync all" runs, how far it is (on any screen size)
                        if (g.syncing)
                        {
                            m_animated = true;
                            const int x = content.x + g.pad;
                            const std::string count = "Synced " + std::to_string(g.syncDone) + " of " + std::to_string(g.syncTotal);
                            c.text(x, r0.y + (r0.h - c.line_height(f.m.body())) / 2, c.fit(count, f.m.body(), r0.x - x - f.m.u(14)), f.m.body(), f.theme.text_dim);
                        }
                        else if (size != Size::Small)
                        {
                            const Readiness ready = make_readiness(ctx.model, now, ctx.auto_sync.enabled(), ctx.auto_sync.last_checked());
                            if (ready.kind != Ready::None)
                            {
                                const Color tone = ready.kind == Ready::Ready ? f.theme.good : ready.kind == Ready::Attention ? f.theme.bad : f.theme.warn;
                                const int x = content.x + g.pad;
                                c.circle(x + f.m.u(6), r0.y + r0.h / 2, f.m.u(5), tone);
                                c.text(x + f.m.u(20), r0.y + (r0.h - c.line_height(f.m.body())) / 2, c.fit(ready.headline, f.m.body(), r0.x - x - f.m.u(34)), f.m.body(), f.theme.text_dim);
                                if (ready.kind == Ready::Catching) { m_animated = true; }
                            }
                        }
                    }
                    if (g.tools)
                    {
                        const std::string search = m_query.empty() ? std::string("Search") : "Search: " + m_query;
                        draw_button(f, g.toolRect[0], c.fit(search, f.m.bold(), g.toolRect[0].w - f.m.u(28)), m_zone == Zone::Tools && m_tool == 0, m_query.empty() ? Tone::Neutral : Tone::Accent);
                        draw_button(f, g.toolRect[1], std::string("Sort: ") + sort_name(m_sort), m_zone == Zone::Tools && m_tool == 1, Tone::Neutral);
                        f.hit(g.toolRect[0], HIT_TOOL); f.hit(g.toolRect[1], HIT_TOOL + 1);
                    }
                    if (g.chips)
                    {
                        const char *names[3] = {"All", "Ready to play", "Needs attention"};
                        const int counts[3] = {g.count, g.count - g.attention, g.attention};
                        for (int i = 0; i < 3; ++i)
                        {
                            const Rect r = g.chipRect[i];
                            const bool on = m_filter == i, focused = m_zone == Zone::Chips && m_chip == i;
                            const Color tone = i == 2 && g.attention > 0 ? f.theme.warn : f.theme.text_dim;
                            c.fill_round(r, r.h / 2, on ? f.theme.panel_focus : f.theme.panel);
                            c.stroke_round(r, r.h / 2, focused ? std::max(2, f.m.u(3)) : 1, focused ? f.theme.accent : f.theme.line);
                            const std::string text = std::string(names[i]) + " (" + std::to_string(counts[i]) + ")";
                            c.text(r.x + (r.w - c.text_width(text, f.m.small())) / 2, r.y + (r.h - c.line_height(f.m.small())) / 2, text, f.m.small(), on ? f.theme.text : tone);
                            f.hit(r, HIT_CHIP + i);
                        }
                    }
                    c.pop_clip();
                    c.push_clip({content.x, viewTop, content.w, viewH});

                    // the grid
                    if (g.ids.empty() && g.tools && !m_query.empty())
                    {
                        c.text(g.pad, shifted(Rect{0, g.gridTop, 0, 0}).y + f.m.u(8), c.fit("No games match \"" + m_query + "\".", f.m.body(), content.w - 2 * g.pad), f.m.body(), f.theme.text_dim);
                    }
                    else if (g.ids.empty() && g.count > 0 && m_filter != 0)
                    {
                        const std::string text = m_filter == 2 ? "Nothing needs attention." : "No game can be played on this device yet. Set one up to play it here.";   // Carryover's words
                        const int top = shifted(Rect{0, g.gridTop, 0, 0}).y + f.m.u(8);
                        c.text(g.pad, top, c.fit(text, f.m.body(), content.w - 2 * g.pad), f.m.body(), f.theme.text_dim);
                        // Nothing is wrong with a game that has never synced, but its saves are only on this device: Carryover says how many there are.
                        int never = 0;
                        for (const GameEntry &game : ctx.model.games) { if (game.added && game.supported && ctx.model.status_of(game.recipe.id).cloud_time <= 0) { ++never; } }
                        if (m_filter == 2 && never > 0)
                        {
                            const std::string line = std::to_string(never) + (never == 1 ? " game has not been synced yet." : " games have not been synced yet.");
                            c.text(g.pad, top + c.line_height(f.m.body()) + f.m.u(4), c.fit(line, f.m.body(), content.w - 2 * g.pad), f.m.body(), f.theme.text_dim);
                        }
                    }
                    for (int i = 0; i <= static_cast<int>(g.ids.size()); ++i)
                    {
                        const Rect t = shifted(tile_rect(g, content, i));
                        if (t.bottom() < content.y || t.y > content.bottom()) { continue; }
                        const bool focusedTile = m_zone == Zone::Grid && m_idx == i && m_sub == 0;
                        if (i == static_cast<int>(g.ids.size())) { draw_add_tile(f, t, focusedTile, g.ids.empty() && ctx.model.games.empty()); f.hit(t, HIT_TILE + i * 2); continue; }
                        draw_tile(f, ctx, g, t, g.ids[static_cast<size_t>(i)], focusedTile, m_zone == Zone::Grid && m_idx == i && m_sub == 1, now);
                        f.hit(t, HIT_TILE + i * 2);
                        f.hit(play_rect(g, t), HIT_TILE + i * 2 + 1);
                    }
                    c.pop_clip();
                    draw_scrollbar(f, {content.right() - f.m.u(8), viewTop + f.m.u(2), std::max(3, f.m.u(5)), viewH - f.m.u(4)}, gridH + g.gap / 2, viewH, m_scroll);
                }

                void draw_tile(Frame &f, Ctx &ctx, const Geo &g, Rect t, const std::string &id, bool focused, bool playFocused, double now)
                {
                    Canvas &c = f.canvas;
                    const Size size = size_class(c);
                    const GameEntry *game = ctx.model.find(id);
                    const SharedGame *shared = game ? nullptr : find_shared(ctx.model, id);
                    if (!game && !shared) { return; }
                    const std::string name = game ? game->recipe.name : shared->name;
                    GameStatus needsSetup;
                    needsSetup.kind = StatusKind::NotAdded;
                    const GameStatus &st = game ? ctx.model.status_of(id) : needsSetup;
                    // As in Carryover: a game that is not selected has no box; the selected one gets the outline.
                    if (focused)
                    {
                        // The selector goes round the cover, name and status only. The Play button under it is a stop of its own, so it is left outside the outline (it would
                        // look as if A on the cover pressed Play).
                        const int radius = f.m.u(12);
                        const Rect play = play_rect(g, t);
                        const Rect body{t.x, t.y, t.w, play.y - t.y - g.inner / 2};
                        c.fill_round(body, radius, f.theme.panel_focus);
                        c.stroke_round(body, radius, std::max(2, f.m.u(3)), f.theme.accent);
                    }
                    const int small = f.m.u(5);
                    const Rect cover{t.x + g.inner, t.y + g.inner, g.coverW, g.coverH};
                    draw_poster(c, cover, cover_of(ctx.model, id), name, TextStyle{true, std::max(f.m.u(48), g.coverW / 3)}, f.m.u(8));
                    const Badge badge = status_badge(st.kind);
                    if (size == Size::Small) { if (st.kind != StatusKind::InSync) { draw_badge(f, cover.right() - f.m.u(4), cover.y + f.m.u(4) + (c.line_height(TextStyle{true, f.m.u(18)}) + f.m.u(6)) / 2, badge.text, badge.tone); } }
                    if (st.kind == StatusKind::Syncing || st.kind == StatusKind::Checking || st.stale) { m_animated = true; }
                    int y = cover.bottom() + small;
                    const TextStyle nameStyle = {true, f.m.u(20)};
                    const std::vector<std::string> lines = c.wrap(name, nameStyle, g.coverW);
                    const int maxLines = size == Size::Small ? 1 : 2;
                    for (int i = 0; i < maxLines && i < static_cast<int>(lines.size()); ++i)
                    {
                        std::string line = lines[static_cast<size_t>(i)];
                        if (i == maxLines - 1 && static_cast<int>(lines.size()) > maxLines) { line = lines[static_cast<size_t>(i)] + " " + lines[static_cast<size_t>(i) + 1]; }
                        c.text(cover.x, y + i * c.line_height(nameStyle), c.fit(line, nameStyle, g.coverW), nameStyle, f.theme.text);
                    }
                    y += g.nameH + small;
                    if (size != Size::Small)
                    {
                        const int cy = y + g.badgeH / 2;
                        const int w = draw_pill(f, cover.x, cy, badge.text, badge.tone);
                        std::string ago = st.kind == StatusKind::InSync && st.cloud_time > 0 ? ago_text(now, st.cloud_time) : std::string();
                        if (st.stale) { ago = ago.empty() ? std::string("checking...") : ago + ", checking..."; }
                        if (!ago.empty()) { c.text(cover.x + w + f.m.u(8), cy - c.line_height(f.m.small()) / 2, c.fit(ago, f.m.small(), cover.right() - (cover.x + w + f.m.u(8))), f.m.small(), f.theme.text_dim); }
                    }
                    bool canPlay = false;
                    Tone tone = Tone::Accent;
                    const std::string label = play_label(ctx, id, canPlay, tone);
                    draw_button(f, play_rect(g, t), label, playFocused, tone, st.kind != StatusKind::Waiting);
                }

                void draw_add_tile(Frame &f, Rect t, bool focused, bool onlyOne)
                {
                    Canvas &c = f.canvas;
                    draw_card(f, t, focused);
                    const int cx = t.x + t.w / 2, cy = t.y + t.h / 2 - f.m.u(14);
                    const int arm = std::max(f.m.u(18), t.w / 8);
                    c.line(static_cast<float>(cx - arm), static_cast<float>(cy), static_cast<float>(cx + arm), static_cast<float>(cy), std::max(2.0f, static_cast<float>(f.m.u(5))), f.theme.accent);
                    c.line(static_cast<float>(cx), static_cast<float>(cy - arm), static_cast<float>(cx), static_cast<float>(cy + arm), std::max(2.0f, static_cast<float>(f.m.u(5))), f.theme.accent);
                    const std::string text = onlyOne ? "Add your first game" : "Add game";
                    const TextStyle style = f.m.bold();
                    const std::vector<std::string> lines = c.wrap(text, style, t.w - f.m.u(16));
                    int y = cy + arm + f.m.u(12);
                    for (const std::string &line : lines) { c.text(cx - c.text_width(line, style) / 2, y, line, style, f.theme.text_dim); y += c.line_height(style); }
                }

                void clamp_focus(const Geo &g)
                {
                    const int n = static_cast<int>(g.ids.size()) + 1;
                    m_idx = std::max(0, std::min(m_idx, n - 1));
                    if (m_idx == n - 1) { m_sub = 0; }
                    m_head = std::max(0, std::min(m_head, 1));
                    m_chip = std::max(0, std::min(m_chip, 2));
                    m_tool = std::max(0, std::min(m_tool, 1));
                    if (m_zone == Zone::Tools && !g.tools) { m_zone = Zone::Header; }
                    if (m_zone == Zone::Chips && !g.chips) { m_zone = Zone::Header; }
                }

                // The list changes by itself (the shared library arrives, a sync changes the order): the cursor stays on its game instead of finding another one under it.
                void follow(Ctx &ctx)
                {
                    Geo g;
                    refresh(ctx, g);
                    if (g.ids == m_shown) { return; }
                    if (m_idx < static_cast<int>(m_shown.size()))
                    {
                        const auto at = std::find(g.ids.begin(), g.ids.end(), m_shown[static_cast<size_t>(m_idx)]);
                        if (at != g.ids.end()) { m_idx = static_cast<int>(at - g.ids.begin()); }
                    }
                    m_shown = g.ids;
                }

                void library_key(Ctx &ctx, Key k)
                {
                    follow(ctx);
                    load_sort(ctx);
                    refresh(ctx, m_geo);
                    const Geo &g = m_geo;
                    const int n = static_cast<int>(g.ids.size()) + 1;
                    const int cols = std::max(1, g.cols);
                    switch (k)
                    {
                        case Key::Left:
                            if (m_zone == Zone::Header) { m_head = std::max(0, m_head - 1); }
                            else if (m_zone == Zone::Tools) { m_tool = std::max(0, m_tool - 1); }
                            else if (m_zone == Zone::Chips) { m_chip = std::max(0, m_chip - 1); }
                            else if (m_idx % cols > 0) { --m_idx; }
                            break;
                        case Key::Right:
                            if (m_zone == Zone::Header) { m_head = std::min(1, m_head + 1); }
                            else if (m_zone == Zone::Tools) { m_tool = std::min(1, m_tool + 1); }
                            else if (m_zone == Zone::Chips) { m_chip = std::min(2, m_chip + 1); }
                            else if (m_idx % cols < cols - 1 && m_idx + 1 < n) { ++m_idx; }
                            break;
                        case Key::Down:
                            if (m_zone == Zone::Header) { if (g.tools) { m_zone = Zone::Tools; } else if (g.chips) { m_zone = Zone::Chips; } else { enter_grid(); } }
                            else if (m_zone == Zone::Tools) { if (g.chips) { m_zone = Zone::Chips; } else { enter_grid(); } }
                            else if (m_zone == Zone::Chips) { enter_grid(); }
                            else if (m_sub == 0 && m_idx < n - 1) { m_sub = 1; }
                            else if (m_idx + cols < n) { m_idx += cols; m_sub = 0; }
                            else if ((m_idx / cols) < ((n - 1) / cols)) { m_idx = n - 1; m_sub = 0; }   // the last row is shorter: its last tile is below
                            break;
                        case Key::Up:
                            if (m_zone == Zone::Grid)
                            {
                                if (m_sub == 1) { m_sub = 0; }
                                else if (m_idx - cols >= 0) { m_idx -= cols; m_sub = 1; }
                                else { m_zone = g.chips ? Zone::Chips : g.tools ? Zone::Tools : Zone::Header; }
                            }
                            else if (m_zone == Zone::Chips) { m_zone = g.tools ? Zone::Tools : Zone::Header; }
                            else if (m_zone == Zone::Tools) { m_zone = Zone::Header; }
                            break;
                        case Key::Accept: library_activate(ctx); break;
                        case Key::Back:
                            if (m_zone == Zone::Grid && m_sub == 1) { m_sub = 0; }
                            break;
                        case Key::Alt1:
                            if (m_zone == Zone::Tools && m_tool == 0 && !m_query.empty()) { m_query.clear(); m_idx = 0; m_sub = 0; m_scroll = 0; m_shown.clear(); }
                            break;
                        case Key::Alt2: sync_all(ctx); break;
                        default: break;
                    }
                    ctx.model.dirty = true;
                }

                void enter_grid() { m_zone = Zone::Grid; m_sub = 0; }

                // "Sync all", or while one runs "Cancel sync" (Carryover's library header does the same).
                void sync_all(Ctx &ctx)
                {
                    int done = 0, total = 0;
                    if (ctx.auto_sync.sync_all_progress(done, total)) { ctx.auto_sync.cancel_sync_all(); }
                    else { ctx.auto_sync.sync_all(); }
                }

                void library_activate(Ctx &ctx)
                {
                    refresh(ctx, m_geo);
                    const Geo &g = m_geo;
                    if (m_zone == Zone::Header)
                    {
                        if (m_head == 1) { ctx.nav.push(make_add_game()); }
                        else if (g.signIn) { ctx.nav.push(make_sign_in()); }
                        else { sync_all(ctx); }
                        return;
                    }
                    if (m_zone == Zone::Tools)
                    {
                        if (m_tool == 0)
                        {
                            ctx.nav.push(make_text_input("Search", m_query, 60, [this](Ctx &c, const std::string &text) { m_query = text; m_idx = 0; m_sub = 0; m_scroll = 0; m_shown.clear(); c.model.dirty = true; }));
                        }
                        else
                        {
                            ctx.nav.push(make_choice_list("Sort", "", {"Sort by name", "Sort by last sync"}, m_sort,
                                [this](Ctx &c, int index)
                                {
                                    m_sort = index; m_idx = 0; m_sub = 0; m_scroll = 0; m_shown.clear();
                                    c.model.config.set("library_sort", index == 1 ? "recent" : "name");   // remembered, as Carryover remembers it
                                    c.model.save_config();
                                    c.model.dirty = true;
                                }));
                        }
                        return;
                    }
                    if (m_zone == Zone::Chips) { m_filter = m_chip; m_idx = 0; m_sub = 0; m_scroll = 0; m_shown.clear(); ctx.model.dirty = true; return; }
                    if (m_idx >= static_cast<int>(g.ids.size())) { ctx.nav.push(make_add_game()); return; }
                    const std::string id = g.ids[static_cast<size_t>(m_idx)];
                    if (is_shared(id))
                    {
                        const SharedGame *found = find_shared(ctx.model, id);
                        if (!found) { return; }
                        const SharedGame game = *found;
                        if (m_sub == 0) { ctx.nav.push(make_shared_game(game.key, game.name)); } else { open_set_up(ctx, game); }
                        return;
                    }
                    if (m_sub == 0) { ctx.nav.push(make_game(id)); return; }
                    bool canPlay = false;
                    Tone tone = Tone::Accent;
                    play_label(ctx, id, canPlay, tone);
                    const StatusKind kind = ctx.model.status_of(id).kind;
                    if (kind == StatusKind::Waiting) { return; }
                    if (kind == StatusKind::NeedsSignIn) { ctx.nav.push(make_sign_in()); }
                    else if (canPlay) { ctx.nav.push(make_play(id)); }
                    else if (kind == StatusKind::Conflict) { ctx.nav.push(make_sync(id)); }
                    else { ctx.auto_sync.sync_game_now(id); }
                }

                // ---- the cloud section ---------------------------------------------------------------------------------
                struct InfoRow { std::string label, value; bool action; };

                std::vector<InfoRow> cloud_rows(Ctx &ctx) const
                {
                    std::vector<InfoRow> out;
                    std::string problem;
                    const bool ready = ctx.model.plat.cloud->ready(problem);
                    const bool in = ready && ctx.model.plat.cloud->signed_in() && !sign_in_expired(ctx.model);
                    out.push_back({ctx.model.plat.cloud->name(), !ready ? problem : in ? "Signed in" : sign_in_expired(ctx.model) ? "The sign-in has expired: sign in again" : "Not signed in", !in});
                    if (in && !ctx.model.plat.cloud->login_source().empty()) { out.push_back({"Login", ctx.model.plat.cloud->login_source(), false}); }
                    out.push_back({"Automatic sync", ctx.auto_sync.enabled() ? "On" : "Paused", true});
                    out.push_back({"Sync all games now", "", true});
                    const std::string line = ctx.model.plat.background_line ? ctx.model.plat.background_line() : std::string();
                    if (!line.empty()) { out.push_back({"In the background", line, false}); }
                    out.push_back({"Recent activity", "", true});
                    return out;
                }

                void draw_cloud(Frame &f, Rect content, Ctx &ctx)
                {
                    Canvas &c = f.canvas;
                    const auto rows = cloud_rows(ctx);
                    m_cloudFocus = std::max(0, std::min(m_cloudFocus, static_cast<int>(rows.size()) - 1));
                    const Size size = size_class(c);
                    const int pad = f.m.u(size == Size::Small ? 12 : 24), gap = f.m.u(10);
                    const int rowH = std::max(f.m.u(64), c.line_height(f.m.bold()) + c.line_height(f.m.small()) + f.m.u(22));
                    const int focusTop = m_cloudFocus * (rowH + gap), viewH = content.h - pad;
                    if (focusTop < m_scroll) { m_scroll = focusTop; }
                    if (focusTop + rowH > m_scroll + viewH) { m_scroll = focusTop + rowH - viewH; }
                    m_scroll = std::max(0, m_scroll);
                    c.push_clip(content);
                    for (size_t i = 0; i < rows.size(); ++i)
                    {
                        const Rect r{content.x + pad, content.y + pad / 2 + static_cast<int>(i) * (rowH + gap) - m_scroll, content.w - 2 * pad - f.m.u(10), rowH};
                        if (r.bottom() < content.y || r.y > content.bottom()) { continue; }
                        const bool focused = static_cast<int>(i) == m_cloudFocus;
                        draw_card(f, r, focused && rows[i].action);
                        f.hit(r, static_cast<int>(i));
                        const int tx = r.x + f.m.u(18);
                        const bool two = !rows[i].value.empty();
                        const int top = r.y + (r.h - (c.line_height(f.m.bold()) + (two ? c.line_height(f.m.small()) + f.m.u(2) : 0))) / 2;
                        c.text(tx, top, rows[i].label, f.m.bold(), f.theme.text);
                        if (two) { c.text(tx, top + c.line_height(f.m.bold()) + f.m.u(2), c.fit(rows[i].value, f.m.small(), r.w - f.m.u(60)), f.m.small(), f.theme.text_dim); }
                        if (rows[i].action) { draw_icon(f, Icon::Arrow, r.right() - f.m.u(28), r.y + r.h / 2, f.m.u(26), focused ? f.theme.accent : f.theme.text_dim); }
                    }
                    c.pop_clip();
                    draw_scrollbar(f, {content.right() - f.m.u(8), content.y + f.m.u(6), std::max(3, f.m.u(5)), content.h - f.m.u(12)}, static_cast<int>(rows.size()) * (rowH + gap) + pad, content.h, m_scroll);
                }

                void cloud_key(Ctx &ctx, Key k)
                {
                    const int n = static_cast<int>(cloud_rows(ctx).size());
                    if (k == Key::Up) { m_cloudFocus = std::max(0, m_cloudFocus - 1); }
                    else if (k == Key::Down) { m_cloudFocus = std::min(n - 1, m_cloudFocus + 1); }
                    else if (k == Key::Accept) { cloud_activate(ctx, m_cloudFocus); }
                    else if (k == Key::Back) { switch_tab(ctx, Tab::Library); }
                    else if (k == Key::Alt2) { sync_all(ctx); }
                    ctx.model.dirty = true;
                }

                void cloud_activate(Ctx &ctx, int index)
                {
                    const auto rows = cloud_rows(ctx);
                    if (index < 0 || index >= static_cast<int>(rows.size()) || !rows[static_cast<size_t>(index)].action) { return; }
                    const std::string &label = rows[static_cast<size_t>(index)].label;
                    if (label == "Automatic sync")
                    {
                        ctx.model.config.set("auto", !ctx.auto_sync.enabled());
                        ctx.model.save_config();
                        if (ctx.auto_sync.enabled()) { ctx.auto_sync.sync_now(); }
                        ctx.model.dirty = true;
                    }
                    else if (label == "Sync all games now") { sync_all(ctx); }
                    else if (label == "Recent activity") { ctx.nav.push(make_activity()); }
                    else { ctx.nav.push(make_sign_in()); }
                }

                Tab m_tab{Tab::Library};
                std::unique_ptr<Screen> m_settings;
                Zone m_zone{Zone::Grid};
                std::vector<std::string> m_shown;   // the games m_idx counts in
                int m_idx{0}, m_sub{0}, m_head{0}, m_chip{0}, m_tool{0}, m_filter{0}, m_sort{0}, m_scroll{0}, m_cloudFocus{0};
                std::string m_query;
                bool m_sortLoaded{false};
                bool m_animated{false};
                mutable bool m_syncing{false};   // a "Sync all" is under way (the hints say "Cancel sync")
                Geo m_geo;
        };
    } // namespace

    std::unique_ptr<Screen> make_home() { return std::make_unique<Library>(); }
} // namespace gssui

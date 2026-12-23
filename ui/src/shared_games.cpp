#include "shared_games.hpp"

#include "covers.hpp"

#include "gss/gamedb.hpp"

#include <algorithm>
#include <mutex>

namespace gssui
{
    namespace
    {
        constexpr double RETRY_SECONDS = 120;   // after the library could not be read
        const char *const CACHE = "shared-games.json";

        struct SharedJob
        {
            std::mutex mutex;
            bool finished{false}, ok{false};
            std::string error;
            std::vector<LibraryChoice> rows;
            std::map<std::string, std::string> covers;
            std::vector<CoverTransfer> transfers;
        };

        gss::Json strings(const std::vector<std::string> &values) { gss::Json a = gss::Json::array(); for (const std::string &v : values) { a.push(v); } return a; }
        std::vector<std::string> strings_of(const gss::Json &a) { std::vector<std::string> out; for (const gss::Json &v : a.items()) { if (v.is_string()) { out.push_back(v.str()); } } return out; }

        std::string to_text(const std::vector<LibraryChoice> &rows)
        {
            gss::Json list = gss::Json::array();
            for (const LibraryChoice &r : rows)
            {
                gss::Json o = gss::Json::object();
                o.set("game_id", r.game_id).set("name", r.name).set("store_app_id", r.store_app_id).set("emulator_id", r.emulator_id).set("emulator_name", r.emulator_name)
                 .set("where", r.where).set("include", strings(r.include)).set("exclude", strings(r.exclude));
                list.push(o);
            }
            gss::Json doc = gss::Json::object();
            doc.set("games", list);
            return doc.dump(true);
        }

        std::vector<LibraryChoice> from_text(const std::string &text)
        {
            std::vector<LibraryChoice> rows;
            gss::Json doc;
            if (!gss::Json::parse(text, doc)) { return rows; }
            for (const gss::Json &o : doc.get("games").items())
            {
                LibraryChoice r;
                r.game_id = o.get("game_id").str(); r.name = o.get("name").str(); r.store_app_id = o.get("store_app_id").str();
                r.emulator_id = o.get("emulator_id").str(); r.emulator_name = o.get("emulator_name").str(); r.where = o.get("where").str();
                r.include = strings_of(o.get("include")); r.exclude = strings_of(o.get("exclude"));
                if (!r.game_id.empty()) { rows.push_back(std::move(r)); }
            }
            return rows;
        }
    } // namespace

    /// Kept in the model, so each app (and each test's) has its own.
    struct SharedLibrary
    {
        std::vector<LibraryChoice> rows;
        std::vector<SharedGame> shown;
        std::string shown_for;                 // the added games `shown` was made for
        bool loaded{false}, fresh{false};      // the copy kept here was read; `shown` is up to date with `rows`
        double retry_at{0};
        std::shared_ptr<SharedJob> job;
    };

    namespace
    {
        SharedLibrary &state(Model &model)
        {
            if (!model.shared) { model.shared = std::make_shared<SharedLibrary>(); }
            SharedLibrary &s = *model.shared;
            if (!s.loaded)
            {
                s.loaded = true;
                std::string text;
                if (model.plat.files && model.plat.files->read(model.plat.data_dir, CACHE, text)) { s.rows = from_text(text); }
            }
            return s;
        }
    } // namespace

    void shared_poll(Ctx &ctx)
    {
        Model &model = ctx.model;
        if (!carryover_enabled(model)) { return; }
        SharedLibrary &s = state(model);
        const double now = model.plat.clock ? model.plat.clock->now() : 0;
        if (s.job)
        {
            std::lock_guard<std::mutex> lock(s.job->mutex);
            if (!s.job->finished) { return; }
            if (s.job->ok)
            {
                take_chosen_covers(model, std::move(s.job->covers), std::move(s.job->transfers));
                const std::string before = to_text(s.rows), after = to_text(s.job->rows);
                if (before != after)
                {
                    s.rows  = std::move(s.job->rows);
                    s.fresh = false;
                    if (model.plat.files) { model.plat.files->write(model.plat.data_dir, CACHE, after); }
                    model.dirty = true;
                }
            }
            else
            {
                model.shared_wanted = true;
                s.retry_at = now + RETRY_SECONDS;
                model.add_log("shared library: " + s.job->error);
            }
            s.job.reset();
            return;
        }
        if (!model.shared_wanted || now < s.retry_at || ctx.worker.busy() || ctx.auto_sync.pending()) { return; }
        std::string problem;
        if (!model.plat.cloud || !model.plat.cloud->ready(problem) || !model.plat.cloud->signed_in()) { return; }
        auto job = std::make_shared<SharedJob>();
        Model *m = &model;
        if (!ctx.worker.start([m, job, added = added_games(model)]()
        {
            std::vector<LibraryChoice> rows;
            std::string error;
            bool ok = false;
            std::map<std::string, std::string> covers;
            std::vector<CoverTransfer> transfers;
            if (auto cloud = m->open_cloud(error))
            {
                gss::carryover::Library library;
                ok = carryover_library_choices(*m, *cloud, added, rows, error, &library);
                if (ok) { read_chosen_covers(*m, *cloud, library, covers, transfers); }
            }
            std::lock_guard<std::mutex> lock(job->mutex);
            job->ok = ok; job->error = error; job->rows = std::move(rows); job->covers = std::move(covers); job->transfers = std::move(transfers); job->finished = true;
        })) { return; }
        model.shared_wanted = false;
        s.job = job;
    }

    const std::vector<SharedGame> &shared_games(Model &model)
    {
        static const std::vector<SharedGame> none;
        if (!carryover_enabled(model)) { return none; }
        SharedLibrary &s = state(model);
        std::string added;
        for (const GameEntry &g : model.games) { if (g.added) { added += g.recipe.id + "\n" + g.recipe.name + "\n"; } }
        if (s.fresh && added == s.shown_for) { return s.shown; }
        s.fresh = true; s.shown_for = added;
        s.shown.clear();
        // A game added here is the shared one it was linked or bound to; until its first sync has settled that, the one with its Steam id or name.
        std::vector<std::string> ids, stores, names;
        for (const GameEntry &g : model.games)
        {
            if (!g.added) { continue; }
            const std::string id = carryover_library_id(model, g.recipe.id);
            if (!id.empty()) { ids.push_back(id); continue; }
            if (!g.recipe.store_app_id.empty()) { stores.push_back(g.recipe.store_app_id); }
            names.push_back(gss::normalize_title(g.recipe.name));
        }
        auto in = [](const std::vector<std::string> &list, const std::string &v) { return !v.empty() && std::find(list.begin(), list.end(), v) != list.end(); };
        for (const LibraryChoice &row : s.rows)
        {
            if (in(ids, row.game_id) || in(stores, row.store_app_id) || in(names, gss::normalize_title(row.name))) { continue; }
            auto it = std::find_if(s.shown.begin(), s.shown.end(), [&](const SharedGame &g) { return g.game_id == row.game_id; });
            if (it == s.shown.end())
            {
                s.shown.push_back(SharedGame{"shared:" + row.game_id, row.game_id, row.name, row.store_app_id, row.where, {}});
                it = s.shown.end() - 1;
            }
            it->ways.push_back(row);
        }
        return s.shown;
    }

    const SharedGame *find_shared(Model &model, const std::string &key)
    {
        if (key.compare(0, 7, "shared:") != 0) { return nullptr; }
        for (const SharedGame &g : shared_games(model)) { if (g.key == key) { return &g; } }
        return nullptr;
    }

    void open_set_up(Ctx &ctx, const SharedGame &game)
    {
        if (game.ways.empty()) { return; }
        if (game.ways.size() == 1) { set_up_game(ctx, game.ways[0]); return; }
        std::vector<std::string> names;
        for (const LibraryChoice &w : game.ways) { names.push_back((w.emulator_name.empty() ? std::string("The game itself, shared with the PC's save") : w.emulator_name) + "  -  " + w.where); }
        const std::vector<LibraryChoice> ways = game.ways;
        ctx.nav.push(make_choice_list("Set up " + game.name, "How do you play it on this device?", names, -1, [ways](Ctx &c, int index)
        {
            if (index >= 0 && index < static_cast<int>(ways.size())) { set_up_game(c, ways[static_cast<size_t>(index)]); }
        }));
    }

    std::unique_ptr<Screen> make_shared_game(const std::string &key, const std::string &name)
    {
        return make_rows_screen(name, [key](Ctx &ctx)
        {
            std::vector<RowSpec> rows;
            const SharedGame *game = find_shared(ctx.model, key);
            if (!game) { rows.push_back({"This game is not in the list any more", "", false, nullptr}); return rows; }
            const SharedGame g = *game;
            rows.push_back({"Set up for this device", "Needs setup", true, [g](Ctx &c) { open_set_up(c, g); }});
            rows.push_back({"Delete from library...", "", true, [g](Ctx &c) { open_delete_from_library(c, "", g.name, g.game_id); }});
            rows.push_back({g.where, "", false, nullptr});
            return rows;
        });
    }
} // namespace gssui

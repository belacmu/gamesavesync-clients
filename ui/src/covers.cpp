#include "covers.hpp"

#include "art.hpp"
#include "shared_games.hpp"

#include "gss/carryover_library.hpp"
#include "gss/gamedb.hpp"
#include "gss/json.hpp"

#include <algorithm>
#include <cctype>
#include <mutex>

namespace gssui
{
    namespace
    {
        constexpr double RETRY_SECONDS = 6 * 3600;        // a game nothing was found for is looked at again after this
        constexpr size_t MAX_COVER_BYTES = 2 * 1024 * 1024;

        std::string cache_name(const std::string &gameId)
        {
            std::string safe;
            for (const char c : gameId) { safe += (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.') ? c : '_'; }
            for (size_t at = safe.find(".."); at != std::string::npos; at = safe.find("..")) { safe.replace(at, 2, "__"); }
            return "covers/" + safe + ".img";
        }

        bool fetch(gss::Http &http, const std::string &url, std::string &bytes)
        {
            gss::HttpRequest request;
            request.url = url;
            request.headers.push_back({"Accept", "image/jpeg,image/png"});
            const gss::HttpResponse response = http.perform(request);
            if (response.status != 200 || response.body.empty() || response.body.size() > MAX_COVER_BYTES) { return false; }
            bytes = response.body;
            return true;
        }
    } // namespace

    bool load_cover(const CoverSource &source, gss::FileAccess &files, gss::Http *http, Image &out, bool &fetched, bool *isChosen)
    {
        fetched = false;
        std::string bytes;
        if (isChosen) { *isChosen = false; }
        if (!source.chosen.empty() && files.read(source.data_dir, "covers/" + source.chosen, bytes) && decode_image(bytes, COVER_MAX_W, COVER_MAX_H, out))
        {
            if (isChosen) { *isChosen = true; }
            return true;
        }
        if (files.read(source.data_dir, cache_name(source.game_id), bytes) && decode_image(bytes, COVER_MAX_W, COVER_MAX_H, out)) { return true; }
        if (!http) { return false; }
        std::string steam = source.steam_id;
        if (steam.empty() && !source.gamedb_root.empty())
        {
            gss::DbGame known;
            if (gss::find_in_file(files, source.gamedb_root, "games.tsv", "", source.name, known)) { steam = known.steam_id; }
        }
        if (steam.empty()) { return false; }
        for (const char c : steam) { if (c < '0' || c > '9') { return false; } }
        const std::string base = "https://shared.fastly.steamstatic.com/store_item_assets/steam/apps/" + steam + "/";
        // The tall poster, which most games have; older ones only have the wide header.
        for (const char *name : {"library_600x900.jpg", "header.jpg"})
        {
            if (!fetch(*http, base + name, bytes)) { continue; }
            if (!decode_image(bytes, COVER_MAX_W, COVER_MAX_H, out)) { continue; }
            files.write(source.data_dir, cache_name(source.game_id), bytes);   // kept for next time; failing to keep it is no problem
            fetched = true;
            return true;
        }
        return false;
    }

    namespace
    {
        struct CoverJob
        {
            std::mutex mutex;
            bool finished{false}, ok{false}, chosen{false};
            std::string game_id;
            Image image;
        };
        std::shared_ptr<CoverJob> g_job;   // the one cover being looked for (screen thread owns the pointer; the worker fills the job under its mutex)
    } // namespace

    void forget_cover(Model &model, const std::string &gameId)
    {
        model.plat.files->remove(model.plat.data_dir, cache_name(gameId));
        model.covers.erase(gameId);
    }

    // ---- chosen covers ----
    struct ChosenCovers
    {
        std::map<std::string, std::string> names;   // library game id -> file name; "local:<recipe id>" for a game that is not in the library
        std::vector<CoverTransfer> transfers;       // still to do
        std::shared_ptr<gss::Cloud> cloud;          // kept open between two of them
        struct Job { std::mutex mutex; bool finished{false}, ok{false}; CoverTransfer what; std::string error; std::shared_ptr<gss::Cloud> cloud; };
        std::shared_ptr<Job> job;
    };

    namespace
    {
        const char *const CHOSEN = "chosen-covers.json";
        constexpr uint64_t MAX_CHOSEN_BYTES = 16u << 20;   // as much as Carryover takes from SteamGridDB

        ChosenCovers &chosen(Model &model)
        {
            if (!model.chosen_covers)
            {
                model.chosen_covers = std::make_shared<ChosenCovers>();
                std::string text;
                gss::Json doc;
                if (model.plat.files && model.plat.files->read(model.plat.data_dir, CHOSEN, text) && gss::Json::parse(text, doc))
                {
                    for (const auto &[id, name] : doc.members()) { if (gss::carryover::plain_file_name(name.str())) { model.chosen_covers->names[id] = name.str(); } }
                }
            }
            return *model.chosen_covers;
        }

        void keep_names(Model &model)
        {
            gss::Json doc = gss::Json::object();
            for (const auto &[id, name] : chosen(model).names) { doc.set(id, name); }
            if (model.plat.files) { model.plat.files->write(model.plat.data_dir, CHOSEN, doc.dump(true)); }
        }

        // The game as `names` calls it. `id` is a recipe's, or "shared:<library id>".
        std::string chosen_name(Model &model, const std::string &id)
        {
            const std::map<std::string, std::string> &names = chosen(model).names;
            if (names.empty()) { return {}; }
            const std::string libraryId = id.compare(0, 7, "shared:") == 0 ? id.substr(7) : carryover_enabled(model) ? carryover_library_id(model, id) : std::string();
            auto it = libraryId.empty() ? names.end() : names.find(libraryId);
            if (it == names.end()) { it = names.find("local:" + id); }
            return it == names.end() ? std::string() : it->second;
        }

        // Loads the pictures again whose file is one of these (all shown games are looked through; there are few). The old picture stays until the new one is there.
        void show_again(Model &model)
        {
            for (auto &[id, cover] : model.covers) { cover.again = true; cover.tried = false; }
            model.dirty = true;
        }

        // One picture between the cloud and here. True while it has the worker or wants it.
        bool copy_next(Ctx &ctx)
        {
            Model &model = ctx.model;
            ChosenCovers &c = chosen(model);
            if (c.job)
            {
                std::lock_guard<std::mutex> lock(c.job->mutex);
                if (!c.job->finished) { return true; }
                if (c.job->ok) { if (!c.job->what.up) { show_again(model); } }
                else { model.add_log("cover " + c.job->what.name + ": " + c.job->error); }
                c.cloud = c.job->ok ? c.job->cloud : nullptr;
                c.job.reset();
                if (c.transfers.empty()) { c.cloud.reset(); }
                return false;
            }
            if (c.transfers.empty() || ctx.worker.busy() || ctx.auto_sync.pending() || !model.plat.files) { return false; }
            if (!model.share_covers()) { c.transfers.clear(); c.cloud.reset(); return false; }
            auto job = std::make_shared<ChosenCovers::Job>();
            job->what = c.transfers.front(); job->cloud = c.cloud;
            Model *m = &model;
            if (!ctx.worker.start([m, job]()
            {
                std::string error, bytes;
                const std::string path = std::string(gss::carryover::COVERS_DIR) + "/" + job->what.name;
                std::shared_ptr<gss::Cloud> cloud = job->cloud;
                if (!cloud) { cloud = std::shared_ptr<gss::Cloud>(m->open_cloud(error)); }
                bool ok = false;
                if (cloud && job->what.up)
                {
                    ok = m->plat.files->read(m->plat.data_dir, "covers/" + job->what.name, bytes) && cloud->write(path, bytes);
                    if (!ok) { error = "not uploaded: " + cloud->last_error(); }
                }
                else if (cloud)
                {
                    ok = cloud->read(path, bytes) == gss::Result::Ok && m->plat.files->write(m->plat.data_dir, "covers/" + job->what.name, bytes);
                    if (!ok) { error = "not downloaded: " + cloud->last_error(); }
                }
                std::lock_guard<std::mutex> lock(job->mutex);
                job->ok = ok; job->error = error; job->cloud = cloud; job->finished = true;
            })) { return false; }
            c.transfers.erase(c.transfers.begin());
            c.job = job;
            return true;
        }
    } // namespace

    void read_chosen_covers(Model &model, gss::Cloud &cloud, const gss::carryover::Library &library, std::map<std::string, std::string> &names, std::vector<CoverTransfer> &transfers)
    {
        names.clear(); transfers.clear();
        std::vector<std::string> wanted;
        for (const gss::carryover::GameInfo &game : library.games())
        {
            if (!gss::carryover::plain_file_name(game.cover)) { continue; }
            names[game.id] = game.cover;
            if (std::find(wanted.begin(), wanted.end(), game.cover) == wanted.end()) { wanted.push_back(game.cover); }
        }
        if (wanted.empty() || !model.share_covers()) { return; }
        std::vector<gss::CloudEntry> listed;
        if (cloud.list(gss::carryover::COVERS_DIR, listed) == gss::Result::Error) { model.add_log("couldn't list cloud images: " + cloud.last_error()); return; }
        std::map<std::string, gss::carryover::ImageStat> here, there;
        for (const gss::CloudEntry &e : listed) { if (!e.is_dir && e.size <= MAX_CHOSEN_BYTES) { there.emplace(e.name, gss::carryover::ImageStat{e.size, e.mtime}); } }
        std::vector<gss::FileEntry> files;
        model.plat.files->list(model.plat.data_dir + "/covers", files);
        for (const gss::FileEntry &e : files) { here[e.path] = {e.size, static_cast<double>(e.mtime)}; }
        std::vector<std::string> up, down;
        gss::carryover::cover_delta(wanted, here, there, up, down);
        for (const std::string &n : down) { transfers.push_back({n, false}); }
        for (const std::string &n : up) { transfers.push_back({n, true}); }
    }

    void take_chosen_covers(Model &model, std::map<std::string, std::string> names, std::vector<CoverTransfer> transfers)
    {
        ChosenCovers &c = chosen(model);
        for (const auto &[id, name] : c.names) { if (id.compare(0, 6, "local:") == 0) { names[id] = name; } }
        if (names != c.names)
        {
            c.names = std::move(names);
            keep_names(model);
            show_again(model);
        }
        c.transfers = std::move(transfers);
    }

    bool choose_cover(Model &model, const std::string &gameId, const std::string &libraryId, const std::string &bytes, std::string &name, std::string &error)
    {
        Image shown;
        if (bytes.size() > MAX_CHOSEN_BYTES || !decode_image(bytes, COVER_MAX_W, COVER_MAX_H, shown)) { error = "That is not a PNG or JPEG picture this program can show."; return false; }
        const std::string ext = bytes.compare(0, 4, "\x89PNG") == 0 ? ".png" : ".jpg";
        std::string base = cache_name(gameId);                          // "covers/<id>.img"
        base = base.substr(7, base.size() - 11);
        name = (libraryId.empty() ? base : libraryId) + ext;
        if (!gss::carryover::plain_file_name(name)) { error = "the game's id is not usable as a file name"; return false; }
        if (!model.plat.files->write(model.plat.data_dir, "covers/" + name, bytes)) { error = "The picture could not be kept on this device."; return false; }
        if (libraryId.empty()) { return true; }
        if (!carryover_set_cover(model, libraryId, name, error)) { return false; }
        if (!model.share_covers()) { return true; }
        std::string problem;
        auto cloud = model.open_cloud(problem);                         // not uploaded now: the next reading of the library sees it is missing there
        if (!cloud || !cloud->write(std::string(gss::carryover::COVERS_DIR) + "/" + name, bytes)) { model.add_log("cover " + name + " was not uploaded yet"); }
        return true;
    }

    void cover_was_chosen(Model &model, const std::string &gameId, const std::string &libraryId, const std::string &name)
    {
        ChosenCovers &c = chosen(model);
        std::string &slot = c.names[libraryId.empty() ? "local:" + gameId : libraryId];
        if (!slot.empty() && slot != name) { model.plat.files->remove(model.plat.data_dir, "covers/" + slot); }
        slot = name;
        if (!libraryId.empty()) { c.names.erase("local:" + gameId); model.shared_wanted = true; }   // what was read of the library before this is out of date
        keep_names(model);
        show_again(model);
    }

    void drop_images(Model &model, const std::vector<std::string> &names)
    {
        if (names.empty()) { return; }
        for (const std::string &n : names) { model.plat.files->remove(model.plat.data_dir, "covers/" + n); }
        if (!model.share_covers()) { return; }
        std::string problem;
        auto cloud = model.open_cloud(problem);
        for (const std::string &n : names)
        {
            if (!cloud || !cloud->remove(std::string(gss::carryover::COVERS_DIR) + "/" + n)) { model.add_log("delete cloud images: " + (cloud ? cloud->last_error() : problem)); return; }
        }
    }

    const Image *cover_of(const Model &model, const std::string &gameId)
    {
        const auto it = model.covers.find(gameId);
        return it != model.covers.end() && it->second.image && !it->second.image->empty() ? it->second.image.get() : nullptr;
    }

    void covers_poll(Ctx &ctx)
    {
        Model &model = ctx.model;
        if (g_job)
        {
            std::lock_guard<std::mutex> lock(g_job->mutex);
            if (!g_job->finished) { return; }
            Model::Cover &cover = model.covers[g_job->game_id];
            cover.loading = false;
            cover.tried   = true;
            if (g_job->ok) { cover.image = std::make_shared<Image>(std::move(g_job->image)); cover.chosen = g_job->chosen; }
            else { cover.retry_at = (model.plat.clock ? model.plat.clock->now() : 0) + RETRY_SECONDS; }
            model.dirty = true;
            g_job.reset();
            return;
        }
        if (copy_next(ctx)) { return; }
        if (ctx.worker.busy() || !model.plat.files) { return; }
        const double now = model.plat.clock ? model.plat.clock->now() : 0;
        std::vector<CoverSource> wanted;
        for (const GameEntry &game : model.games) { if (game.added) { wanted.push_back(CoverSource{game.recipe.id, game.recipe.name, game.recipe.store_app_id, "", "", ""}); } }
        for (const SharedGame &game : shared_games(model)) { wanted.push_back(CoverSource{game.key, game.name, game.store_app_id, "", "", ""}); }
        for (CoverSource &source : wanted)
        {
            Model::Cover &cover = model.covers[source.game_id];
            if ((cover.image && !cover.again) || cover.loading || (cover.tried && now < cover.retry_at)) { continue; }
            cover.loading = true;
            cover.again   = false;
            source.chosen = chosen_name(model, source.game_id);
            source.data_dir = model.plat.data_dir; source.gamedb_root = model.gamedb_root();
            auto job = std::make_shared<CoverJob>();
            job->game_id = source.game_id;
            g_job = job;
            gss::FileAccess *files = model.plat.files;
            gss::Http *http = model.plat.http;
            if (!ctx.worker.start([job, source, files, http]()
            {
                Image image;
                bool fetched = false, chosen = false;
                const bool ok = load_cover(source, *files, http, image, fetched, &chosen);
                std::lock_guard<std::mutex> lock(job->mutex);
                job->ok = ok; job->chosen = chosen; job->image = std::move(image); job->finished = true;
            }))
            {
                cover.loading = false;
                g_job.reset();
            }
            return;
        }
    }
} // namespace gssui

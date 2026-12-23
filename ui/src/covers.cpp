#include "covers.hpp"

#include "art.hpp"
#include "shared_games.hpp"

#include "gss/gamedb.hpp"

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

    bool load_cover(const CoverSource &source, gss::FileAccess &files, gss::Http *http, Image &out, bool &fetched)
    {
        fetched = false;
        std::string bytes;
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
            bool finished{false}, ok{false};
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
            if (g_job->ok) { cover.image = std::make_shared<Image>(std::move(g_job->image)); }
            else { cover.retry_at = (model.plat.clock ? model.plat.clock->now() : 0) + RETRY_SECONDS; }
            model.dirty = true;
            g_job.reset();
            return;
        }
        if (ctx.worker.busy() || !model.plat.files) { return; }
        const double now = model.plat.clock ? model.plat.clock->now() : 0;
        std::vector<CoverSource> wanted;
        for (const GameEntry &game : model.games) { if (game.added) { wanted.push_back(CoverSource{game.recipe.id, game.recipe.name, game.recipe.store_app_id, "", ""}); } }
        for (const SharedGame &game : shared_games(model)) { wanted.push_back(CoverSource{game.key, game.name, game.store_app_id, "", ""}); }
        for (CoverSource &source : wanted)
        {
            Model::Cover &cover = model.covers[source.game_id];
            if (cover.image || cover.loading || (cover.tried && now < cover.retry_at)) { continue; }
            cover.loading = true;
            source.data_dir = model.plat.data_dir; source.gamedb_root = model.gamedb_root();
            auto job = std::make_shared<CoverJob>();
            job->game_id = source.game_id;
            g_job = job;
            gss::FileAccess *files = model.plat.files;
            gss::Http *http = model.plat.http;
            if (!ctx.worker.start([job, source, files, http]()
            {
                Image image;
                bool fetched = false;
                const bool ok = load_cover(source, *files, http, image, fetched);
                std::lock_guard<std::mutex> lock(job->mutex);
                job->ok = ok; job->image = std::move(image); job->finished = true;
            }))
            {
                cover.loading = false;
                g_job.reset();
            }
            return;
        }
    }
} // namespace gssui

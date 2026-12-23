#include "grid_art.hpp"

#include "steam_search.hpp"

#include "gss/json.hpp"

#include <cctype>
#include <ctime>

namespace gssui
{
    namespace
    {
        constexpr const char *API = "https://www.steamgriddb.com/api/v2";

        // `found` is false for "no such game or art", which is no error.
        bool get(gss::Http &http, const std::string &key, const std::string &path, gss::Json &data, bool &found, std::string &error)
        {
            found = false;
            if (key.empty()) { error = "add your SteamGridDB API key in Settings first"; return false; }
            gss::HttpRequest request;
            request.url = API + path;
            request.headers.push_back({"Authorization", "Bearer " + key});
            request.headers.push_back({"Accept", "application/json"});
            const gss::HttpResponse response = http.perform(request);
            if (response.status == 0) { error = "no connection"; return false; }
            if (response.status == 401 || response.status == 403) { error = "SteamGridDB rejected the API key"; return false; }
            if (response.status == 404) { return true; }
            if (response.status != 200) { error = "SteamGridDB: " + std::to_string(response.status); return false; }
            gss::Json json;
            if (response.body.size() > (4u << 20) || !gss::Json::parse(response.body, json)) { error = "SteamGridDB: bad response"; return false; }
            if (!json.get("success").boolean(false))
            {
                std::string text;
                for (const gss::Json &e : json.get("errors").items()) { text += (text.empty() ? "" : "; ") + e.str(); }
                if (text.empty()) { return true; }
                error = "SteamGridDB: " + text;
                return false;
            }
            data = json.get("data");
            found = true;
            return true;
        }
    } // namespace

    bool grid_test_key(gss::Http &http, const std::string &key, std::string &error)
    {
        std::vector<GridGame> ignored;
        return grid_search(http, key, "portal", ignored, error);
    }

    bool grid_search(gss::Http &http, const std::string &key, const std::string &term, std::vector<GridGame> &out, std::string &error)
    {
        out.clear();
        gss::Json data;
        bool found = false;
        if (!get(http, key, "/search/autocomplete/" + percent_encode(term), data, found, error)) { return false; }
        for (const gss::Json &item : data.items())
        {
            GridGame game;
            game.id = static_cast<long long>(item.get("id").num(0));
            game.name = item.get("name").str();
            if (game.id <= 0 || game.name.empty()) { continue; }
            const std::time_t released = static_cast<std::time_t>(item.get("release_date").num(0));
            if (released > 0) { std::tm when{}; if (gmtime_r(&released, &when)) { game.year = when.tm_year + 1900; } }
            out.push_back(std::move(game));
        }
        return true;
    }

    bool grid_covers(gss::Http &http, const std::string &key, long long gameId, const std::string &steamId, std::vector<GridImage> &out, std::string &error)
    {
        out.clear();
        std::string path = "/grids/";
        if (gameId > 0) { path += "game/" + std::to_string(gameId); }
        else
        {
            if (steamId.empty() || steamId.find_first_not_of("0123456789") != std::string::npos) { error = "invalid Steam app id \"" + steamId + "\""; return false; }
            path += "steam/" + steamId;
        }
        path += "?dimensions=600x900,342x482,660x930&humor=false&mimes=image/png,image/jpeg&nsfw=false&types=static";
        gss::Json data;
        bool found = false;
        if (!get(http, key, path, data, found, error)) { return false; }
        for (const gss::Json &item : data.items())
        {
            GridImage image{static_cast<long long>(item.get("id").num(0)), item.get("url").str(), item.get("thumb").str()};
            if (!grid_image_url(image.url)) { continue; }
            if (!grid_image_url(image.thumb)) { image.thumb.clear(); }
            out.push_back(std::move(image));
        }
        return true;
    }

    bool grid_image_url(const std::string &url)
    {
        const std::string scheme = "https://";
        if (url.compare(0, scheme.size(), scheme) != 0) { return false; }
        const size_t end = url.find_first_of("/?#\\", scheme.size());
        std::string host = url.substr(scheme.size(), end == std::string::npos ? std::string::npos : end - scheme.size());
        if (host.find('@') != std::string::npos) { return false; }
        host = host.substr(0, host.find(':'));
        for (char &c : host) { c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }
        const std::string site = "steamgriddb.com";
        return host == site || (host.size() > site.size() + 1 && host.compare(host.size() - site.size() - 1, std::string::npos, "." + site) == 0);
    }

    bool grid_download(gss::Http &http, const std::string &url, std::string &bytes, std::string &error)
    {
        if (!grid_image_url(url)) { error = "that is not a SteamGridDB picture"; return false; }
        gss::HttpRequest request;
        request.url = url;
        request.headers.push_back({"Accept", "image/png,image/jpeg"});
        gss::HttpResponse response = http.perform(request);
        if (response.status == 0) { error = "no connection"; return false; }
        if (response.status != 200) { error = "download cover: " + std::to_string(response.status); return false; }
        if (response.body.size() > (16u << 20)) { error = "the picture is too big"; return false; }
        bytes = std::move(response.body);
        return true;
    }
} // namespace gssui

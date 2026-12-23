// Covers from SteamGridDB (steamgriddb.com) with the player's own free key, as Carryover's steamgrid package asks for them: games by name, portrait covers by SteamGridDB
// game or by Steam app, and the picture itself. Only PNG and JPEG are asked for: this program cannot show WebP.
#pragma once
#include "gss/adapters.hpp"

#include <string>
#include <vector>

namespace gssui
{
    struct GridGame { long long id{}; std::string name; int year{}; };
    struct GridImage { long long id{}; std::string url, thumb; };

    /// Checks the key with a cheap request.
    bool grid_test_key(gss::Http &http, const std::string &key, std::string &error);
    /// Games by name. None found is an empty list, not an error.
    bool grid_search(gss::Http &http, const std::string &key, const std::string &term, std::vector<GridGame> &out, std::string &error);
    /// Portrait covers for a SteamGridDB game or, when `gameId` is 0, for a Steam app; best first.
    bool grid_covers(gss::Http &http, const std::string &key, long long gameId, const std::string &steamId, std::vector<GridImage> &out, std::string &error);
    /// Whether an address is a picture on SteamGridDB's own servers. The addresses come from its answers; only these are ever fetched.
    bool grid_image_url(const std::string &url);
    /// The picture's bytes.
    bool grid_download(gss::Http &http, const std::string &url, std::string &bytes, std::string &error);
} // namespace gssui

// Looks up a game on the Steam store by name (Carryover's "Find on Steam").
#pragma once
#include "gss/adapters.hpp"

#include <string>
#include <vector>

namespace gssui
{
    struct SteamMatch { std::string app_id, name; };

    /// The games the store finds for `term` (at least two characters). False, with the reason, if Steam did not answer.
    bool steam_search(gss::Http &http, const std::string &term, std::vector<SteamMatch> &out, std::string &error);
    /// Text made safe inside a web address: everything but letters and digits becomes %XX.
    std::string percent_encode(const std::string &text);
} // namespace gssui

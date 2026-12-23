#include "steam_search.hpp"

#include "gss/json.hpp"

namespace gssui
{
    std::string percent_encode(const std::string &text)
    {
        std::string out;
        for (const char ch : text)
        {
            const unsigned char c = static_cast<unsigned char>(ch);
            if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) { out += ch; continue; }
            const char *hex = "0123456789ABCDEF";
            out += '%'; out += hex[c >> 4]; out += hex[c & 15];
        }
        return out;
    }

    bool steam_search(gss::Http &http, const std::string &term, std::vector<SteamMatch> &out, std::string &error)
    {
        out.clear();
        gss::HttpRequest request;
        request.url = "https://store.steampowered.com/api/storesearch/?cc=US&l=english&term=" + percent_encode(term);
        request.headers.push_back({"Accept", "application/json"});
        const gss::HttpResponse response = http.perform(request);
        if (response.status == 0) { error = "no connection"; return false; }
        if (response.status != 200) { error = "steam store search: " + std::to_string(response.status); return false; }
        gss::Json json;
        if (response.body.size() > (1u << 20) || !gss::Json::parse(response.body, json)) { error = "Steam's answer could not be read"; return false; }
        for (const gss::Json &item : json.get("items").items())
        {
            if (item.get("type").str() != "app" || item.get("name").str().empty() || !item.get("id").is_number()) { continue; }
            out.push_back({std::to_string(static_cast<long long>(item.get("id").num(0))), item.get("name").str()});
        }
        return true;
    }
} // namespace gssui

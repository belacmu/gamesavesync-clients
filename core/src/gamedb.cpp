#include "gss/gamedb.hpp"

#include "gss/util.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <set>

namespace gss
{
    namespace
    {
        bool starts_with(const std::string &s, size_t at, const char *what)
        {
            const size_t n = std::char_traits<char>::length(what);
            return s.compare(at, n, what) == 0;
        }

        // One line of the file: name <TAB> steam id <TAB> paths separated by '|'. False for comments and damaged lines.
        bool parse_line(const std::string &line, DbGame &out)
        {
            if (line.empty() || line[0] == '#') { return false; }
            const size_t a = line.find('\t');
            if (a == std::string::npos || a == 0) { return false; }
            const size_t b = line.find('\t', a + 1);
            if (b == std::string::npos) { return false; }
            out = DbGame{};
            out.name     = line.substr(0, a);
            out.steam_id = line.substr(a + 1, b - a - 1);
            for (const std::string &path : split(line.substr(b + 1), '|'))
            {
                if (path.empty()) { continue; }
                std::string p = path;
                for (size_t at; (at = p.find("%7C")) != std::string::npos;) { p.replace(at, 3, "|"); }
                out.paths.push_back(std::move(p));
            }
            return true;
        }

        std::vector<std::string> words_of(const std::string &query)
        {
            std::vector<std::string> words;
            std::string current;
            for (unsigned char ch : query)
            {
                if (std::isalnum(ch) || ch >= 0x80) { current += static_cast<char>(std::tolower(ch)); }
                else if (!current.empty()) { words.push_back(normalize_title(current)); current.clear(); }
            }
            if (!current.empty()) { words.push_back(normalize_title(current)); }
            words.erase(std::remove(words.begin(), words.end(), std::string()), words.end());
            return words;
        }
    } // namespace

    std::string normalize_title(const std::string &title)
    {
        std::string out;
        for (size_t i = 0; i < title.size();)
        {
            const unsigned char ch = static_cast<unsigned char>(title[i]);
            if (ch < 0x80)
            {
                if (std::isalnum(ch)) { out += static_cast<char>(std::tolower(ch)); }
                ++i;
            }
            else if (starts_with(title, i, "\xE2\x84\xA2") || starts_with(title, i, "\xC2\xAE") || starts_with(title, i, "\xC2\xA9")) { i += starts_with(title, i, "\xE2\x84\xA2") ? 3 : 2; }   // tm, (R), (C)
            else { out += title[i++]; }
        }
        return out;
    }

    bool GameDb::load(FileAccess &files, const std::string &root, const std::string &path, std::string &error)
    {
        m_games.clear();
        std::string text;
        if (!files.exists(root) || !files.read(root, path, text)) { error = "the game database is not there"; return false; }
        size_t at = 0;
        while (at < text.size())
        {
            size_t end = text.find('\n', at);
            if (end == std::string::npos) { end = text.size(); }
            DbGame game;
            if (parse_line(text.substr(at, end - at), game)) { m_games.push_back(std::move(game)); }
            at = end + 1;
        }
        if (m_games.empty()) { error = "the game database is empty or not in the expected form"; return false; }
        return true;
    }

    const DbGame *GameDb::find(const std::string &steamId, const std::string &name) const
    {
        if (!steamId.empty()) { for (const DbGame &g : m_games) { if (g.steam_id == steamId) { return &g; } } }
        const std::string wanted = normalize_title(name);
        if (wanted.empty()) { return nullptr; }
        for (const DbGame &g : m_games) { if (normalize_title(g.name) == wanted) { return &g; } }
        return nullptr;
    }

    std::vector<const DbGame *> GameDb::search(const std::string &query, size_t limit) const
    {
        const std::vector<std::string> words = words_of(query);
        std::vector<const DbGame *> out;
        if (words.empty() || limit == 0) { return out; }
        const std::string whole = normalize_title(query);
        struct Hit { const DbGame *game; int score; };
        std::vector<Hit> hits;
        for (const DbGame &g : m_games)
        {
            const std::string name = normalize_title(g.name);
            bool all = true;
            for (const std::string &w : words) { if (name.find(w) == std::string::npos) { all = false; break; } }
            if (!all) { continue; }
            hits.push_back({&g, (name.compare(0, whole.size(), whole) == 0 ? 0 : 100000) + static_cast<int>(name.size())});
        }
        std::stable_sort(hits.begin(), hits.end(), [](const Hit &a, const Hit &b) { return a.score < b.score; });
        for (size_t i = 0; i < hits.size() && i < limit; ++i) { out.push_back(hits[i].game); }
        return out;
    }

    bool find_in_file(FileAccess &files, const std::string &root, const std::string &path, const std::string &steamId, const std::string &name, DbGame &out)
    {
        if (!files.exists(root)) { return false; }
        const std::string wanted = normalize_title(name);
        if (steamId.empty() && wanted.empty()) { return false; }
        std::unique_ptr<FileReader> reader = files.begin_read(root, path);
        std::string whole;
        size_t wholeAt = 0;
        if (!reader && !files.read(root, path, whole)) { return false; }
        std::string pending, byName;
        bool haveName = false;
        DbGame nameMatch;
        char buffer[16 * 1024];
        auto consume = [&](const std::string &line) -> bool   // true when the Steam id matched (nothing better can follow)
        {
            DbGame game;
            if (!parse_line(line, game)) { return false; }
            if (!steamId.empty() && game.steam_id == steamId) { out = std::move(game); return true; }
            if (!haveName && !wanted.empty() && normalize_title(game.name) == wanted) { nameMatch = std::move(game); haveName = true; }
            return false;
        };
        for (;;)
        {
            size_t got = 0;
            const char *piece = buffer;
            if (reader) { got = reader->read(buffer, sizeof(buffer)); }
            else { got = std::min(sizeof(buffer), whole.size() - wholeAt); piece = whole.data() + wholeAt; wholeAt += got; }
            if (got == 0) { break; }
            pending.append(piece, got);
            size_t at = 0, nl;
            while ((nl = pending.find('\n', at)) != std::string::npos)
            {
                if (consume(pending.substr(at, nl - at))) { return true; }
                at = nl + 1;
            }
            pending.erase(0, at);
        }
        if (!pending.empty() && consume(pending)) { return true; }
        if (haveName) { out = std::move(nameMatch); return true; }
        return false;
    }

    namespace
    {
        // A name that ends like a file's (".sav", ".json"), as Carryover tells a file from a folder in the manifest.
        bool looks_like_file(const std::string &s)
        {
            const size_t dot = s.rfind('.');
            if (dot == std::string::npos || dot == 0 || s.find(' ') != std::string::npos || s.size() - dot - 1 < 1 || s.size() - dot - 1 > 5) { return false; }
            return std::all_of(s.begin() + static_cast<long>(dot) + 1, s.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; });
        }
        bool has_wildcard(const std::string &s) { return s.find_first_of("*?[") != std::string::npos; }

        // Looks for a folder whose last names are `tail`, up to `depth` levels below `dir`, visiting at most `budget` folders.
        void find_tail(FileAccess &files, const std::string &dir, const std::vector<std::string> &tail, int depth, int &budget, std::vector<std::string> &found)
        {
            if (depth < 0 || budget <= 0) { return; }
            std::vector<DirEntry> kids;
            --budget;
            if (!files.children(dir, kids)) { return; }
            std::sort(kids.begin(), kids.end(), [](const DirEntry &a, const DirEntry &b) { return a.name < b.name; });
            for (const DirEntry &kid : kids)
            {
                if (!kid.is_dir) { continue; }
                const std::string next = dir + "/" + kid.name;
                if (kid.name == tail.front())
                {
                    // follow the rest of the tail down from here
                    std::string at = next;
                    bool ok = true;
                    for (size_t i = 1; i < tail.size() && ok; ++i)
                    {
                        std::vector<DirEntry> below;
                        ok = files.children(at, below) && std::any_of(below.begin(), below.end(), [&](const DirEntry &d) { return d.is_dir && d.name == tail[i]; });
                        at += "/" + tail[i];
                    }
                    if (ok) { found.push_back(at); continue; }
                }
                find_tail(files, next, tail, depth - 1, budget, found);
            }
        }
    } // namespace

    std::vector<SaveSpot> save_spots(FileAccess &files, const DbGame &game, const DbEnv &env, size_t limit)
    {
        std::vector<SaveSpot> spots;
        std::set<std::string> seen;
        const std::string home = env.home;
        const std::string config = !env.xdg_config.empty() ? env.xdg_config : (home.empty() ? std::string() : home + "/.config");
        const std::string data   = !env.xdg_data.empty() ? env.xdg_data : (home.empty() ? std::string() : home + "/.local/share");
        auto add = [&](const std::string &folder, const std::vector<std::string> &include, bool exists)
        {
            if (!seen.insert(folder).second)
            {
                // Two entries for one folder are one place: the patterns of both, or everything if one of them takes everything.
                for (SaveSpot &spot : spots)
                {
                    if (spot.folder != folder) { continue; }
                    if (spot.include.empty() || include.empty()) { spot.include.clear(); break; }
                    for (const std::string &p : include) { if (std::find(spot.include.begin(), spot.include.end(), p) == spot.include.end()) { spot.include.push_back(p); } }
                    break;
                }
                return;
            }
            if (spots.size() >= 64) { return; }
            spots.push_back({folder, include, exists});
        };
        int budget = 400;
        size_t templates = 0;
        for (const std::string &raw : game.paths)
        {
            if (++templates > 8) { break; }
            // "<token>/a/b/c" : the token, then the folders, the last part possibly a file pattern
            if (raw.size() < 3 || raw[0] != '<') { continue; }
            const size_t close = raw.find('>');
            if (close == std::string::npos) { continue; }
            const std::string token = raw.substr(1, close - 1);
            std::vector<std::string> parts = split(raw.substr(close + 1), '/');
            parts.erase(std::remove(parts.begin(), parts.end(), std::string()), parts.end());
            if (parts.empty()) { continue; }
            std::vector<std::string> include;
            if (has_wildcard(parts.back())) { include.push_back(parts.back()); parts.pop_back(); }
            else if (parts.size() > 1 && looks_like_file(parts.back())) { include.push_back(parts.back()); parts.pop_back(); }   // "Game/save.dat": the folder, and that file in it
            bool wildInside = false;
            for (const std::string &p : parts) { if (has_wildcard(p)) { wildInside = true; } }
            if (wildInside || parts.empty()) { continue; }
            std::string rel;
            for (const std::string &p : parts) { rel += "/" + p; }

            const std::string base = token == "home" ? home : token == "xdgConfig" ? config : token == "xdgData" ? data : std::string();
            if (!base.empty() && files.exists(base + rel)) { add(base + rel, include, true); }
            else if (!base.empty()) { add(base + rel, include, false); }

            // A port keeps its saves under its own folder: look for the template's last folders there (two or more, so "saves" alone does not match everything).
            if (token == "base" || token == "root" || token == "storeUserId") { continue; }
            std::vector<std::string> tail = parts;
            if (tail.size() > 3) { tail.erase(tail.begin(), tail.end() - 3); }
            if (tail.size() < 2 && !(tail.size() == 1 && tail[0].size() >= 8)) { continue; }
            for (const std::string &searchRoot : env.search_roots)
            {
                std::vector<std::string> found;
                find_tail(files, searchRoot, tail, 5, budget, found);
                for (const std::string &folder : found) { add(folder, include, true); }
            }
        }
        std::stable_sort(spots.begin(), spots.end(), [](const SaveSpot &a, const SaveSpot &b) { return a.exists > b.exists; });
        if (spots.size() > limit) { spots.resize(limit); }
        return spots;
    }
} // namespace gss

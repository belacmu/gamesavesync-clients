// The game database: which games exist, their Steam ids, and where their saves usually are. Built by tools/build-gamedb.py from Carryover's index (Ludusavi's manifest,
// MIT, see recipes/gamedb/LICENSE.txt). One shared implementation for every platform.
//
// What it is for: (1) recognising a game across devices (a Switch title called "Stardew Valley" is the PC game with Steam id 413150, which is how Carryover's shared
// library matches games), (2) adding a game without a hand-written recipe: search by name, then offer the places its saves could be on this device.
#pragma once
#include "gss/adapters.hpp"

#include <string>
#include <vector>

namespace gss
{
    struct DbGame
    {
        std::string name;
        std::string steam_id;                // "" if the game has none
        std::vector<std::string> paths;      // save-path templates for Linux and every system: "<xdgConfig>/StardewValley/Saves", "<home>/.config/x/*.dat", "<base>/saves"
    };

    /// Lower case letters and digits only (other bytes kept), so "DARK SOULS(tm) III" and "Dark Souls III" are the same title.
    std::string normalize_title(const std::string &title);

    class GameDb
    {
        public:
            /// Reads the whole file (about a megabyte, a few megabytes in memory): for the screens that search it, never for a background job.
            bool load(FileAccess &files, const std::string &root, const std::string &path, std::string &error);
            bool available() const { return !m_games.empty(); }
            size_t size() const { return m_games.size(); }
            /// By Steam app id first, then by title.
            const DbGame *find(const std::string &steamId, const std::string &name) const;
            /// Games whose title has every word of the query, the ones that start with it first, then shorter titles. At most `limit`.
            std::vector<const DbGame *> search(const std::string &query, size_t limit) const;

        private:
            std::vector<DbGame> m_games;
    };

    /// The same lookup as GameDb::find, but reading the file in pieces and holding nothing: for the places that must stay small (the Switch's background job).
    bool find_in_file(FileAccess &files, const std::string &root, const std::string &path, const std::string &steamId, const std::string &name, DbGame &out);

    /// Where a device keeps things a save-path template is written in terms of.
    struct DbEnv
    {
        std::string home;                       // "/root", "/home/deck": "" if there is no such folder
        std::string xdg_config, xdg_data;       // default to <home>/.config and <home>/.local/share
        std::vector<std::string> search_roots;  // folders to look inside for a game's own data (a port's folder), searched a few levels deep
    };

    /// One place a game's saves could be.
    struct SaveSpot
    {
        std::string folder;
        std::vector<std::string> include;       // the pattern the template ends in ("*.celeste"), empty for everything
        bool exists{false};
    };

    /// The places the game's saves could be on this device, the ones that exist first: each template's standard folder (<home>, <xdgConfig>, <xdgData>), and its last
    /// folders searched for inside the search roots. Templates that depend on the install folder or the store are not guessed at.
    std::vector<SaveSpot> save_spots(FileAccess &files, const DbGame &game, const DbEnv &env, size_t limit = 6);
} // namespace gss

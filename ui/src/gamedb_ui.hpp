// The game database as the add-a-game screens use it (the lookup itself is core/include/gss/gamedb.hpp).
#pragma once
#include "gss/gamedb.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace gssui
{
    struct Model;

    /// Loads the game database once (a megabyte of text, a few in memory) from the recipe folder that holds games.tsv; null when there is none or it is unreadable.
    const gss::GameDb *gamedb_for(Model &model);

    /// A recipe for a database game on this device, written to the device's recipe folder (a recipe that already works here is used as it is). Its place choices are the
    /// spots the database knows (standard folders and a port's own data), the group is PC-compatible (a database game is a PC game, so its saves are in the PC's form).
    /// Returns the recipe's id, or "" with `error`.
    std::string recipe_from_db(Model &model, const gss::DbGame &game, std::string &error);

    /// One known save location of a game, looked at on this device (Carryover's SaveSuggestion).
    struct SaveSuggestion
    {
        std::string folder;
        std::vector<std::string> include;   // empty: the whole folder
        bool exists{false};
        int files{0};
        uint64_t bytes{0};
        int64_t newest{0};
    };
    struct SuggestResult
    {
        std::string matched;                // the game's name in the database, "" if it does not know the game
        std::vector<SaveSuggestion> suggestions;
    };
    /// Where the game's saves could be on this device: those with saves first, then the folders that exist. Reads the disk only; safe on a worker.
    SuggestResult suggest_saves(Model &model, const std::string &steamId, const std::string &name);
    /// "found - 3 files - 12 KB - 2 h ago", "Folder exists, no saves" or "Not on this device".
    std::string suggestion_state(const SaveSuggestion &suggestion, double now);
} // namespace gssui

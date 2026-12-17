// The game database as the add-a-game screens use it (the lookup itself is core/include/gss/gamedb.hpp).
#pragma once
#include "gss/gamedb.hpp"

#include <string>

namespace gssui
{
    struct Model;

    /// Loads the game database once (a megabyte of text, a few in memory) from the recipe folder that holds games.tsv; null when there is none or it is unreadable.
    const gss::GameDb *gamedb_for(Model &model);

    /// A recipe for a database game on this device, written to the device's recipe folder (a recipe that already works here is used as it is). Its place choices are the
    /// spots the database knows (standard folders and a port's own data), the group is PC-compatible (a database game is a PC game, so its saves are in the PC's form).
    /// Returns the recipe's id, or "" with `error`.
    std::string recipe_from_db(Model &model, const gss::DbGame &game, std::string &error);
} // namespace gssui

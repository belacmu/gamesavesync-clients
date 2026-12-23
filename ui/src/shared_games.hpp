// The games of Carryover's shared library that this device has not set up: Carryover's library lists every game, with "Needs setup" and a "Set up" button on these. The list
// is read when the app opens, after "Sync all" and after a game is added, removed or restored (when Carryover reads it too), and kept on the device, so it also shows offline.
#pragma once
#include "carryover_ui.hpp"
#include "nav.hpp"

namespace gssui
{
    struct SharedGame
    {
        std::string key;                    // what the library screen calls it ("shared:<library id>"); no recipe has such an id
        std::string game_id, name, store_app_id, where;
        std::vector<LibraryChoice> ways;    // the game itself and/or one per emulator it has a profile for
    };

    /// Starts reading the list when it is wanted and collects it when it is there. Call it as the library updates; it lets syncing go first.
    void shared_poll(Ctx &ctx);
    /// The games to show, without the ones a game added here already is.
    const std::vector<SharedGame> &shared_games(Model &model);
    const SharedGame *find_shared(Model &model, const std::string &key);
    /// The game's page while it is not set up here: what Carryover's says ("Needs setup"), "Set up for this device" and "Delete from library...".
    std::unique_ptr<Screen> make_shared_game(const std::string &key, const std::string &name);
    /// Sets the game up: how it starts here (where the device has a choice), then where its saves are.
    void open_set_up(Ctx &ctx, const SharedGame &game);
    /// The same for one way of playing it (screens_add.cpp).
    void set_up_game(Ctx &ctx, const LibraryChoice &choice);
} // namespace gssui

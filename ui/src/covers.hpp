// The pictures of the games. First the cover someone chose for the game, on this device or another (Carryover's: the shared library names a file in the cloud's covers/
// folder, kept here in data/covers/). Else one is looked for once and kept on the device (data/covers/<game id>.img), so the next start needs no network: the copy kept here,
// then the public Steam store art for the game's Steam id (the recipe's, else the game database's by name): the tall library poster, else the wide store header.
// A game nothing is found for keeps its generated poster. Never blocks the screen: the work is on the worker, one game at a time.
#pragma once
#include "nav.hpp"

namespace gssui
{
    /// What is needed to find one game's picture, copied so the work can run off the screen thread.
    struct CoverSource
    {
        std::string game_id, name, steam_id, data_dir, gamedb_root;
        std::string chosen;   // the file name of the cover that was chosen, "" if none was
    };

    /// The picture: the copy kept on the device, else fetched (and kept). False if there is none. `fetched` says whether the network was used.
    bool load_cover(const CoverSource &source, gss::FileAccess &files, gss::Http *http, Image &out, bool &fetched, bool *isChosen = nullptr);

    /// Starts looking for the next game that has no picture yet and collects one that is done. Call it as a screen that shows games updates; it does nothing while the
    /// worker is busy.
    void covers_poll(Ctx &ctx);

    /// The picture of a game, or null (draw its generated poster).
    const Image *cover_of(const Model &model, const std::string &gameId);

    /// Drops the picture kept for a game, so it is looked for again.
    void forget_cover(Model &model, const std::string &gameId);

    // ---- chosen covers (Carryover's Game.cover) ----
    struct CoverTransfer { std::string name; bool up{false}; };
    /// What the shared library says: the cover of each game (by library id) and which pictures to copy, by Carryover's rule. For a worker; only covers, not Steam's artwork.
    void read_chosen_covers(Model &model, gss::Cloud &cloud, const gss::carryover::Library &library, std::map<std::string, std::string> &names, std::vector<CoverTransfer> &transfers);
    /// Takes that in: the changed games' pictures are loaded again and the copying starts, one picture at a time while nothing else is going on (covers_poll).
    void take_chosen_covers(Model &model, std::map<std::string, std::string> names, std::vector<CoverTransfer> transfers);
    /// Makes a picture the game's cover: kept here, named in the shared library and uploaded (for a game that is not in the library: on this device only). For a worker.
    /// `name` is the file it got; tell cover_was_chosen afterwards. Refuses what this program cannot show.
    bool choose_cover(Model &model, const std::string &gameId, const std::string &libraryId, const std::string &bytes, std::string &name, std::string &error);
    void cover_was_chosen(Model &model, const std::string &gameId, const std::string &libraryId, const std::string &name);
    /// Deletes pictures no game uses any more, here and, when covers are shared, in the cloud. A stray picture costs nothing, so failing is no error. For a worker.
    void drop_images(Model &model, const std::vector<std::string> &names);
    /// The screens to choose one: from a file on this device, or from SteamGridDB with the player's key (screens_cover.cpp).
    void open_cover_choice(Ctx &ctx, const std::string &gameId);
    /// Asks for the SteamGridDB key, tests it and keeps it.
    void open_grid_key(Ctx &ctx, std::function<void(Ctx &)> saved);

    /// The picture's maximum size when decoded: enough for a poster on the largest screen.
    constexpr int COVER_MAX_W = 300, COVER_MAX_H = 450;
} // namespace gssui

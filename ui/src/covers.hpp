// The pictures of the games. A cover is looked for once and kept on the device (data/covers/<game id>.img), so the next start needs no network: first the copy kept here,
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
    };

    /// The picture: the copy kept on the device, else fetched (and kept). False if there is none. `fetched` says whether the network was used.
    bool load_cover(const CoverSource &source, gss::FileAccess &files, gss::Http *http, Image &out, bool &fetched);

    /// Starts looking for the next game that has no picture yet and collects one that is done. Call it as a screen that shows games updates; it does nothing while the
    /// worker is busy.
    void covers_poll(Ctx &ctx);

    /// The picture of a game, or null (draw its generated poster).
    const Image *cover_of(const Model &model, const std::string &gameId);

    /// Drops the picture kept for a game, so it is looked for again.
    void forget_cover(Model &model, const std::string &gameId);

    /// The picture's maximum size when decoded: enough for a poster on the largest screen.
    constexpr int COVER_MAX_W = 300, COVER_MAX_H = 450;
} // namespace gssui

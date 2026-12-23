// Games kept in Carryover's cloud layout (see core/include/gss/carryover.hpp), as the apps use them: whether it is switched on, which games are bound to which cloud
// folder (kept in carryover.json in the data folder, shared by the window app and the background program), and the step that makes sure a game is bound before it is
// synced. The sync itself stays in gss::Sync; a bound game just carries a CarryoverBinding.
#pragma once
#include "gss/carryover_library.hpp"
#include "gss/sync.hpp"

#include <map>
#include <vector>

#include <set>
#include <string>

namespace gssui
{
    struct Model;
    struct GameJob;
    struct GameEntry;

    bool carryover_enabled(const Model &model);
    void set_carryover_enabled(Model &model, bool on);

    /// "" (the recipe decides), "pc" or "emulation": what the player chose for a game on this device.
    std::string carryover_group_choice(const Model &model, const std::string &gameId);
    /// Remembers the player's choice; the game is registered in the other group the next time it syncs (its cloud folders and saves stay as they are).
    void carryover_set_group_choice(Model &model, const std::string &gameId, const std::string &group);

    /// What the game is, in a sentence for its screen, and how that decides where its saves go and how it is started: "A Switch game, kept as this console's own copy",
    /// "A Switch game, shared with the PC's save", "A homebrew or port game, shared with the PC's save", "A PC game", "An emulator's save (RetroArch mGBA)". The player's own
    /// choice of group (from the game screen) is respected. Not about Carryover's layout: it says what the game is whether or not that is on.
    std::string game_kind_text(const Model &model, const GameEntry &game);

    /// The group this game is in on this device, as a sentence for the screen ("shared with your PC", "kept as Switch saves"); "" when it is not in Carryover's layout.
    std::string carryover_group_text(const Model &model, const GameJob &job);

    /// The game (recipe id) whose saves live in the cloud folder `key`, "" if none: what the cloud's change feed names for a game kept in Carryover's layout.
    std::string carryover_game_for_key(const Model &model, const std::string &key);

    /// Library sharing off: the games' list is read from and written to a copy on this device (made from the shared one the first time). On again: what the copy has is merged
    /// into the shared library, and the copy goes.
    void carryover_attach_library(Model &model, gss::Cloud &cloud);
    /// The Steam apps the games are linked to, by game id ("" for one that was unlinked). Games not listed keep what their recipe says.
    std::map<std::string, std::string> carryover_steam_ids(Model &model);
    /// Links a game to a Steam app here and in the shared library, and gives it the store's name ("" for either: unlink, keep the name).
    bool carryover_link_steam(Model &model, const std::string &gameId, const std::string &libraryId, const std::string &appId, const std::string &name, std::string &error);

    /// Names the file in the cloud's covers/ folder that is the game's picture, for every device (see covers.hpp).
    bool carryover_set_cover(Model &model, const std::string &libraryId, const std::string &file, std::string &error);

    /// Deletes pictures no game uses any more, here and, when covers are shared, in the cloud. A stray picture costs nothing, so failing is no error. For a worker.
    void drop_images(Model &model, const std::vector<std::string> &names);

    /// A game from the shared library that this device has not set up yet: the same list Carryover shows other devices as "needs setup". One row per way the game is kept
    /// (the game itself, shared with the PC; and one per emulator it has a profile for).
    struct LibraryChoice
    {
        std::string game_id, name, store_app_id;
        std::string emulator_id, emulator_name;     // "" for the game itself
        std::string where;                          // "Set up on Desktop, Steam Deck"
        std::vector<std::string> include, exclude;  // the slot's filters, as whoever set the game up chose them
    };
    /// The recipe ids of the games set up on this device. For the screen thread.
    std::set<std::string> added_games(const Model &model);
    /// The games in the shared library this device has not set up (and has not just picked), by name. False, with the reason, if the library cannot be read. Safe on a worker.
    /// `added` are the recipe ids of the games set up here (added_games), taken on the screen thread: the list of games is that thread's.
    bool carryover_library_choices(Model &model, gss::Cloud &cloud, const std::set<std::string> &added, std::vector<LibraryChoice> &out, std::string &error, gss::carryover::Library *read = nullptr);
    /// The recipe to add for a library game: a recipe already here that covers the game (found by store id or name) is used, so its conversions and launch settings come
    /// along; else one is made on the spot (suggested save folders from the game database, the filters the library has). Remembers the link, so the first sync joins exactly
    /// this game: no matching by store id or name. Returns the recipe id, or "" with the reason.
    std::string carryover_recipe_for(Model &model, const LibraryChoice &choice, std::string &error);
    /// Says which library game a recipe is, when the player chose the game first: its first sync joins that game, in the way the recipe keeps it.
    void carryover_link_game(Model &model, const std::string &recipeId, const std::string &libraryId);
    /// One sentence for the add-a-game screen: what the shared library and Drive hold for this game, so the person knows what adding it here will do.
    /// With `others`, also where the other devices keep this game's saves (for "it is probably a folder of the same name here").
    std::string carryover_cloud_note(Model &model, gss::Cloud &cloud, const gss::Recipe &recipe, std::vector<gss::carryover::Elsewhere> *others = nullptr);
    /// The last part of a folder path ("userdata"), for either kind of slash; "" for a console's save data.
    std::string folder_name(const std::string &path);
    /// The end of a folder path, the part that tends to be the same on every device: ".../insaniquarium/userdata". A console's save data says so.
    std::string folder_tail(const std::string &path, int parts = 3);
    /// The names of the devices whose folder for this game is called the same as `path`'s, "" if none.
    std::string same_folder_as(const std::vector<gss::carryover::Elsewhere> &others, const std::string &path);
    /// Looks on this device for folders called the same as the ones the other devices keep this game in, inside the game's own folder (found by its name under the
    /// places ports keep their data, and around the recipe's suggestions). Offers only: the player chooses, as with Carryover's suggestions. Safe on a worker.
    std::vector<std::string> find_same_folders(Model &model, const GameEntry &game, const std::vector<gss::carryover::Elsewhere> &others);
    /// How many files under `root` this location's patterns would take as saves.
    int save_files_in(Model &model, const std::string &root, const std::vector<std::string> &include, const std::vector<std::string> &exclude);

    /// The shared library's id for a game on this device: the one it is bound to or was linked to. "" when it has not joined the shared library yet.
    std::string carryover_library_id(Model &model, const std::string &gameId);

    /// Names that replace a recipe's on this device: the game was renamed, here or (as the shared library says) on another device.
    std::map<std::string, std::string> carryover_names(Model &model);
    /// Carryover's editor saving a new name: written into the shared library for every device when the game is in it (`libraryId` not empty), and kept here.
    bool carryover_rename_game(Model &model, const std::string &gameId, const std::string &libraryId, const std::string &name, std::string &error);

    /// Carryover's Trash, as its Delete game and Trash page do them. All of these talk to the cloud (call them from a worker) and change the shared library, so
    /// every device sees it: a deleted game goes to the trash with all its settings and stays restorable for 30 days; saves and backups on Drive are not touched.
    bool carryover_trash_game(Model &model, const std::string &libraryId, std::string &error);
    bool carryover_restore_game(Model &model, const std::string &libraryId, std::string &error);
    /// Deletes a game for good (live or from the trash). With `withSaves` its cloud saves and backups go first: the folder of the game and of every emulator it has or
    /// had; without, they stay and are listed as leftovers. Nothing is changed in the library if a cloud folder cannot be deleted.
    bool carryover_delete_game_forever(Model &model, const std::string &libraryId, bool withSaves, std::string &error);
    /// The cloud save folders no game in the library uses, newest sync first.
    bool carryover_read_leftovers(Model &model, std::vector<gss::carryover::Leftover> &out, std::string &error);
    /// Puts a leftover back in the library (the game made again under its id with the slots found in the cloud, or the emulator added to the game again). `gameId` says which.
    bool carryover_restore_leftover(Model &model, const std::string &key, std::string &gameId, std::string &error);
    /// Permanently deletes the saves and backups in a leftover folder; refuses one a game uses.
    bool carryover_delete_leftover(Model &model, const std::string &key, std::string &error);
    /// What is in the trash, newest first. Games that have been there longer than 30 days lose their settings first, as Carryover does when its Trash page opens.
    bool carryover_read_trash(Model &model, std::vector<gss::carryover::TrashedGame> &out, std::string &error);

    /// One of a game's save locations (the Saves card of Carryover's editor): its label and filters are shared by every device, the folder is each device's own.
    struct SaveLocation
    {
        std::string key, label;
        std::vector<std::string> include, exclude;
        std::string here;                                   // this device's folder for it, "" if it has none
        bool main{};                                        // the one this device's save folder for the game (the recipe's location) is kept in
        std::vector<gss::carryover::Elsewhere> elsewhere;   // the other devices' folders
    };
    /// The slot this device syncs as the game's main one, and the emulator profile the game is kept in ("" = the game's own save). From the stored binding.
    std::string carryover_bound_slot(Model &model, const std::string &gameId);
    std::string carryover_emulator_id(Model &model, const std::string &gameId);
    /// Makes the game's binding be read from the shared library again the next time it is looked at (after its locations changed).
    void carryover_refresh_binding(Model &model, const std::string &gameId);
    /// A game's save locations from the shared library. Talks to the cloud: call from a worker. `gameId` is the recipe id, `libraryId` the library's.
    bool carryover_read_save_locations(Model &model, const std::string &gameId, const std::string &libraryId, std::vector<SaveLocation> &out, std::string &error);
    /// Changes a save location's label and filters on every device. Which files are synced follows from the next sync on.
    bool carryover_edit_save_location(Model &model, const std::string &gameId, const std::string &libraryId, const std::string &key, const std::string &label,
                                      const std::vector<std::string> &include, const std::vector<std::string> &exclude, std::string &error);
    /// Removes a save location (the game keeps at least one) and this device's folder for it. Its cloud saves stay and show as a leftover if nothing uses them.
    bool carryover_remove_save_location(Model &model, const std::string &gameId, const std::string &libraryId, const std::string &key, std::string &error);
    /// Adds a save location with this device's folder for it; the game then syncs both.
    bool carryover_add_save_location(Model &model, const std::string &gameId, const std::string &libraryId, const std::string &label, const std::string &path, std::string &error,
                                     const std::vector<std::string> &include = {});
    /// This device's folder for one of the game's other save locations ("" takes it away: the location is then not synced here).
    bool carryover_set_save_location_folder(Model &model, const std::string &gameId, const std::string &libraryId, const std::string &key, const std::string &path, std::string &error);

    /// Carryover's Devices page, writing: removes another device's settings from the shared library on every device (its cloud saves and backups stay), or takes over
    /// the settings of an earlier install of this device. Both make the catalog version 3 (older Carryover clients then refuse to rewrite it). They talk to the cloud: call
    /// them from a worker. Taking over is refused for a device of another platform and while a game is being played here.
    bool carryover_forget_device(Model &model, const std::string &deviceId, std::string &error);
    bool carryover_take_over_device(Model &model, const std::string &deviceId, std::string &error);
    /// Whether a device that registered `platform` can be this one ("" = unknown): its save folders are where this device's are only on the same platform.
    bool carryover_can_take_over(const Model &model, const std::string &platform);

    /// Makes `job.binding` right for a game: none when Carryover's layout is off, the stored one when it is still good, else the game is registered in the
    /// cloud's library.json (needs `cloud`). False, with the reason, when it cannot be told yet (offline, no emulator named): the game is then not synced
    /// at all, never synced in our own layout by mistake. Safe to call from a worker thread.
    bool carryover_prepare(Model &model, GameJob &job, gss::Cloud *cloud, std::string &error);

    /// Puts how this device starts a game into the shared library, where Carryover keeps it (a game's device entry: exe, args, working directory, wait process, env).
    /// Does nothing, successfully, when the library is not in use, the game is not in it yet (registering it writes the launch then), or it is an emulator's game.
    /// Talks to the cloud: call it from a worker, not from a screen.
    bool carryover_write_launch(Model &model, const std::string &gameId, std::string &error);
} // namespace gssui

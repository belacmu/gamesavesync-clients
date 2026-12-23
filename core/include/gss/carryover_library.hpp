// Carryover's shared game list, `library.json` in the cloud folder: which game is which, the save slots each game has, and where each device keeps them.
// Other devices (and Carryover itself) edit the same file, so this is written as a guest: it changes only what belongs to this device and to the
// one game it is registering, and leaves everything else in the document exactly as it found it (unknown fields included, which is why it works on
// the JSON tree and not on a fixed record). A catalog written by a newer Carryover than this understands is read, never rewritten (`read_only()`; `update_library` refuses).
//
//   {"version":2,"games":[{"id":"<uuid>","name":..,"storeAppId":"413150","slots":[{"key","label","include","exclude"}],
//                          "emulators":[{"emulatorId","shareWith","slots":[..]}],
//                          "devices":{"<device id>":{"deviceName","launchMode","paths":{"<slot>":"<path>"},
//                                                     "emulators":{"<emulator id>":{"paths":{..}}},"updatedAt"}},
//                          "createdAt","updatedAt"}],
//    "emulators":[{"id","name","platforms":[..],"devices":{"<device id>":{"updatedAt"}},"createdAt","updatedAt"}],
//    "devices":{"<device id>":{"name","platform","updatedAt","forgottenAt"}}}
//
// Merging, as Carryover does it: a game's shared settings come from the copy with the newer game-level `updatedAt`; each device's entry is merged by
// its own `updatedAt`. So a change to this device's own entry must not touch the game's `updatedAt` (it would let this copy's older shared settings win),
// and a change to the shared settings (a new emulator profile) must.
//
// A device that keeps the game's save in another form (a Switch, whose Stardew files are zlib streams where the PC's are plain XML) is a device of the
// game's own entry like any other: it sets its path for the game's slot, the cloud folder is the game's (`games/<game id>/`), and the conversion happens
// on the device (see Slot::to_cloud in carryover.hpp). So the Switch and the PC share one save and one cloud copy.
#pragma once
#include "gss/carryover.hpp"
#include "gss/json.hpp"
#include "gss/launch.hpp"

#include <functional>
#include <map>
#include <string>
#include <vector>

namespace gss::carryover
{
    constexpr int LIBRARY_VERSION_KNOWN = 3;
    /// What a player is told when a change to the shared library is refused because a newer Carryover wrote it.
    constexpr const char *NEWER_LIBRARY_MESSAGE = "The shared library was written by a newer Carryover than this one understands, so it is read but not changed. Update this device.";

    struct SlotInfo
    {
        std::string key;
        std::string label;
        std::vector<std::string> include, exclude;
    };

    struct ProfileInfo
    {
        std::string emulator_id;
        std::string share_with;   // another profile of the game whose cloud save this one uses ("" = its own)
        std::vector<SlotInfo> slots;
    };

    /// Where another device keeps a game's saves.
    struct Elsewhere
    {
        std::string device;   // its name
        std::string path;     // the folder as it was recorded there (may hold tokens such as {home}, or "nxsave:<title>")
    };

    struct GameInfo
    {
        std::string id;
        std::string name;
        std::string store_app_id;
        std::string cover;                    // the picture's file name in the cloud's covers/ folder, "" if none was chosen
        bool deleted{};
        std::vector<SlotInfo> slots;          // the game's own (native) save slots
        std::vector<ProfileInfo> profiles;    // one per emulator
    };

    /// The device a profile is registered for.
    struct DeviceRef
    {
        std::string id;
        std::string name;
        std::string platform;   // what Carryover calls the OS ("windows", "linux", "darwin", "android"); "" when it is none of those
    };

    struct EmulatorInfo
    {
        std::string id;
        std::string name;
        std::string preset;
        std::vector<std::string> platforms;
    };

    /// Which cloud folder a device's save goes to. PcCompatible: the game's own folder, shared with the PC (the device converts if its form differs).
    /// Emulation: the folder of an emulator profile, the save as that emulator (or the console) keeps it.
    enum class Group { PcCompatible, Emulation };

    /// The emulator (or console) a profile stands for. Devices that name the same one end up in the same folder, so the id is derived from the name.
    struct EmulatorSpec
    {
        std::string name;                    // "Nintendo Switch (console)", "RetroArch mGBA", ...
        std::string preset;                  // Carryover's own kind of emulator, when this is one of theirs ("" for ours)
        std::vector<std::string> platforms;  // the platforms that can run it (empty: any); a console's own, so that others are not asked to set it up
    };

    std::string emulator_id_for(const std::string &name);

    /// A device the library knows: one with settings in a game or an emulator, or one that registered itself (Carryover's Devices page lists these).
    struct DeviceSummary
    {
        std::string id;
        std::string name;        // the registered name, else the name its newest game settings carry; "" when neither is known
        std::string platform;    // what its Carryover runs on ("windows", "linux", "darwin", "android"); "" if unknown
        double last_seen{0};     // the newest change to its settings or its record, in seconds since the epoch (0: none)
        int games{0};            // games set up on it (not those in the trash)
        int emulators{0};        // emulators set up on it (not those in the trash)
    };

    /// How long a deleted game can be restored (Carryover's library.TrashRetention: 30 days). After that its settings are removed for good.
    constexpr double TRASH_SECONDS = 30.0 * 24 * 3600;

    /// A deleted game that can still be restored.
    struct TrashedGame
    {
        std::string id;
        std::string name;
        double deleted_at{0};    // seconds since the epoch
        double expires_at{0};    // when its settings are removed for good
        int emulators{0};        // how many emulator profiles it keeps
    };

    /// A cloud save folder (games/<key>) that no game in the library uses: the game was deleted for good, or the emulator was removed from it. Carryover's "Leftover cloud saves".
    struct Leftover
    {
        std::string key;             // the folder name: the game's id, or "<game id>.<emulator id>"
        std::string game_id, game_name;          // the name is "" when the library does not know the game
        std::string emulator_id, emulator_name;  // "" for the game's own saves
        std::vector<std::string> slots;
        int files{0};
        uint64_t bytes{0};
        double time{0};              // of the last sync, 0 if unknown
        int backups{0};
    };

    class Library
    {
        public:
            Library();
            /// Empty text is an empty library. False (with the reason) for text that is not a catalog. A catalog from a newer Carryover parses but is `read_only()`.
            static bool parse(const std::string &text, Library &out, std::string &error);
            std::string dump() const;
            /// True when a newer Carryover wrote it: look, never change or write it back.
            bool read_only() const { return m_read_only; }

            std::vector<GameInfo> games() const;   // not the trash
            /// The devices the library knows, most recently seen first; forgotten ones are left out (as Carryover's Devices page does).
            std::vector<DeviceSummary> devices() const;
            bool game(const std::string &id, GameInfo &out) const;
            /// By the store's app id when there is one, then by name (ignoring case and spacing). Games in the trash are not found.
            bool find_game(const std::string &storeAppId, const std::string &name, GameInfo &out) const;
            /// An emulator already in the library, by Carryover's preset first, then by name (ignoring case and spacing). Not the trash.
            bool find_emulator(const std::string &preset, const std::string &name, EmulatorInfo &out) const;
            /// An emulator by its id (what a game's profile names).
            bool emulator_by_id(const std::string &id, EmulatorInfo &out) const;
            /// The names of the devices that have the game's profile set up ("" = the game's own): the ones with a path for any of its slots.
            std::vector<std::string> setup_devices(const std::string &gameId, const std::string &emulatorId) const;
            /// The save folders the other devices have for the game (its own and any emulator's), by device name.
            std::vector<Elsewhere> folders_elsewhere(const std::string &gameId, const std::string &exceptDeviceId) const;
            /// The folders the other devices have for one slot of the game's own save ("" emulator) or of a profile, by device name.
            std::vector<Elsewhere> slot_folders(const std::string &gameId, const std::string &emulatorId, const std::string &slotKey, const std::string &exceptDeviceId) const;
            /// The slots of the game's own save ("" emulator) or of an emulator's profile (the other profile's, for one that shares its cloud save).
            std::vector<SlotInfo> slots_of(const std::string &gameId, const std::string &emulatorId) const;
            /// True if the device has any path for the game, in the game's own profile or any emulator's.
            bool set_up_on(const std::string &gameId, const std::string &deviceId) const;
            /// Where this device keeps a profile's slots ("" profile = the game's own).
            std::map<std::string, std::string> device_paths(const std::string &gameId, const std::string &deviceId, const std::string &emulatorId) const;
            /// How this device starts a game: the game's own settings (`game`; for an emulator profile only its rom) and, for an emulator profile, the emulator's command on
            /// this device (`emulator`). False if the game is not in the library. Other devices' entries are not looked at.
            bool launch_settings(const std::string &gameId, const std::string &deviceId, const std::string &emulatorId, LaunchConfig &game, LaunchConfig &emulator) const;
            /// The cloud folder name for a profile: the game id, "<game id>.<emulator id>", or the profile it shares with.
            std::string cloud_key(const std::string &gameId, const std::string &emulatorId) const;

            // ---- changes; each returns whether anything changed, and false with `error` set when it cannot be done ----
            bool register_device(const DeviceRef &device, const std::string &now, std::string &error);
            /// A new game; returns its id (a UUID).
            std::string add_game(const std::string &name, const std::string &storeAppId, const std::string &seed, const std::string &now, std::string &error);
            /// A native save slot for the game, if it has none of that name. Changes the game's shared settings (so also its `updatedAt`) only if it adds one.
            bool ensure_native_slot(const std::string &gameId, const SlotInfo &slot, const std::string &now, std::string &error);
            // The save locations (slots) of a game's own save ("" emulator) or of an emulator's profile; a profile that shares another's cloud save uses the other's slots.
            /// Changes a slot's label and filters, which every device uses (the Saves card of Carryover's editor). The key never changes. True if anything did; then the
            /// game's shared settings are newer (`updatedAt`), so the change wins the merge.
            bool edit_slot(const std::string &gameId, const std::string &emulatorId, const std::string &key, const std::string &label, const std::vector<std::string> &include,
                           const std::vector<std::string> &exclude, const std::string &now, std::string &error);
            /// Removes a slot, and this device's folder for it. The game keeps at least one. Other devices' folders for the key and the slot's cloud saves are left alone (a
            /// Carryover editor does the same): the cloud saves show as a leftover if nothing uses them.
            bool remove_slot(const std::string &gameId, const std::string &emulatorId, const std::string &key, const DeviceRef &device, const std::string &now, std::string &error);
            /// Adds a slot named `label` (its key is the label as a file-safe word, made unique) with this device's folder for it. `key` says which key it got.
            bool add_slot(const std::string &gameId, const std::string &emulatorId, const std::string &label, const DeviceRef &device, const std::string &path, const std::string &now,
                          std::string &key, std::string &error);
            /// This device's folder for one slot ("" removes it), leaving its other slots' folders as they are. Touches only this device's entry.
            bool set_slot_path(const std::string &gameId, const DeviceRef &device, const std::string &emulatorId, const std::string &key, const std::string &path,
                               const std::string &now, std::string &error);
            /// Creates the emulator record if it is missing and puts this device in its list. An existing record's own name and platforms are left alone.
            bool ensure_emulator(const std::string &emulatorId, const EmulatorSpec &spec, const DeviceRef &device, const std::string &now, std::string &error);
            /// The game's profile for an emulator, with a slot if it has none. Changes the game's shared settings (so also its `updatedAt`) only if it adds something.
            bool ensure_profile(const std::string &gameId, const std::string &emulatorId, const SlotInfo &slot, const std::string &now, std::string &error);
            /// Takes this device's paths for a profile ("" = native) out of the game. Cloud folders and other devices are not touched.
            bool clear_device_paths(const std::string &gameId, const DeviceRef &device, const std::string &emulatorId, const std::string &now, std::string &error);
            /// This device's paths for a profile ("" = native). Touches only this device's entry in the game.
            bool set_device_paths(const std::string &gameId, const DeviceRef &device, const std::string &emulatorId, const std::map<std::string, std::string> &paths,
                                  const std::string &now, std::string &error);

            /// This device's launch settings. For the game itself ("" profile) `game` is everything; for an emulator profile `game.rom` goes on the game's device entry and
            /// `emulator` on the emulator's. Touches only this device's entries (their own `updatedAt`, never the game's or the emulator's).
            bool set_launch(const std::string &gameId, const DeviceRef &device, const std::string &emulatorId, const LaunchConfig &game, const LaunchConfig &emulator,
                            const std::string &now, std::string &error);

            // ---- the trash (a deletion is a tombstone that syncs to every device and keeps the game's settings for TRASH_SECONDS) ----
            /// The deleted games that can still be restored, newest deletion first.
            std::vector<TrashedGame> trash() const;
            /// Moves a game to the trash on every device. Deleting one that is already in the trash changes nothing.
            bool delete_game(const std::string &gameId, const std::string &now, std::string &error);
            /// Carryover's editor saving a new name. False with an empty `error` when it already has it.
            bool rename_game(const std::string &gameId, const std::string &name, const std::string &now, std::string &error);
            /// Takes a game out of the trash with its settings as they were. False, with `error`, for one whose settings are gone.
            bool restore_game(const std::string &gameId, const std::string &now, std::string &error);
            /// Links the game to a Steam app ("" unlinks it). False without an error if it is linked that way already.
            bool link_store(const std::string &gameId, const std::string &storeAppId, const std::string &now, std::string &error);
            /// Names the file in the cloud's covers/ folder that is the game's picture. False without an error if it is that one already.
            bool set_cover(const std::string &gameId, const std::string &file, const std::string &now, std::string &error);
            /// The picture files (covers and Steam artwork) the games name, in order; those in the trash too with `trashed`. Names that are not plain file names are left out.
            std::vector<std::string> images(bool trashed) const;
            /// Takes in another copy of the library, as Carryover's MergeCatalog does: of each game, emulator and device record the newer one counts, and of a game's
            /// settings per device the newer of each. False if the other one is from a newer Carryover.
            bool merge(const Library &other, std::string &error);
            /// Deletes a game for good, live or in the trash: only what identifies it stays. Its cloud saves are not touched.
            bool delete_game_forever(const std::string &gameId, const std::string &now, std::string &error);
            /// Removes the settings of the games that have been in the trash longer than TRASH_SECONDS. True if there was any.
            bool expire_trash(const std::string &now, std::string &error);

            // ---- devices ----
            /// True when the library knows the device: it has settings in a game or an emulator, or a record that is not forgotten.
            bool has_device(const std::string &id) const;
            /// The platform a device registered ("linux", "windows", "darwin", "android"), "" when it has no record or none was written.
            std::string device_platform(const std::string &id) const;
            /// Removes a device's settings from every game and emulator, on every device: its record is marked forgotten at `now`, and the settings it had then are dropped
            /// (and from any copy another client merges). Settings it writes later are kept, so a device forgotten by mistake comes back when it syncs. The catalog
            /// becomes version 3, which older Carryover clients refuse to rewrite. Cloud saves and backups are not touched.
            bool forget_device(const std::string &id, const std::string &now, std::string &error);
            /// Gives `to` the settings of `from` (an earlier install of this device): where only `from` has settings they move; where both have, the newer is kept (from's on a
            /// tie). The moved settings are stamped `now`. `from` is then forgotten (see forget_device).
            bool move_device(const std::string &from, const std::string &to, const std::string &now, std::string &error);

            // ---- cloud saves of games that are gone ----
            /// True when no game in the library uses the cloud folder `key`. The folders of a game in the trash are not leftovers: restoring the game needs them.
            bool is_leftover(const std::string &key) const;
            /// The cloud folders a game's saves are in: its own and one per emulator profile.
            std::vector<std::string> own_save_keys(const std::string &gameId) const;
            /// The names the library has for a folder's game and emulator, "" for what it does not know (a deleted-for-good game keeps its name).
            void names_for_key(const std::string &key, std::string &gameName, std::string &emulatorName) const;
            /// Puts a leftover folder back in the library: the game is made again under its old id (or taken out of the trash) with the slots found in the cloud, or the
            /// emulator's profile is added to the game again. This device gets an entry with no folder yet. An emulator that is gone cannot come back this way.
            bool restore_leftover(const std::string &key, const std::vector<SlotInfo> &slots, const DeviceRef &device, const std::string &now, std::string &gameId, std::string &error);

        private:
            static Json *slots_holder(Json &game, const std::string &emulatorId);
            /// Drops the settings of forgotten devices that are not newer than when the device was forgotten. True if there was any.
            bool prune_forgotten();
            void mark_forgotten(const std::string &id, const std::string &now);
            Json *game_node(const std::string &id);
            const Json *game_node(const std::string &id) const;
            Json m_doc;
            bool m_read_only{};
    };

    struct Registration
    {
        std::string game_id;
        std::string cloud_key;   // the Syncer's "game": the game's own cloud folder, shared with every device
        SlotInfo slot;           // the slot this device syncs, with the filters every device uses for it
        bool created{};          // the game was not in the library before
        Group group{Group::PcCompatible};
        std::string emulator_id; // for the emulation group: the profile
        /// The game's other slots, and this device's folder for each that has one: a game with several save locations syncs them all.
        std::vector<SlotInfo> others;
        std::map<std::string, std::string> other_paths;
        std::string name;        // what the library calls the game (it may have been renamed on another device)
        std::string store_app_id;   // the Steam app the library links it to ("" if none)
    };

    struct GameSpec
    {
        std::string name;
        std::string store_app_id;
        std::string save_path;        // what this device calls the save ("nxsave:0100E65002BB8000", "/mnt/SDCARD/Saves/GBA")
        std::string slot_key;         // "" = the game's only slot, or a new "saves"
        Group group{Group::Emulation};   // the safe default: a save that nothing says is PC-compatible is not put in the PC's folder
        EmulatorSpec emulator;        // for the emulation group
        std::vector<std::string> slot_include, slot_exclude;   // filters for a slot this registration creates (the recipe's); an existing slot keeps its own
        std::string game_id;          // the game in the library this device is joining, when the player picked it from the library: no matching by store id or name
    };

    /// Registers the game for this device in its group. With `move`, this device's entry in the other group is taken out (the cloud folders stay).
    bool register_game(Library &library, const DeviceRef &device, const GameSpec &spec, bool move, const std::string &now, Registration &out, std::string &error);

    /// Registers this device as one that has the game's save: the game (found by store id or name, else created), the slot (`slotKey`; empty means the
    /// game's only one, or a new "saves" if it has none; a game with several slots needs one named), and this device's path for it.
    /// `savePath` is whatever this device calls the save ("nxsave:0100E65002BB8000").
    bool register_native_game(Library &library, const DeviceRef &device, const std::string &gameName, const std::string &storeAppId,
                              const std::string &savePath, const std::string &slotKey, const std::string &now, Registration &out, std::string &error,
                              const std::vector<std::string> &slotInclude = {}, const std::vector<std::string> &slotExclude = {}, const std::string &gameId = "");

    /// Which group a location is in: what its recipe says; else a save that names an emulator (a ROM game) is an emulation save; a PC is PC-compatible by nature; the
    /// console's own save data (nxsave:) is a console save; and any other plain folder on a Switch or a handheld (a homebrew or PortMaster port) is PC-compatible.
    Group group_for(const Location &location);
    /// The emulator or console a location's saves belong to when it is in the emulation group and nothing names one ("" if it cannot be told).
    std::string default_emulator_name(const Location &location);

    struct BindRequest
    {
        DeviceRef device;
        GameSpec game;       // name, store id, this device's save path, group, emulator
        bool move{false};
        std::string now;     // the time now, as format_time gives it: it decides who wins a merge
    };

    /// Registers a game for this device in the cloud's library.json (found or created) and says which cloud folder, slot and filters to use.
    bool bind_game(Cloud &cloud, const BindRequest &request, Registration &out, std::string &error);

    /// The cloud folder the games' pictures are in, by the names the library gives.
    constexpr const char *COVERS_DIR = "covers";
    /// Whether a picture's name from the library is a plain file name (the library comes from the cloud).
    bool plain_file_name(const std::string &name);
    struct ImageStat { uint64_t size{}; double mtime{}; };
    /// Which pictures to upload and which to download, as Carryover's coverDelta: one that is missing on a side is copied there; when the two differ in size the newer counts.
    void cover_delta(const std::vector<std::string> &names, const std::map<std::string, ImageStat> &local, const std::map<std::string, ImageStat> &cloud,
                     std::vector<std::string> &up, std::vector<std::string> &down);

    /// A folder name that is safe to address as games/<key>.
    bool valid_save_key(const std::string &key);
    /// Every cloud folder a game's saves are in: its own, one per emulator profile, and any other games/<id>.<emulator> folder found by listing (an emulator that was
    /// removed from the game earlier). False, with the reason, when the cloud cannot be listed.
    bool save_keys_of(Cloud &cloud, const Library &library, const std::string &gameId, std::vector<std::string> &keys, std::string &error);
    /// Deletes the cloud folders (saves, backups, lock). False, with the reason, at the first one that cannot be removed; it can be repeated.
    bool purge_saves(Cloud &cloud, const std::vector<std::string> &keys, std::string &error);
    /// The cloud save folders no game uses, newest sync first.
    bool list_leftovers(Cloud &cloud, const Library &library, std::vector<Leftover> &out, std::string &error);
    /// Restore a leftover (see Library::restore_leftover): checks the folder is still there and reads its slots first. For use inside update_library.
    bool restore_leftover_saves(Cloud &cloud, Library &library, const DeviceRef &device, const std::string &key, const std::string &now, std::string &gameId, std::string &error);

    /// Reads library.json from the cloud, lets `edit` change it, and writes it back only if it changed. If another device wrote in between, it starts again
    /// from what they wrote (a few times), so their change is kept.
    bool update_library(Cloud &cloud, const std::function<bool(Library &, std::string &error)> &edit, std::string &error);
    bool read_library(Cloud &cloud, Library &out, std::string &error);
} // namespace gss::carryover

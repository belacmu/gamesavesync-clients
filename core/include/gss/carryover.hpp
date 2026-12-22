// A spike: can this core speak the cloud layout of Carryover (github.com/akfaiz/carryover), so that a device running our code and a device
// running Carryover can share one cloud folder? It follows the layout Carryover documents (docs/architecture.md, "Cloud layout") and the
// behaviour its docs describe; the code is our own.
//
//   games/<id>/manifest.json                  {"revision","device","deviceName","time","files":{"<slot>/<path>":{"size","sha256","mtime"}}}
//   games/<id>/current/<slot>/<path>          the save files, one cloud file each (no bundle, no versions)
//   games/<id>/lock.json                      {"device","deviceName","since"}: "being played on <device>"
//   games/<id>/backups/<time>_<device>_<kind>.zip, games/<id>/pinned.json (names without ".zip")
//
// Their sync model is the same three-way comparison as ours (this device now, the cloud, what this device last synced), with one difference that
// matters here: the cloud holds exactly one copy. There are no versions to fall back on, so before the cloud copy is overwritten this adapter
// puts it in a backup zip, and a conflict's losing side is pinned so that it is never pruned.
//
// Not handled yet (see STATUS.md): library.json (which game is which, and where its slots are on each device), Carryover's rclone-style filters
// (slot include/exclude use our glob rules), and big files (a pull holds every changed file in memory).
#pragma once
#include "gss/adapters.hpp"
#include "gss/cloud.hpp"
#include "gss/recipe.hpp"

#include <atomic>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace gss::carryover
{
    struct FileInfo
    {
        uint64_t size{};
        std::string sha256;
        std::string mtime;   // RFC 3339, kept as text (Carryover writes UTC with milliseconds)
        uint64_t stored{};   // the size of the cloud object when the folder is compressed ("storedSize"), 0 otherwise. size and sha256 are always of the uncompressed file
    };
    using Files = std::map<std::string, FileInfo>;   // key "<slot>/<path>"

    struct Manifest
    {
        std::string revision;      // opaque: Carryover writes a random UUID on every push
        std::string device;        // the pushing device's id
        std::string device_name;
        std::string time;          // RFC 3339
        int format{};              // how current/ holds the files: 0 as they are, 1 each one zstd-compressed as "<name>.zst" (Carryover 0.8). A newer format is refused
        Files files;
    };

    struct Lock
    {
        std::string device, device_name, since;
    };

    /// Parses a manifest. False if it is not valid JSON, has no "files" object, or names a file that could escape its folder.
    bool parse_manifest(const std::string &text, Manifest &out);
    std::string write_manifest(const Manifest &manifest);
    bool parse_lock(const std::string &text, Lock &out);
    std::string write_lock(const Lock &lock);

    /// Same file set by size and SHA-256 (times and revisions are ignored). Null counts as empty.
    bool same_files(const Manifest *a, const Manifest *b);

    enum class Action { None, Push, Pull, Conflict };
    /// This device now, the cloud (null if it has nothing) and this device's last synced manifest (null if never synced).
    Action decide(const Manifest &local, const Manifest *remote, const Manifest *last);

    /// A UUID-shaped id (version 4 layout) made from a seed: the same seed always gives the same id. Callers put something unique in the seed.
    std::string uuid_from(const std::string &seed);

    /// "2026-11-10T07:01:53.123Z" (UTC); `millis` = false drops the fraction.
    std::string format_time(double epochSeconds, bool millis = true);
    /// Seconds since the epoch from an RFC 3339 time (any fraction, "Z" or +hh:mm); -1 if it is not one.
    double parse_time(const std::string &text);

    /// The names Carryover gives things in the cloud.
    std::string game_dir(const std::string &game);
    std::string backup_name(double epochSeconds, const std::string &deviceName, const std::string &kind);

    /// A zip archive with every entry stored (no compression), the form Carryover's backups have. Names use '/'.
    std::string make_zip(const std::vector<std::pair<std::string, std::string>> &entries, double modified);

    /// rclone's filter globs, which is what Carryover's slots use: `*` stops at '/', `**` does not, `?`, `[a-z]`, `{a,b}`; a pattern without a leading '/'
    /// matches at any depth; a trailing '/' means folders (so it never matches a file).
    bool rclone_glob_match(const std::string &pattern, const std::string &path);
    /// A file is kept unless an exclude rule matches it, and (when there are include rules) only if one of them does.
    bool filter_allows(const std::vector<std::string> &include, const std::vector<std::string> &exclude, const std::string &path);

    struct Slot
    {
        std::string key;                      // the name Carryover gives this save location in the cloud ("saves")
        std::string root;                     // the folder on this device (a FileAccess root)
        std::vector<std::string> include;     // empty = everything; rclone filter globs, the same on every device
        std::vector<std::string> exclude;
        /// This device's own filters (the recipe location's, in our glob rules), applied on top of the slot's: a file must pass both. They keep a settings file the recipe
        /// leaves out of the sync out of it in this layout too, exactly as in our own layout, and never change what other devices see.
        std::vector<std::string> device_include, device_exclude;
        /// Conversion at the edge, for a device whose save is not in the form the cloud has (a Switch's zlib files, where Carryover's PC devices keep
        /// plain XML). The cloud always holds the PC form: `to_cloud` is applied to this device's files when they are read, `from_cloud` to the cloud's
        /// files before they are written here. Hashes and sizes in the manifest are of the cloud form. Both need a codec on the Syncer.
        const Transform *to_cloud{};
        const Transform *from_cloud{};
    };

    struct Device
    {
        std::string id;
        std::string name;
    };

    struct Plan
    {
        Action action{Action::None};
        Manifest local;
        bool has_remote{};
        Manifest remote;           // the cloud's manifest cut down to this device's slots (what the decision and the transfers work from)
        Manifest remote_all;       // the whole of it, for backups
        bool has_last{};
        Manifest last;
        bool locked_elsewhere{};   // another device's lock is on the game (and not stale)
        Lock lock;
        std::string summary;
        std::string signature;     // of this device's files as they are on disk (paths, sizes, times): changes whenever a file is added, removed, resized or touched
    };

    /// A cheap look (one small cloud read, one folder listing, no file contents) at whether anything needs a real sync.
    struct Probe
    {
        bool first{false};           // this device has never synced the game
        bool local_changed{false};   // files were added, removed, resized or touched since the last sync
        bool cloud_changed{false};   // the cloud's manifest is not the one this device last synced
        bool needs_sync() const { return first || local_changed || cloud_changed; }
    };

    // DeleteCloud is "keep this device's saves" when the device has none left, chosen by the player in a conflict: the cloud's saves are backed up and deleted, and the
    // other devices delete theirs at their next sync (Carryover's "Delete the cloud saves"). KeepLocal never does this, so nothing else can empty the cloud by accident.
    enum class Resolution { Auto, KeepLocal, KeepCloud, DeleteCloud };

    struct Outcome
    {
        bool ok{true};
        bool changed_local{};
        bool changed_cloud{};
        std::string message;
        std::string timing;   // where the time went, for the log: "backup 11.2 s, upload 14.0 s"
        bool cancelled{};     // stopped by the player (see Syncer::set_cancel); last, so that the positional initializers above stay right
    };

    class Syncer
    {
        public:
            /// `stateRoot` is a FileAccess root for this device's own records (the last synced manifest, safety copies).
            Syncer(Cloud &cloud, FileAccess &files, Clock &clock, Device device, std::string stateRoot, int keep = 5, Codec *codec = nullptr);
            /// How many copies of this device's saves are kept on it per game before a download replaces them (0: as the backup count, or 5).
            void set_safety_copies(int count) { m_safety = count; }
            /// Carryover's "Cancel sync" / "Cancel upload": set the flag from another thread and apply() stops at the next piece of a file. An upload stopped this way leaves
            /// the cloud's manifest as it was (files already transferred are kept, the next sync continues); a download stopped before its files are all checked changes
            /// nothing on the device. Once the last step has begun it is finished.
            void set_cancel(std::shared_ptr<std::atomic<bool>> flag) { m_cancel = std::move(flag); }
            bool cancelled() const { return m_cancel && m_cancel->load(); }

            bool plan(const std::string &game, const std::vector<Slot> &slots, Plan &out, std::string &error);
            /// Reads the cloud's small manifest.json and lists the folders. False if the cloud cannot be reached.
            bool probe(const std::string &game, const std::vector<Slot> &slots, Probe &out, std::string &error);
            /// Folder listing only, no network: has anything changed since the last sync? Also gives the signature seen.
            bool local_changed(const std::string &game, const std::vector<Slot> &slots, bool &changed, std::string &signature, std::string &error);
            /// The revision this device last synced ("" if never).
            std::string last_revision(const std::string &game);
            Outcome apply(const std::string &game, const std::vector<Slot> &slots, const Plan &plan, Resolution resolution = Resolution::Auto);

            /// "Being played on <device>" locks (honoured for 12 hours, like Carryover).
            bool acquire_lock(const std::string &game);
            bool release_lock(const std::string &game);
            /// True, with the lock, if another device's (not stale) lock is on the game. Reads one small file; no listing.
            bool lock_elsewhere(const std::string &game, Lock &out);

            /// Backups in the cloud, oldest first (names without ".zip"), and which are pinned.
            std::vector<std::string> backups(const std::string &game, std::vector<std::string> *pinned = nullptr);

            /// The cloud's backups of a game and this device's own safety copies, newest first, with what their names say: when, which device, and why ("cloud": taken before
            /// an upload replaced the cloud's copy; "conflict": the same, with cloud backups off; "local": before a download replaced a device's own; "manual": asked
            /// for; "safety": a copy kept on this device, made before a download while cloud backups are off).
            struct BackupInfo
            {
                std::string name;
                double time{0};
                std::string device;
                std::string kind;
                bool pinned{false};
                bool on_device{false};   // a safety copy: on this device only, not in the cloud
            };
            std::vector<BackupInfo> list_backups(const std::string &game);

            /// Puts a backup (or a safety copy) back as the game's saves, for every device: it is checked whole first (nothing changes if it is damaged), this device's saves
            /// are backed up to the cloud (also with backups off), the cloud's too if Carryover would (backups on, or it holds saves this device never had), then the
            /// cloud's saves are replaced by the backup's (for the slots given, within their filters), a new manifest is written and this device's files are made to match.
            Outcome restore_backup(const std::string &game, const std::vector<Slot> &slots, const std::string &name);

            /// Carryover's "Back up now": this device's saves, in the cloud's form, as a pinned backup of kind "manual". Never touches the cloud's saves or this device's.
            Outcome back_up_now(const std::string &game, const std::vector<Slot> &slots);
            /// Pins a backup (the pruning never deletes it) or lets it go. Nothing else changes.
            bool set_pinned(const std::string &game, const std::string &name, bool pinned, std::string &error);
            /// Deletes a backup for every device (and its pin), or a safety copy on this device.
            bool delete_backup(const std::string &game, const std::string &name, std::string &error);

        private:
            std::shared_ptr<std::atomic<bool>> m_cancel;
            /// `overUnseen`: the cloud's saves being replaced were never on this device, so they are backed up even with backups off.
            Outcome push(const std::string &game, const std::vector<Slot> &slots, const Plan &plan, bool overUnseen);
            /// `keepCopy`: first keep what is about to be replaced (a backup in the cloud, or a safety copy here with backups off).
            Outcome pull(const std::string &game, const std::vector<Slot> &slots, const Plan &plan, bool keepCopy);
            /// This device's saves as a backup of the given kind ("local": a download is about to replace them; "manual": asked for), in the cloud's form; `name` gets its name.
            bool back_up_local(const std::string &game, const std::vector<Slot> &slots, const Manifest &local, const std::string &kind, std::string &name, std::string &error);
            bool back_up_cloud(const std::string &game, const Manifest &remote, const std::string &kind, std::string &error);
            bool write_saves_zip(std::unique_ptr<FileWriter> writer, const std::vector<Slot> &slots, const Manifest &saves, std::string &error);
            void prune_backups(const std::string &game);
            void prune_conflicts(const std::string &game);
            /// This device's safety copies of a game, oldest first (names without ".zip").
            std::vector<std::string> safety_names(const std::string &game);
            void prune_safety(const std::string &game);
            bool list_cloud_files(const std::string &dir, const std::string &prefix, std::vector<std::string> &out);
            std::string new_revision(const Manifest &manifest);
            bool save_state(const std::string &game, const Manifest &manifest, const std::string &signature);
            bool load_state(const std::string &game, Manifest &manifest, std::string &signature);
            Outcome fail(const std::string &message) const { return Outcome{false, false, false, message}; }

            Cloud &m_cloud;
            FileAccess &m_files;
            Clock &m_clock;
            Device m_device;
            std::string m_state;
            int m_keep;
            int m_safety{0};
            Codec *m_codec;
            int m_counter{0};
            std::string m_protectBackup;   // a backup that must not be pruned while it is being restored from
    };
} // namespace gss::carryover

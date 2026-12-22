// The sync engine. Pure rules: it decides, then carries the decision out through the adapters.
//
// Usage from a shell:
//   Plan plan; engine.plan(target, plan, error);
//   if (plan.action == Action::Conflict) { ask the user -> Resolution }
//   Outcome outcome = engine.execute(target, plan, resolution);
#pragma once
#include "gss/adapters.hpp"
#include "gss/carryover.hpp"
#include "gss/cloud.hpp"
#include "gss/layout.hpp"
#include "gss/summary.hpp"
#include "gss/recipe.hpp"
#include "gss/snapshot.hpp"

#include <atomic>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace gss
{
    struct Adapters
    {
        FileAccess *files{};
        Cloud *cloud{};
        Ui *ui{};         // optional
        Clock *clock{};
        Codec *codec{};   // optional: only recipes with conversion steps need it
    };

    struct Settings
    {
        std::string device{"device"};  // shown in version names and prompts
        int keep{5};                   // versions kept per device, also local backups
        int safety_copies{0};          // in Carryover's layout: how many copies of this device's saves are kept on it before a download replaces them (Carryover 0.8.2's setting, 1 to 100). 0: as `keep`, or 5
        std::string device_id;         // stable id of this device in a shared Carryover library ("" if not used)
    };

    /// A game that is kept in Carryover's cloud layout (see carryover.hpp) instead of our own: which cloud folder, which slot and filters, and which group.
    struct CarryoverBinding
    {
        std::string key;                         // games/<key>: the game's own folder, or "<game id>.<emulator id>" for an emulation save
        std::string slot{"saves"};
        std::vector<std::string> include, exclude;   // the slot's filters, the same on every device
        std::string group;                       // "pc" (shared with the PC, converted here if the form differs) or "emulation"
        /// The game's other save locations that this device has a folder for: they sync with the one above, each to its own place in the cloud folder.
        struct Extra
        {
            std::string slot, root;
            std::vector<std::string> include, exclude;
        };
        std::vector<Extra> more;
    };

    /// A game as this device sees it: the recipe, the location chosen for this device, and the resolved save root.
    struct GameTarget
    {
        const Recipe *recipe{};
        const Location *location{};
        std::string root;
        const CarryoverBinding *carryover{};   // set: this game is kept in Carryover's layout
    };

    enum class Action
    {
        NothingHere,  // no local saves and nothing in the cloud
        InSync,
        Upload,       // this device changed (or the cloud is empty)
        Download,     // the cloud has something newer, this device did not change
        Conflict      // both sides changed since this device's last sync: ask the user
    };

    struct Plan
    {
        Action action{Action::NothingHere};
        Snapshot local;
        bool has_latest{};
        Pointer latest;
        std::string base_local;  // fingerprint of the files this device held after its last sync, "" if never synced
        std::string base_cloud;  // fingerprint of the cloud version that sync was based on
        std::string summary;  // one human sentence, for previews and prompts
        Summary local_summary;  // how far the saves on this device have got (empty if the recipe has no summary)
        std::shared_ptr<carryover::Plan> carryover;   // set for a game kept in Carryover's layout: what execute() works from
    };

    /// Which save becomes the active one when both sides changed. The other is always kept in the cloud.
    enum class Resolution { LocalActive, CloudActive, Skip, DeleteCloud };   // DeleteCloud: see carryover::Resolution (the shared layout only)

    struct Outcome
    {
        bool ok{true};
        bool changed_local{};
        bool changed_cloud{};
        std::string message;
        std::string version;  // the version written or applied, if any
        std::string timing;   // where the time went, for the log ("backup 11.2 s, upload 14.0 s"); empty when not measured
        bool cancelled{};     // stopped by the player (see Sync::set_cancel)
    };

    struct VersionInfo
    {
        std::string name;
        std::string device;
        double time{};
        int count{};
        bool active{};
        std::string kept_reason;  // non-empty if protected
        bool pinned{};            // Carryover's layout: pinned, so the pruning never deletes it
        std::string summary;      // how far the game had got in this version ("Espresso, Winter, day 6, 32 h"), if the recipe can tell
        bool on_device{};         // Carryover's layout: a copy kept on this device while cloud backups are off; it cannot be pinned
    };

    /// A cheap look (no file contents are read) at whether anything needs a real sync.
    struct Probe
    {
        bool first{false};          // this device has never synced the game
        bool local_changed{false};  // files were added, removed, resized or touched since the last sync
        bool cloud_changed{false};  // the cloud's newest version is not the one this device last synced
        bool needs_sync() const { return first || local_changed || cloud_changed; }
    };

    class Sync
    {
        public:
            Sync(Adapters adapters, std::string configRoot, Settings settings);
            /// Lets the player stop a running execute() (carryover::Syncer::set_cancel; games in the shared layout only).
            void set_cancel(std::shared_ptr<std::atomic<bool>> flag);

            bool plan(const GameTarget &target, Plan &out, std::string &error);
            /// Reads the folder listing and the cloud's tiny latest.json only. False if the cloud cannot be reached.
            bool probe(const GameTarget &target, Probe &out, std::string &error);
            /// Folder listing only, no network: has anything in scope changed since the last sync? Also returns the signature seen.
            bool local_changed(const GameTarget &target, bool &changed, std::string &signature, std::string &error);
            Outcome execute(const GameTarget &target, const Plan &plan, Resolution resolution = Resolution::Skip);

            bool versions(const std::string &game, std::vector<VersionInfo> &out);
            /// Versions of a game kept in Carryover's layout are its backups in the cloud (made whenever a sync was about to replace a save, or on request), oldest first. For a game in our
            /// own layout this is the same list as versions(game).
            bool versions(const GameTarget &target, std::vector<VersionInfo> &out);
            /// Emergency path: put an old version into this device and make it the active save everywhere.
            Outcome restore(const GameTarget &target, const std::string &version);
            /// Carryover's layout only (anything else says so): "Back up now" (this device's saves, as a pinned backup), pin or unpin a backup, delete one for every device.
            Outcome back_up_now(const GameTarget &target);
            bool set_backup_pinned(const GameTarget &target, const std::string &name, bool pinned, std::string &error);
            bool delete_backup(const GameTarget &target, const std::string &name, std::string &error);

            /// "Being played on this device" (Carryover's lock.json, honoured by every device for 12 hours): taken when a play session starts, released when it ends. A game
            /// kept in our own layout has no such lock: both return true and do nothing. Release only removes this device's own lock.
            bool acquire_play_lock(const GameTarget &target);
            bool release_play_lock(const GameTarget &target);
            /// True, with that device's name ("" if it has none), if another device holds a current "being played" lock on the game (Carryover's layout only).
            bool play_lock_elsewhere(const GameTarget &target, std::string &deviceName);

            /// The fingerprint of the files this device held after its last sync of a game ("" if never).
            std::string last_synced(const std::string &game);

        private:
            std::shared_ptr<std::atomic<bool>> m_cancel;
            Outcome push(const GameTarget &target, const Snapshot &local, bool movePointer, const std::string &protectReason);
            Outcome apply(const GameTarget &target, const Manifest &manifest, const Snapshot &local);
            /// The fixed-memory version of apply() for bundled versions (see stream.hpp).
            Outcome apply_streaming(const GameTarget &target, const Manifest &manifest, const Snapshot &local, const Transform *transform);
            void prune(const std::string &game, const std::string &current);
            void say(Level level, const std::string &text);
            bool backup_local(const GameTarget &target, const Snapshot &local, const std::string &stamp);
            /// Backs the local saves up and leaves a marker, so an interrupted download (a crash, a power cut) is undone, never left half done.
            bool begin_apply(const GameTarget &target, const Snapshot &local);
            void end_apply(const std::string &game);
            /// Puts the saves back as they were before the interrupted or failed download. False if that could not be done.
            bool rollback(const GameTarget &target, const std::string &stamp);
            /// If an earlier download was interrupted, undoes it. Called before every plan.
            void recover(const GameTarget &target);
            Outcome fail_apply(const GameTarget &target, const std::string &message);
            void set_synced(const std::string &game, const std::string &local, const std::string &cloud, const std::string &signature);
            std::string last_signature(const std::string &game);
            std::string last_cloud(const std::string &game);

            // ---- games kept in Carryover's layout (sync_carryover.cpp) ----
            carryover::Syncer &carryover_syncer();
            bool plan_carryover(const GameTarget &target, Plan &out, std::string &error);
            bool probe_carryover(const GameTarget &target, Probe &out, std::string &error);
            bool local_changed_carryover(const GameTarget &target, bool &changed, std::string &signature, std::string &error);
            Outcome execute_carryover(const GameTarget &target, const Plan &plan, Resolution resolution);
            Outcome restore_carryover(const GameTarget &target, const std::string &version);

            Adapters m_adapters;
            std::string m_configRoot;
            Settings m_settings;
            std::unique_ptr<carryover::Syncer> m_carryover;
            std::map<std::string, std::string> m_carryoverKeys;   // game id -> cloud key, for the calls that only get the id
    };
} // namespace gss

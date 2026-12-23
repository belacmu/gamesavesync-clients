// Sync for a game kept in Carryover's cloud layout: the same plan / probe / execute calls the apps already make, answered by carryover::Syncer.
// Plan and Outcome keep their shapes, so the screens and the background scheduler do not need to know which layout a game is in.
#include "gss/sync.hpp"

#include "gss/summary.hpp"
#include "gss/util.hpp"

#include <algorithm>

namespace gss
{
    namespace
    {
        // The Syncer needs a cloud even for calls that never use one (a folder listing); apps that only look at the local side pass none.
        class NullCloud : public Cloud
        {
            public:
                Result list(const std::string &, std::vector<CloudEntry> &) override { return Result::Error; }
                Result read(const std::string &, std::string &) override { return Result::Error; }
                bool write(const std::string &, const std::string &) override { return false; }
                bool remove(const std::string &) override { return false; }
        };

        // Lets go of every folder of the game when it is done with (a console save's cache), the main one and the other locations'.
        struct Release
        {
            FileAccess *files;
            std::vector<std::string> roots;
            Release(FileAccess *f, const GameTarget &target) : files(f)
            {
                roots.push_back(target.root);
                if (target.carryover) { for (const CarryoverBinding::Extra &extra : target.carryover->more) { roots.push_back(extra.root); } }
            }
            ~Release() { if (files) { for (const std::string &root : roots) { files->release(root); } } }
        };

        bool is_pc(const std::string &platform) { return platform == "mac" || platform == "windows" || platform == "linux"; }

        /// This device's slot for the game: its folder, the filters every device uses, and the conversion between this device's form and the cloud's.
        carryover::Slot slot_of(const GameTarget &target)
        {
            const CarryoverBinding &binding = *target.carryover;
            carryover::Slot slot;
            slot.key = binding.slot; slot.root = target.root; slot.include = binding.include; slot.exclude = binding.exclude;
            slot.device_include = target.location->include;   // the recipe's own filters hold in this layout as in ours
            slot.device_exclude = target.location->exclude;
            // The cloud holds the PC form. A PC keeps its saves in it already. Any other device converts: the transform that leads from its location to a PC
            // location is the way up, and the one back is the way down.
            if (binding.group == "pc" && !is_pc(target.location->platform))
            {
                for (const Transform &transform : target.recipe->transforms)
                {
                    if (std::find(transform.from.begin(), transform.from.end(), target.location->id) == transform.from.end()) { continue; }
                    const Location *destination = target.recipe->find_location(transform.to.front());
                    if (!destination || !is_pc(destination->platform)) { continue; }
                    slot.to_cloud   = &transform;
                    slot.from_cloud = target.recipe->find_transform(destination->id, target.location->id);
                    break;
                }
            }
            return slot;
        }

        /// Every save location of the game that this device syncs: the main one first, then the others.
        std::vector<carryover::Slot> slots_of(const GameTarget &target)
        {
            std::vector<carryover::Slot> slots{slot_of(target)};
            for (const CarryoverBinding::Extra &extra : target.carryover->more)
            {
                carryover::Slot slot;
                slot.key = extra.slot; slot.root = extra.root; slot.include = extra.include; slot.exclude = extra.exclude;
                slots.push_back(slot);
            }
            return slots;
        }

        // A file as the screens name it: relative to the folder when the game has one location, "location/file" when it has several (two folders can hold the same name).
        std::string rel_of(const std::vector<carryover::Slot> &slots, const std::string &key) { return slots.size() == 1 ? key.substr(slots[0].key.size() + 1) : key; }
    } // namespace

    carryover::Syncer &Sync::carryover_syncer()
    {
        if (!m_carryover)
        {
            static NullCloud none;
            const std::string id = m_settings.device_id.empty() ? carryover::uuid_from("GameSaveSync device|" + m_settings.device) : m_settings.device_id;
            m_carryover = std::make_unique<carryover::Syncer>(m_adapters.cloud ? *m_adapters.cloud : static_cast<Cloud &>(none), *m_adapters.files, *m_adapters.clock,
                                                              carryover::Device{id, m_settings.device}, m_configRoot, m_settings.keep, m_adapters.codec);
            m_carryover->set_safety_copies(m_settings.safety_copies);
            m_carryover->set_cancel(m_cancel);
        }
        return *m_carryover;
    }

    void Sync::set_cancel(std::shared_ptr<std::atomic<bool>> flag)
    {
        m_cancel = std::move(flag);
        if (m_carryover) { m_carryover->set_cancel(m_cancel); }
    }

    bool Sync::plan_carryover(const GameTarget &target, Plan &out, std::string &error)
    {
        const Release releaseWhenDone{m_adapters.files, target};
        const std::string &key = target.carryover->key;
        m_carryoverKeys[target.recipe->id] = key;
        const std::vector<carryover::Slot> slots = slots_of(target);
        carryover::Plan cp;
        if (!carryover_syncer().plan(key, slots, cp, error)) { return false; }

        Plan plan;
        plan.carryover = std::make_shared<carryover::Plan>(cp);
        plan.summary   = cp.summary;
        for (const auto &[file, info] : cp.local.files)
        {
            plan.local.files[rel_of(slots, file)] = info.sha256;
            plan.local.total_bytes += info.size;
            plan.local.newest_mtime = std::max<int64_t>(plan.local.newest_mtime, static_cast<int64_t>(carryover::parse_time(info.mtime)));
        }
        plan.local.signature = cp.signature;

        plan.has_latest = cp.has_remote;
        if (cp.has_remote)
        {
            Snapshot remote;
            for (const auto &[file, info] : cp.remote.files) 
            {
                remote.files[rel_of(slots, file)] = info.sha256;
                plan.latest.bytes += info.size;
                if (cp.remote.format == 1) { plan.latest.stored += info.stored ? info.stored : info.size; }
            }
            plan.latest.version = cp.remote.revision;
            plan.latest.device  = cp.remote.device_name.empty() ? cp.remote.device : cp.remote.device_name;
            plan.latest.tree    = remote.fingerprint();
            plan.latest.time    = carryover::parse_time(cp.remote.time);
            plan.latest.count   = static_cast<int>(cp.remote.files.size());
        }
        switch (cp.action)
        {
            case carryover::Action::None:     plan.action = (!cp.has_remote && cp.local.files.empty()) ? Action::NothingHere : Action::InSync; break;
            case carryover::Action::Push:     plan.action = Action::Upload; break;
            case carryover::Action::Pull:     plan.action = Action::Download; break;
            case carryover::Action::Conflict: plan.action = Action::Conflict; break;
        }
        if (plan.action == Action::NothingHere) { plan.summary = "There are no saves here and none in the cloud yet."; }
        if (!plan.local.files.empty())
        {
            std::vector<std::string> paths;
            const std::string own = slots.size() == 1 ? std::string() : slots[0].key + "/";   // the recipe's summary reads the main folder
            for (const auto &[path, hash] : plan.local.files) { if (own.empty()) { paths.push_back(path); } else if (path.compare(0, own.size(), own) == 0) { paths.push_back(path.substr(own.size())); } }
            plan.local_summary = summarize_files(target.recipe->summary, *m_adapters.files, target.root, paths);
        }
        out = std::move(plan);
        return true;
    }

    bool Sync::acquire_play_lock(const GameTarget &target)
    {
        if (!target.carryover) { return true; }
        return carryover_syncer().acquire_lock(target.carryover->key);
    }

    bool Sync::play_lock_elsewhere(const GameTarget &target, std::string &deviceName)
    {
        if (!target.carryover) { return false; }
        carryover::Lock lock;
        if (!carryover_syncer().lock_elsewhere(target.carryover->key, lock)) { return false; }
        deviceName = lock.device_name;
        return true;
    }

    bool Sync::release_play_lock(const GameTarget &target)
    {
        if (!target.carryover) { return true; }
        return carryover_syncer().release_lock(target.carryover->key);
    }

    bool Sync::probe_carryover(const GameTarget &target, Probe &out, std::string &error)
    {
        const Release releaseWhenDone{m_adapters.files, target};
        m_carryoverKeys[target.recipe->id] = target.carryover->key;
        carryover::Probe probe;
        if (!carryover_syncer().probe(target.carryover->key, slots_of(target), probe, error)) { return false; }
        out = Probe{probe.first, probe.local_changed, probe.cloud_changed};
        return true;
    }

    bool Sync::local_changed_carryover(const GameTarget &target, bool &changed, std::string &signature, std::string &error)
    {
        const Release releaseWhenDone{m_adapters.files, target};
        m_carryoverKeys[target.recipe->id] = target.carryover->key;
        return carryover_syncer().local_changed(target.carryover->key, slots_of(target), changed, signature, error);
    }

    Outcome Sync::execute_carryover(const GameTarget &target, const Plan &plan, Resolution resolution)
    {
        const Release releaseWhenDone{m_adapters.files, target};
        if (!plan.carryover) { return Outcome{false, false, false, "this plan was not made for a Carryover game", {}}; }
        carryover::Resolution how = carryover::Resolution::Auto;
        if (resolution == Resolution::LocalActive) { how = carryover::Resolution::KeepLocal; }
        else if (resolution == Resolution::CloudActive) { how = carryover::Resolution::KeepCloud; }
        else if (resolution == Resolution::DeleteCloud) { how = carryover::Resolution::DeleteCloud; }
        const carryover::Outcome outcome = carryover_syncer().apply(target.carryover->key, slots_of(target), *plan.carryover, how);
        return Outcome{outcome.ok, outcome.changed_local, outcome.changed_cloud, outcome.message, {}, outcome.timing, outcome.cancelled};
    }

    bool Sync::versions(const GameTarget &target, std::vector<VersionInfo> &out)
    {
        if (!target.carryover) { return versions(target.recipe->id, out); }
        out.clear();
        const std::vector<carryover::Syncer::BackupInfo> backups = carryover_syncer().list_backups(target.carryover->key);
        for (auto it = backups.rbegin(); it != backups.rend(); ++it)   // oldest first, like the versions of our own layout
        {
            VersionInfo info;
            info.name   = it->name;
            info.device = it->device;
            std::replace(info.device.begin(), info.device.end(), '_', ' ');   // the name's underscores stand for spaces
            info.time   = it->time;
            info.on_device = it->on_device;
            if (it->on_device) { info.summary = info.device + "'s saves (copy kept on this device)"; }
            else if (it->kind == "cloud" || it->kind == "conflict") { info.summary = "What Drive had, before an upload replaced it"; }
            else if (it->kind == "local") { info.summary = "What this device had, before a download or a restore replaced it"; }
            else if (it->kind == "manual") { info.summary = "A backup made on request"; }
            else { info.summary = "A backup"; }
            if (it->pinned) { info.kept_reason = "kept until you remove it"; info.pinned = true; }
            out.push_back(std::move(info));
        }
        return true;
    }

    Outcome Sync::back_up_now(const GameTarget &target)
    {
        if (!target.carryover) { return Outcome{false, false, false, "Backing up on request needs Carryover's layout."}; }
        const Release releaseWhenDone{m_adapters.files, target};
        m_carryoverKeys[target.recipe->id] = target.carryover->key;
        const carryover::Outcome outcome = carryover_syncer().back_up_now(target.carryover->key, slots_of(target));
        return Outcome{outcome.ok, outcome.changed_local, outcome.changed_cloud, outcome.message, {}, outcome.timing, outcome.cancelled};
    }

    bool Sync::set_backup_pinned(const GameTarget &target, const std::string &name, bool pinned, std::string &error)
    {
        if (!target.carryover) { error = "Pinning needs Carryover's layout."; return false; }
        return carryover_syncer().set_pinned(target.carryover->key, name, pinned, error);
    }

    bool Sync::delete_backup(const GameTarget &target, const std::string &name, std::string &error)
    {
        if (!target.carryover) { error = "Deleting a backup needs Carryover's layout."; return false; }
        return carryover_syncer().delete_backup(target.carryover->key, name, error);
    }

    Outcome Sync::restore_carryover(const GameTarget &target, const std::string &version)
    {
        const Release releaseWhenDone{m_adapters.files, target};
        m_carryoverKeys[target.recipe->id] = target.carryover->key;
        const carryover::Outcome outcome = carryover_syncer().restore_backup(target.carryover->key, slots_of(target), version);
        return Outcome{outcome.ok, outcome.changed_local, outcome.changed_cloud, outcome.message, {}, outcome.timing, outcome.cancelled};
    }
} // namespace gss

#include "gss/sync.hpp"

#include "gss/stream.hpp"

#include "gss/sha256.hpp"
#include "gss/transform.hpp"
#include "gss/util.hpp"

#include <algorithm>
#include <cstdio>
#include <set>

namespace gss
{
    namespace
    {
        Outcome failure(const std::string &message)
        {
            Outcome outcome;
            outcome.ok      = false;
            outcome.message = message;
            return outcome;
        }
    } // namespace

    Sync::Sync(Adapters adapters, std::string configRoot, Settings settings)
        : m_adapters(adapters),
          m_configRoot(std::move(configRoot)),
          m_settings(std::move(settings))
    {
    }

    void Sync::say(Level level, const std::string &text)
    {
        if (m_adapters.ui) { m_adapters.ui->message(level, text); }
    }

    // ---- this device's bookkeeping ---------------------------------------------------------------------------

    // State is {"synced": {game: {"local": fp, "cloud": fp}}}. Older state files held just one fingerprint per game,
    // which meant both were the same.
    std::string Sync::last_synced(const std::string &game)
    {
        if (m_carryoverKeys.count(game)) { return carryover_syncer().last_revision(m_carryoverKeys[game]); }
        std::string text;
        Json json;
        if (!m_adapters.files->read(m_configRoot, "state.json", text) || !Json::parse(text, json)) { return {}; }
        const Json &entry = json.get("synced").get(game);
        return entry.is_string() ? entry.str() : entry.get("local").str();
    }

    std::string Sync::last_cloud(const std::string &game)
    {
        std::string text;
        Json json;
        if (!m_adapters.files->read(m_configRoot, "state.json", text) || !Json::parse(text, json)) { return {}; }
        const Json &entry = json.get("synced").get(game);
        return entry.is_string() ? entry.str() : entry.get("cloud").str();
    }

    std::string Sync::last_signature(const std::string &game)
    {
        std::string text;
        Json json;
        if (!m_adapters.files->read(m_configRoot, "state.json", text) || !Json::parse(text, json)) { return {}; }
        return json.get("synced").get(game).get("sig").str();
    }

    void Sync::set_synced(const std::string &game, const std::string &local, const std::string &cloud, const std::string &signature)
    {
        std::string text;
        Json json = Json::object();
        if (m_adapters.files->read(m_configRoot, "state.json", text)) { Json::parse(text, json); }
        if (!json.is_object()) { json = Json::object(); }
        Json synced = json.get("synced").is_object() ? json.get("synced") : Json::object();
        Json entry  = Json::object();
        entry.set("local", local).set("cloud", cloud).set("sig", signature);
        synced.set(game, entry);
        json.set("synced", synced);
        m_adapters.files->write(m_configRoot, "state.json", json.dump(true));
    }

    namespace
    {
        // Tells the file adapter the root is not needed for now (a Switch save is unmounted so a game can open it).
        struct ReleaseRoot
        {
            FileAccess *files;
            std::string root;
            ~ReleaseRoot() { if (files) { files->release(root); } }
        };
    } // namespace

    bool Sync::probe(const GameTarget &target, Probe &out, std::string &error)
    {
        if (target.carryover) { return probe_carryover(target, out, error); }
        const ReleaseRoot releaseWhenDone{m_adapters.files, target.root};
        const std::string &game = target.recipe->id;
        out                     = Probe{};
        std::string signature;
        if (!local_signature(*m_adapters.files, target.root, target.location->include, target.location->exclude, signature, error)) { return false; }

        Pointer latest;
        const Result pointer = layout::read_pointer(*m_adapters.cloud, game, latest);
        if (pointer == Result::Error) { error = "the cloud's latest.json could not be read"; return false; }

        const std::string baseCloud = last_cloud(game);
        const std::string baseSig   = last_signature(game);
        out.first                   = last_synced(game).empty() && baseCloud.empty();
        out.local_changed           = baseSig.empty() ? !signature.empty() : signature != baseSig;
        out.cloud_changed           = pointer == Result::Ok ? latest.tree != baseCloud : !baseCloud.empty();
        return true;
    }

    bool Sync::local_changed(const GameTarget &target, bool &changed, std::string &signature, std::string &error)
    {
        if (target.carryover) { return local_changed_carryover(target, changed, signature, error); }
        const ReleaseRoot releaseWhenDone{m_adapters.files, target.root};
        if (!local_signature(*m_adapters.files, target.root, target.location->include, target.location->exclude, signature, error)) { return false; }
        const std::string base = last_signature(target.recipe->id);
        changed                = base.empty() ? !signature.empty() : signature != base;
        return true;
    }

    // ---- planning --------------------------------------------------------------------------------------------

    bool Sync::plan(const GameTarget &target, Plan &out, std::string &error)
    {
        if (target.carryover) { return plan_carryover(target, out, error); }
        const ReleaseRoot releaseWhenDone{m_adapters.files, target.root};
        recover(target);
        Plan plan;
        const std::string &game = target.recipe->id;
        if (!take_snapshot(*m_adapters.files, target.root, target.location->include, target.location->exclude, plan.local, error)) { return false; }

        const Result pointer = layout::read_pointer(*m_adapters.cloud, game, plan.latest);
        if (pointer == Result::Error) { error = "the cloud's latest.json could not be read"; return false; }
        plan.has_latest = pointer == Result::Ok;
        plan.base_local = last_synced(game);
        plan.base_cloud = last_cloud(game);

        // "Same" means: this device already holds the cloud's latest version, possibly in its own format.
        if (!target.recipe->summary.file.empty())
        {
            std::vector<std::string> paths;
            for (const auto &[path, hash] : plan.local.files) { paths.push_back(path); }
            plan.local_summary = summarize_files(target.recipe->summary, *m_adapters.files, target.root, paths);
        }
        const std::string localTree = plan.local.fingerprint();
        const bool cloudSame        = plan.has_latest && plan.base_cloud == plan.latest.tree;
        const bool localSame        = !plan.base_local.empty() && localTree == plan.base_local;
        if (!plan.has_latest && plan.local.empty())
        {
            plan.action  = Action::NothingHere;
            plan.summary = "There are no saves here and none in the cloud yet.";
        }
        else if (!plan.has_latest)
        {
            plan.action  = Action::Upload;
            plan.summary = "The cloud is empty, so this device's " + std::to_string(plan.local.files.size()) + " files will be uploaded.";
        }
        else if (localTree == plan.latest.tree || (cloudSame && localSame))
        {
            plan.action  = Action::InSync;
            plan.summary = "Already in sync.";
        }
        else if (!plan.local.empty() && cloudSame)
        {
            plan.action  = Action::Upload;
            plan.summary = "Saves on this device changed since the last sync, so they will be uploaded.";
        }
        else if (plan.local.empty() || localSame)
        {
            plan.action  = Action::Download;
            plan.summary = "Drive has a newer save, saved on " + plan.latest.device + ". It will replace the saves on this device; a backup is made first.";
        }
        else
        {
            plan.action  = Action::Conflict;
            plan.summary = "Both this device and Drive changed since the last sync. Drive's newest save was saved on " + plan.latest.device + ". Pick which save becomes the active one; the other is kept.";
        }
        out = std::move(plan);
        return true;
    }

    // ---- carrying out ----------------------------------------------------------------------------------------

    Outcome Sync::execute(const GameTarget &target, const Plan &plan, Resolution resolution)
    {
        if (target.carryover) { return execute_carryover(target, plan, resolution); }
        const ReleaseRoot releaseWhenDone{m_adapters.files, target.root};
        const std::string &game = target.recipe->id;
        switch (plan.action)
        {
            case Action::NothingHere: return Outcome{true, false, false, "Nothing to do.", {}};

            case Action::InSync:
                set_synced(game, plan.local.fingerprint(), plan.has_latest ? plan.latest.tree : plan.local.fingerprint(), plan.local.signature);
                return Outcome{true, false, false, "Already in sync.", {}};

            case Action::Upload: return push(target, plan.local, true, "");

            case Action::Download:
            {
                Manifest manifest;
                if (layout::read_manifest(*m_adapters.cloud, game, plan.latest.version, manifest) != Result::Ok) { return failure("the newest version's manifest is missing or unreadable"); }
                return apply(target, manifest, plan.local);
            }

            case Action::Conflict:
            {
                if (resolution == Resolution::Skip) { return Outcome{true, false, false, "Skipped. Nothing was changed.", {}}; }
                if (resolution == Resolution::DeleteCloud) { return failure("deleting the cloud's saves is only for games in Carryover's shared library; nothing was changed"); }
                const double now = m_adapters.clock->now();
                if (resolution == Resolution::LocalActive)
                {
                    // The cloud's current save stays on the cloud, protected, then this device's save becomes the active one.
                    if (!layout::protect(*m_adapters.cloud, game, plan.latest.version, "lost a conflict to " + m_settings.device, now)) { return failure("could not mark the cloud save as kept"); }
                    return push(target, plan.local, true, "");
                }
                // CloudActive: first make sure this device's save survives on the cloud, then take the cloud's.
                Outcome kept = push(target, plan.local, false, "local save of " + m_settings.device + " that lost a conflict");
                if (!kept.ok) { return failure("could not preserve this device's save on the cloud, so nothing was changed: " + kept.message); }
                Manifest manifest;
                if (layout::read_manifest(*m_adapters.cloud, game, plan.latest.version, manifest) != Result::Ok) { return failure("the cloud's save could not be read"); }
                Outcome applied = apply(target, manifest, plan.local);
                if (applied.ok) { applied.message += " Your previous save is kept in the cloud as " + kept.version + "."; applied.changed_cloud = true; }
                return applied;
            }
        }
        return failure("unknown action");
    }

    Outcome Sync::push(const GameTarget &target, const Snapshot &local, bool movePointer, const std::string &protectReason)
    {
        const std::string &game = target.recipe->id;
        Cloud &cloud            = *m_adapters.cloud;

        // With a streaming codec the files are read, checked and compressed piece by piece into the bundle; otherwise they are held whole.
        const bool streamed = can_stream(m_adapters.codec, true);
        std::string packedBundle;
        std::map<std::string, std::string> contents;
        if (streamed)
        {
            std::string error;
            if (!pack_bundle(*m_adapters.files, *m_adapters.codec, target.root, local.files, packedBundle, error)) { return failure(error); }
        }
        else
        {
            for (const auto &[path, hash] : local.files)
            {
                std::string data;
                if (!m_adapters.files->read(target.root, path, data)) { return failure("could not read " + path); }
                if (sha256_hex(data) != hash) { return failure(path + " changed while syncing; run the sync again"); }
                contents[path] = std::move(data);
            }
        }

        Manifest manifest;
        manifest.version = slug(m_settings.device) + "__" + m_adapters.clock->stamp();
        manifest.game    = game;
        manifest.device  = m_settings.device;
        manifest.location = target.location->id;
        manifest.time    = m_adapters.clock->now();
        manifest.files   = local.files;
        manifest.tree    = local.fingerprint();
        {
            std::vector<std::string> paths;
            for (const auto &[path, hash] : local.files) { paths.push_back(path); }
            const Summary summary = summarize_files(target.recipe->summary, *m_adapters.files, target.root, paths);
            manifest.summary_text     = summary.text;
            manifest.summary_progress = summary.progress;
        }

        const bool written = streamed ? layout::write_version_packed(cloud, game, manifest, packedBundle) : layout::write_version(cloud, game, manifest, contents, m_adapters.codec);
        if (!written) { return failure("could not write the new version to the cloud"); }
        if (!protectReason.empty() && !layout::protect(cloud, game, manifest.version, protectReason, manifest.time)) { return failure("could not mark the version as kept"); }

        Outcome outcome;
        outcome.version       = manifest.version;
        outcome.changed_cloud = true;
        outcome.message       = "Uploaded " + std::to_string(local.files.size()) + " files as " + manifest.version + ".";
        if (!movePointer) { return outcome; }

        Pointer pointer;
        pointer.version = manifest.version;
        pointer.device  = m_settings.device;
        pointer.tree    = manifest.tree;
        pointer.time    = manifest.time;
        pointer.count   = static_cast<int>(local.files.size());
        pointer.summary_text     = manifest.summary_text;
        pointer.summary_progress = manifest.summary_progress;
        if (!layout::write_pointer(cloud, game, pointer)) { return failure("the files were uploaded but the pointer could not be updated"); }
        set_synced(game, manifest.tree, manifest.tree, local.signature);
        prune(game, manifest.version);
        return outcome;
    }

    bool Sync::backup_local(const GameTarget &target, const Snapshot &local, const std::string &stamp)
    {
        if (local.empty()) { return true; }
        const std::string game  = target.recipe->id;
        for (const auto &[path, hash] : local.files)
        {
            std::string data;
            if (!m_adapters.files->read(target.root, path, data)) { return false; }
            if (!m_adapters.files->write(m_configRoot, "backups/" + game + "/" + stamp + "/" + path, data)) { return false; }
        }
        // Keep only the newest `keep` backup folders for this game.
        std::vector<FileEntry> entries;
        if (m_adapters.files->list(m_configRoot, entries))
        {
            const std::string prefix = "backups/" + game + "/";
            std::set<std::string> stamps;
            for (const FileEntry &entry : entries)
            {
                if (entry.path.compare(0, prefix.size(), prefix) != 0) { continue; }
                const std::string rest = entry.path.substr(prefix.size());
                const size_t slash     = rest.find('/');
                if (slash != std::string::npos) { stamps.insert(rest.substr(0, slash)); }
            }
            while (static_cast<int>(stamps.size()) > m_settings.keep)
            {
                const std::string oldest = *stamps.begin();
                stamps.erase(stamps.begin());
                for (const FileEntry &entry : entries)
                {
                    if (entry.path.compare(0, prefix.size() + oldest.size() + 1, prefix + oldest + "/") == 0) { m_adapters.files->remove(m_configRoot, entry.path); }
                }
            }
        }
        return true;
    }

    // ---- all-or-nothing downloads ----------------------------------------------------------------------------
    // Before the first local file is touched, the local saves are backed up and a marker names that backup. If the download
    // fails, or the device loses power half way, the next plan() puts the backup back, so a save is never left made of two.

    namespace
    {
        std::string marker_path(const std::string &game) { return "pending/" + game + ".txt"; }
    } // namespace

    bool Sync::begin_apply(const GameTarget &target, const Snapshot &local)
    {
        std::string stamp;
        if (!local.empty())
        {
            stamp = m_adapters.clock->stamp();
            if (!backup_local(target, local, stamp)) { return false; }
        }
        return m_adapters.files->write(m_configRoot, marker_path(target.recipe->id), stamp.empty() ? "none" : stamp);
    }

    void Sync::end_apply(const std::string &game) { m_adapters.files->remove(m_configRoot, marker_path(game)); }

    bool Sync::rollback(const GameTarget &target, const std::string &stamp)
    {
        const std::string game = target.recipe->id;
        std::vector<FileEntry> entries;
        std::map<std::string, std::string> saved;   // path -> backed-up data
        if (!stamp.empty())
        {
            const std::string prefix = "backups/" + game + "/" + stamp + "/";
            if (!m_adapters.files->list(m_configRoot, entries)) { return false; }
            for (const FileEntry &entry : entries)
            {
                if (entry.path.compare(0, prefix.size(), prefix) != 0) { continue; }
                std::string data;
                if (!m_adapters.files->read(m_configRoot, entry.path, data)) { return false; }
                saved[entry.path.substr(prefix.size())] = std::move(data);
            }
            if (saved.empty()) { return false; }   // the backup is gone: leave things as they are rather than guess
        }
        Snapshot now;
        std::string error;
        if (!take_snapshot(*m_adapters.files, target.root, target.location->include, target.location->exclude, now, error)) { return false; }
        bool ok = true;
        for (const auto &[path, hash] : now.files) { if (!saved.count(path)) { ok = m_adapters.files->remove(target.root, path) && ok; } }
        for (const auto &[path, data] : saved) { ok = m_adapters.files->write(target.root, path, data) && ok; }
        return ok;
    }

    void Sync::recover(const GameTarget &target)
    {
        std::string stamp;
        if (!m_adapters.files->read(m_configRoot, marker_path(target.recipe->id), stamp)) { return; }
        if (stamp == "none") { stamp.clear(); }
        if (rollback(target, stamp))
        {
            end_apply(target.recipe->id);
            say(Level::Warning, "An earlier download was interrupted; this device's previous saves were put back.");
        }
    }

    Outcome Sync::fail_apply(const GameTarget &target, const std::string &message)
    {
        std::string stamp;
        m_adapters.files->read(m_configRoot, marker_path(target.recipe->id), stamp);
        if (stamp == "none") { stamp.clear(); }
        const bool restored = rollback(target, stamp);
        if (restored) { end_apply(target.recipe->id); }
        return failure(message + (restored ? "; the previous saves were put back" : "; a backup of the previous saves was made"));
    }

    Outcome Sync::apply_streaming(const GameTarget &target, const Manifest &manifest, const Snapshot &local, const Transform *transform)
    {
        const std::string &game = target.recipe->id;
        std::string compressed;
        if (m_adapters.cloud->read(layout::version_dir(game, manifest.version) + "/" + manifest.bundle, compressed) != Result::Ok)
        {
            return failure("download failed, local saves untouched: missing on the cloud: " + manifest.bundle);
        }
        StreamedDownload download(*m_adapters.files, *m_adapters.codec, *target.location, transform, target.root);
        std::string error;
        if (!download.run(compressed, manifest, error)) { return failure("download failed, local saves untouched: " + error); }
        std::string().swap(compressed);   // the compressed copy is not needed any more

        Snapshot expected;
        expected.files = download.written();
        if (expected.files.empty()) { return failure("the downloaded version has no files this location uses, local saves untouched"); }

        if (!begin_apply(target, local)) { return failure("could not back up the local saves, so nothing was changed"); }
        if (!download.commit(error)) { return fail_apply(target, error); }
        for (const auto &[path, hash] : local.files)
        {
            if (!expected.files.count(path)) { m_adapters.files->remove(target.root, path); }
        }

        m_adapters.files->reopen(target.root);   // read it back from where it was really stored, not from what is still in memory
        Snapshot after;
        if (!take_snapshot(*m_adapters.files, target.root, target.location->include, target.location->exclude, after, error) || after.fingerprint() != expected.fingerprint())
        {
            return fail_apply(target, "the files were written but do not match what was downloaded");
        }
        end_apply(game);
        set_synced(game, expected.fingerprint(), manifest.tree, after.signature);

        Outcome outcome;
        outcome.changed_local = true;
        outcome.version       = manifest.version;
        outcome.message       = "Downloaded " + std::to_string(expected.files.size()) + " files from " + manifest.device + " (" + manifest.version + ")" +
                                (transform ? ", converted for this device" : "") + ". The previous saves were backed up.";
        return outcome;
    }

    Outcome Sync::apply(const GameTarget &target, const Manifest &manifest, const Snapshot &local)
    {
        const std::string &game = target.recipe->id;

        // A version from a location this recipe has never heard of cannot be converted safely. If saves arriving here are ever converted,
        // copying it unchanged could put a wrongly formatted save on this device (a damaged manifest looks exactly like this), so refuse.
        if (!manifest.location.empty() && manifest.location != target.location->id && !target.recipe->find_location(manifest.location))
        {
            for (const Transform &t : target.recipe->transforms)
            {
                if (std::find(t.to.begin(), t.to.end(), target.location->id) != t.to.end())
                {
                    return failure("this version was made at \"" + manifest.location + "\", which this device's recipe does not know, so it cannot be converted safely; local saves untouched");
                }
            }
        }

        // A bundled version is unpacked, converted and written piece by piece when the device can (fixed memory).
        if (!manifest.bundle.empty())
        {
            const Transform *transform = nullptr;
            if (!manifest.location.empty() && manifest.location != target.location->id) { transform = target.recipe->find_transform(manifest.location, target.location->id); }
            if (can_stream(m_adapters.codec, transform != nullptr)) { return apply_streaming(target, manifest, local, transform); }
        }

        // Fetch and verify everything (against the manifest, as uploaded) before touching a single local file.
        std::map<std::string, std::string> contents;
        std::string error;
        if (!layout::read_version_files(*m_adapters.cloud, game, manifest, contents, error, m_adapters.codec)) { return failure("download failed, local saves untouched: " + error); }

        // A version made on another kind of install may need converting first (done here, on the receiving device).
        bool converted = false;
        if (!manifest.location.empty() && manifest.location != target.location->id)
        {
            if (const Transform *transform = target.recipe->find_transform(manifest.location, target.location->id))
            {
                std::vector<std::string> warnings;
                if (!apply_transform(*transform, m_adapters.codec, contents, warnings, error)) { return failure("could not convert the downloaded save, local saves untouched: " + error); }
                for (const std::string &warning : warnings) { say(Level::Warning, warning); }
                converted = true;
            }
        }

        // Only files this location treats as saves are written; the fingerprint to expect is over exactly those.
        Snapshot expected;
        for (auto it = contents.begin(); it != contents.end();)
        {
            if (!matches_any(target.location->include, it->first) || matches_any(target.location->exclude, it->first)) { it = contents.erase(it); continue; }
            expected.files[it->first] = sha256_hex(it->second);
            ++it;
        }
        if (contents.empty()) { return failure("the downloaded version has no files this location uses, local saves untouched"); }

        if (!begin_apply(target, local)) { return failure("could not back up the local saves, so nothing was changed"); }

        // Write the new files first, then remove local files that are no longer part of the save.
        for (const auto &[path, data] : contents)
        {
            if (!m_adapters.files->write(target.root, path, data)) { return fail_apply(target, "could not write " + path); }
        }
        for (const auto &[path, hash] : local.files)
        {
            if (!expected.files.count(path)) { m_adapters.files->remove(target.root, path); }
        }

        // Check the result the same way the next sync will.
        m_adapters.files->reopen(target.root);   // read it back from where it was really stored, not from what is still in memory
        Snapshot after;
        if (!take_snapshot(*m_adapters.files, target.root, target.location->include, target.location->exclude, after, error) || after.fingerprint() != expected.fingerprint())
        {
            return fail_apply(target, "the files were written but do not match what was downloaded");
        }
        end_apply(game);
        set_synced(game, expected.fingerprint(), manifest.tree, after.signature);

        Outcome outcome;
        outcome.changed_local = true;
        outcome.version       = manifest.version;
        outcome.message       = "Downloaded " + std::to_string(contents.size()) + " files from " + manifest.device + " (" + manifest.version + ")" +
                                (converted ? ", converted for this device" : "") + ". The previous saves were backed up.";
        return outcome;
    }

    void Sync::prune(const std::string &game, const std::string &current)
    {
        Cloud &cloud = *m_adapters.cloud;
        std::map<std::string, ProtectedEntry> kept;
        layout::read_protected(cloud, game, kept);
        const std::string prefix = slug(m_settings.device) + "__";

        std::vector<std::string> mine;
        for (const std::string &name : layout::list_versions(cloud, game))
        {
            if (name.compare(0, prefix.size(), prefix) == 0 && !kept.count(name)) { mine.push_back(name); }
        }
        while (static_cast<int>(mine.size()) > m_settings.keep)
        {
            const std::string oldest = mine.front();
            mine.erase(mine.begin());
            if (oldest != current) { layout::remove_version(cloud, game, oldest); }
        }
    }

    // ---- listing and restoring -------------------------------------------------------------------------------

    bool Sync::versions(const std::string &game, std::vector<VersionInfo> &out)
    {
        out.clear();
        Cloud &cloud = *m_adapters.cloud;
        Pointer latest;
        const Result pointer = layout::read_pointer(cloud, game, latest);
        std::map<std::string, ProtectedEntry> kept;
        layout::read_protected(cloud, game, kept);
        for (const std::string &name : layout::list_versions(cloud, game))
        {
            Manifest manifest;
            VersionInfo info;
            info.name = name;
            info.device = name.substr(0, name.find("__"));   // the folder is <device>__<stamp>, so the source is known even without a manifest
            if (layout::read_manifest(cloud, game, name, manifest) == Result::Ok)
            {
                info.device = manifest.device;
                info.time   = manifest.time;
                info.count  = static_cast<int>(manifest.files.size());
                info.summary = manifest.summary_text;
            }
            info.active = pointer == Result::Ok && latest.version == name;
            if (kept.count(name)) { info.kept_reason = kept[name].reason; }
            out.push_back(info);
        }
        return true;
    }

    Outcome Sync::restore(const GameTarget &target, const std::string &version)
    {
        if (target.carryover) { return restore_carryover(target, version); }
        const ReleaseRoot releaseWhenDone{m_adapters.files, target.root};
        const std::string &game = target.recipe->id;
        Manifest manifest;
        if (layout::read_manifest(*m_adapters.cloud, game, version, manifest) != Result::Ok) { return failure("no such version: " + version); }

        Plan plan;
        std::string error;
        if (!take_snapshot(*m_adapters.files, target.root, target.location->include, target.location->exclude, plan.local, error)) { return failure(error); }
        Outcome outcome = apply(target, manifest, plan.local);
        if (!outcome.ok) { return outcome; }

        Pointer pointer;
        pointer.version  = manifest.version;
        pointer.device   = manifest.device;
        pointer.tree     = manifest.tree;
        pointer.time     = manifest.time;
        pointer.count    = static_cast<int>(manifest.files.size());
        pointer.restored = true;
        layout::protect(*m_adapters.cloud, game, version, "restored by hand", m_adapters.clock->now());
        if (!layout::write_pointer(*m_adapters.cloud, game, pointer)) { return failure("restored locally, but the cloud's active version could not be updated"); }
        outcome.changed_cloud = true;
        outcome.message       = "Restored " + version + ". It is now the active save, and the previous local saves are backed up.";
        return outcome;
    }
} // namespace gss

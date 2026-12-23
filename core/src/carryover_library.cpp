#include "gss/carryover_library.hpp"

#include "gss/util.hpp"

#include <algorithm>
#include <cctype>
#include <set>

namespace gss::carryover
{
    namespace
    {
        const char *LIBRARY_PATH = "library.json";

        std::string squash(const std::string &name)
        {
            std::string out;
            for (unsigned char ch : name) { if (std::isalnum(ch)) { out += static_cast<char>(std::tolower(ch)); } }
            return out;
        }

        // The rules Carryover applies to ids and slot keys (they end up in file names).
        bool valid_emulator_id(const std::string &id) { return !id.empty() && id.find_first_of("/\\:*?\"<>|. ") == std::string::npos; }
        bool valid_slot_key(const std::string &key) { return !key.empty() && key.find_first_of("/\\:*?\"<>|") == std::string::npos; }

        std::vector<std::string> strings_of(const Json &array)
        {
            std::vector<std::string> out;
            for (const Json &item : array.items()) { if (item.is_string()) { out.push_back(item.str()); } }
            return out;
        }

        std::vector<SlotInfo> slots_of(const Json &array)
        {
            std::vector<SlotInfo> out;
            for (const Json &item : array.items())
            {
                if (!item.is_object()) { continue; }
                SlotInfo slot;
                slot.key     = item.get("key").str();
                slot.label   = item.get("label").str();
                slot.include = strings_of(item.get("include"));
                slot.exclude = strings_of(item.get("exclude"));
                out.push_back(std::move(slot));
            }
            return out;
        }

        Json slots_json(const std::vector<SlotInfo> &slots)
        {
            Json array = Json::array();
            for (const SlotInfo &slot : slots)
            {
                Json item = Json::object();
                item.set("key", slot.key).set("label", slot.label.empty() ? slot.key : slot.label);
                if (!slot.include.empty()) { Json inc = Json::array(); for (const std::string &s : slot.include) { inc.push(s); } item.set("include", inc); }
                if (!slot.exclude.empty()) { Json exc = Json::array(); for (const std::string &s : slot.exclude) { exc.push(s); } item.set("exclude", exc); }
                array.push(item);
            }
            return array;
        }

        Json strings_json(const std::vector<std::string> &values)
        {
            Json array = Json::array();
            for (const std::string &v : values) { array.push(v); }
            return array;
        }

        GameInfo game_of(const Json &node)
        {
            GameInfo game;
            game.id           = node.get("id").str();
            game.name         = node.get("name").str();
            game.store_app_id = node.get("storeAppId").str();
            game.cover        = node.get("cover").str();
            game.deleted      = node.get("deleted").boolean(false);
            game.slots        = slots_of(node.get("slots"));
            for (const Json &item : node.get("emulators").items())
            {
                if (!item.is_object()) { continue; }
                ProfileInfo profile;
                profile.emulator_id = item.get("emulatorId").str();
                profile.share_with  = item.get("shareWith").str();
                profile.slots       = slots_of(item.get("slots"));
                game.profiles.push_back(std::move(profile));
            }
            return game;
        }

        bool forgotten(const Json &record)
        {
            const double forgottenAt = parse_time(record.get("forgottenAt").str());
            return forgottenAt > 0 && !(parse_time(record.get("updatedAt").str()) > forgottenAt);
        }
    } // namespace

    std::string emulator_id_for(const std::string &name) { return uuid_from("GameSaveSync emulator|" + squash(name)); }

    Library::Library()
    {
        m_doc = Json::object();
        m_doc.set("version", 2).set("games", Json::array());
    }

    bool Library::parse(const std::string &text, Library &out, std::string &error)
    {
        Library library;
        if (!text.empty())
        {
            Json doc;
            if (!Json::parse(text, doc) || !doc.is_object()) { error = "library.json is not a library"; return false; }
            // A newer catalog is read as far as it can be understood and never written (Carryover's own rule for its older clients).
            library.m_read_only = doc.has("version") && doc.get("version").num(2) > LIBRARY_VERSION_KNOWN;
            if (doc.has("games") && !doc.get("games").is_array()) { error = "library.json has no list of games"; return false; }
            for (const Json &game : doc.get("games").items()) { if (!game.is_object() || game.get("id").str().empty()) { error = "library.json has a game without an id"; return false; } }
            if (doc.has("emulators") && !doc.get("emulators").is_array()) { error = "library.json has no list of emulators"; return false; }
            if (doc.has("devices") && !doc.get("devices").is_object()) { error = "library.json has no list of devices"; return false; }
            if (!doc.has("games")) { doc.set("games", Json::array()); }
            library.m_doc = std::move(doc);
            if (!library.m_read_only) { library.prune_forgotten(); }   // what an older client left of a forgotten device's settings (Carryover drops it on every merge)
        }
        out = std::move(library);
        return true;
    }

    std::string Library::dump() const { return m_doc.dump(true); }

    Json *Library::game_node(const std::string &id)
    {
        for (Json &node : m_doc.member("games").elements()) { if (node.get("id").str() == id) { return &node; } }
        return nullptr;
    }

    const Json *Library::game_node(const std::string &id) const
    {
        for (const Json &node : m_doc.get("games").items()) { if (node.get("id").str() == id) { return &node; } }
        return nullptr;
    }

    std::vector<DeviceSummary> Library::devices() const
    {
        std::map<std::string, DeviceSummary> byId;
        std::map<std::string, double> named;   // when the name taken from a game entry was written
        auto info = [&](const std::string &id) -> DeviceSummary & { DeviceSummary &d = byId[id]; d.id = id; return d; };
        auto seen = [](DeviceSummary &d, double t) { if (t > d.last_seen) { d.last_seen = t; } };
        // A device that was forgotten and has not been back since is not listed, whatever an older client left in the games.
        std::set<std::string> forgotten;
        for (const auto &[id, record] : m_doc.get("devices").members())
        {
            const double gone = parse_time(record.get("forgottenAt").str());
            if (gone > 0 && !(parse_time(record.get("updatedAt").str()) > gone)) { forgotten.insert(id); }
        }
        for (const Json &game : m_doc.get("games").items())
        {
            for (const auto &[id, config] : game.get("devices").members())
            {
                if (forgotten.count(id)) { continue; }
                DeviceSummary &d = info(id);
                const double updated = parse_time(config.get("updatedAt").str());
                seen(d, updated);
                if (!config.get("deviceName").str().empty() && !(named.count(id) && named[id] > updated)) { d.name = config.get("deviceName").str(); named[id] = updated; }
                if (!game.get("deleted").boolean()) { ++d.games; }
            }
        }
        for (const Json &emulator : m_doc.get("emulators").items())
        {
            for (const auto &[id, config] : emulator.get("devices").members())
            {
                if (forgotten.count(id)) { continue; }
                DeviceSummary &d = info(id);
                seen(d, parse_time(config.get("updatedAt").str()));
                if (!emulator.get("deleted").boolean()) { ++d.emulators; }
            }
        }
        for (const auto &[id, record] : m_doc.get("devices").members())
        {
            if (forgotten.count(id)) { continue; }
            DeviceSummary &d = info(id);
            seen(d, parse_time(record.get("updatedAt").str()));
            if (!record.get("name").str().empty()) { d.name = record.get("name").str(); }
            d.platform = record.get("platform").str();
        }
        std::vector<DeviceSummary> out;
        for (auto &entry : byId) { out.push_back(entry.second); }
        std::sort(out.begin(), out.end(), [](const DeviceSummary &a, const DeviceSummary &b) { return a.last_seen != b.last_seen ? a.last_seen > b.last_seen : a.id < b.id; });
        return out;
    }

    std::vector<GameInfo> Library::games() const
    {
        std::vector<GameInfo> out;
        for (const Json &node : m_doc.get("games").items()) { GameInfo game = game_of(node); if (!game.deleted) { out.push_back(std::move(game)); } }
        return out;
    }

    bool Library::game(const std::string &id, GameInfo &out) const
    {
        const Json *node = game_node(id);
        if (!node) { return false; }
        out = game_of(*node);
        return true;
    }

    bool Library::find_game(const std::string &storeAppId, const std::string &name, GameInfo &out) const
    {
        const std::vector<GameInfo> all = games();
        if (!storeAppId.empty())
        {
            for (const GameInfo &game : all) { if (game.store_app_id == storeAppId) { out = game; return true; } }
        }
        const std::string wanted = squash(name);
        if (wanted.empty()) { return false; }
        for (const GameInfo &game : all) { if (squash(game.name) == wanted) { out = game; return true; } }
        return false;
    }

    bool Library::find_emulator(const std::string &preset, const std::string &name, EmulatorInfo &out) const
    {
        const std::string wanted = squash(name);
        const Json *byName = nullptr, *byPreset = nullptr;
        for (const Json &emulator : m_doc.get("emulators").items())
        {
            if (emulator.get("deleted").boolean(false)) { continue; }
            if (!preset.empty() && emulator.get("preset").str() == preset && !byPreset) { byPreset = &emulator; }
            if (!wanted.empty() && squash(emulator.get("name").str()) == wanted && !byName) { byName = &emulator; }
        }
        const Json *found = byPreset ? byPreset : byName;
        if (!found) { return false; }
        out.id = found->get("id").str();
        out.name = found->get("name").str();
        out.preset = found->get("preset").str();
        out.platforms = strings_of(found->get("platforms"));
        return true;
    }

    bool Library::emulator_by_id(const std::string &id, EmulatorInfo &out) const
    {
        for (const Json &emulator : m_doc.get("emulators").items())
        {
            if (emulator.get("id").str() != id || emulator.get("deleted").boolean(false)) { continue; }
            out.id        = id;
            out.name      = emulator.get("name").str();
            out.preset    = emulator.get("preset").str();
            out.platforms = strings_of(emulator.get("platforms"));
            return true;
        }
        return false;
    }

    std::vector<std::string> Library::setup_devices(const std::string &gameId, const std::string &emulatorId) const
    {
        std::vector<std::string> names;
        const Json *node = game_node(gameId);
        if (!node) { return names; }
        for (const auto &[deviceId, entry] : node->get("devices").members())
        {
            const Json &paths = emulatorId.empty() ? entry.get("paths") : entry.get("emulators").get(emulatorId).get("paths");
            bool any = false;
            for (const auto &[slot, path] : paths.members()) { if (path.is_string() && !path.str().empty()) { any = true; } }
            if (any) { names.push_back(entry.get("deviceName").str().empty() ? deviceId : entry.get("deviceName").str()); }
        }
        return names;
    }

    std::vector<Elsewhere> Library::slot_folders(const std::string &gameId, const std::string &emulatorId, const std::string &slotKey, const std::string &exceptDeviceId) const
    {
        std::vector<Elsewhere> found;
        const Json *node = game_node(gameId);
        if (!node) { return found; }
        for (const auto &[deviceId, entry] : node->get("devices").members())
        {
            const Json &paths = emulatorId.empty() ? entry.get("paths") : entry.get("emulators").get(emulatorId).get("paths");
            const std::string path = paths.get(slotKey).str();
            if (deviceId == exceptDeviceId || path.empty()) { continue; }
            found.push_back({entry.get("deviceName").str().empty() ? deviceId : entry.get("deviceName").str(), path});
        }
        std::sort(found.begin(), found.end(), [](const Elsewhere &a, const Elsewhere &b) { return a.device != b.device ? name_less(a.device, b.device) : a.path < b.path; });
        return found;
    }

    std::vector<Elsewhere> Library::folders_elsewhere(const std::string &gameId, const std::string &exceptDeviceId) const
    {
        std::vector<Elsewhere> found;
        const Json *node = game_node(gameId);
        if (!node) { return found; }
        for (const auto &[deviceId, entry] : node->get("devices").members())
        {
            if (deviceId == exceptDeviceId) { continue; }
            const std::string name = entry.get("deviceName").str().empty() ? deviceId : entry.get("deviceName").str();
            auto take = [&](const Json &paths)
            {
                for (const auto &[slot, path] : paths.members())
                {
                    if (!path.is_string() || path.str().empty()) { continue; }
                    bool have = false;
                    for (const Elsewhere &e : found) { if (e.device == name && e.path == path.str()) { have = true; } }
                    if (!have) { found.push_back({name, path.str()}); }
                }
            };
            take(entry.get("paths"));
            for (const auto &[emulatorId, profile] : entry.get("emulators").members()) { take(profile.get("paths")); }
        }
        std::sort(found.begin(), found.end(), [](const Elsewhere &a, const Elsewhere &b) { return a.device != b.device ? name_less(a.device, b.device) : a.path < b.path; });
        return found;
    }

    bool Library::set_up_on(const std::string &gameId, const std::string &deviceId) const
    {
        const Json *node = game_node(gameId);
        if (!node) { return false; }
        const Json &entry = node->get("devices").get(deviceId);
        auto has = [](const Json &paths) { for (const auto &[slot, path] : paths.members()) { if (path.is_string() && !path.str().empty()) { return true; } } return false; };
        if (has(entry.get("paths"))) { return true; }
        for (const auto &[emulatorId, profile] : entry.get("emulators").members()) { if (has(profile.get("paths"))) { return true; } }
        return false;
    }

    std::map<std::string, std::string> Library::device_paths(const std::string &gameId, const std::string &deviceId, const std::string &emulatorId) const
    {
        std::map<std::string, std::string> out;
        const Json *node = game_node(gameId);
        if (!node) { return out; }
        const Json &device = node->get("devices").get(deviceId);
        const Json &paths = emulatorId.empty() ? device.get("paths") : device.get("emulators").get(emulatorId).get("paths");
        for (const auto &[slot, path] : paths.members()) { if (path.is_string()) { out[slot] = path.str(); } }
        return out;
    }

    std::string Library::cloud_key(const std::string &gameId, const std::string &emulatorId) const
    {
        if (emulatorId.empty()) { return gameId; }
        GameInfo info;
        if (game(gameId, info))
        {
            for (const ProfileInfo &profile : info.profiles)
            {
                if (profile.emulator_id == emulatorId && !profile.share_with.empty()) { return gameId + "." + profile.share_with; }
            }
        }
        return gameId + "." + emulatorId;
    }

    namespace
    {
        // A tombstone that no longer holds the game's settings (Carryover's `gone`).
        bool settings_gone(const Json &node)
        {
            return node.get("deleted").boolean(false) && node.get("devices").members().empty() && node.get("slots").items().empty() && node.get("emulators").items().empty()
                   && node.get("cover").str().empty() && node.get("art").members().empty();
        }

        // When the game was deleted; tombstones from before deletedAt existed carry the time in updatedAt.
        double deleted_time(const Json &node)
        {
            const double at = parse_time(node.get("deletedAt").str());
            return at > 0 ? at : parse_time(node.get("updatedAt").str());
        }

        // What stays of a game deleted for good: Carryover's tombstoneGame.
        Json tombstone_of(const Json &node, const std::string &now)
        {
            Json out = Json::object();
            out.set("id", node.get("id").str()).set("name", node.get("name").str()).set("devices", Json::object()).set("deleted", true);
            const bool wasDeleted = node.get("deleted").boolean(false);
            const std::string at  = node.get("deletedAt").str().empty() ? node.get("updatedAt").str() : node.get("deletedAt").str();
            out.set("deletedAt", wasDeleted ? at : now);   // a game that was in the trash keeps the time it was deleted
            if (node.has("createdAt")) { out.set("createdAt", node.get("createdAt").str()); }
            out.set("updatedAt", now);
            return out;
        }
    } // namespace

    std::vector<TrashedGame> Library::trash() const
    {
        std::vector<TrashedGame> out;
        for (const Json &node : m_doc.get("games").items())
        {
            if (!node.get("deleted").boolean(false) || settings_gone(node)) { continue; }
            TrashedGame game;
            game.id         = node.get("id").str();
            game.name       = node.get("name").str();
            game.deleted_at = deleted_time(node);
            game.expires_at = game.deleted_at + TRASH_SECONDS;
            game.emulators  = static_cast<int>(node.get("emulators").items().size());
            out.push_back(std::move(game));
        }
        std::stable_sort(out.begin(), out.end(), [](const TrashedGame &a, const TrashedGame &b) { return a.deleted_at > b.deleted_at; });
        return out;
    }

    bool Library::delete_game(const std::string &gameId, const std::string &now, std::string &error)
    {
        Json *node = game_node(gameId);
        if (!node) { error = "the game is not in the library"; return false; }
        if (node->get("deleted").boolean(false)) { return false; }
        node->set("deleted", true).set("deletedAt", now).set("updatedAt", now);
        return true;
    }

    bool Library::restore_game(const std::string &gameId, const std::string &now, std::string &error)
    {
        Json *node = game_node(gameId);
        if (!node) { error = "the game is not in the library"; return false; }
        if (!node->get("deleted").boolean(false)) { return false; }
        if (settings_gone(*node)) { error = "This game was deleted for good: its settings are gone, so it can't be restored."; return false; }
        node->remove("deleted");
        node->remove("deletedAt");
        node->set("updatedAt", now);
        return true;
    }

    bool Library::delete_game_forever(const std::string &gameId, const std::string &now, std::string &error)
    {
        Json *node = game_node(gameId);
        if (!node) { error = "the game is not in the library"; return false; }
        if (settings_gone(*node)) { return false; }
        *node = tombstone_of(*node, now);
        return true;
    }

    bool Library::expire_trash(const std::string &now, std::string &error)
    {
        (void)error;
        const double nowSeconds = parse_time(now);
        bool changed = false;
        for (Json &node : m_doc.member("games").elements())
        {
            if (!node.get("deleted").boolean(false) || settings_gone(node)) { continue; }
            if (nowSeconds - deleted_time(node) > TRASH_SECONDS) { node = tombstone_of(node, now); changed = true; }
        }
        return changed;
    }

    // ---- devices -----------------------------------------------------------------------------------------------------------------------

    bool Library::has_device(const std::string &id) const
    {
        const Json &record = m_doc.get("devices").get(id);
        if (record.is_object() && !forgotten(record)) { return true; }
        for (const Json &game : m_doc.get("games").items()) { if (game.get("devices").has(id)) { return true; } }
        for (const Json &emulator : m_doc.get("emulators").items()) { if (emulator.get("devices").has(id)) { return true; } }
        return false;
    }

    std::string Library::device_platform(const std::string &id) const { return m_doc.get("devices").get(id).get("platform").str(); }

    void Library::mark_forgotten(const std::string &id, const std::string &now)
    {
        Json &devices = m_doc.member("devices");
        Json record = devices.get(id).is_object() ? devices.get(id) : Json::object();
        if (!devices.get(id).is_object()) { record.set("name", "").set("updatedAt", "0001-01-01T00:00:00Z"); }   // as Carryover writes a record that was never registered
        if (parse_time(now) > parse_time(record.get("forgottenAt").str())) { record.set("forgottenAt", now); }
        devices.member(id) = record;
        if (m_doc.get("version").num(2) < 3) { m_doc.set("version", 3); }   // an older client must not drop the record and bring the settings back
    }

    bool Library::prune_forgotten()
    {
        std::map<std::string, double> gone;
        for (const auto &[id, record] : m_doc.get("devices").members())
        {
            const double at = parse_time(record.get("forgottenAt").str());
            if (at > 0) { gone[id] = at; }
        }
        if (gone.empty()) { return false; }
        bool changed = false;
        auto prune = [&](Json &node)
        {
            std::vector<std::string> drop;
            for (const auto &[id, entry] : node.get("devices").members())
            {
                const auto it = gone.find(id);
                if (it != gone.end() && !(parse_time(entry.get("updatedAt").str()) > it->second)) { drop.push_back(id); }
            }
            for (const std::string &id : drop) { node.member("devices").remove(id); changed = true; }
        };
        for (Json &game : m_doc.member("games").elements()) { prune(game); }
        for (Json &emulator : m_doc.member("emulators").elements()) { prune(emulator); }
        return changed;
    }

    bool Library::forget_device(const std::string &id, const std::string &now, std::string &error)
    {
        if (id.empty()) { error = "the library does not know that device"; return false; }
        mark_forgotten(id, now);
        prune_forgotten();
        return true;
    }

    bool Library::move_device(const std::string &from, const std::string &to, const std::string &now, std::string &error)
    {
        if (from.empty() || to.empty() || from == to) { error = "the library does not know that device"; return false; }
        auto move = [&](Json &node)
        {
            if (!node.get("devices").has(from)) { return; }
            Json entry = node.get("devices").get(from);
            const Json &current = node.get("devices").get(to);
            if (!current.is_object() || !(parse_time(current.get("updatedAt").str()) > parse_time(entry.get("updatedAt").str())))
            {
                entry.set("updatedAt", now);
                node.member("devices").member(to) = entry;
            }
            node.member("devices").remove(from);
        };
        for (Json &game : m_doc.member("games").elements()) { move(game); }
        for (Json &emulator : m_doc.member("emulators").elements()) { move(emulator); }
        mark_forgotten(from, now);
        prune_forgotten();
        return true;
    }

    // ---- cloud saves of games that are gone --------------------------------------------------------------------------------------------

    namespace
    {
        // "<game id>" or "<game id>.<emulator id>" (a game id is a UUID, so it has no dot).
        void split_key(const std::string &key, std::string &gameId, std::string &emulatorId)
        {
            const size_t dot = key.find('.');
            gameId     = key.substr(0, dot);
            emulatorId = dot == std::string::npos ? std::string() : key.substr(dot + 1);
        }
    } // namespace

    bool valid_save_key(const std::string &key) { return !key.empty() && key != "." && key != ".." && key.find_first_of("/\\") == std::string::npos; }

    bool Library::is_leftover(const std::string &key) const
    {
        std::string gameId, emulatorId;
        split_key(key, gameId, emulatorId);
        const Json *node = game_node(gameId);
        if (!node) { return true; }
        if (node->get("deleted").boolean(false)) { return settings_gone(*node); }
        if (emulatorId.empty()) { return node->get("slots").items().empty(); }   // only a game with slots of its own syncs its bare-id folder
        for (const Json &profile : node->get("emulators").items()) { if (profile.get("emulatorId").str() == emulatorId) { return false; } }
        return true;
    }

    std::vector<std::string> Library::own_save_keys(const std::string &gameId) const
    {
        std::vector<std::string> keys{gameId};
        if (const Json *node = game_node(gameId))
        {
            for (const Json &profile : node->get("emulators").items()) { keys.push_back(gameId + "." + profile.get("emulatorId").str()); }
        }
        return keys;
    }

    void Library::names_for_key(const std::string &key, std::string &gameName, std::string &emulatorName) const
    {
        std::string gameId, emulatorId;
        split_key(key, gameId, emulatorId);
        gameName.clear();
        emulatorName.clear();
        if (const Json *node = game_node(gameId)) { gameName = node->get("name").str(); }
        for (const Json &emulator : m_doc.get("emulators").items()) { if (!emulatorId.empty() && emulator.get("id").str() == emulatorId) { emulatorName = emulator.get("name").str(); } }
    }

    bool Library::restore_leftover(const std::string &key, const std::vector<SlotInfo> &slots, const DeviceRef &device, const std::string &now, std::string &gameId, std::string &error)
    {
        if (!valid_save_key(key)) { error = "that is not a cloud save folder"; return false; }
        if (!is_leftover(key)) { error = "a game in the library uses these saves"; return false; }
        std::string emulatorId;
        split_key(key, gameId, emulatorId);
        if (!emulatorId.empty())
        {
            Json *emulator = nullptr;
            for (Json &candidate : m_doc.member("emulators").elements()) { if (candidate.get("id").str() == emulatorId) { emulator = &candidate; } }
            if (!emulator) { error = "the emulator of these saves no longer exists: create it again and add it to the game"; return false; }
            if (emulator->get("deleted").boolean(false))
            {
                // In the trash it comes back with the game (Carryover restores it too); with its settings gone it cannot.
                if (emulator->get("devices").members().empty()) { error = "the emulator " + emulator->get("name").str() + " was deleted for good: create it again and add it to the game"; return false; }
                emulator->remove("deleted");
                emulator->remove("deletedAt");
                emulator->set("updatedAt", now);
            }
        }
        Json *node = game_node(gameId);
        if (!node)
        {
            Json game = Json::object();
            game.set("id", gameId).set("name", "Recovered game " + gameId.substr(0, 8)).set("devices", Json::object()).set("createdAt", now).set("updatedAt", now);
            m_doc.member("games").elements().push_back(game);
            node = game_node(gameId);
        }
        if (node->get("name").str().empty()) { node->set("name", "Recovered game " + gameId.substr(0, 8)); }
        node->remove("deleted");
        node->remove("deletedAt");
        if (emulatorId.empty())
        {
            if (node->get("slots").items().empty()) { node->set("slots", slots_json(slots)); }
        }
        else
        {
            bool has = false;
            for (const Json &profile : node->get("emulators").items()) { if (profile.get("emulatorId").str() == emulatorId) { has = true; } }
            if (!has)
            {
                Json profile = Json::object();
                profile.set("emulatorId", emulatorId).set("slots", slots_json(slots));
                node->member("emulators").elements().push_back(profile);
            }
        }
        if (!node->get("devices").get(device.id).is_object())
        {
            Json entry = Json::object();
            entry.set("deviceName", device.name).set("paths", Json::object()).set("updatedAt", now);
            node->member("devices").member(device.id) = entry;
        }
        node->set("updatedAt", now);
        return true;
    }

    bool save_keys_of(Cloud &cloud, const Library &library, const std::string &gameId, std::vector<std::string> &keys, std::string &error)
    {
        std::set<std::string> found;
        for (const std::string &key : library.own_save_keys(gameId)) { found.insert(key); }
        std::vector<CloudEntry> entries;
        const Result listed = cloud.list("games", entries);
        if (listed == Result::Error) { error = "the cloud's saves could not be listed"; return false; }
        for (const CloudEntry &entry : entries)
        {
            std::string id, emulatorId;
            split_key(entry.name, id, emulatorId);
            if (entry.is_dir && id == gameId) { found.insert(entry.name); }
        }
        keys.assign(found.begin(), found.end());
        return true;
    }

    bool purge_saves(Cloud &cloud, const std::vector<std::string> &keys, std::string &error)
    {
        for (const std::string &key : keys) { if (!valid_save_key(key)) { error = "\"" + key + "\" is not a cloud save folder"; return false; } }
        for (const std::string &key : keys)
        {
            if (!cloud.remove("games/" + key)) { error = "the cloud saves of " + key + " could not be deleted"; return false; }
        }
        return true;
    }

    namespace
    {
        // The slots a cloud folder has files for: from its manifest or, when that is missing, from the folders under current/.
        std::vector<SlotInfo> cloud_slots(Cloud &cloud, const std::string &key, Manifest *manifestOut = nullptr)
        {
            std::set<std::string> names;
            std::string text;
            Manifest manifest;
            if (cloud.read("games/" + key + "/manifest.json", text) == Result::Ok && parse_manifest(text, manifest))
            {
                if (manifestOut) { *manifestOut = manifest; }
                for (const auto &[file, info] : manifest.files) { const size_t slash = file.find('/'); if (slash != std::string::npos) { names.insert(file.substr(0, slash)); } }
            }
            if (names.empty())
            {
                std::vector<CloudEntry> entries;
                if (cloud.list("games/" + key + "/current", entries) == Result::Ok) { for (const CloudEntry &entry : entries) { if (entry.is_dir) { names.insert(entry.name); } } }
            }
            std::vector<SlotInfo> slots;
            for (const std::string &name : names) { if (valid_slot_key(name)) { slots.push_back(SlotInfo{name, name, {}, {}}); } }
            return slots;
        }
    } // namespace

    bool list_leftovers(Cloud &cloud, const Library &library, std::vector<Leftover> &out, std::string &error)
    {
        out.clear();
        std::vector<CloudEntry> entries;
        const Result listed = cloud.list("games", entries);
        if (listed == Result::Error) { error = "the cloud's saves could not be listed"; return false; }
        for (const CloudEntry &entry : entries)
        {
            if (!entry.is_dir || !valid_save_key(entry.name) || !library.is_leftover(entry.name)) { continue; }
            Leftover leftover;
            leftover.key = entry.name;
            split_key(entry.name, leftover.game_id, leftover.emulator_id);
            library.names_for_key(entry.name, leftover.game_name, leftover.emulator_name);
            Manifest manifest;
            for (const SlotInfo &slot : cloud_slots(cloud, entry.name, &manifest)) { leftover.slots.push_back(slot.key); }
            for (const auto &[file, info] : manifest.files) { ++leftover.files; leftover.bytes += info.size; }
            leftover.time = manifest.time.empty() ? 0 : parse_time(manifest.time);
            std::vector<CloudEntry> backups;
            if (cloud.list("games/" + entry.name + "/backups", backups) == Result::Ok) { leftover.backups = static_cast<int>(backups.size()); }
            out.push_back(std::move(leftover));
        }
        std::stable_sort(out.begin(), out.end(), [](const Leftover &a, const Leftover &b) { return a.time > b.time; });
        return true;
    }

    bool restore_leftover_saves(Cloud &cloud, Library &library, const DeviceRef &device, const std::string &key, const std::string &now, std::string &gameId, std::string &error)
    {
        if (!valid_save_key(key)) { error = "that is not a cloud save folder"; return false; }
        if (!library.is_leftover(key)) { error = "a game in the library uses these saves"; return false; }
        // A stale list (the folder was deleted from another device) must not make an empty game.
        std::vector<CloudEntry> entries;
        if (cloud.list("games", entries) == Result::Error) { error = "the cloud's saves could not be listed"; return false; }
        bool there = false;
        for (const CloudEntry &entry : entries) { if (entry.is_dir && entry.name == key) { there = true; } }
        if (!there) { error = "these cloud saves no longer exist"; return false; }
        return library.restore_leftover(key, cloud_slots(cloud, key), device, now, gameId, error);
    }

    bool Library::register_device(const DeviceRef &device, const std::string &now, std::string &error)
    {
        if (device.id.empty() || device.name.empty()) { error = "the device needs an id and a name"; return false; }
        Json &devices = m_doc.member("devices");
        const Json &current = devices.get(device.id);
        if (current.is_object() && current.get("name").str() == device.name && current.get("platform").str() == device.platform && !forgotten(current)) { return false; }
        Json record = current.is_object() ? current : Json::object();   // keeps a forgottenAt (and anything newer versions add)
        record.set("name", device.name).set("updatedAt", now);
        if (device.platform.empty()) { record.remove("platform"); } else { record.set("platform", device.platform); }
        devices.member(device.id) = record;
        return true;
    }

    std::string Library::add_game(const std::string &name, const std::string &storeAppId, const std::string &seed, const std::string &now, std::string &error)
    {
        if (name.empty()) { error = "the game needs a name"; return ""; }
        const std::string id = uuid_from(seed + "|" + name + "|" + now);
        Json game = Json::object();
        game.set("id", id).set("name", name).set("devices", Json::object()).set("createdAt", now).set("updatedAt", now);
        if (!storeAppId.empty()) { game.set("storeAppId", storeAppId); }
        m_doc.member("games").elements().push_back(game);
        return id;
    }

    bool Library::rename_game(const std::string &gameId, const std::string &name, const std::string &now, std::string &error)
    {
        if (name.empty()) { error = "Give the game a name to save it"; return false; }   // Carryover's words
        Json *node = game_node(gameId);
        if (!node) { error = "the game is not in the library"; return false; }
        if (node->get("name").str() == name) { return false; }
        node->set("name", name);
        node->set("updatedAt", now);
        return true;
    }

    bool Library::link_store(const std::string &gameId, const std::string &storeAppId, const std::string &now, std::string &error)
    {
        Json *node = game_node(gameId);
        if (!node) { error = "the game is not in the library"; return false; }
        if (node->get("storeAppId").str() == storeAppId) { return false; }
        if (storeAppId.empty()) { node->remove("storeAppId"); } else { node->set("storeAppId", storeAppId); }
        node->set("updatedAt", now);
        return true;
    }

    bool Library::set_cover(const std::string &gameId, const std::string &file, const std::string &now, std::string &error)
    {
        Json *node = game_node(gameId);
        if (!node) { error = "the game is not in the library"; return false; }
        if (!file.empty() && !plain_file_name(file)) { error = "\"" + file + "\" is not a usable file name"; return false; }
        if (node->get("cover").str() == file) { return false; }
        if (file.empty()) { node->remove("cover"); } else { node->set("cover", file); }
        node->set("updatedAt", now);
        return true;
    }

    std::vector<std::string> Library::images(bool trashed) const
    {
        std::set<std::string> names;
        auto take = [&](const std::string &name) { if (plain_file_name(name)) { names.insert(name); } };
        for (const Json &node : m_doc.get("games").items())
        {
            if (!trashed && node.get("deleted").boolean(false)) { continue; }
            take(node.get("cover").str());
            for (const auto &[kind, file] : node.get("art").members()) { (void)kind; take(file.str()); }
        }
        return {names.begin(), names.end()};
    }

    bool plain_file_name(const std::string &name)
    {
        return !name.empty() && name != "." && name != ".." && name.find_first_of("/\\:") == std::string::npos && name.find('\0') == std::string::npos;
    }

    void cover_delta(const std::vector<std::string> &names, const std::map<std::string, ImageStat> &local, const std::map<std::string, ImageStat> &cloud,
                     std::vector<std::string> &up, std::vector<std::string> &down)
    {
        up.clear(); down.clear();
        for (const std::string &name : names)
        {
            const auto here = local.find(name), there = cloud.find(name);
            if (here == local.end() && there == cloud.end()) { continue; }
            if (there == cloud.end()) { up.push_back(name); }
            else if (here == local.end()) { down.push_back(name); }
            else if (here->second.size != there->second.size) { (here->second.mtime > there->second.mtime ? up : down).push_back(name); }
        }
    }

    bool Library::merge(const Library &other, std::string &error)
    {
        if (m_read_only || other.m_read_only) { error = NEWER_LIBRARY_MESSAGE; return false; }
        auto time_of = [](const Json &node, const char *field) { return parse_time(node.get(field).str()); };
        for (const auto &[id, theirs] : other.m_doc.get("devices").members())
        {
            const Json mine = m_doc.get("devices").get(id);
            Json out = !mine.is_object() || time_of(theirs, "updatedAt") > time_of(mine, "updatedAt") ? theirs : mine;
            for (const Json *side : {&mine, &theirs}) { if (time_of(*side, "forgottenAt") > time_of(out, "forgottenAt")) { out.set("forgottenAt", side->get("forgottenAt").str()); } }
            m_doc.member("devices").set(id, out);
        }
        auto take = [&](const char *list, bool games)
        {
            for (const Json &theirs : other.m_doc.get(list).items())
            {
                Json *mine = nullptr;
                if (m_doc.get(list).is_array()) { for (Json &node : m_doc.member(list).elements()) { if (node.get("id").str() == theirs.get("id").str()) { mine = &node; } } }
                if (!mine)
                {
                    if (!m_doc.get(list).is_array()) { m_doc.set(list, Json::array()); }
                    m_doc.member(list).push(theirs);
                    continue;
                }
                Json out = time_of(theirs, "updatedAt") > time_of(*mine, "updatedAt") ? theirs : *mine;
                // Settings removed for good stay removed.
                const bool gone = games ? settings_gone(out) : out.get("deleted").boolean(false) && out.get("devices").members().empty();
                if (!gone)
                {
                    Json devices = mine->get("devices").is_object() ? mine->get("devices") : Json::object();
                    for (const auto &[id, config] : theirs.get("devices").members())
                    {
                        if (!devices.has(id) || time_of(config, "updatedAt") > time_of(devices.get(id), "updatedAt")) { devices.set(id, config); }
                    }
                    out.set("devices", devices);
                    const double created = time_of(*mine, "createdAt"), theirCreated = time_of(theirs, "createdAt");
                    if (created > 0 && created < theirCreated) { out.set("createdAt", mine->get("createdAt").str()); }
                }
                *mine = out;
            }
        };
        take("emulators", false);
        take("games", true);
        if (other.m_doc.get("version").num(2) > m_doc.get("version").num(2)) { m_doc.set("version", other.m_doc.get("version")); }
        prune_forgotten();
        return true;
    }

    bool Library::ensure_native_slot(const std::string &gameId, const SlotInfo &slot, const std::string &now, std::string &error)
    {
        if (!valid_slot_key(slot.key)) { error = "\"" + slot.key + "\" is not a usable save slot name"; return false; }
        Json *node = game_node(gameId);
        if (!node) { error = "the game is not in the library"; return false; }
        for (const Json &existing : node->get("slots").items()) { if (existing.get("key").str() == slot.key) { return false; } }
        node->member("slots").elements().push_back(slots_json({slot}).items()[0]);
        node->set("updatedAt", now);   // a shared setting changed: this must win the merge
        return true;
    }

    namespace
    {
        // The slots a profile has, whether its own or those of the profile it shares with.
        std::vector<SlotInfo> profile_slots(const GameInfo &game, const std::string &emulatorId)
        {
            for (const ProfileInfo &profile : game.profiles)
            {
                if (profile.emulator_id != emulatorId) { continue; }
                if (profile.share_with.empty()) { return profile.slots; }
                for (const ProfileInfo &target : game.profiles) { if (target.emulator_id == profile.share_with) { return target.slots; } }
            }
            return {};
        }

        std::string slot_word(const std::string &label)
        {
            std::string out;
            for (const char raw : label)
            {
                const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(raw)));
                if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) { out += c; }
                else if (!out.empty() && out.back() != '-') { out += '-'; }
            }
            while (!out.empty() && out.back() == '-') { out.pop_back(); }
            return out.empty() ? "saves" : out;
        }
    } // namespace

    // The node whose "slots" array holds the slots of the game's own save, or of an emulator's profile (the profile it shares with, if it shares).
    Json *Library::slots_holder(Json &game, const std::string &emulatorId)
    {
        if (emulatorId.empty()) { return &game; }
        Json *profile = nullptr;
        for (Json &candidate : game.member("emulators").elements()) { if (candidate.get("emulatorId").str() == emulatorId) { profile = &candidate; } }
        if (!profile) { return nullptr; }
        const std::string target = profile->get("shareWith").str();
        if (target.empty()) { return profile; }
        for (Json &candidate : game.member("emulators").elements()) { if (candidate.get("emulatorId").str() == target) { return &candidate; } }
        return nullptr;
    }

    std::vector<SlotInfo> Library::slots_of(const std::string &gameId, const std::string &emulatorId) const
    {
        GameInfo info;
        if (!game(gameId, info)) { return {}; }
        return emulatorId.empty() ? info.slots : profile_slots(info, emulatorId);
    }

    bool Library::edit_slot(const std::string &gameId, const std::string &emulatorId, const std::string &key, const std::string &label, const std::vector<std::string> &include,
                            const std::vector<std::string> &exclude, const std::string &now, std::string &error)
    {
        Json *node = game_node(gameId);
        if (!node || node->get("deleted").boolean()) { error = "the game is not in the library"; return false; }
        Json *holder = slots_holder(*node, emulatorId);
        if (!holder) { error = "the game has no such emulator profile"; return false; }
        for (Json &slot : holder->member("slots").elements())
        {
            if (slot.get("key").str() != key) { continue; }
            SlotInfo next{key, label.empty() ? key : label, include, exclude};
            Json replaced = slots_json({next}).items()[0];
            if (replaced.dump() == slot.dump()) { return false; }
            slot = replaced;
            node->set("updatedAt", now);
            return true;
        }
        error = "the game has no save location called \"" + key + "\"";
        return false;
    }

    bool Library::remove_slot(const std::string &gameId, const std::string &emulatorId, const std::string &key, const DeviceRef &device, const std::string &now, std::string &error)
    {
        Json *node = game_node(gameId);
        if (!node || node->get("deleted").boolean()) { error = "the game is not in the library"; return false; }
        Json *holder = slots_holder(*node, emulatorId);
        if (!holder) { error = "the game has no such emulator profile"; return false; }
        std::vector<Json> &list = holder->member("slots").elements();
        size_t at = list.size();
        for (size_t i = 0; i < list.size(); ++i) { if (list[i].get("key").str() == key) { at = i; } }
        if (at == list.size()) { error = "the game has no save location called \"" + key + "\""; return false; }
        if (list.size() < 2) { error = "a game keeps at least one save location"; return false; }
        list.erase(list.begin() + static_cast<std::ptrdiff_t>(at));
        Json &entry = node->member("devices").member(device.id);
        if (!device.id.empty() && entry.is_object())
        {
            Json &paths = emulatorId.empty() ? entry.member("paths") : entry.member("emulators").member(emulatorId).member("paths");
            if (paths.has(key)) { paths.remove(key); entry.set("updatedAt", now); }
        }
        node->set("updatedAt", now);
        return true;
    }

    bool Library::add_slot(const std::string &gameId, const std::string &emulatorId, const std::string &label, const DeviceRef &device, const std::string &path,
                           const std::string &now, std::string &key, std::string &error)
    {
        if (label.empty() || path.empty()) { error = "a save location needs a name and a folder"; return false; }
        Json *node = game_node(gameId);
        if (!node || node->get("deleted").boolean()) { error = "the game is not in the library"; return false; }
        Json *holder = slots_holder(*node, emulatorId);
        if (!holder) { error = "the game has no such emulator profile"; return false; }
        const std::string base = slot_word(label);
        std::string chosen = base;
        for (int n = 2;; ++n)
        {
            bool taken = false;
            for (const Json &existing : holder->get("slots").items()) { if (existing.get("key").str() == chosen) { taken = true; } }
            if (!taken) { break; }
            chosen = base + "-" + std::to_string(n);
        }
        holder->member("slots").elements().push_back(slots_json({SlotInfo{chosen, label, {}, {}}}).items()[0]);
        node->set("updatedAt", now);
        key = chosen;
        return set_slot_path(gameId, device, emulatorId, chosen, path, now, error) || error.empty();
    }

    bool Library::set_slot_path(const std::string &gameId, const DeviceRef &device, const std::string &emulatorId, const std::string &key, const std::string &path,
                                const std::string &now, std::string &error)
    {
        if (device.id.empty() || device.name.empty()) { error = "the device needs an id and a name"; return false; }
        if (!emulatorId.empty() && !valid_emulator_id(emulatorId)) { error = "\"" + emulatorId + "\" is not a usable emulator id"; return false; }
        if (!valid_slot_key(key)) { error = "\"" + key + "\" is not a usable save slot name"; return false; }
        Json *node = game_node(gameId);
        if (!node) { error = "the game is not in the library"; return false; }
        Json &entry = node->member("devices").member(device.id);
        bool changed = false;
        if (!entry.is_object()) { entry = Json::object(); entry.set("launchMode", "direct").set("paths", Json::object()); changed = true; }
        if (entry.get("deviceName").str() != device.name) { entry.set("deviceName", device.name); changed = true; }
        Json &target = emulatorId.empty() ? entry.member("paths") : entry.member("emulators").member(emulatorId).member("paths");
        if (path.empty()) { if (target.has(key)) { target.remove(key); changed = true; } }
        else if (target.get(key).str() != path || !target.has(key)) { target.set(key, path); changed = true; }
        if (changed) { entry.set("updatedAt", now); }
        return changed;
    }

    bool Library::ensure_emulator(const std::string &emulatorId, const EmulatorSpec &spec, const DeviceRef &device, const std::string &now, std::string &error)
    {
        if (!valid_emulator_id(emulatorId)) { error = "\"" + emulatorId + "\" is not a usable emulator id"; return false; }
        if (spec.name.empty() || device.id.empty()) { error = "the emulator needs a name and a device"; return false; }
        Json &list = m_doc.member("emulators");
        for (Json &emulator : list.elements())
        {
            if (emulator.get("id").str() != emulatorId) { continue; }
            if (emulator.get("devices").get(device.id).is_object()) { return false; }
            // Only this device's entry changes, so the emulator's own updatedAt stays (see the header).
            Json entry = Json::object();
            entry.set("updatedAt", now);
            emulator.member("devices").member(device.id) = entry;
            return true;
        }
        Json emulator = Json::object(), devices = Json::object(), entry = Json::object();
        entry.set("updatedAt", now);
        devices.set(device.id, entry);
        emulator.set("id", emulatorId).set("name", spec.name).set("devices", devices).set("createdAt", now).set("updatedAt", now);
        if (!spec.preset.empty()) { emulator.set("preset", spec.preset); }
        if (!spec.platforms.empty()) { emulator.set("platforms", strings_json(spec.platforms)); }
        list.elements().push_back(emulator);
        return true;
    }

    bool Library::ensure_profile(const std::string &gameId, const std::string &emulatorId, const SlotInfo &slot, const std::string &now, std::string &error)
    {
        if (!valid_emulator_id(emulatorId)) { error = "\"" + emulatorId + "\" is not a usable emulator id"; return false; }
        if (!valid_slot_key(slot.key)) { error = "\"" + slot.key + "\" is not a usable save slot name"; return false; }
        Json *node = game_node(gameId);
        if (!node) { error = "the game is not in the library"; return false; }
        Json &profiles = node->member("emulators");
        for (Json &profile : profiles.elements())
        {
            if (profile.get("emulatorId").str() != emulatorId) { continue; }
            // A profile that shares another's cloud save has the other's slots, and one that already has slots keeps them: nothing to add.
            if (!profile.get("shareWith").str().empty() || !profile.get("slots").items().empty()) { return false; }
            profile.set("slots", slots_json({slot}));
            node->set("updatedAt", now);
            return true;
        }
        Json profile = Json::object();
        profile.set("emulatorId", emulatorId).set("slots", slots_json({slot}));
        profiles.elements().push_back(profile);
        node->set("updatedAt", now);   // a shared setting changed: this must win the merge
        return true;
    }

    bool Library::clear_device_paths(const std::string &gameId, const DeviceRef &device, const std::string &emulatorId, const std::string &now, std::string &error)
    {
        Json *node = game_node(gameId);
        if (!node) { error = "the game is not in the library"; return false; }
        if (!node->get("devices").get(device.id).is_object()) { return false; }
        Json &entry = node->member("devices").member(device.id);
        bool changed = false;
        if (emulatorId.empty())
        {
            if (!entry.get("paths").members().empty()) { entry.member("paths") = Json::object(); changed = true; }
        }
        else if (entry.get("emulators").has(emulatorId)) { entry.member("emulators").remove(emulatorId); changed = true; }
        if (changed) { entry.set("updatedAt", now); }
        return changed;
    }

    bool Library::set_device_paths(const std::string &gameId, const DeviceRef &device, const std::string &emulatorId, const std::map<std::string, std::string> &paths,
                                   const std::string &now, std::string &error)
    {
        if (device.id.empty() || device.name.empty()) { error = "the device needs an id and a name"; return false; }
        if (!emulatorId.empty() && !valid_emulator_id(emulatorId)) { error = "\"" + emulatorId + "\" is not a usable emulator id"; return false; }
        Json *node = game_node(gameId);
        if (!node) { error = "the game is not in the library"; return false; }
        Json &entry = node->member("devices").member(device.id);
        bool changed = false;
        if (!entry.is_object()) { entry = Json::object(); entry.set("launchMode", "direct").set("paths", Json::object()); changed = true; }
        if (entry.get("deviceName").str() != device.name) { entry.set("deviceName", device.name); changed = true; }
        Json wanted = Json::object();
        for (const auto &[slot, path] : paths) { wanted.set(slot, path); }
        Json &target = emulatorId.empty() ? entry.member("paths") : entry.member("emulators").member(emulatorId).member("paths");
        if (target.dump() != wanted.dump()) { target = wanted; changed = true; }
        if (changed) { entry.set("updatedAt", now); }   // this device's entry only: the game's own updatedAt stays
        return changed;
    }

    namespace
    {
        LaunchConfig read_launch(const Json &node)
        {
            LaunchConfig out;
            out.exe          = node.get("exe").str();
            out.args         = node.get("args").str();
            out.work_dir     = node.get("workDir").str();
            out.wait_process = node.get("waitProcess").str();
            for (const auto &[key, value] : node.get("env").members()) { out.env[key] = value.str(); }
            return out;
        }

        // Writes the fields that have a value and takes out the ones that do not; any other field of the node (and its place in the file) is left as it was.
        bool write_launch(Json &node, const LaunchConfig &config)
        {
            bool changed = false;
            auto put = [&](const char *key, const std::string &value)
            {
                if (value.empty()) { if (node.has(key)) { node.remove(key); changed = true; } }
                else if (node.get(key).str() != value) { node.set(key, value); changed = true; }
            };
            put("exe", config.exe);
            put("args", config.args);
            put("workDir", config.work_dir);
            put("waitProcess", config.wait_process);
            Json env = Json::object();
            for (const auto &[key, value] : config.env) { env.set(key, value); }
            if (config.env.empty()) { if (node.has("env")) { node.remove("env"); changed = true; } }
            else if (node.get("env").dump() != env.dump()) { node.set("env", env); changed = true; }
            return changed;
        }
    } // namespace

    bool Library::launch_settings(const std::string &gameId, const std::string &deviceId, const std::string &emulatorId, LaunchConfig &game, LaunchConfig &emulator) const
    {
        const Json *node = game_node(gameId);
        if (!node) { return false; }
        const Json &entry = node->get("devices").get(deviceId);
        if (emulatorId.empty()) { game = read_launch(entry); return true; }
        game = LaunchConfig{};
        game.rom = entry.get("emulators").get(emulatorId).get("rom").str();
        emulator = LaunchConfig{};
        for (const Json &record : m_doc.get("emulators").items())
        {
            if (record.get("id").str() == emulatorId) { emulator = read_launch(record.get("devices").get(deviceId)); break; }
        }
        return true;
    }

    bool Library::set_launch(const std::string &gameId, const DeviceRef &device, const std::string &emulatorId, const LaunchConfig &game, const LaunchConfig &emulator,
                             const std::string &now, std::string &error)
    {
        if (device.id.empty() || device.name.empty()) { error = "the device needs an id and a name"; return false; }
        if (!emulatorId.empty() && !valid_emulator_id(emulatorId)) { error = "\"" + emulatorId + "\" is not a usable emulator id"; return false; }
        Json *node = game_node(gameId);
        if (!node) { error = "the game is not in the library"; return false; }
        Json &entry = node->member("devices").member(device.id);
        bool changed = false, emulatorChanged = false;
        if (!entry.is_object()) { entry = Json::object(); entry.set("launchMode", "direct").set("paths", Json::object()); changed = true; }
        if (entry.get("deviceName").str() != device.name) { entry.set("deviceName", device.name); changed = true; }
        if (emulatorId.empty())
        {
            if (write_launch(entry, game)) { changed = true; }
        }
        else
        {
            Json &profile = entry.member("emulators").member(emulatorId);
            if (!profile.is_object()) { profile = Json::object(); profile.set("paths", Json::object()); changed = true; }
            if (game.rom.empty()) { if (profile.has("rom")) { profile.remove("rom"); changed = true; } }
            else if (profile.get("rom").str() != game.rom) { profile.set("rom", game.rom); changed = true; }
            Json *record = nullptr;
            for (Json &candidate : m_doc.member("emulators").elements()) { if (candidate.get("id").str() == emulatorId) { record = &candidate; break; } }
            if (!record) { if (!emulator.empty()) { error = "the emulator is not in the library"; return false; } }
            else
            {
                Json &deviceEntry = record->member("devices").member(device.id);
                if (!deviceEntry.is_object()) { deviceEntry = Json::object(); emulatorChanged = true; }
                if (write_launch(deviceEntry, emulator)) { emulatorChanged = true; }
                if (emulatorChanged) { deviceEntry.set("updatedAt", now); }   // this device's entry in the emulator only: the emulator's own updatedAt stays
            }
        }
        if (changed) { entry.set("updatedAt", now); }
        return changed || emulatorChanged;
    }

    namespace
    {
        // Which of a game's several slots this device syncs when nothing says: the one it already has a folder for, else the first.
        SlotInfo primary_slot(const std::vector<SlotInfo> &slots, const std::map<std::string, std::string> &paths)
        {
            for (const SlotInfo &slot : slots) { const auto found = paths.find(slot.key); if (found != paths.end() && !found->second.empty()) { return slot; } }
            return slots.front();
        }

        // The slots the registration did not pick, with this device's folder for each that has one.
        void fill_others(const Library &library, Registration &result, const DeviceRef &device, const std::string &emulatorId)
        {
            const std::map<std::string, std::string> paths = library.device_paths(result.game_id, device.id, emulatorId);
            for (const SlotInfo &slot : library.slots_of(result.game_id, emulatorId))
            {
                if (slot.key == result.slot.key) { continue; }
                result.others.push_back(slot);
                const auto found = paths.find(slot.key);
                if (found != paths.end() && !found->second.empty()) { result.other_paths[slot.key] = found->second; }
            }
        }
    } // namespace

    bool register_native_game(Library &library, const DeviceRef &device, const std::string &gameName, const std::string &storeAppId,
                              const std::string &savePath, const std::string &slotKey, const std::string &now, Registration &out, std::string &error,
                              const std::vector<std::string> &slotInclude, const std::vector<std::string> &slotExclude, const std::string &gameId)
    {
        Registration result;
        error.clear();
        GameInfo game;
        if (!gameId.empty() && !(library.game(gameId, game) && !game.deleted)) { error = "That game is no longer in the shared library. If it was deleted, restore it from Settings > Trash, or stop syncing it here."; return false; }
        const bool existing = !gameId.empty() || library.find_game(storeAppId, gameName, game);
        if (existing)
        {
            result.game_id = game.id;
            if (!slotKey.empty())
            {
                for (const SlotInfo &slot : game.slots) { if (slot.key == slotKey) { result.slot = slot; } }
                if (result.slot.key.empty()) { result.slot = SlotInfo{slotKey, "Saves", slotInclude, slotExclude}; }   // added below
            }
            else if (game.slots.size() == 1) { result.slot = game.slots[0]; }
            else if (game.slots.empty()) { result.slot = SlotInfo{"saves", "Saves", slotInclude, slotExclude}; }
            else { result.slot = primary_slot(game.slots, library.device_paths(game.id, device.id, "")); }   // several: the one this device already has a folder for, else the first
        }
        else
        {
            result.game_id = library.add_game(gameName, storeAppId, device.id, now, error);
            if (result.game_id.empty()) { return false; }
            result.created = true;
            result.slot = SlotInfo{slotKey.empty() ? "saves" : slotKey, "Saves", slotInclude, slotExclude};
        }
        if (!library.register_device(device, now, error) && !error.empty()) { return false; }
        if (!library.ensure_native_slot(result.game_id, result.slot, now, error) && !error.empty()) { return false; }
        if (!library.set_slot_path(result.game_id, device, "", result.slot.key, savePath, now, error) && !error.empty()) { return false; }
        fill_others(library, result, device, "");
        result.cloud_key = result.game_id;
        if (library.game(result.game_id, game)) { result.name = game.name; result.store_app_id = game.store_app_id; }
        out = std::move(result);
        return true;
    }


    bool register_game(Library &library, const DeviceRef &device, const GameSpec &spec, bool move, const std::string &now, Registration &out, std::string &error)
    {
        error.clear();
        if (spec.group == Group::PcCompatible)
        {
            if (!register_native_game(library, device, spec.name, spec.store_app_id, spec.save_path, spec.slot_key, now, out, error, spec.slot_include, spec.slot_exclude, spec.game_id)) { return false; }
            out.group = Group::PcCompatible;
            if (move && !spec.emulator.name.empty())
            {
                // Out of the emulation profile it was in (only that one: this device may have the game in another emulator too).
                EmulatorInfo known;
                const std::string id = library.find_emulator(spec.emulator.preset, spec.emulator.name, known) ? known.id : emulator_id_for(spec.emulator.name);
                if (!library.clear_device_paths(out.game_id, device, id, now, error) && !error.empty()) { return false; }
            }
            return true;
        }

        if (spec.emulator.name.empty()) { error = "an emulation save needs the name of its emulator or console"; return false; }
        Registration result;
        result.group = Group::Emulation;
        GameInfo game;
        if (!spec.game_id.empty())
        {
            if (!(library.game(spec.game_id, game) && !game.deleted)) { error = "That game is no longer in the shared library. If it was deleted, restore it from Settings > Trash, or stop syncing it here."; return false; }
            result.game_id = game.id;
        }
        else if (library.find_game(spec.store_app_id, spec.name, game)) { result.game_id = game.id; }
        else
        {
            result.game_id = library.add_game(spec.name, spec.store_app_id, device.id, now, error);
            if (result.game_id.empty()) { return false; }
            result.created = true;
        }
        EmulatorInfo known;
        const bool emulatorExists = library.find_emulator(spec.emulator.preset, spec.emulator.name, known);
        result.emulator_id = emulatorExists ? known.id : emulator_id_for(spec.emulator.name);

        // The slot: the profile's own if it has one (a game with several needs one named), else the one asked for, else "saves".
        library.game(result.game_id, game);
        const std::vector<SlotInfo> existing = profile_slots(game, result.emulator_id);
        if (!spec.slot_key.empty()) { result.slot = SlotInfo{spec.slot_key, "Saves", spec.slot_include, spec.slot_exclude}; for (const SlotInfo &s : existing) { if (s.key == spec.slot_key) { result.slot = s; } } }
        else if (existing.size() == 1) { result.slot = existing[0]; }
        else if (existing.empty()) { result.slot = SlotInfo{"saves", "Saves", spec.slot_include, spec.slot_exclude}; }
        else { result.slot = primary_slot(existing, library.device_paths(result.game_id, device.id, result.emulator_id)); }

        if (!library.register_device(device, now, error) && !error.empty()) { return false; }
        // An emulator that is already in the library (someone's Eden) is theirs: this device's save joins its folder, it does not claim to have it installed.
        if (!emulatorExists && !library.ensure_emulator(result.emulator_id, spec.emulator, device, now, error) && !error.empty()) { return false; }
        if (!library.ensure_profile(result.game_id, result.emulator_id, result.slot, now, error) && !error.empty()) { return false; }
        if (!library.set_slot_path(result.game_id, device, result.emulator_id, result.slot.key, spec.save_path, now, error) && !error.empty()) { return false; }
        fill_others(library, result, device, result.emulator_id);
        if (move && !library.clear_device_paths(result.game_id, device, "", now, error) && !error.empty()) { return false; }   // out of the PC group
        result.cloud_key = library.cloud_key(result.game_id, result.emulator_id);
        if (library.game(result.game_id, game)) { result.name = game.name; result.store_app_id = game.store_app_id; }
        out = std::move(result);
        return true;
    }

    Group group_for(const Location &location)
    {
        if (location.group == "pc") { return Group::PcCompatible; }
        if (location.group == "emulation") { return Group::Emulation; }
        if (!location.emulator.empty()) { return Group::Emulation; }   // a save the recipe says belongs to an emulator or a core
        const std::string &p = location.platform;
        if (p == "mac" || p == "windows" || p == "linux") { return Group::PcCompatible; }
        // The console's own save data (a retail Switch game) is a console save, unless the recipe says it is the PC's (Stardew's is).
        for (const std::string &path : location.paths) { if (path.compare(0, 7, "nxsave:") == 0) { return Group::Emulation; } }
        // Anything else on a Switch or a handheld is a plain folder of a program that runs there itself: a homebrew port, a PortMaster port. It is the same game as the PC
        // one and shares its save (converted at the edge if its form differs), never an emulation save.
        return Group::PcCompatible;
    }

    std::string default_emulator_name(const Location &location)
    {
        if (!location.emulator.empty()) { return location.emulator; }   // the recipe says which emulator or console the save belongs to
        return location.platform == "switch" ? std::string("Nintendo Switch (console)") : std::string();
    }

    bool bind_game(Cloud &cloud, const BindRequest &request, Registration &out, std::string &error)
    {
        return update_library(cloud, [&](Library &library, std::string &e) { return register_game(library, request.device, request.game, request.move, request.now, out, e); }, error);
    }

    namespace
    {
        Result read_text(Cloud &cloud, std::string &out)
        {
            if (!cloud.own_library) { return cloud.read(LIBRARY_PATH, out); }
            Result result = cloud.own_library->read(out);
            if (result != Result::NotFound) { return result; }
            // The first time: this device's own library starts as the shared one is now.
            result = cloud.read(LIBRARY_PATH, out);
            if (result == Result::Ok && !cloud.own_library->write(out)) { return Result::Error; }
            return result;
        }
        bool write_text(Cloud &cloud, const std::string &text) { return cloud.own_library ? cloud.own_library->write(text) : cloud.write(LIBRARY_PATH, text); }
    } // namespace

    bool read_library(Cloud &cloud, Library &out, std::string &error)
    {
        std::string text;
        const Result result = read_text(cloud, text);
        if (result == Result::Error) { error = "could not reach the cloud"; return false; }
        if (result == Result::NotFound) { text.clear(); }
        return Library::parse(text, out, error);
    }

    bool update_library(Cloud &cloud, const std::function<bool(Library &, std::string &)> &edit, std::string &error)
    {
        for (int attempt = 0; attempt < 4; ++attempt)
        {
            std::string startText;
            const Result first = read_text(cloud, startText);
            if (first == Result::Error) { error = "could not reach the cloud"; return false; }
            if (first == Result::NotFound) { startText.clear(); }
            Library library;
            if (!Library::parse(startText, library, error)) { return false; }
            if (library.read_only()) { error = NEWER_LIBRARY_MESSAGE; return false; }
            const std::string before = library.dump();
            error.clear();
            if (!edit(library, error)) { if (error.empty()) { error = "the change was refused"; } return false; }
            const std::string after = library.dump();
            if (after == before) { return true; }

            // Written only if nobody else wrote since: their change must not be lost to ours.
            std::string again;
            const Result second = read_text(cloud, again);
            if (second == Result::Error) { error = "could not reach the cloud"; return false; }
            if (second == Result::NotFound) { again.clear(); }
            if (again != startText) { continue; }
            if (!write_text(cloud, after)) { error = "could not write library.json"; return false; }
            return true;
        }
        error = "library.json keeps changing under us; try again";
        return false;
    }
} // namespace gss::carryover

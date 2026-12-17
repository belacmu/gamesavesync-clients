#include "gss/recipe.hpp"

#include "gss/json.hpp"
#include "gss/util.hpp"

#include <algorithm>

namespace gss
{
    const Location *Recipe::find_location(const std::string &locationId) const
    {
        for (const Location &location : locations)
        {
            if (location.id == locationId) { return &location; }
        }
        return nullptr;
    }

    const Transform *Recipe::find_transform(const std::string &fromLocation, const std::string &toLocation) const
    {
        for (const Transform &transform : transforms)
        {
            const bool fromOk = std::find(transform.from.begin(), transform.from.end(), fromLocation) != transform.from.end();
            const bool toOk   = std::find(transform.to.begin(), transform.to.end(), toLocation) != transform.to.end();
            if (fromOk && toOk) { return &transform; }
        }
        return nullptr;
    }

    std::vector<const Location *> Recipe::for_platform(const std::string &platform) const
    {
        // Exact matches first, then the platform's family: a handheld Linux distribution (knulli, muos, rocknix, batocera,
        // steamdeck) also uses a recipe's plain "linux" locations, so a recipe written for Linux works on a handheld.
        std::vector<const Location *> found;
        for (const Location &location : locations)
        {
            if (location.platform == platform) { found.push_back(&location); }
        }
        const bool linuxFamily = platform == "knulli" || platform == "baseos" || platform == "muos" || platform == "rocknix" || platform == "batocera" || platform == "steamdeck";
        if (linuxFamily)
        {
            for (const Location &location : locations)
            {
                if (location.platform == "linux") { found.push_back(&location); }
            }
        }
        return found;
    }

    static std::vector<std::string> strings_of(const Json &array)
    {
        std::vector<std::string> out;
        for (const Json &item : array.items())
        {
            if (item.is_string()) { out.push_back(item.str()); }
        }
        return out;
    }

    // Accepts "a" or ["a","b"].
    static std::vector<std::string> one_or_many(const Json &value)
    {
        if (value.is_string()) { return {value.str()}; }
        return strings_of(value);
    }

    bool parse_recipe(const std::string &text, Recipe &out, std::string &error)
    {
        Json root;
        std::string parseError;
        if (!Json::parse(text, root, &parseError)) { error = "recipe is not valid JSON: " + parseError; return false; }
        if (!root.is_object()) { error = "recipe must be a JSON object"; return false; }

        Recipe recipe;
        recipe.id    = root.get("id").str();
        recipe.name  = root.get("name").str();
        recipe.notes = root.get("notes").str();
        recipe.revision = static_cast<int>(root.get("revision").num(0));
        const Json &summary = root.get("summary");
        if (summary.is_object())
        {
            recipe.summary.file     = summary.get("file").str();
            recipe.summary.progress = summary.get("progress").str();
            for (const Json &field : summary.get("fields").items())
            {
                SummaryField f;
                f.tag   = field.get("tag").str();
                f.label = field.get("label").str();
                f.kind  = field.get("kind").str("text");
                if (!f.tag.empty()) { recipe.summary.fields.push_back(f); }
            }
        }
        if (recipe.id.empty() || slug(recipe.id) != recipe.id) { error = "recipe id must be a lowercase slug"; return false; }
        if (recipe.name.empty()) { recipe.name = recipe.id; }

        {
            const Json &steam = root.get("links").get("steam");
            if (steam.is_number()) { recipe.store_app_id = std::to_string(static_cast<long long>(steam.num())); }
            else if (steam.is_string()) { recipe.store_app_id = steam.str(); }
        }
        for (const Json &entry : root.get("locations").items())
        {
            Location location;
            location.id       = entry.get("id").str();
            location.platform = entry.get("platform").str();
            location.kind     = entry.get("kind").str("folder");
            location.app      = entry.get("app").str();
            location.paths    = strings_of(entry.get("paths"));
            location.include  = strings_of(entry.get("include"));
            location.exclude  = strings_of(entry.get("exclude"));
            location.version  = entry.get("version").str();
            location.status   = entry.get("status").str().empty() ? "untested" : entry.get("status").str();
            location.status_note = entry.get("status_note").str();
            location.processes = strings_of(entry.get("processes"));
            location.group     = entry.get("group").str();
            location.emulator  = entry.get("emulator").str();
            {
                const Json &launch        = entry.get("launch");
                location.launch.exe          = launch.get("exe").str();
                location.launch.args         = launch.get("args").str();
                location.launch.work_dir     = launch.get("workDir").str();
                location.launch.wait_process = launch.get("waitProcess").str();
                location.launch.rom          = launch.get("rom").str();
                for (const auto &[key, value] : launch.get("env").members()) { location.launch.env[key] = value.str(); }
            }
            if (!location.group.empty() && location.group != "pc" && location.group != "emulation") { error = "a location's group is \"pc\" or \"emulation\""; return false; }
            if (location.kind.empty()) { location.kind = "folder"; }
            if (location.id.empty() || location.platform.empty()) { error = "every location needs an id and a platform"; return false; }
            if (location.include.empty()) { location.include.push_back("*"); }
            recipe.locations.push_back(std::move(location));
        }
        if (recipe.locations.empty()) { error = "recipe has no locations"; return false; }

        for (const Json &entry : root.get("transforms").items())
        {
            Transform transform;
            transform.from = one_or_many(entry.get("from"));
            transform.to   = one_or_many(entry.get("to"));
            if (transform.from.empty() || transform.to.empty()) { error = "a transform needs from and to"; return false; }
            for (const std::string &id : transform.from) { if (!recipe.find_location(id)) { error = "a transform names an unknown location: " + id; return false; } }
            for (const std::string &id : transform.to) { if (!recipe.find_location(id)) { error = "a transform names an unknown location: " + id; return false; } }
            for (const Json &step : entry.get("steps").items())
            {
                TransformStep parsed;
                parsed.op    = step.get("op").str();
                parsed.match = strings_of(step.get("match"));
                parsed.skip  = strings_of(step.get("skip"));
                if (parsed.op != "zlib_inflate" && parsed.op != "zlib_deflate") { error = "unknown transform step: " + parsed.op; return false; }
                if (parsed.match.empty()) { parsed.match.push_back("*"); }
                transform.steps.push_back(std::move(parsed));
            }
            recipe.transforms.push_back(std::move(transform));
        }

        out = std::move(recipe);
        return true;
    }
} // namespace gss

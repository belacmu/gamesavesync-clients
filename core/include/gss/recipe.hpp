// A recipe says where a game's saves live and what to include. Plain data (JSON), never code.
#pragma once
#include "gss/launch.hpp"

#include <string>
#include <vector>

namespace gss
{
    struct Location
    {
        std::string id;        // "switch-nx", "mac-portable"
        std::string platform;  // "switch", "mac", "windows", "linux", "knulli"...
        std::string kind;      // "folder" (default) or "switch-savedata"
        std::string app;
        std::vector<std::string> paths;    // suggestions, tried in order
        std::vector<std::string> include;  // patterns relative to the save root
        std::vector<std::string> exclude;
        std::string version;               // informational
        std::string status;                // how far this location has been tried on a real device: "verified", "partial", "untested" (default) or "guess"
        std::string status_note;           // one sentence saying what was seen
        std::vector<std::string> processes;   // program names of the game; the app waits for them to close before replacing saves
        /// Which cloud folder a device with this location uses when it shares saves through a Carryover-style library: "pc" = the game's own folder, shared with
        /// the PC (the save here is the PC's form, or a transform converts it); "emulation" = an emulator or console profile of its own. Empty: not said, and a
        /// save that is not said to be PC-compatible is treated as an emulation save, never put in the PC's folder.
        std::string group;
        /// For a save kept as an emulator's: the emulator or console it belongs to ("RetroArch mGBA", "Nintendo Switch (console)"). Devices that name the same one share a
        /// cloud folder. Empty: a Switch's own saves are the console's, anything else has to say.
        std::string emulator;
        /// How a device with this location starts the game from the app, in Carryover's words (see launch.hpp): the exe and args are what is run (a port's script, an
        /// emulator's program with "{rom}" in its args, "switch:<title id>" for a Switch title), `rom` the game's file for an emulator. Written into library.json for this
        /// device when the game is registered. Empty: the app cannot start this game here.
        carryover::LaunchConfig launch;
    };

    /// One edit applied to files while a save moves between two locations.
    struct TransformStep
    {
        std::string op;                    // "zlib_inflate", "zlib_deflate"
        std::vector<std::string> match;    // files it applies to (default: all)
        std::vector<std::string> skip;     // files it leaves alone
    };

    /// Applied by the device that RECEIVES a version, when the version came from one of `from` and lands on one of `to`.
    struct Transform
    {
        std::vector<std::string> from;     // location ids
        std::vector<std::string> to;
        std::vector<TransformStep> steps;
    };

    /// How to describe how far a save has got, from a plain-text file the game keeps inside the save (see summary.hpp).
    struct SummaryField
    {
        std::string label;   // "day": shown before the value; empty shows the value alone
        std::string tag;     // the XML tag to read, for example "farmName"
        std::string kind;    // "text" (default), "number", "hours" (milliseconds shown as hours) or "season" (0 to 3)
    };

    struct SummarySpec
    {
        std::string file;                    // pattern of the file to read, for example "*/SaveGameInfo"
        std::string progress;                // tag holding a number to compare saves by (more is further along)
        std::vector<SummaryField> fields;
    };

    struct Recipe
    {
        std::string id;
        std::string name;
        std::vector<Location> locations;
        std::vector<Transform> transforms;
        std::string notes;
        std::string store_app_id;  // the game's Steam app id when the recipe says so ("links": {"steam": 413150}); how a shared library recognises the game
        int revision{0};          // bumped whenever the recipe changes; when two copies of a recipe exist (built in, updated) the higher one is used
        SummarySpec summary;

        const Location *find_location(const std::string &locationId) const;
        /// The transform for a save moving from one location to another, or null for a straight copy.
        const Transform *find_transform(const std::string &fromLocation, const std::string &toLocation) const;
        /// The locations that exist for a platform, in recipe order.
        std::vector<const Location *> for_platform(const std::string &platform) const;
    };

    bool parse_recipe(const std::string &json, Recipe &out, std::string &error);
} // namespace gss

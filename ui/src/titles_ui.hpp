// The games installed on a console (the Switch), as something to add: no recipe needed. A game's save data is the console's own, kept as the console's copy
// (the "Nintendo Switch (console)" profile of Carryover's library), and the game is started by its title id. A recipe that already knows the title (Stardew's, which
// shares the PC's save) is used instead, so what it knows comes along.
#pragma once
#include "gssui/app.hpp"

#include "gss/launch.hpp"

#include <string>
#include <vector>

namespace gssui
{
    struct Model;

    /// A title that a recipe here already covers (some location's save is `nxsave:<id>`): its recipe id, and whether it is already added. False if no recipe knows it.
    bool title_recipe(const Model &model, const std::string &titleId, std::string &recipeId, bool &added);

    /// What choosing the title will do, for the list: "shared with the PC's save" (a recipe that maps it to the PC), "homebrew" (a recipe that starts it as a shortcut for a
    /// program whose saves are on the SD card), or "" (nothing is known: it is kept as the console's own copy).
    std::string title_hint(const Model &model, const std::string &titleId);

    /// The recipe to add for an installed title: the one that already covers it, else one made on the spot (the title's save data, every file in it; the Steam id from the
    /// game database when it knows the game, so a PC copy can be found in the shared library). "" with the reason if it cannot be done.
    std::string recipe_from_title(Model &model, const TitleInfo &title, std::string &error);

    /// A recipe for a program the person names (a homebrew program): this platform's location with no folder yet (the add screen asks for it next). False, with the reason,
    /// if the recipe cannot be written. Returns the recipe id, or "".
    std::string recipe_for_name(Model &model, const std::string &name, std::string &error);

    /// Says how this device starts a game: the launch of this platform's location ("switch:<title id>" for a HOME-menu shortcut, a .nro path for a homebrew program, an
    /// emulator's program with the game's file). It is kept in this device's own settings, so it works for a recipe that came with the app too. False, with the reason,
    /// if it cannot.
    bool set_recipe_launch(Model &model, const std::string &recipeId, const std::string &exe, std::string &error);
    bool set_recipe_launch(Model &model, const std::string &recipeId, const gss::carryover::LaunchConfig &launch, std::string &error);
    /// ... and the program names the game runs as (what the background program watches to see it close: "cmdline:<text in its command line>").
    bool set_recipe_launch(Model &model, const std::string &recipeId, const gss::carryover::LaunchConfig &launch, const std::vector<std::string> &processes, std::string &error);

    /// How a launch script is started on this device: by the frontend's own port launcher when it has one, else by itself. Also the program name the background program
    /// watches ("cmdline:<its folder and file>").
    void script_launch(const Model &model, const std::string &script, gss::carryover::LaunchConfig &launch, std::vector<std::string> &processes);

    /// True for a title that is a shortcut to a homebrew program (a forwarder), not a game: a recipe here starts it for a folder of saves, or its id does not look like a
    /// retail game's. A guess for a title nothing knows; the next question (where are its saves) is how a wrong guess is put right.
    bool title_is_shortcut(const Model &model, const TitleInfo &title);

    /// A game's name from the name of its file: no folder, no extension, no tags in brackets ("Super Game (USA) [!].gba" -> "Super Game").
    std::string name_from_file(const std::string &path);

    /// A recipe for a game played in an emulator from a game file: this platform's location as that emulator's save (the group "emulation"), with only the files named after
    /// the game file included, and the emulator's likely save `folders` (the add screen offers them, and asks for another if none fits). "" with the reason if it cannot be written.
    std::string recipe_for_rom(Model &model, const std::string &name, const std::string &romFile, const std::string &emulator, const std::vector<std::string> &folders, std::string &error);

    /// The installed titles that are not added yet, by name.
    std::vector<TitleInfo> titles_to_add(const Model &model, const std::vector<TitleInfo> &all);
} // namespace gssui

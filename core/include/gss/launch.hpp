// Starting a game: what to run, written down the way Carryover (github.com/akfaiz/carryover) writes it in library.json, so the decision "how is this game started on
// this device" is made once, here, and each platform only supplies the act of starting a process (or asking the system to start a title).
//
// Carryover's shape: a game's entry for a device (`devices.<id>`) holds `exe`, `args`, `workDir`, `env`, `waitProcess` and `launchMode`. A game played in an emulator keeps
// the emulator's command on the emulator's own device entry (`emulators[].devices.<id>`: exe, args with a `{rom}` placeholder, workDir, env, waitProcess) and the game's file
// for it on the game's device entry (`devices.<id>.emulators.<emulator id>.rom`). Another device's entry is never read or changed: a PC's `exe` means nothing here.
//
// Platform differences are data, not code: a recipe says, per location, how that platform starts the game (a handheld's port script, a Switch title id), and registration
// writes it into this device's entry. A Switch title is written as exe "switch:<16 hex digits>"; Carryover's own apps only ever read their own device's entry.
#pragma once
#include <map>
#include <string>
#include <vector>

namespace gss
{
    /// What to start.
    struct LaunchSpec
    {
        std::string exe;                          // a program, a script, or "switch:<title id>" for a Switch title
        std::vector<std::string> args;
        std::string work_dir;                     // "" = the program's own folder
        std::map<std::string, std::string> env;   // added to the environment
        std::string wait_process;                 // for launchers that exit at once: the process whose end is the end of the session
        int appear_seconds{90};                   // how long that process may take to show up
        bool empty() const { return exe.empty(); }
        /// For a Switch title: its id ("0100E65002BB8000"), else "".
        std::string switch_title() const;
        /// A Switch homebrew program (a file ending in .nro): started by chain-loading it, and ended with the homebrew session it runs in, not by a process of its own.
        bool homebrew() const;
    };

    /// Splits a command line the way Carryover does (launcher.SplitArgs): spaces separate, single and double quotes group, a backslash escapes a quote or a backslash
    /// inside double quotes. False, with a reason, for an unterminated quote.
    bool split_args(const std::string &text, std::vector<std::string> &out, std::string &error);

    /// "{home}" and a leading "~" become `home`; "{rom}" is left alone. Everything else is as written.
    std::string expand_launch_path(const std::string &text, const std::string &home);
} // namespace gss

namespace gss::carryover
{
    /// A device's launch settings for a game, as written in library.json.
    struct LaunchConfig
    {
        std::string exe;
        std::string args;                         // one command line, as Carryover keeps it
        std::string work_dir;
        std::map<std::string, std::string> env;
        std::string wait_process;
        std::string rom;                          // emulator profiles only: the game's file, put where "{rom}" stands in the emulator's args
        bool empty() const { return exe.empty() && args.empty() && work_dir.empty() && env.empty() && wait_process.empty() && rom.empty(); }
        bool operator==(const LaunchConfig &o) const { return exe == o.exe && args == o.args && work_dir == o.work_dir && env == o.env && wait_process == o.wait_process && rom == o.rom; }
    };

    /// What to run, from the settings a device has for a game. For an emulator profile `emulator` is the emulator's command on this device and `game` carries the rom;
    /// for the game itself `emulator` is not used. False, with the reason in words, if there is nothing to run or the arguments cannot be read.
    bool make_launch_spec(const LaunchConfig &game, const LaunchConfig *emulator, const std::string &home, LaunchSpec &out, std::string &error);
} // namespace gss::carryover

#include "gss/launch.hpp"

namespace gss
{
    std::string LaunchSpec::switch_title() const
    {
        if (exe.compare(0, 7, "switch:") != 0 || exe.size() != 7 + 16) { return {}; }
        for (size_t i = 7; i < exe.size(); ++i)
        {
            const char c = exe[i];
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) { return {}; }
        }
        return exe.substr(7);
    }

    bool LaunchSpec::homebrew() const
    {
        if (exe.size() < 5 || switch_title().size() > 0) { return false; }
        const std::string tail = exe.substr(exe.size() - 4);
        return (tail[0] == '.') && (tail[1] == 'n' || tail[1] == 'N') && (tail[2] == 'r' || tail[2] == 'R') && (tail[3] == 'o' || tail[3] == 'O');
    }

    // A port of Carryover's launcher.SplitArgs (internal/launcher/launcher.go). Quotes and backslashes are ASCII, so working on bytes gives what working on runes gives.
    bool split_args(const std::string &text, std::vector<std::string> &out, std::string &error)
    {
        out.clear();
        std::string current;
        bool inArg = false;
        char quote = 0;
        for (size_t i = 0; i < text.size(); ++i)
        {
            const char c = text[i];
            if (quote != 0)
            {
                if (c == quote) { quote = 0; }
                else if (c == '\\' && quote == '"' && i + 1 < text.size() && (text[i + 1] == '"' || text[i + 1] == '\\')) { ++i; current += text[i]; }
                else { current += c; }
            }
            else if (c == '"' || c == '\'') { quote = c; inArg = true; }
            else if (c == ' ' || c == '\t' || c == '\n')
            {
                if (inArg) { out.push_back(current); current.clear(); inArg = false; }
            }
            else { current += c; inArg = true; }
        }
        if (quote != 0) { out.clear(); error = "unterminated quote in arguments"; return false; }
        if (inArg) { out.push_back(current); }
        return true;
    }

    std::string expand_launch_path(const std::string &text, const std::string &home)
    {
        std::string out;
        for (size_t i = 0; i < text.size();)
        {
            if (text.compare(i, 6, "{home}") == 0 && !home.empty()) { out += home; i += 6; }
            else { out += text[i]; ++i; }
        }
        if (!home.empty() && (out == "~" || out.compare(0, 2, "~/") == 0)) { out = home + out.substr(1); }
        return out;
    }
} // namespace gss

namespace gss::carryover
{
    bool make_launch_spec(const LaunchConfig &game, const LaunchConfig *emulator, const std::string &home, LaunchSpec &out, std::string &error)
    {
        out = LaunchSpec{};
        const LaunchConfig &command = emulator ? *emulator : game;   // an emulator profile runs the emulator's command, the game only supplies its file
        if (command.exe.empty()) { error = emulator ? "the emulator has no program set on this device" : "no way to start this game is set on this device"; return false; }
        out.exe          = command.exe.compare(0, 7, "switch:") == 0 ? command.exe : expand_launch_path(command.exe, home);
        out.work_dir     = expand_launch_path(command.work_dir, home);
        out.env          = command.env;
        out.wait_process = command.wait_process;
        std::vector<std::string> args;
        if (!split_args(command.args, args, error)) { return false; }
        if (emulator)
        {
            const std::string rom = expand_launch_path(game.rom, home);
            bool used = false;
            for (std::string &arg : args)
            {
                size_t at = 0;
                while ((at = arg.find("{rom}", at)) != std::string::npos) { arg.replace(at, 5, rom); at += rom.size(); used = true; }
            }
            if (!used && !rom.empty()) { args.push_back(rom); }   // an emulator whose command does not say where the file goes gets it last, as Carryover does
        }
        out.args = std::move(args);
        return true;
    }
} // namespace gss::carryover

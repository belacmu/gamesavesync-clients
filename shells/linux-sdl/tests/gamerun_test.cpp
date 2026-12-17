// The handheld's game runner: starts programs, reports failures in words, waits for a launcher's real game process. Plain POSIX; runs on a Mac or Linux.
//   clang++ -std=c++17 -I../../core/include -I.. tests/gamerun_test.cpp ../../core/src/launch.cpp -o /tmp/gamerun_test && /tmp/gamerun_test
#include "../gamerun.hpp"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <thread>

using gssdesktop::GameRunner;

static int checks = 0, failures = 0;
static void check(bool ok, const std::string &what) { ++checks; if (!ok) { ++failures; std::printf("  FAIL %s\n", what.c_str()); } }
static void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
static std::string slurp(const std::string &path) { std::ifstream in(path); std::stringstream s; s << in.rdbuf(); return s.str(); }
static bool wait_until(GameRunner &runner, bool wantRunning, int ms) { for (int i = 0; i < ms / 10; ++i) { if (runner.running() == wantRunning) { return true; } sleep_ms(10); } return false; }

int main()
{
    char tmpl[] = "/tmp/gamerun-XXXXXX";
    const std::string dir = mkdtemp(tmpl);
    const std::string log = dir + "/game.log";

    // refusals, in words
    {
        GameRunner runner([](const std::string &) { return false; });
        gss::LaunchSpec spec;
        std::string error;
        check(!runner.start(spec, log, error) && error.find("Nothing to start") != std::string::npos, "no program");
        spec.exe = dir + "/missing.sh";
        check(!runner.start(spec, log, error) && error.find("was not found") != std::string::npos, "a missing launcher is named: " + error);
        { std::ofstream f(dir + "/plain.txt"); f << "x"; }
        spec.exe = dir + "/plain.txt";
        check(!runner.start(spec, log, error) && error.find("cannot be run") != std::string::npos, "a file that is not a program: " + error);
        spec.exe = dir;
        check(!runner.start(spec, log, error) && error.find("cannot be run") != std::string::npos, "a folder");
        spec.exe = "switch:0100E65002BB8000";
        check(!runner.start(spec, log, error) && error.find("Switch") != std::string::npos, "a Switch title is not started here");
        { std::ofstream f(dir + "/nointerp.sh"); f << "#!/nonexistent/interpreter\n"; }
        chmod((dir + "/nointerp.sh").c_str(), 0755);
        spec.exe = dir + "/nointerp.sh";
        check(!runner.start(spec, log, error) && error.find("could not be started") != std::string::npos, "an exec failure is reported (not a silent nothing): " + error);
        check(!runner.running(), "nothing runs after a refusal");
    }

    // a program that runs a while and exits: arguments, environment, working folder and output
    {
        { std::ofstream f(dir + "/game.sh"); f << "#!/bin/sh\necho \"args: $1 | $2\"\necho \"env: $GSS_TEST_VAR\"\npwd\nsleep 0.3\nexit 3\n"; }
        chmod((dir + "/game.sh").c_str(), 0755);
        GameRunner runner([](const std::string &) { return false; });
        gss::LaunchSpec spec;
        spec.exe = dir + "/game.sh";
        spec.args = {"--fullscreen", "two words"};
        spec.env["GSS_TEST_VAR"] = "kms";
        spec.work_dir = "/";
        std::string error;
        check(runner.start(spec, log, error), "starts: " + error);
        check(runner.running(), "running while it runs");
        check(wait_until(runner, false, 5000), "over when the program exits");
        const std::string out = slurp(log);
        check(out.find("args: --fullscreen | two words") != std::string::npos, "arguments arrive whole: " + out);
        check(out.find("env: kms") != std::string::npos, "environment arrives");
        check(out.find("\n/\n") != std::string::npos, "the working folder is the one asked for");
        check(!runner.running(), "stays over");
    }

    // the default working folder is the launcher's own
    {
        { std::ofstream f(dir + "/where.sh"); f << "#!/bin/sh\npwd > \"" + dir + "/where.txt\"\n"; }
        chmod((dir + "/where.sh").c_str(), 0755);
        GameRunner runner([](const std::string &) { return false; });
        gss::LaunchSpec spec;
        spec.exe = dir + "/where.sh";
        std::string error;
        check(runner.start(spec, log, error) && wait_until(runner, false, 5000), "ran");
        check(slurp(dir + "/where.txt").find(dir.substr(dir.find_last_of('/'))) != std::string::npos, "the folder of the launcher");
    }

    // a launcher that exits at once and starts the real game: over only when that process has appeared and gone
    {
        bool gameProcess = false;
        GameRunner runner([&](const std::string &name) { return name == "realgame" && gameProcess; });
        { std::ofstream f(dir + "/launcher.sh"); f << "#!/bin/sh\nexit 0\n"; }
        chmod((dir + "/launcher.sh").c_str(), 0755);
        gss::LaunchSpec spec;
        spec.exe = dir + "/launcher.sh";
        spec.wait_process = "realgame";
        spec.appear_seconds = 5;
        std::string error;
        check(runner.start(spec, log, error), "starts the launcher");
        sleep_ms(300);
        check(runner.running(), "the launcher is gone but the game has not shown up yet: still running");
        gameProcess = true;
        check(runner.running(), "the game showed up");
        sleep_ms(50);
        check(runner.running(), "and is still there");
        gameProcess = false;
        check(!runner.running(), "over when the game process is gone");
        check(!runner.running(), "stays over");
    }

    // a game that never shows up does not hold the session for ever
    {
        GameRunner runner([](const std::string &) { return false; });
        gss::LaunchSpec spec;
        spec.exe = dir + "/launcher.sh";
        spec.wait_process = "never";
        spec.appear_seconds = 1;
        std::string error;
        check(runner.start(spec, log, error), "starts");
        check(wait_until(runner, false, 4000), "after the time to appear, it is over");
    }

    // stop ends a game that does not (and takes its group with it)
    {
        { std::ofstream f(dir + "/forever.sh"); f << "#!/bin/sh\nsleep 30 &\nsleep 30\n"; }
        chmod((dir + "/forever.sh").c_str(), 0755);
        GameRunner runner([](const std::string &) { return false; });
        gss::LaunchSpec spec;
        spec.exe = dir + "/forever.sh";
        std::string error;
        check(runner.start(spec, log, error) && runner.running(), "a long game runs");
        runner.stop();
        check(wait_until(runner, false, 5000), "stop ends it");
    }

    std::printf("%d checks, %d failed\n", checks, failures);
    std::string cleanup = "rm -rf " + dir;
    if (std::system(cleanup.c_str()) != 0) { /* a temporary folder is left; harmless */ }
    return failures == 0 ? 0 : 1;
}

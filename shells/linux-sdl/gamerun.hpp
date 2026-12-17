// Starting a game on a Linux handheld (or a Mac or desktop Linux for testing) and knowing when it is over. Plain POSIX, no SDL: the program that owns the screen
// hands it over around this (see main.cpp). What to run comes from the shared code (gss::LaunchSpec, made from a recipe's or library.json's launch settings).
//
// The game runs in a session of its own (setsid), so it is not stopped with this program; its output goes to a log file for finding out why a launch did nothing. A
// launcher that exits at once (PortMaster's scripts, an emulator frontend) says which process is the game (`wait_process`): the game is over when that process has
// shown up and is gone again (it has `appear_seconds` to show up after the launcher exits).
#pragma once
#include "gss/launch.hpp"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace gssdesktop
{
    class GameRunner
    {
        public:
            /// `processRunning(name)` says whether a process with that name exists (a platform's own way of looking).
            explicit GameRunner(std::function<bool(const std::string &)> processRunning) : m_processRunning(std::move(processRunning)) {}

            /// Looks at the spec without starting anything: false, with a reason in plain words, if it could not possibly run.
            static bool check(const gss::LaunchSpec &spec, std::string &error)
            {
                if (spec.exe.empty()) { error = "Nothing to start."; return false; }
                if (!spec.switch_title().empty()) { error = "This game is a Nintendo Switch title; it can only be started on a Switch."; return false; }
                if (spec.exe.find('/') == std::string::npos) { return true; }   // looked up in PATH when started
                struct stat st;
                if (stat(spec.exe.c_str(), &st) != 0) { error = "The game's launcher was not found: " + spec.exe; return false; }
                if (S_ISDIR(st.st_mode) || access(spec.exe.c_str(), X_OK) != 0) { error = "The game's launcher cannot be run (not a program or not executable): " + spec.exe; return false; }
                return true;
            }

            bool start(const gss::LaunchSpec &spec, const std::string &logPath, std::string &error)
            {
                if (!check(spec, error)) { return false; }
                int failure[2];
                if (pipe(failure) != 0) { error = "Could not start the game (no pipe)."; return false; }
                fcntl(failure[1], F_SETFD, FD_CLOEXEC);

                std::vector<std::string> words;
                words.push_back(spec.exe);
                for (const std::string &arg : spec.args) { words.push_back(arg); }
                std::vector<char *> argv;
                for (std::string &word : words) { argv.push_back(&word[0]); }
                argv.push_back(nullptr);
                std::string dir = spec.work_dir;
                if (dir.empty() && spec.exe.find('/') != std::string::npos) { dir = spec.exe.substr(0, spec.exe.find_last_of('/')); if (dir.empty()) { dir = "/"; } }

                const pid_t pid = fork();
                if (pid < 0) { close(failure[0]); close(failure[1]); error = "Could not start the game (fork failed)."; return false; }
                if (pid == 0)
                {
                    setsid();
                    if (!dir.empty() && chdir(dir.c_str()) != 0) { const int e = errno; if (write(failure[1], &e, sizeof(e)) < 0) { /* nothing more to do */ } _exit(126); }
                    for (const auto &[key, value] : spec.env) { setenv(key.c_str(), value.c_str(), 1); }
                    const int devnull = open("/dev/null", O_RDONLY);
                    if (devnull >= 0) { dup2(devnull, 0); }
                    const int log = logPath.empty() ? -1 : open(logPath.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
                    if (log >= 0) { dup2(log, 1); dup2(log, 2); }
                    execvp(argv[0], argv.data());
                    const int e = errno;
                    if (write(failure[1], &e, sizeof(e)) < 0) { /* nothing more to do */ }
                    _exit(127);
                }
                close(failure[1]);
                int childError = 0;
                const ssize_t got = read(failure[0], &childError, sizeof(childError));   // EOF when the exec worked
                close(failure[0]);
                if (got == static_cast<ssize_t>(sizeof(childError)))
                {
                    int status = 0;
                    waitpid(pid, &status, 0);
                    error = std::string("The game could not be started: ") + std::strerror(childError) + " (" + spec.exe + ")";
                    return false;
                }
                m_pid         = pid;
                m_wait        = spec.wait_process;
                m_appear      = spec.appear_seconds > 0 ? spec.appear_seconds : 90;
                m_seen        = false;
                m_exitedAt    = 0;
                m_started     = true;
                return true;
            }

            /// True while the game is running: the program started is alive, or (when it said which process is the game) that process has shown up and is still there.
            bool running()
            {
                if (!m_started) { return false; }
                if (m_pid > 0)
                {
                    int status = 0;
                    const pid_t r = waitpid(m_pid, &status, WNOHANG);
                    if (r == 0) { return true; }
                    m_pid      = 0;
                    m_exitedAt = now();
                }
                if (m_wait.empty()) { m_started = false; return false; }
                if (m_processRunning && m_processRunning(m_wait)) { m_seen = true; return true; }
                if (m_seen || now() - m_exitedAt >= m_appear) { m_started = false; return false; }
                return true;   // the launcher is gone but the game has not shown up yet
            }

            /// Asks the game to quit (its whole session), for a test or a shutdown.
            void stop()
            {
                if (m_pid > 0) { kill(-m_pid, SIGTERM); kill(m_pid, SIGTERM); }
            }

        private:
            static double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
            std::function<bool(const std::string &)> m_processRunning;
            pid_t m_pid{0};
            std::string m_wait;
            double m_appear{90};
            double m_exitedAt{0};
            bool m_seen{false};
            bool m_started{false};
    };
} // namespace gssdesktop

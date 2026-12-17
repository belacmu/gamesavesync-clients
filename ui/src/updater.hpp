// Finds, checks and installs updates (see gss/update.hpp). Runs its work on the app's one worker, only when sync is idle. Internal.
#pragma once
#include "model.hpp"

#include <memory>
#include <mutex>

namespace gssui
{
    class Updater
    {
        public:
            Updater(Model &model, Worker &worker) : m_model(model), m_worker(worker) {}
            /// Every frame, when nothing else is using the worker.
            void tick(double now);
            /// "Check for updates" was chosen.
            void check_now();
            /// Download, verify and install the program package ("switch-job" installs the background job instead).
            void install(const std::string &key = "");
            bool busy() const { return m_busy; }
            /// Whether this build can update itself at all (it carries a key and a package kind).
            bool enabled() const;
            bool auto_install() const;

        private:
            struct Shared
            {
                std::mutex mutex;
                bool finished{false};
                UpdateInfo info;
                bool recipes_installed{false};
                std::string recipes_release;
                std::string log;
            };
            void start(bool checkOnly, const std::string &key);
            void drain(double now);

            Model &m_model;
            Worker &m_worker;
            std::shared_ptr<Shared> m_shared;
            bool m_busy{false};
            double m_nextCheck{0};
            bool m_wantCheck{false};
            bool m_wantInstall{false};
            std::string m_installKey;
            bool m_started{false};
    };
} // namespace gssui

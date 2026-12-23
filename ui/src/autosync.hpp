// Automatic sync: decides when to look, looks cheaply, and syncs without being asked. Internal.
#pragma once
#include "model.hpp"

#include <atomic>

#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace gssui
{
    class AutoSync
    {
        public:
            AutoSync(Model &model, Worker &worker) : m_model(model), m_worker(worker) {}
            ~AutoSync();

            /// Called every frame from the app's update. Never blocks: real work runs on the worker.
            void update();
            /// The user pressed "Sync now": everything is looked at straight away.
            void sync_now();
            void sync_game_now(const std::string &id);
            /// While a screen acts on what it found (see Screen::acting_on_saves) nothing new is started.
            void set_foreground(bool on) { m_foreground = on; }
            /// The player's "Sync all": sync_now(), counted, so that it can be shown ("Synced 2 of 5") and stopped.
            void sync_all();
            /// Whether a game's saves are being synced right now, or a "Sync all" is under way (a look at what changed does not count).
            bool syncing() const { return m_syncing || !m_batch.empty(); }
            void cancel_sync_all();
            /// The player cancelled this game's sync: leave it alone until they ask for it, play it, or its saves change (see SyncHold).
            void hold(const std::string &id);
            /// The player asked for a sync of everything, or turned automatic sync back on.
            void release_holds();
            /// True while a "Sync all" is under way, with how many of its games have been dealt with.
            bool sync_all_progress(int &done, int &total) const;
            /// Tells the scheduler the user is active (it looks a bit more often while someone is there).
            void note_input();
            bool enabled() const { return m_model.config.get("auto").is_null() || m_model.config.get("auto").boolean(true); }
            double next_wake_seconds() const;
            /// "observe", "upload" or "full" (config "mode", else the platform default).
            std::string mode() const;
            /// Triggers from a shell (see App).
            void game_closed(const std::string &titleId);
            void home_pressed();
            /// A crash marker left by an earlier run pauses syncing; call once after the model has loaded.
            void check_crash();
            double last_checked() const { return m_lastChecked; }
            /// Something is running, or a game is due to be synced right now.
            bool pending() const;
            /// True if the other half (the app, or the background job) is using the saves right now, so this one must wait.
            bool other_busy() const;

        private:
            struct Item
            {
                enum class Type { Scan, Sync, Feed, Lock } type{Type::Scan};
                std::string id;
                std::string signature;
                bool changed{false};
                StatusKind kind{StatusKind::Unknown};
                std::string detail, cloud_line, local_line, log;
                std::string cloud_device;           // the device that made the newest save on Drive, and when
                double cloud_time{0};
                bool cloud_by_this{false};
                std::string activity;               // one line for the "recent activity" list, set when a sync really changed something
                bool quiet{false};          // nothing was needed and nothing is to be reported
                bool conflict{false};
                bool waiting{false};
                bool error{false};
                bool needs_sign_in{false};
                bool observed{false};                // nothing was changed on purpose (observe mode, or downloads off)
                bool feed_init{false};               // Feed: this was the first look (just getting a starting point)
                bool feed_ok{false};                 // Feed: the cloud could tell what changed
                std::string token;                   // Feed: where to continue from next time
                std::vector<std::string> games;      // Feed: games whose cloud save changed
                std::string held_by;                 // Lock: another device's current lock on the game (its name)
            };
            struct Shared
            {
                std::mutex mutex;
                std::vector<Item> done;
                bool finished{false};
            };
            struct Entry
            {
                bool want{false};
                bool full{false};            // look in full (hash and plan) even if the probe is quiet
                double retry_at{0};
                std::string prev_sig;
                double unstable_until{0};
                int errors{0};
                bool conflict_told{false};
            };

            void start_feed();
            void start_scan(bool includeTitles);
            void start_sync(const std::string &id);
            void start_locks();
            void watch(double now);
            void update_awake(double now);
            void drain(double now);
            void heartbeat(double now);
            bool acquire(double now);
            double power_scale(const PowerState &power, bool &paused) const;

            Model &m_model;
            Worker &m_worker;
            std::map<std::string, Entry> m_entries;
            std::shared_ptr<Shared> m_shared;
            bool m_foreground{false};
            bool m_syncing{false};          // the job out on the worker is the sync of a game
            bool m_running{false};          // a job of ours is out on the worker
            bool m_started{false};
            bool m_wasOnBattery{false};
            int m_seenRevision{-1};
            double m_nextScan{0}, m_nextPoll{0}, m_lastInput{0}, m_lastChecked{0};
            bool m_menuWas{false}, m_menuSeenAway{false};   // the handheld's menu: was it showing, and has it been away since we started?
            double m_lastMenuLook{0}, m_lastConfigRead{0}, m_nextTitleScan{0};
            double m_feedRetryAt{0};   // when to try the change feed again after it failed
            bool m_signInTold{false};   // the "sign in again" message has been shown for this episode
            std::string m_current;
            std::set<std::string> m_batch;          // the games of a "Sync all" still to be dealt with
            int m_batchTotal{0};
            std::shared_ptr<std::atomic<bool>> m_cancel;   // of the sync that is running
            double m_lastBeat{-1000}, m_lockRetryAt{0};
            bool m_waitLogged{false};
            bool m_busyWritten{false};
            double m_updateWaitFrom{-1};
            std::string m_feedToken;        // the cloud change feed position; empty until the first look
            bool m_feedTried{false};        // the first feed look has happened (it may have said "cannot tell")
            int m_feedFailures{0};
            bool m_feedWorks{false};        // the cloud can say what changed, so polling can be one call
            // Games started outside this app (watch_games platforms): seen running, so their saves are held; their lock is taken on the worker; when they are gone they are finished.
            double m_nextWatch{0};
            std::set<std::string> m_watching;
            std::vector<std::string> m_lockQueue;
            std::set<std::string> m_finishing;      // games over, whose upload and lock release have not finished: the device is asked to stay awake meanwhile
            bool m_awakeHeld{false};
            double m_awakeSince{0}, m_awakeBlockedUntil{0};
    };
} // namespace gssui

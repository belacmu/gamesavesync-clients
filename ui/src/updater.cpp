#include "updater.hpp"

#include "gss/ed25519.hpp"
#include "gss/util.hpp"
#include "gss/version.hpp"

namespace gssui
{
    namespace
    {
        constexpr double CHECK_EVERY = 6 * 3600;

        /// Recipes are data: writing them never needs a restart, and a bad file is simply skipped by the recipe parser.
        bool install_recipes(Model &model, const std::vector<gss::PackFile> &files, std::string &message)
        {
            int written = 0;
            for (const gss::PackFile &f : files)
            {
                if (f.path.size() < 6 || f.path.compare(f.path.size() - 5, 5, ".json") != 0 || f.path.find('/') != std::string::npos) { continue; }
                gss::Recipe check; std::string error;
                if (!gss::parse_recipe(f.data, check, error)) { continue; }            // never install a recipe the app itself cannot read
                if (model.plat.files->write(model.plat.data_dir + "/recipes", f.path, f.data)) { ++written; }
            }
            message = std::to_string(written) + " game recipes updated";
            return written > 0;
        }
    } // namespace

    bool Updater::enabled() const { return !m_model.plat.update_key.empty() && m_model.plat.files && m_model.plat.codec && m_model.plat.cloud; }

    bool Updater::auto_install() const
    {
        const gss::Json &c = m_model.config.get("auto_update");
        return c.is_null() ? (m_model.plat.role.empty() || m_model.plat.update_auto) : c.boolean(false);   // desktops and handhelds update themselves; a console asks first
    }

    void Updater::check_now() { m_wantCheck = true; m_model.update.message.clear(); }
    void Updater::install(const std::string &key) { m_wantInstall = true; m_installKey = key; }

    void Updater::drain(double)
    {
        if (!m_shared) { return; }
        bool finished = false;
        UpdateInfo info;
        bool recipes = false;
        std::string release, log;
        {
            std::lock_guard<std::mutex> lock(m_shared->mutex);
            finished = m_shared->finished; info = m_shared->info; recipes = m_shared->recipes_installed; release = m_shared->recipes_release; log = m_shared->log;
            m_shared->log.clear();
        }
        if (!log.empty()) { m_model.add_log(log); }
        if (!finished) { return; }
        m_model.update = info;
        if (info.state == UpdateInfo::State::Error && !info.message.empty()) { m_model.add_log("Update problem: " + info.message); }
        if (recipes && !release.empty())
        {
            m_model.config.set("recipes_release", release);
            m_model.save_config();
            m_model.reload_recipes();
            m_model.revision++;
        }
        m_busy = false;
        m_shared.reset();
        m_model.dirty = true;
    }

    void Updater::tick(double now)
    {
        if (!enabled()) { return; }
        drain(now);
        if (m_busy || m_worker.busy()) { return; }
        std::string problem;
        if (!m_model.plat.cloud->ready(problem) || !m_model.plat.cloud->signed_in()) { return; }
        if (!m_started) { m_started = true; m_nextCheck = now + m_model.plat.update_first_check_seconds; }

        if (m_wantInstall) { m_wantInstall = false; start(false, m_installKey); return; }
        const bool autoNow = auto_install() && m_model.update.state == UpdateInfo::State::Available && m_model.update.has_program && !m_model.update.needs_restart;
        if (autoNow && !m_model.update.required) { start(false, ""); return; }
        if (m_model.update.required && m_model.update.state == UpdateInfo::State::Available && m_model.update.has_program && auto_install()) { start(false, ""); return; }
        if (m_wantCheck || now >= m_nextCheck)
        {
            m_wantCheck = false;
            m_nextCheck = now + CHECK_EVERY;
            start(true, "");
        }
    }

    void Updater::start(bool checkOnly, const std::string &key)
    {
        m_shared = std::make_shared<Shared>();
        m_busy   = true;
        m_model.update.state = checkOnly ? UpdateInfo::State::Checking : UpdateInfo::State::Working;
        m_model.dirty = true;
        Model *model = &m_model;
        auto shared  = m_shared;
        const UpdateInfo before = m_model.update;
        const bool recipesDone  = m_model.config.get("recipes_release").str() == before.version && !before.version.empty();
        m_worker.start([model, shared, checkOnly, key, before, recipesDone]()
        {
            UpdateInfo info = before;
            auto done = [&]() { std::lock_guard<std::mutex> lock(shared->mutex); shared->info = info; shared->finished = true; };
            std::string problem;
            std::unique_ptr<gss::Cloud> cloud = model->plat.cloud->open(problem);
            if (!cloud) { info.state = UpdateInfo::State::Error; info.message = "Could not reach the update folder: " + problem; done(); return; }
            uint8_t pub[32];
            const bool keyed = !model->plat.update_public_key.empty() ? gss::from_hex(model->plat.update_public_key, pub, 32) : gss::built_in_update_key(pub);
            if (!keyed) { info.state = UpdateInfo::State::UpToDate; info.message = "This build has no update key."; done(); return; }
            const gss::UpdateCheck check = gss::check_for_update(*cloud, pub, model->plat.version);
            info.checked_at = model->plat.clock ? model->plat.clock->now() : 0;
            if (check.state == gss::UpdateState::NoChannel) { info.state = UpdateInfo::State::UpToDate; info.required = false; info.message = ""; done(); return; }
            if (check.state == gss::UpdateState::Invalid || check.state == gss::UpdateState::Error) { info.state = UpdateInfo::State::Error; info.message = check.message; done(); return; }
            info.version = check.release.version; info.notes = check.release.notes; info.required = check.required;
            info.has_program = check.release.packages.count(model->plat.update_key) > 0;
            info.has_job = check.release.packages.count("switch-job") > 0;
            info.state = check.state == gss::UpdateState::Available ? UpdateInfo::State::Available : UpdateInfo::State::UpToDate;
            info.message.clear();

            // Game recipes are data: always brought up to date, silently, whenever the release has them.
            if (check.release.packages.count("recipes") && !(recipesDone && check.state == gss::UpdateState::UpToDate && false))
            {
                const bool newer = gss::compare_versions(check.release.version, model->config.get("recipes_release").str()) > 0;
                if (newer)
                {
                    std::string bytes, error, message;
                    std::vector<gss::PackFile> files;
                    if (gss::fetch_package(*cloud, check.release, "recipes", bytes, error) && gss::unpack_update(*model->plat.codec, bytes, files, error) && install_recipes(*model, files, message))
                    {
                        std::lock_guard<std::mutex> lock(shared->mutex);
                        shared->recipes_installed = true; shared->recipes_release = check.release.version; shared->log = "Update " + check.release.version + ": " + message;
                    }
                    else if (!error.empty()) { std::lock_guard<std::mutex> lock(shared->mutex); shared->log = "Update " + check.release.version + ": recipes not installed: " + error; }
                }
            }

            if (!checkOnly && check.state == gss::UpdateState::Available)
            {
                const std::string kind = key.empty() ? model->plat.update_key : key;
                std::string bytes, error, message;
                std::vector<gss::PackFile> files;
                bool restart = false;
                if (!check.release.packages.count(kind)) { info.state = UpdateInfo::State::Error; info.message = "This release has no package for this device."; done(); return; }
                if (!model->plat.install_update) { info.state = UpdateInfo::State::Error; info.message = "This build cannot install updates by itself yet."; done(); return; }
                if (!gss::fetch_package(*cloud, check.release, kind, bytes, error) || !gss::unpack_update(*model->plat.codec, bytes, files, error)) { info.state = UpdateInfo::State::Error; info.message = error; done(); return; }
                if (!model->plat.install_update(kind, files, message, restart)) { info.state = UpdateInfo::State::Error; info.message = message; done(); return; }
                info.state = UpdateInfo::State::Installed; info.needs_restart = restart; info.message = message;
                std::lock_guard<std::mutex> lock(shared->mutex);
                shared->log = "Updated (" + kind + ") to " + check.release.version + ": " + message;
            }
            done();
        });
    }
} // namespace gssui

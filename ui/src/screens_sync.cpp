#include "art.hpp"
#include "carryover_ui.hpp"
#include "chrome.hpp"
#include "covers.hpp"
#include "nav.hpp"
#include "play.hpp"

#include <atomic>
#include <algorithm>
#include <memory>
#include <mutex>

namespace gssui
{
    namespace
    {
        // Runs one sync action (plan already made) on a worker with its own cloud connection.
        struct ExecuteShared
        {
            std::mutex mutex;
            bool finished{false};
            gss::Outcome outcome;
            std::string cloudError;
        };

        // False if the worker was still busy (the look that came just before has not quite let go of it): the caller tries again on a later frame.
        bool start_execute(Ctx &ctx, std::shared_ptr<GameJob> job, gss::Plan plan, gss::Resolution resolution, std::shared_ptr<ExecuteShared> shared, std::shared_ptr<std::atomic<bool>> cancel)
        {
            Model *model = &ctx.model;
            return ctx.worker.start([model, job, plan, resolution, shared, cancel]()
            {
                gss::Outcome outcome;
                std::string problem, cloudError;
                auto cloud = model->plat.cloud->open(problem);
                if (!cloud) { outcome.ok = false; outcome.message = problem; }
                else
                {
                    GameJob prepared = *job;
                    std::string prepareError;
                    if (!carryover_prepare(*model, prepared, cloud.get(), prepareError)) { outcome.ok = false; outcome.message = prepareError; }
                    else
                    {
                        gss::Sync sync(gss::Adapters{model->plat.files, cloud.get(), nullptr, model->plat.clock, model->plat.codec}, prepared.dataDir, prepared.settings);
                        const gss::Location *location = prepared.recipe.find_location(prepared.locationId);
                        gss::GameTarget target{&prepared.recipe, location, prepared.root, prepared.binding.get()};
                        sync.set_cancel(cancel);
                        outcome = sync.execute(target, plan, resolution);
                        if (!outcome.ok && !outcome.cancelled) { cloudError = cloud->last_error(); }
                    }
                    if (model->plat.cloud->needs_sign_in(*cloud)) { outcome.message += " Your Google sign-in has expired; sign in again."; }
                }
                std::lock_guard<std::mutex> lock(shared->mutex);
                shared->outcome    = outcome;
                shared->cloudError = cloudError;
                shared->finished   = true;
            });
        }

        // ---- the sync of one game ---------------------------------------------------------------------------------
        class SyncScreen : public Screen
        {
            public:
                /// With `play`, this is the way into a game: the same look at both sides and the same choices as a sync, and then the game is started (see play.hpp).
                explicit SyncScreen(std::string id, bool play = false, bool resume = false) : m_id(std::move(id)), m_play(play), m_resume(resume)
                {
                    // A play session that outlived the app (a console starts the game when this app ends, and brings the app back when the game closes): there is nothing to check
                    // or to start, only the end of the session to do, which is the same "Saving to Drive" step as when the app waited for the game.
                    if (resume) { m_state = State::Finishing; m_started = true; }
                }
                std::string title(const Model &m) const override { const GameEntry *g = m.find(m_id); return g ? std::string(m_play ? "Play: " : "Sync: ") + g->recipe.name : (m_play ? "Play" : "Sync"); }
                bool acting_on_saves() const override { return (m_state == State::Checking && m_started) || m_state == State::Working || m_state == State::Starting; }
                bool busy_working() const override { return m_state == State::Working || m_state == State::Starting || m_state == State::Playing || m_state == State::Finishing; }
                bool animated() const override { return m_state == State::Checking || m_state == State::Working || m_state == State::Starting || m_state == State::Playing || m_state == State::Finishing; }

                std::vector<Hint> hints(const Model &m) const override
                {
                    switch (m_state)
                    {
                        case State::Checking: return {};
                        case State::Working: return can_cancel(m) && !cancelling() ? std::vector<Hint>{hint(m, Key::Back, m_play ? "Cancel and don't play" : "Cancel")} : std::vector<Hint>{};
                        case State::Finishing: return can_cancel(m) && !cancelling() ? std::vector<Hint>{hint(m, Key::Back, "Cancel upload")} : std::vector<Hint>{};
                        case State::Starting: case State::Playing: return {};
                        case State::Conflict: return {hint(m, Key::Accept, "Select"), hint(m, Key::Back, m_play ? "Skip sync and play" : "Cancel")};   // as Carryover: B is the safe answer
                        case State::Preview: case State::AskLock: return {hint(m, Key::Accept, "Select"), hint(m, Key::Back, "Cancel")};
                        default: return {hint(m, Key::Accept, "Done")};
                    }
                }

                void draw(Frame &f, Rect content, Ctx &ctx) override
                {
                    Canvas &c = f.canvas;
                    const GameEntry *game = ctx.model.find(m_id);
                    if (!game) { return; }
                    m_title = std::string(m_play ? "Play: " : "Sync: ") + game->recipe.name;
                    const int pad = f.m.u(32);
                    const int cx  = content.w / 2;

                    if (m_play && (m_state == State::Checking || m_state == State::Working || m_state == State::Starting || m_state == State::Playing || m_state == State::Finishing))
                    {
                        const double now = ctx.model.plat.clock ? ctx.model.plat.clock->now() : 0;
                        const int step = (m_state == State::Checking || m_state == State::Working) ? 0 : m_state == State::Finishing ? 2 : 1;
                        std::string headline, note;
                        if (m_state == State::Checking) { headline = "Checking Google Drive and this device..."; note = "This only reads. Nothing is changed."; }
                        else if (m_state == State::Working) { headline = working_text(); note = "Please keep the app open. Nothing is replaced until the new files are fully checked."; }
                        else if (m_state == State::Starting) { headline = "Getting ready..."; note = "Taking the game's place on Drive and starting it."; }
                        else if (m_state == State::Finishing) { headline = "Saving to Drive..."; note = "Please keep the app open until this finishes."; }
                        else { headline = "Playing " + game->recipe.name; note = (now > m_playStart ? std::to_string(static_cast<int>((now - m_playStart) / 60)) + " min so far. " : std::string()) + "Your saves go to Drive when you quit the game."; }
                        if (cancelling()) { headline = "Cancelling..."; }
                        draw_session(f, content, ctx, *game, step, headline, note);
                        return;
                    }

                    if (m_state == State::Checking || m_state == State::Working)
                    {
                        draw_spinner(f, cx, content.y + content.h / 2 - f.m.u(30), f.m.u(84));
                        const std::string text = m_state == State::Checking ? "Checking Google Drive and this device..." : cancelling() ? std::string("Cancelling...") : working_text();
                        const int w = c.text_width(text, f.m.large());
                        c.text(cx - w / 2, content.y + content.h / 2 + f.m.u(40), text, f.m.large(), f.theme.text);
                        const std::string note = m_state == State::Working ? "Please keep the app open. Nothing is replaced until the new files are fully checked." : "This only reads. Nothing is changed.";
                        c.text(cx - c.text_width(note, f.m.small()) / 2, content.y + content.h / 2 + f.m.u(40) + c.line_height(f.m.large()) + f.m.u(12), note, f.m.small(), f.theme.text_dim);
                        return;
                    }

                    if (m_state == State::Starting || m_state == State::Playing || m_state == State::Finishing)
                    {
                        draw_spinner(f, cx, content.y + content.h / 2 - f.m.u(30), f.m.u(84));
                        const double now = ctx.model.plat.clock ? ctx.model.plat.clock->now() : 0;
                        std::string text = m_state == State::Starting ? "Getting ready..." : m_state == State::Finishing ? (cancelling() ? "Cancelling..." : "Saving to Drive...") : "Playing " + game->recipe.name;
                        std::string note = m_state == State::Starting ? "Taking the game's place on Drive and starting it."
                                         : m_state == State::Finishing ? "Please keep the app open until this finishes."
                                                                       : (now > m_playStart ? std::to_string(static_cast<int>((now - m_playStart) / 60)) + " min so far. " : std::string()) + "Your saves go to Drive when you quit the game.";
                        const int w = c.text_width(text, f.m.large());
                        c.text(cx - w / 2, content.y + content.h / 2 + f.m.u(40), text, f.m.large(), f.theme.text);
                        c.text(cx - c.text_width(note, f.m.small()) / 2, content.y + content.h / 2 + f.m.u(40) + c.line_height(f.m.large()) + f.m.u(12), note, f.m.small(), f.theme.text_dim);
                        return;
                    }

                    if (m_state == State::AskLock)
                    {
                        const Rect card{pad, content.y + f.m.u(24), content.w - pad * 2, f.m.u(250)};
                        draw_card(f, card, false);
                        draw_icon(f, Icon::Warning, card.x + f.m.u(56), card.y + f.m.u(64), f.m.u(64), f.theme.warn);
                        c.text(card.x + f.m.u(112), card.y + f.m.u(24), "Also being played somewhere else", f.m.large(), f.theme.text);
                        const gss::carryover::Lock &lock = m_check.plan.carryover->lock;
                        const std::string where = lock.device_name.empty() ? "another device" : lock.device_name;
                        const std::string since = lock.since.empty() ? std::string() : " since " + format_time(gss::carryover::parse_time(lock.since));
                        c.text_wrapped({card.x + f.m.u(112), card.y + f.m.u(24) + c.line_height(f.m.large()) + f.m.u(12), card.w - f.m.u(150), card.h - f.m.u(70)},
                                       where + " has this game open" + since + ". If you play here too, the two saves can end up different and you will have to choose between them.", f.m.body(), f.theme.text_dim, 6);
                        const int bw = f.m.u(380), bh = f.m.u(66), by = card.bottom() + f.m.u(28);
                        Rect go{pad, by, bw, bh}, cancel{pad + bw + f.m.u(20), by, f.m.u(260), bh};
                        draw_button(f, go, "Play here anyway", m_focus == 0, Tone::Warn);
                        draw_button(f, cancel, "Cancel", m_focus == 1, Tone::Neutral);
                        f.hit(go, 0);
                        f.hit(cancel, 1);
                        return;
                    }

                    if (m_state == State::Conflict)
                    {
                        draw_conflict(f, content, ctx, *game);
                        return;
                    }

                    if (m_state == State::Preview)
                    {
                        const Rect card{pad, content.y + f.m.u(24), content.w - pad * 2, f.m.u(250)};
                        draw_card(f, card, false);
                        const bool up = m_check.kind == StatusKind::Upload;
                        draw_icon(f, Icon::Arrow, card.x + f.m.u(56), card.y + f.m.u(60), f.m.u(54), f.theme.accent);
                        c.text(card.x + f.m.u(110), card.y + f.m.u(26), up ? "Upload this device's saves to Drive" : "Replace this device's saves with the Drive version", f.m.large(), f.theme.text);
                        std::string detail = m_check.detail + "\n";
                        if (!up && !m_check.latest.device.empty())
                        {
                            detail += "Newest version: saved on " + m_check.latest.device + ", " + format_time(m_check.latest.time) + (m_check.latest.summary_text.empty() ? "" : " (" + m_check.latest.summary_text + ")") + (stored_text(m_check.latest).empty() ? "" : ", " + stored_text(m_check.latest)) + "\n";
                        }
                        detail += up ? "Drive keeps the previous version, so you can always go back." : "A backup of the current saves on this device is made first, and the files are checked before anything is replaced.";
                        c.text_wrapped({card.x + f.m.u(110), card.y + f.m.u(26) + c.line_height(f.m.large()) + f.m.u(14), card.w - f.m.u(140), card.h - f.m.u(80)}, detail, f.m.body(), f.theme.text_dim, 6);
                        const int bw = f.m.u(420), bh = f.m.u(66), by = card.bottom() + f.m.u(28);
                        Rect go{pad, by, bw, bh}, cancel{pad + bw + f.m.u(20), by, f.m.u(260), bh};
                        draw_button(f, go, up ? "Upload now" : "Replace and keep a backup", m_focus == 0, Tone::Accent);
                        draw_button(f, cancel, "Cancel", m_focus == 1, Tone::Neutral);
                        f.hit(go, 0);
                        f.hit(cancel, 1);
                        return;
                    }

                    // result
                    const bool ok = m_ok;
                    const Rect card{pad, content.y + f.m.u(24), content.w - pad * 2, f.m.u(250)};
                    draw_card(f, card, false);
                    draw_icon(f, ok ? Icon::Tick : Icon::Warning, card.x + f.m.u(56), card.y + f.m.u(64), f.m.u(64), ok ? f.theme.good : f.theme.warn);
                    c.text(card.x + f.m.u(112), card.y + f.m.u(24), ok ? "All done" : "That did not work", f.m.large(), f.theme.text);
                    c.text_wrapped({card.x + f.m.u(112), card.y + f.m.u(24) + c.line_height(f.m.large()) + f.m.u(12), card.w - f.m.u(150), card.h - f.m.u(70)}, m_message, f.m.body(), f.theme.text_dim, 7);
                    const int bh = f.m.u(66), by = card.bottom() + f.m.u(28);
                    const bool needsSignIn = m_check.kind == StatusKind::NeedsSignIn || m_message.find("sign in") != std::string::npos || m_message.find("Sign in") != std::string::npos;
                    int x = pad;
                    if (m_playAnyway)
                    {
                        const Rect r{x, by, f.m.u(380), bh};
                        draw_button(f, r, "Play anyway", m_focus == 0, Tone::Warn);
                        f.hit(r, 0);
                        const Rect cancel{x + f.m.u(400), by, f.m.u(260), bh};
                        draw_button(f, cancel, "Cancel", m_focus == 1, Tone::Neutral);
                        f.hit(cancel, 1);
                        m_resultButtons = 2;
                        return;
                    }
                    if (needsSignIn)
                    {
                        const Rect r{x, by, f.m.u(380), bh};
                        draw_button(f, r, "Sign in to Drive", m_focus == 0, Tone::Accent);
                        f.hit(r, 0);
                        x += f.m.u(400);
                    }
                    const Rect done{x, by, f.m.u(240), bh};
                    draw_button(f, done, "Done", m_focus == (needsSignIn ? 1 : 0), needsSignIn ? Tone::Neutral : Tone::Accent);
                    f.hit(done, needsSignIn ? 1 : 0);
                    m_resultButtons = needsSignIn ? 2 : 1;
                }

                void key(Ctx &ctx, Key k) override
                {
                    if (m_state == State::Checking || m_state == State::Working || m_state == State::Starting || m_state == State::Playing || m_state == State::Finishing)
                    {
                        if (k == Key::Back && m_state == State::Checking) { ctx.nav.pop(); }
                        else if (k == Key::Back && (m_state == State::Working || m_state == State::Finishing) && can_cancel(ctx.model) && !cancelling())
                        {
                            if (!m_cancel) { m_cancel = std::make_shared<std::atomic<bool>>(false); }
                            m_cancel->store(true);
                            ctx.auto_sync.hold(m_id);   // and the background sync leaves it alone too
                            ctx.model.add_log("Cancel pressed: " + m_id);
                            ctx.model.dirty = true;
                        }
                        return;
                    }
                    const int count = (m_state == State::Preview || m_state == State::AskLock) ? 2 : (m_state == State::Conflict ? 3 : m_resultButtons);
                    if (k == Key::Left || k == Key::Up) { m_focus = std::max(0, m_focus - 1); }
                    else if (k == Key::Right || k == Key::Down) { m_focus = std::min(count - 1, m_focus + 1); }
                    else if (k == Key::Accept) { choose(ctx, m_focus); }
                    else if (k == Key::Back && m_state == State::Conflict && m_play) { choose(ctx, 0); }
                    else if (k == Key::Back) { if (m_state == State::Preview || m_state == State::Conflict || m_state == State::Result || m_state == State::AskLock) { ctx.nav.pop(); } }
                }
                void hit(Ctx &ctx, int id) override
                {
                    if (m_state == State::Checking || m_state == State::Working || m_state == State::Starting || m_state == State::Playing || m_state == State::Finishing) { return; }
                    m_focus = id;
                    choose(ctx, id);
                }

                void update(Ctx &ctx, float) override
                {
                    if (m_resume && !m_job)
                    {
                        GameEntry *game = ctx.model.find(m_id);
                        if (!game) { ctx.nav.pop(); return; }
                        m_job = std::make_shared<GameJob>(make_game_job(ctx.model, *game));
                        m_workStarted = false; m_cleanup = false;
                        ctx.model.add_log("Game ended: " + m_id + " (the app was started again by the console)");
                    }
                    if (m_state == State::Checking)
                    {
                        if (!m_started && !ctx.worker.busy())
                        {
                            if (ctx.auto_sync.other_busy())
                            {
                                // The background job is syncing a save right now; two processes must not touch it together.
                                m_started = true; m_ok = false; m_state = State::Result; m_focus = 0; m_resultButtons = 1;
                                m_message = "The background job is syncing right now. Wait a few seconds and try again.";
                                ctx.model.dirty = true;
                            }
                            else { begin_check(ctx); }
                        }
                        if (m_checkShared)
                        {
                            std::lock_guard<std::mutex> lock(m_checkShared->mutex);
                            if (m_checkShared->finished && !m_checkShared->done.empty()) { got_check(ctx, m_checkShared->done.back().second); m_checkShared.reset(); }
                        }
                    }
                    else if (m_state == State::Working && m_exec && m_retryExecute)
                    {
                        if (!ctx.worker.busy()) { m_retryExecute = !start_execute(ctx, m_job, m_check.plan, m_resolution, m_exec, m_cancel); }
                    }
                    else if (m_state == State::Working && m_exec)
                    {
                        std::lock_guard<std::mutex> lock(m_exec->mutex);
                        if (m_exec->finished)
                        {
                            m_ok      = m_exec->outcome.ok;
                            m_message = m_exec->outcome.message + (m_exec->outcome.ok || m_exec->cloudError.empty() ? "" : " (" + m_exec->cloudError + ")");
                            const bool stopped = m_exec->outcome.cancelled;
                            if (m_ok) { sync_hold_release(ctx.model, m_id); }   // it got through (also past a late "Cancel")
                            ctx.model.add_log((m_ok ? "Sync ok: " : stopped ? "Sync cancelled: " : "Sync failed: ") + m_id + ": " + m_message + (m_exec->outcome.timing.empty() ? std::string() : " (" + m_exec->outcome.timing + ")"));
                            m_state = State::Result;
                            m_focus = 0;
                            m_exec.reset();
                            if (m_play) { m_playAnyway = !m_ok && !stopped; }   // "Cancel and don't play" means that
                            if (m_ok)
                            {
                                ctx.model.revision++; note_download_proven(ctx);
                                const GameEntry *done = ctx.model.find(m_id);
                                const std::string name = done ? done->recipe.name : m_id;
                                const bool down = m_check.kind == StatusKind::Download || m_resolution == gss::Resolution::CloudActive;
                                ctx.model.add_activity(down ? name + " updated from Drive" : name + " saved to Drive");
                            }
                            ctx.model.dirty = true;
                            if (m_play && m_ok) { begin_play(ctx); }   // the saves are as they should be: on to the game
                        }
                    }
                    else if (m_state == State::Starting) { update_starting(ctx); }
                    else if (m_state == State::Playing) { update_playing(ctx); }
                    else if (m_state == State::Finishing) { update_finishing(ctx); }
                }

            private:
                enum class State { Checking, Preview, Conflict, Working, Result, AskLock, Starting, Playing, Finishing };

                // Carryover's play session: the cover and the name, the three steps (Sync saves, Play, Upload saves) with the current one marked, and what is happening.
                void draw_session(Frame &f, Rect content, Ctx &ctx, const GameEntry &game, int step, const std::string &headline, const std::string &note)
                {
                    Canvas &c = f.canvas;
                    const Size size = size_class(c);
                    const int cx = content.x + content.w / 2;
                    const int posterH = std::min(content.h * (size == Size::Small ? 36 : 40) / 100, f.m.u(320)), posterW = posterH * 2 / 3;
                    int y = content.y + f.m.u(size == Size::Small ? 8 : 18);
                    draw_poster(c, {cx - posterW / 2, y, posterW, posterH}, cover_of(ctx.model, game.recipe.id), game.recipe.name, TextStyle{true, std::max(f.m.u(40), posterW / 3)}, f.m.u(8));
                    y += posterH + f.m.u(8);
                    const TextStyle nameStyle = f.m.large();
                    const std::string name = c.fit(game.recipe.name, nameStyle, content.w - f.m.u(60));
                    c.text(cx - c.text_width(name, nameStyle) / 2, y, name, nameStyle, f.theme.text);
                    y += c.line_height(nameStyle) + f.m.u(8);
                    // the steps
                    const char *labels[3] = {"Sync saves", "Play", "Upload saves"};
                    const TextStyle pillStyle = {true, f.m.u(20)};
                    const int pillH = c.line_height(pillStyle) + f.m.u(10), gapP = f.m.u(10);
                    int widths[3], total = 0;
                    for (int i = 0; i < 3; ++i) { widths[i] = c.text_width(labels[i], pillStyle) + f.m.u(28); total += widths[i]; }
                    total += 2 * gapP;
                    int x = cx - total / 2;
                    for (int i = 0; i < 3; ++i)
                    {
                        const Rect r{x, y, widths[i], pillH};
                        const bool now = i == step, done = i < step;
                        if (now) { c.fill_round(r, pillH / 2, f.theme.accent.with_alpha(60)); c.stroke_round(r, pillH / 2, std::max(1, f.m.u(2)), f.theme.accent); }
                        else if (done) { c.fill_round(r, pillH / 2, f.theme.good.with_alpha(40)); }
                        else { c.stroke_round(r, pillH / 2, 1, f.theme.line); }
                        c.text(r.x + (r.w - c.text_width(labels[i], pillStyle)) / 2, r.y + (r.h - c.line_height(pillStyle)) / 2, labels[i], pillStyle, now ? f.theme.text : done ? f.theme.good : f.theme.text_dim);
                        x += widths[i] + gapP;
                    }
                    y += pillH + f.m.u(10);
                    // what is happening, centred under the steps: a small spinner, the sentence, and a quieter line under it
                    const int spin = f.m.u(26);
                    const std::string head = c.fit(headline, f.m.body(), content.w - 2 * f.m.u(24) - spin - f.m.u(10));
                    const int headW = c.text_width(head, f.m.body()) + spin + f.m.u(10);
                    const int hx = cx - headW / 2;
                    draw_spinner(f, hx + spin / 2, y + c.line_height(f.m.body()) / 2, spin);
                    c.text(hx + spin + f.m.u(10), y, head, f.m.body(), f.theme.text);
                    y += c.line_height(f.m.body()) + f.m.u(4);
                    const int noteW = content.w - 2 * f.m.u(32);
                    const std::vector<std::string> noteLines = c.wrap(note, f.m.small(), noteW);
                    for (size_t i = 0; i < noteLines.size() && i < 2; ++i)
                    {
                        std::string line = noteLines[i];
                        if (i == 1 && noteLines.size() > 2) { line = c.fit(line + " " + noteLines[2], f.m.small(), noteW); }
                        c.text(cx - c.text_width(line, f.m.small()) / 2, y + static_cast<int>(i) * c.line_height(f.m.small()), line, f.m.small(), f.theme.text_dim);
                    }
                }

                // ---- playing: the sync above is "before playing"; these are the start, the wait and the end (play.hpp) ----
                struct PlayShared
                {
                    std::mutex mutex;
                    bool finished{false};
                    bool ok{true};
                    std::string error;
                    PlayEnd end;
                };

                // The saves are ready: if another device has the game open, ask; else start.
                void begin_play(Ctx &ctx)
                {
                    const gss::Plan &plan = m_check.plan;
                    if (!m_lockAccepted && plan.carryover && plan.carryover->locked_elsewhere) { m_state = State::AskLock; m_focus = 1; ctx.model.dirty = true; return; }
                    m_state = State::Starting;
                    m_workStarted = false;
                    m_playShared.reset();
                    ctx.model.dirty = true;
                }

                void update_starting(Ctx &ctx)
                {
                    if (!m_workStarted)
                    {
                        if (ctx.worker.busy()) { return; }
                        m_workStarted = true;
                        // What to start is known before anything is taken: a game that cannot be started never gets a lock or a marker.
                        const GameEntry *entry = ctx.model.find(m_id);
                        std::string specError;
                        if (!entry || !launch_spec_for(ctx.model, *entry, m_spec, specError))
                        {
                            m_playShared = std::make_shared<PlayShared>();
                            m_playShared->ok = false; m_playShared->error = specError.empty() ? "This game has no way to be started from here yet." : specError; m_playShared->finished = true;
                            m_specFailed = true;
                            return;
                        }
                        m_playShared  = std::make_shared<PlayShared>();
                        Model *model  = &ctx.model;
                        auto job      = m_job;
                        auto shared   = m_playShared;
                        const bool detached = ctx.model.plat.launch_detached;
                        ctx.worker.start([model, job, shared, detached]()
                        {
                            std::string error;
                            const bool ok = play_begin(*model, *job, detached, error);
                            std::lock_guard<std::mutex> lock(shared->mutex);
                            shared->ok = ok; shared->error = error; shared->finished = true;
                        });
                        return;
                    }
                    bool ok = true;
                    std::string error;
                    {
                        std::lock_guard<std::mutex> lock(m_playShared->mutex);
                        if (!m_playShared->finished) { return; }
                        ok = m_playShared->ok; error = m_playShared->error;
                    }
                    m_playShared.reset();
                    const gss::LaunchSpec spec = m_spec;
                    if (ok && !(ctx.model.plat.launch_start && ctx.model.plat.launch_start(spec, error))) { ok = false; if (error.empty()) { error = "The game could not be started."; } }
                    if (!ok)
                    {
                        ctx.model.add_log("Play failed: " + m_id + ": " + error);
                        m_ok = false; m_message = error; m_playAnyway = false; m_resultButtons = 1; m_focus = 0;
                        play_marker_clear(ctx.model, m_id);   // nothing was started: the session is over (a lock taken stays until it is released by the next sync or goes stale)
                        if (m_specFailed) { m_specFailed = false; m_state = State::Result; ctx.model.dirty = true; return; }   // nothing was taken, nothing to release
                        m_cleanup = true;
                        m_state = State::Finishing; m_workStarted = false;   // releases the lock; its result is not shown
                        ctx.model.dirty = true;
                        return;
                    }
                    ctx.model.add_log("Playing: " + m_id);
                    if (ctx.model.plat.launch_detached)
                    {
                        // The system has taken over; this program ends or is left behind. The background program finishes the session when the game closes.
                        m_ok = true; m_message = "The game is starting. Your saves go to Drive when you quit it."; m_state = State::Result; m_focus = 0; m_resultButtons = 1;
                        ctx.model.quit = true;   // the system starts the game when this program has ended
                        ctx.model.dirty = true;
                        return;
                    }
                    m_playStart = ctx.model.plat.clock ? ctx.model.plat.clock->now() : 0;
                    m_lastBeat  = m_playStart;
                    m_state     = State::Playing;
                    ctx.model.dirty = true;
                }

                void update_playing(Ctx &ctx)
                {
                    const double now = ctx.model.plat.clock ? ctx.model.plat.clock->now() : 0;
                    if (now - m_lastBeat >= 10)
                    {
                        // Tells the background program that someone is looking after this session.
                        PlayMarker marker;
                        if (play_marker_read(ctx.model, m_id, marker)) { marker.heartbeat = now; play_marker_write(ctx.model, marker); }
                        m_lastBeat = now;
                    }
                    if (ctx.model.plat.launch_running && ctx.model.plat.launch_running()) { return; }
                    if (ctx.model.plat.launch_ended) { ctx.model.plat.launch_ended(); }
                    ctx.model.add_log("Game ended: " + m_id);
                    m_state = State::Finishing; m_workStarted = false; m_cleanup = false;
                    ctx.model.dirty = true;
                }

                void update_finishing(Ctx &ctx)
                {
                    if (!m_workStarted)
                    {
                        if (ctx.worker.busy()) { return; }
                        m_workStarted = true;
                        m_playShared  = std::make_shared<PlayShared>();
                        Model *model  = &ctx.model;
                        auto job      = m_job;
                        auto shared   = m_playShared;
                        if (!m_cancel || m_state != State::Finishing) { m_cancel = std::make_shared<std::atomic<bool>>(false); }
                        auto cancel   = m_cancel;
                        ctx.worker.start([model, job, shared, cancel]()
                        {
                            PlayEnd end = play_finish(*model, *job, cancel);
                            std::lock_guard<std::mutex> lock(shared->mutex);
                            shared->end = end; shared->finished = true;
                        });
                        return;
                    }
                    PlayEnd end;
                    {
                        std::lock_guard<std::mutex> lock(m_playShared->mutex);
                        if (!m_playShared->finished) { return; }
                        end = m_playShared->end;
                    }
                    m_playShared.reset();
                    if (!m_cleanup)
                    {
                        m_ok = end.ok && !end.offline && !end.conflict && !end.cancelled;
                        if (end.uploaded) { sync_hold_release(ctx.model, m_id); }
                        m_message = end.message;
                        const GameEntry *game = ctx.model.find(m_id);
                        if (end.uploaded) { ctx.model.add_activity((game ? game->recipe.name : m_id) + " saved to Drive"); ctx.model.revision++; }
                        ctx.model.add_log(std::string(m_ok ? "Play ended ok: " : "Play ended: ") + m_id + ": " + m_message + (end.timing.empty() ? std::string() : " (" + end.timing + ")"));
                        m_playAnyway = false; m_resultButtons = 1; m_focus = 0;
                    }
                    m_state = State::Result;
                    ctx.model.dirty = true;
                }

                // The first time a newer save from Drive has been put into a console's real game save from the app (the user is present and the
                // save was read back afterwards), the background job may do this by itself from then on ("earned trust", see AutoSync::mode).
                void note_download_proven(Ctx &ctx)
                {
                    const bool downloaded = m_check.kind == StatusKind::Download || m_resolution == gss::Resolution::CloudActive;
                    if (!downloaded || ctx.model.config.get("download_proven").boolean(false)) { return; }
                    const GameEntry *game = ctx.model.find(m_id);
                    if (!game || !game->location) { return; }
                    bool realSave = false;
                    for (const std::string &path : game->location->paths) { if (path.compare(0, 7, "nxsave:") == 0) { realSave = true; } }
                    if (!realSave) { return; }
                    ctx.model.refresh_config();
                    ctx.model.config.set("download_proven", true);
                    ctx.model.save_config();
                    ctx.model.add_log("A newer save from Drive was put into the real game save and checked. The background job may now do this by itself.");
                }

                std::string working_text() const
                {
                    if (m_resolution == gss::Resolution::Skip && m_check.kind == StatusKind::Upload) { return "Uploading to Drive..."; }
                    if (m_check.kind == StatusKind::Download) { return "Downloading and checking the files..."; }
                    return "Working...";
                }

                void begin_check(Ctx &ctx)
                {
                    GameEntry *game = ctx.model.find(m_id);
                    if (!game) { return; }
                    m_started = true;
                    m_job     = std::make_shared<GameJob>(make_game_job(ctx.model, *game));
                    // reuse the batch type from the home screen through a tiny local copy of the same pattern
                    m_checkShared = std::make_shared<Shared>();
                    Model *model  = &ctx.model;
                    auto job      = m_job;
                    auto shared   = m_checkShared;
                    ctx.worker.start([model, job, shared]()
                    {
                        CheckResult r = run_check(*model, *job);
                        std::lock_guard<std::mutex> lock(shared->mutex);
                        shared->done.emplace_back(job->recipe.id, std::move(r));
                        shared->finished = true;
                    });
                }

                void got_check(Ctx &ctx, const CheckResult &r)
                {
                    m_check = r;
                    apply_check(ctx.model, m_id, r);
                    m_focus = 0;
                    if (m_play)
                    {
                        if (!r.timing.empty()) { ctx.model.add_log("play " + m_id + ": looked at Drive and this device " + r.timing); }
                        // On the way to a game: what is only an upload is left to the end of the session, a newer save from Drive is downloaded first (a backup is made),
                        // a conflict is the player's to settle, and anything that cannot be looked at is the player's to decide (play without syncing, or not).
                        switch (r.kind)
                        {
                            case StatusKind::Download: execute(ctx, gss::Resolution::Skip); return;
                            case StatusKind::Conflict: m_state = State::Conflict; return;
                            case StatusKind::Upload: case StatusKind::InSync: case StatusKind::Nothing: begin_play(ctx); return;
                            default:
                                m_ok = false; m_playAnyway = true; m_resultButtons = 2; m_state = State::Result;
                                m_message = (r.detail.empty() ? std::string("Something went wrong.") : r.detail) + "\n\nYou can still play: the saves on this device are used as they are and uploaded when you are back online.";
                                return;
                        }
                    }
                    switch (r.kind)
                    {
                        case StatusKind::Upload: case StatusKind::Download: m_state = State::Preview; break;
                        case StatusKind::Conflict: m_state = State::Conflict; break;
                        case StatusKind::InSync: m_ok = true; m_message = "Everything is already in sync. Nothing needed to be done."; m_state = State::Result; break;
                        case StatusKind::Nothing: m_ok = true; m_message = "There are no saves on this device or on Drive yet. Play the game and save, then sync again."; m_state = State::Result; break;
                        default: m_ok = false; m_message = r.detail.empty() ? "Something went wrong." : r.detail; m_state = State::Result; break;
                    }
                }

                void execute(Ctx &ctx, gss::Resolution resolution)
                {
                    m_resolution = resolution;
                    m_exec       = std::make_shared<ExecuteShared>();
                    m_cancel     = std::make_shared<std::atomic<bool>>(false);
                    m_state      = State::Working;
                    sync_hold_release(ctx.model, m_id);
                    ctx.model.add_log("Sync started: " + m_id);
                    m_retryExecute = !start_execute(ctx, m_job, m_check.plan, resolution, m_exec, m_cancel);
                }

                void choose(Ctx &ctx, int index)
                {
                    if (m_state == State::Preview)
                    {
                        if (index == 0) { execute(ctx, gss::Resolution::Skip); } else { ctx.nav.pop(); }
                    }
                    else if (m_state == State::Conflict)
                    {
                        if (index == 1) { execute(ctx, deletes_cloud() ? gss::Resolution::DeleteCloud : gss::Resolution::LocalActive); }
                        else if (index == 2) { execute(ctx, gss::Resolution::CloudActive); }
                        else if (m_play)
                        {
                            // Carryover's "Skip sync and play": nothing is read over or written, the game starts with this device's saves; the upload afterwards finds the
                            // same conflict and leaves both as they are.
                            ctx.model.add_log("Skipped the sync before playing: " + m_id);
                            begin_play(ctx);
                        }
                        else { ctx.nav.pop(); }   // "Decide later": the first answer, the one that changes nothing
                    }
                    else if (m_state == State::AskLock)
                    {
                        if (index == 0) { m_lockAccepted = true; begin_play(ctx); } else { ctx.nav.pop(); }
                    }
                    else if (m_state == State::Result)
                    {
                        if (m_playAnyway) { if (index == 0) { m_playAnyway = false; m_lockAccepted = true; begin_play(ctx); } else { ctx.nav.pop(); } }
                        else if (m_resultButtons == 2 && index == 0) { ctx.nav.push(make_sign_in()); }
                        else { ctx.nav.pop(); }
                    }
                }

                // Carryover's "Cancel sync" and "Cancel upload" (games in the shared layout: that is where the engine can stop partway and carry on later).
                bool can_cancel(const Model &m) const { return m_state == State::Finishing ? carryover_enabled(const_cast<Model &>(m)) : static_cast<bool>(m_check.plan.carryover); }
                bool cancelling() const { return m_cancel && m_cancel->load(); }

                // Carryover's DeletesCloud: keeping this device's saves would delete the cloud's, because there are none here (only in the shared layout, where it can be done).
                static std::string files_text(int count, uint64_t bytes, bool shortly) { return std::to_string(count) + (count == 1 ? " file" : " files") + (bytes && !shortly ? ", " + size_text(bytes) : std::string()); }
                static std::string stored_text(const gss::Pointer &p) { return p.stored && p.stored != p.bytes ? size_text(p.stored) + " in the cloud (compressed)" : std::string(); }
                bool deletes_cloud() const { return m_check.plan.carryover && m_check.local_files == 0 && m_check.latest.count > 0; }

                void draw_conflict(Frame &f, Rect content, Ctx &ctx, const GameEntry &game)
                {
                    Canvas &c = f.canvas;
                    const Size size = size_class(c);
                    const int pad = f.m.u(size == Size::Small ? 14 : 32), gap = f.m.u(size == Size::Small ? 10 : 24);
                    const int cardW = (content.w - pad * 2 - gap) / 2;
                    // Carryover's prompt: what happened, that nothing is lost, then the two saves and the three answers (the first changes nothing).
                    c.text(pad, content.y + f.m.u(10), c.fit("Save conflict: " + game.recipe.name, f.m.large(), content.w - 2 * pad), f.m.large(), f.theme.warn);
                    const bool erases = deletes_cloud();
                    // Carryover's words for this case (its "cloud" is Drive here).
                    const std::string why = erases
                        ? "There are no saves on this device any more, but Drive still has them. If the save folder is missing or its path changed, keep Drive's saves to restore them. If you delete the cloud saves, your other devices also delete theirs the next time they sync. A backup of the cloud saves is kept."
                        : "Saves changed both on this device and on Drive since the last sync. Choose which to keep. The other version is stored as a backup, so nothing is lost.";
                    const int whyLines = erases ? 5 : (size == Size::Small ? 2 : 3);
                    const int whyH = c.text_wrapped({pad, content.y + f.m.u(10) + c.line_height(f.m.large()) + f.m.u(4), content.w - 2 * pad, whyLines * c.line_height(f.m.small())}, why, f.m.small(), f.theme.text_dim, whyLines);
                    const int top = content.y + f.m.u(10) + c.line_height(f.m.large()) + f.m.u(4) + whyH + f.m.u(10);
                    const bool hasSummary = !m_check.plan.local_summary.empty() || !m_check.latest.summary_text.empty();
                    const bool localAhead = gss::clearly_ahead(m_check.plan.local_summary.progress, m_check.latest.summary_progress);
                    const bool cloudAhead = gss::clearly_ahead(m_check.latest.summary_progress, m_check.plan.local_summary.progress);
                    // Without a progress comparison, the later change time is the only hint there is (clocks on different devices can differ, so it is
                    // only said when the gap is clear, and it is worded as a time, not as "better").
                    const double localTime = static_cast<double>(m_check.local_newest), cloudTime = m_check.latest.time;
                    const bool localLater = !localAhead && !cloudAhead && gss::clearly_later(localTime, cloudTime);
                    const bool cloudLater = !localAhead && !cloudAhead && gss::clearly_later(cloudTime, localTime);
                    // The card is as tall as what it holds (text does not shrink on small screens); when the two buttons would not then fit
                    // below it, the file count and the change time share one line.
                    const int lh   = c.line_height(f.m.body()) + f.m.u(8);
                    const int bh   = control_height(f, f.m.u(56), f.m.bold());
                    auto cardHeight = [&](bool merge)
                    {
                        int need = f.m.u(16) + c.line_height(f.m.large()) + f.m.u(14) + (hasSummary ? lh : 0) + (merge ? 2 : 3) * lh + f.m.u(14);
                        if (localAhead || cloudAhead || localLater || cloudLater) { need += c.line_height(f.m.small()) + f.m.u(20); }
                        return need;
                    };
                    // What the saves take on Drive, when that is another size than theirs and there is room for a line more.
                    const std::string packed = stored_text(m_check.latest);
                    const bool extra = !packed.empty() && top + cardHeight(false) + lh + f.m.u(14) + bh + f.m.u(8) <= content.bottom();
                    bool merge = false;
                    if (top + cardHeight(false) + f.m.u(14) + bh + f.m.u(8) > content.bottom()) { merge = true; }
                    const int cardH = cardHeight(merge) + (extra ? lh : 0);
                    auto card = [&](int x, const std::string &head, const std::string &files, const std::string &changedIn, const std::string &from, const std::string &progress, const std::string &badge, const std::string &size)
                    {
                        const std::string changed = merge ? files + "  -  " + changedIn : changedIn;
                        const Rect r{x, top, cardW, cardH};
                        draw_card(f, r, false);
                        c.text(r.x + f.m.u(22), r.y + f.m.u(16), head, f.m.large(), f.theme.text);
                        int y = r.y + f.m.u(16) + c.line_height(f.m.large()) + f.m.u(14);
                        if (!badge.empty())
                        {
                            // Beside the heading when it fits, otherwise on a row of its own (small screens).
                            const int badgeW = c.text_width(badge, f.m.small()) + f.m.u(36);
                            if (c.text_width(head, f.m.large()) + badgeW + f.m.u(52) < r.w) { draw_badge(f, r.right() - f.m.u(18), r.y + f.m.u(16) + c.line_height(f.m.large()) / 2, badge, localLater || cloudLater ? Tone::Neutral : Tone::Good); }
                            else
                            {
                                const int rowH = c.line_height(f.m.small()) + f.m.u(14);
                                draw_badge(f, r.x + f.m.u(22) + badgeW, y - f.m.u(4) + rowH / 2, badge, localLater || cloudLater ? Tone::Neutral : Tone::Good);
                                y += rowH + f.m.u(6);
                            }
                        }
                        if (!progress.empty())
                        {
                            // How far the save has got, from the game's own file: the most useful thing for choosing.
                            c.text(r.x + f.m.u(22), y, c.fit(progress, f.m.body(), r.w - f.m.u(44)), f.m.body(), f.theme.text);
                            y += c.line_height(f.m.body()) + f.m.u(8);
                        }
                        for (const std::string &line : merge ? std::vector<std::string>{changed, from} : std::vector<std::string>{files, size, changed, from})
                        {
                            if (line.empty()) { continue; }
                            c.text(r.x + f.m.u(22), y, c.fit(line, f.m.body(), r.w - f.m.u(44)), f.m.body(), f.theme.text_dim);
                            y += c.line_height(f.m.body()) + f.m.u(8);
                        }
                    };
                    card(pad, "This device", files_text(m_check.local_files, m_check.latest.bytes ? m_check.plan.local.total_bytes : 0, merge), "Changed " + format_time(static_cast<double>(m_check.local_newest)), "On " + ctx.model.device() + " (this one)", m_check.plan.local_summary.text, localAhead ? "Looks further along" : localLater ? "Changed more recently" : "", "");
                    card(pad + cardW + gap, "Google Drive", files_text(m_check.latest.count, m_check.latest.bytes, merge), "Changed " + format_time(m_check.latest.time), "Saved on " + m_check.latest.device, m_check.latest.summary_text.empty() && !m_check.plan.local_summary.empty() ? std::string("No progress info (saved by an older version)") : m_check.latest.summary_text, cloudAhead ? "Looks further along" : cloudLater ? "Changed more recently" : "", extra ? packed : "");
                    const int by = top + cardH + f.m.u(14);
                    const int gb = f.m.u(10), bw = (content.w - 2 * pad - 2 * gb) / 3;
                    Rect later{pad, by, bw, bh}, a{pad + bw + gb, by, bw, bh}, b{pad + 2 * (bw + gb), by, bw, bh};
                    draw_button(f, later, m_play ? (size == Size::Small ? "Skip and play" : "Skip sync and play") : "Decide later", m_focus == 0, Tone::Neutral);
                    draw_button(f, a, erases ? "Delete the cloud saves" : "Keep this device", m_focus == 1, erases ? Tone::Bad : Tone::Accent);
                    draw_button(f, b, "Keep Drive's", m_focus == 2, Tone::Accent);
                    f.hit(later, 0); f.hit(a, 1); f.hit(b, 2);
                }

                struct Shared
                {
                    std::mutex mutex;
                    std::vector<std::pair<std::string, CheckResult>> done;
                    bool finished{false};
                };

                std::string m_id;
                std::string m_title{"Sync"};
                State m_state{State::Checking};
                int m_focus{0};
                int m_resultButtons{1};
                bool m_started{false};
                bool m_ok{false};
                std::string m_message;
                CheckResult m_check;
                gss::Resolution m_resolution{gss::Resolution::Skip};
                std::shared_ptr<GameJob> m_job;
                std::shared_ptr<std::atomic<bool>> m_cancel;
                std::shared_ptr<Shared> m_checkShared;
                std::shared_ptr<ExecuteShared> m_exec;
                gss::LaunchSpec m_spec;         // what is started, made before the session begins
                bool m_specFailed{false};
                bool m_resume{false};          // the screen finishes a session that was started before this app was (re)started
                bool m_retryExecute{false};    // the sync could not be started yet (the worker was busy): started on a later frame
                bool m_play{false};
                bool m_playAnyway{false};      // the result offers "Play anyway"
                bool m_lockAccepted{false};    // the player chose to play although another device has the game open
                bool m_workStarted{false};
                bool m_cleanup{false};         // the game could not be started: finishing only releases what was taken, and its result is not shown
                double m_playStart{0}, m_lastBeat{0};
                std::shared_ptr<PlayShared> m_playShared;
        };

        // ---- versions and restore ---------------------------------------------------------------------------------
        struct VersionsShared
        {
            std::mutex mutex;
            bool finished{false};
            bool ok{true};
            std::string problem;
            std::vector<gss::VersionInfo> versions;
            gss::Outcome restored;
            bool restoreDone{false};
            GameJob prepared;           // the job with its Carryover binding (a game kept in Carryover's layout), made while the list was loaded
        };

        // A job on Drive that the player waits for ("Moving it to the trash..."): runs on the worker, then leaves the screen and tells what came of it.
        struct WorkingShared
        {
            std::mutex mutex;
            bool finished{false};
            bool ok{false};
            std::string problem;
        };

        class WorkingScreen : public Screen
        {
            public:
                WorkingScreen(std::string title, std::string text, std::function<bool(Model &, std::string &)> job, std::function<void(Ctx &, bool, const std::string &)> done)
                    : m_title(std::move(title)), m_text(std::move(text)), m_job(std::move(job)), m_done(std::move(done)) {}
                std::string title(const Model &) const override { return m_title; }
                bool animated() const override { return true; }
                bool busy_working() const override { return true; }
                void draw(Frame &f, Rect content, Ctx &) override
                {
                    draw_spinner(f, content.w / 2, content.y + content.h / 2 - f.m.u(20), f.m.u(80));
                    f.canvas.text((content.w - f.canvas.text_width(m_text, f.m.large())) / 2, content.y + content.h / 2 + f.m.u(40), m_text, f.m.large(), f.theme.text);
                }
                void update(Ctx &ctx, float) override
                {
                    if (!m_shared)
                    {
                        if (ctx.worker.busy()) { return; }
                        m_shared = std::make_shared<WorkingShared>();
                        Model *model = &ctx.model;
                        auto shared = m_shared;
                        auto job = m_job;
                        ctx.worker.start([model, shared, job]()
                        {
                            std::string problem;
                            const bool ok = job(*model, problem);
                            std::lock_guard<std::mutex> lock(shared->mutex);
                            shared->ok = ok; shared->problem = problem; shared->finished = true;
                        });
                        return;
                    }
                    bool ok = false;
                    std::string problem;
                    {
                        std::lock_guard<std::mutex> lock(m_shared->mutex);
                        if (!m_shared->finished) { return; }
                        ok = m_shared->ok; problem = m_shared->problem;
                    }
                    ctx.nav.pop();
                    ctx.model.dirty = true;
                    m_done(ctx, ok, problem);
                }

            private:
                std::string m_title, m_text;
                std::function<bool(Model &, std::string &)> m_job;
                std::function<void(Ctx &, bool, const std::string &)> m_done;
                std::shared_ptr<WorkingShared> m_shared;
        };

        // Carryover's Devices page: this device's name and id, and the other devices the shared library holds settings of (last change, games, emulators). A device that
        // is gone can be forgotten (its settings leave the library on every device) and the settings of an earlier install of this device can be taken over ("This is me").
        // Both write the shared library (catalog version 3): see PARITY.md.
        struct DevicesShared
        {
            std::mutex mutex;
            bool finished{false};
            bool ok{true};
            bool stale{false};      // something changed from this screen: read it again
            std::string problem;
            std::vector<gss::carryover::DeviceSummary> devices;
        };

        class DevicesScreen : public Screen
        {
            public:
                std::string title(const Model &) const override { return "Devices"; }
                bool animated() const override { return m_loading; }
                std::vector<Hint> hints(const Model &m) const override
                {
                    if (m_others.empty()) { return {hint(m, Key::Back, "Back")}; }
                    return {hint(m, Key::Accept, "Choose"), hint(m, Key::Back, "Back")};
                }

                void draw(Frame &f, Rect content, Ctx &ctx) override
                {
                    Canvas &c = f.canvas;
                    const int pad = f.m.u(32);
                    if (m_loading)
                    {
                        draw_spinner(f, content.w / 2, content.y + content.h / 2 - f.m.u(20), f.m.u(80));
                        const std::string text = "Reading the shared library...";
                        c.text((content.w - c.text_width(text, f.m.large())) / 2, content.y + content.h / 2 + f.m.u(40), text, f.m.large(), f.theme.text);
                        return;
                    }
                    if (!m_problem.empty()) { c.text_wrapped({pad, content.y + f.m.u(40), content.w - pad * 2, content.h}, m_problem, f.m.large(), f.theme.text); return; }
                    const int rowH = f.m.u(96), gap = f.m.u(10);
                    // Row 0 is this device (nothing to choose in it); then the others, newest change first.
                    const int count = 1 + static_cast<int>(m_others.size());
                    const int note  = f.m.u(70);
                    const int viewH = content.h - f.m.u(20);
                    const int total = count * (rowH + gap) + note;
                    const int maxScroll = std::max(0, total - viewH);
                    const int focusTop = (m_focus + 1) * (rowH + gap);
                    if (!m_others.empty())
                    {
                        if (focusTop < m_scroll) { m_scroll = focusTop; }
                        if (focusTop + rowH > m_scroll + viewH) { m_scroll = focusTop + rowH - viewH; }
                    }
                    m_scroll = std::max(0, std::min(m_scroll, maxScroll));
                    const double now = ctx.model.plat.clock ? ctx.model.plat.clock->now() : 0;
                    for (int i = 0; i < count; ++i)
                    {
                        const Rect r{pad, content.y + f.m.u(14) + i * (rowH + gap) - m_scroll, content.w - pad * 2 - f.m.u(16), rowH};
                        if (r.bottom() < content.y || r.y > content.bottom()) { continue; }
                        const bool self = i == 0;
                        draw_card(f, r, !self && i - 1 == m_focus);
                        if (!self) { f.hit(r, i - 1); }
                        std::string name, line;
                        if (self)
                        {
                            name = ctx.model.device();
                            line = "Device ID " + ctx.model.device_id();
                        }
                        else
                        {
                            const gss::carryover::DeviceSummary &d = m_others[static_cast<size_t>(i - 1)];
                            name = d.name.empty() ? "Unnamed device" : d.name;
                            line = (d.last_seen > 0 ? "Last change " + format_time(d.last_seen) : std::string("No changes yet")) + "  -  games: " + std::to_string(d.games) + "  -  emulators: " + std::to_string(d.emulators);
                            if (!d.platform.empty()) { line += "  -  " + d.platform; }
                        }
                        c.text(r.x + f.m.u(24), r.y + f.m.u(12), c.fit(name, f.m.large(), r.w - f.m.u(260)), f.m.large(), f.theme.text);
                        c.text(r.x + f.m.u(24), r.y + f.m.u(12) + c.line_height(f.m.large()) + f.m.u(6), c.fit(line, f.m.small(), r.w - f.m.u(48)), f.m.small(), f.theme.text_dim);
                        int right = r.right() - f.m.u(20);
                        if (self) { right -= draw_badge(f, right, r.y + f.m.u(12) + c.line_height(f.m.large()) / 2, "This device", Tone::Good) + f.m.u(10); }
                        else if (same_name(m_others[static_cast<size_t>(i - 1)], ctx.model))
                        {
                            right -= draw_badge(f, right, r.y + f.m.u(12) + c.line_height(f.m.large()) / 2, "Same name as this device", Tone::Accent) + f.m.u(10);
                        }
                    }
                    (void)now;
                    const int noteY = content.y + f.m.u(14) + count * (rowH + gap) - m_scroll;
                    const std::string text = m_others.empty() ? "No other devices. A device appears here once it has a game or emulator set up in the shared library."
                                                              : "Forget a device you no longer use, or choose \"This is me\" on an earlier install of this device to take its settings back.";
                    c.text_wrapped({pad, noteY, content.w - pad * 2 - f.m.u(16), note}, text, f.m.small(), f.theme.text_dim);
                    draw_scrollbar(f, {content.right() - f.m.u(20), content.y + f.m.u(14), f.m.u(8), content.h - f.m.u(28)}, total, viewH, m_scroll);
                }

                void key(Ctx &ctx, Key k) override
                {
                    const int n = static_cast<int>(m_others.size());
                    if (k == Key::Back) { ctx.nav.pop(); }
                    else if (k == Key::Down) { m_focus = std::max(0, std::min(n - 1, m_focus + 1)); m_scroll += n == 0 ? 40 : 0; }
                    else if (k == Key::Up) { m_focus = std::max(0, m_focus - 1); if (n == 0) { m_scroll = std::max(0, m_scroll - 40); } }
                    else if (k == Key::PageDown) { m_scroll += 200; }
                    else if (k == Key::PageUp) { m_scroll = std::max(0, m_scroll - 200); }
                    else if (k == Key::Accept) { open(ctx, m_focus); }
                }
                void hit(Ctx &ctx, int id) override { m_focus = id; open(ctx, id); }
                void scroll(Ctx &, int dy) override { m_scroll = std::max(0, m_scroll + dy * 40); }

                void update(Ctx &ctx, float) override
                {
                    if (!m_started && !ctx.worker.busy()) { load(ctx); }
                    if (!m_shared) { return; }
                    {
                        std::lock_guard<std::mutex> lock(m_shared->mutex);
                        if (m_loading && m_shared->finished)
                        {
                            m_loading = false;
                            m_problem = m_shared->ok ? "" : m_shared->problem;
                            m_others.clear();
                            for (const gss::carryover::DeviceSummary &d : m_shared->devices) { if (d.id != ctx.model.device_id()) { m_others.push_back(d); } }
                            m_focus = std::max(0, std::min(m_focus, static_cast<int>(m_others.size()) - 1));
                            ctx.model.dirty = true;
                        }
                        if (m_loading || !m_shared->stale) { return; }
                    }
                    if (!ctx.worker.busy()) { load(ctx); }   // forgotten or taken over from here: read it again
                }

            private:
                static bool lower_equal(const std::string &a, const std::string &b)
                {
                    if (a.size() != b.size() || a.empty()) { return false; }
                    for (size_t i = 0; i < a.size(); ++i) { if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) { return false; } }
                    return true;
                }
                // Another device with this device's name, on a platform that could be this one: likely this device before the app was reinstalled (which gave it a new id).
                static bool same_name(const gss::carryover::DeviceSummary &d, const Model &model)
                {
                    return !model.device().empty() && lower_equal(d.name, model.device()) && carryover_can_take_over(model, d.platform);
                }

                void open(Ctx &ctx, int index)
                {
                    if (index < 0 || index >= static_cast<int>(m_others.size())) { return; }
                    const gss::carryover::DeviceSummary d = m_others[static_cast<size_t>(index)];
                    const std::string name = d.name.empty() ? "Unnamed device" : d.name;
                    const double now = ctx.model.plat.clock ? ctx.model.plat.clock->now() : 0;
                    const bool canTake = carryover_can_take_over(ctx.model, d.platform);
                    const bool recent  = d.last_seen > 0 && now - d.last_seen < 30 * 24 * 3600.0;
                    const std::string when = d.last_seen > 0 ? format_time(d.last_seen) : std::string();
                    auto shared = m_shared;
                    auto finished = [shared](Ctx &c, bool ok, const std::string &problem, const std::string &message)
                    {
                        if (ok) { std::lock_guard<std::mutex> lock(shared->mutex); shared->stale = true; }
                        c.nav.push(make_message(ok ? "Done" : "That did not work", ok ? message : problem, ok ? Tone::Good : Tone::Bad));
                    };
                    std::vector<std::string> items;
                    if (canTake) { items.push_back("This is me..."); }
                    items.push_back("Forget...");
                    ctx.nav.push(make_choice_list(name, "Last change " + (when.empty() ? std::string("unknown") : when) + "  -  games: " + std::to_string(d.games) + "  -  emulators: " + std::to_string(d.emulators), items, -1,
                        [d, name, recent, when, canTake, finished](Ctx &c, int what)
                        {
                            if (canTake && what == 0)
                            {
                                c.nav.push(make_dialog("Use the settings of " + name + " here",
                                    "This device takes over the game and emulator settings of " + name + " (where both have settings for a game, the newer ones stay), and " + name + " is removed from the list on every device. Saves are not touched.",
                                    {{"Cancel", Tone::Neutral}, {"This is me", Tone::Bad}},
                                    [d, name, finished](Ctx &c2, int choice)
                                    {
                                        if (choice != 1) { return; }
                                        c2.nav.push(std::make_unique<WorkingScreen>("This is me", "Taking over the settings of " + name + "...",
                                            [d](Model &m, std::string &error) { return carryover_take_over_device(m, d.id, error); },
                                            [finished, name](Ctx &c3, bool ok, const std::string &problem) { finished(c3, ok, problem, "This device now has the settings of " + name + "."); }));
                                    }, Tone::Warn, 0));
                                return;
                            }
                            std::string body = "Remove " + name + " and its game and emulator settings from the library on every device? Its cloud saves and backups are kept. Only forget a device you no longer use: one still in use loses its setup too.";
                            if (recent) { body = name + " last changed its settings on " + when + ", so it may still be in use. If you forget it, its games have to be set up on it again.\n\n" + body; }
                            c.nav.push(make_dialog("Forget device", body, {{"Cancel", Tone::Neutral}, {"Forget", Tone::Bad}},
                                [d, name, finished](Ctx &c2, int choice)
                                {
                                    if (choice != 1) { return; }
                                    c2.nav.push(std::make_unique<WorkingScreen>("Forget device", "Forgetting " + name + "...",
                                        [d](Model &m, std::string &error) { return carryover_forget_device(m, d.id, error); },
                                        [finished, name](Ctx &c3, bool ok, const std::string &problem) { finished(c3, ok, problem, name + " is forgotten. Its cloud saves and backups are kept."); }));
                                }, Tone::Warn, 0));
                        }));
                }

                void load(Ctx &ctx)
                {
                    m_started = true;
                    m_loading = true;
                    if (!m_shared) { m_shared = std::make_shared<DevicesShared>(); }
                    {
                        std::lock_guard<std::mutex> lock(m_shared->mutex);
                        m_shared->finished = false; m_shared->stale = false;
                    }
                    Model *model = &ctx.model;
                    auto shared = m_shared;
                    ctx.worker.start([model, shared]()
                    {
                        std::string problem;
                        bool ok = true;
                        std::vector<gss::carryover::DeviceSummary> devices;
                        if (!model->plat.cloud->signed_in()) { ok = false; problem = "Sign in to " + model->plat.cloud->name() + " first."; }
                        else if (auto cloud = model->plat.cloud->open(problem))
                        {
                            gss::carryover::Library library;
                            std::string error;
                            if (gss::carryover::read_library(*cloud, library, error)) { devices = library.devices(); }
                            else { ok = false; problem = "The shared library could not be read right now (" + error + ")."; }
                        }
                        else { ok = false; }
                        std::lock_guard<std::mutex> lock(shared->mutex);
                        shared->ok = ok; shared->problem = problem; shared->devices = devices; shared->finished = true;
                    });
                }

                bool m_started{false}, m_loading{false};
                int m_scroll{0}, m_focus{0};
                std::string m_problem;
                std::vector<gss::carryover::DeviceSummary> m_others;
                std::shared_ptr<DevicesShared> m_shared;
        };

        // Carryover's Trash page: the games deleted from the shared library, restorable for 30 days with all their settings, and the "Leftover cloud saves": cloud
        // folders no game uses. Restoring and deleting change the shared library (or Drive) for every device. Emulators in the trash are not here yet (see PARITY.md).
        struct TrashShared
        {
            std::mutex mutex;
            bool finished{false};
            bool ok{true};
            bool stale{false};      // something changed from this screen: read it again
            std::string problem;
            std::vector<gss::carryover::TrashedGame> games;
            std::vector<gss::carryover::Leftover> leftovers;
            std::string leftoverProblem;
        };

        class TrashScreen : public Screen
        {
            public:
                std::string title(const Model &) const override { return "Trash"; }
                bool animated() const override { return m_loading; }
                std::vector<Hint> hints(const Model &m) const override
                {
                    if (selectable() == 0) { return {hint(m, Key::Back, "Back")}; }
                    return {hint(m, Key::Accept, "Choose"), hint(m, Key::Back, "Back")};
                }

                void draw(Frame &f, Rect content, Ctx &ctx) override
                {
                    Canvas &c = f.canvas;
                    const int pad = f.m.u(32);
                    if (m_loading)
                    {
                        draw_spinner(f, content.w / 2, content.y + content.h / 2 - f.m.u(20), f.m.u(80));
                        const std::string text = "Reading the shared library...";
                        c.text((content.w - c.text_width(text, f.m.large())) / 2, content.y + content.h / 2 + f.m.u(40), text, f.m.large(), f.theme.text);
                        return;
                    }
                    if (!m_problem.empty()) { c.text_wrapped({pad, content.y + f.m.u(40), content.w - pad * 2, content.h}, m_problem, f.m.large(), f.theme.text); return; }
                    int top = content.y + f.m.u(14);
                    top += c.text_wrapped({pad, top, content.w - pad * 2, f.m.u(150)}, "Deleted games stay here for 30 days and can be restored with all their settings. Their saves and backups on Drive are not touched unless you delete them too.", f.m.body(), f.theme.text_dim, 4) + f.m.u(12);
                    if (m_entries.empty())
                    {
                        const std::string text = "Trash is empty";
                        c.text((content.w - c.text_width(text, f.m.large())) / 2, top + f.m.u(60), text, f.m.large(), f.theme.text_dim);
                        return;
                    }
                    const int rowH = f.m.u(96), gap = f.m.u(10), headH = f.m.u(50);
                    auto height = [&](const Entry &e) { return (e.kind == Kind::Heading ? headH : rowH) + gap; };
                    const int viewH = content.bottom() - top;
                    int focusTop = 0, y = 0;
                    for (size_t i = 0; i < m_entries.size(); ++i)
                    {
                        if (static_cast<int>(i) == m_focus) { focusTop = y; }
                        y += height(m_entries[i]);
                    }
                    if (focusTop < m_scroll) { m_scroll = focusTop; }
                    if (focusTop + rowH > m_scroll + viewH) { m_scroll = focusTop + rowH - viewH; }
                    m_scroll = std::max(0, m_scroll);
                    const double now = ctx.model.plat.clock ? ctx.model.plat.clock->now() : 0;
                    c.push_clip({0, top, content.w, std::max(0, viewH)});
                    y = top - m_scroll;
                    for (size_t i = 0; i < m_entries.size(); ++i)
                    {
                        const Entry &e = m_entries[i];
                        const int h = e.kind == Kind::Heading ? headH : rowH;
                        const Rect r{pad, y, content.w - pad * 2 - f.m.u(16), h};
                        y += h + gap;
                        if (r.bottom() < top || r.y > content.bottom()) { continue; }
                        if (e.kind == Kind::Heading)
                        {
                            c.text_wrapped({r.x, r.y + f.m.u(8), r.w, h}, e.title, f.m.large(), f.theme.text, 2);
                            continue;
                        }
                        draw_card(f, r, static_cast<int>(i) == m_focus);
                        f.hit(r, static_cast<int>(i));
                        c.text(r.x + f.m.u(24), r.y + f.m.u(12), c.fit(e.title, f.m.large(), r.w - f.m.u(48)), f.m.large(), f.theme.text);
                        c.text(r.x + f.m.u(24), r.y + f.m.u(12) + c.line_height(f.m.large()) + f.m.u(6), c.fit(detail(e, now), f.m.small(), r.w - f.m.u(48)), f.m.small(), f.theme.text_dim);
                    }
                    c.pop_clip();
                }

                void key(Ctx &ctx, Key k) override
                {
                    if (k == Key::Back) { ctx.nav.pop(); }
                    else if (k == Key::Up) { step(-1); }
                    else if (k == Key::Down) { step(1); }
                    else if (k == Key::Accept) { open(ctx, m_focus); }
                }
                void hit(Ctx &ctx, int id) override { m_focus = id; open(ctx, id); }
                void scroll(Ctx &, int dy) override { m_scroll = std::max(0, m_scroll + dy * 40); }

                void update(Ctx &ctx, float) override
                {
                    if (!m_shared) { if (!ctx.worker.busy()) { load(ctx); } return; }
                    {
                        std::lock_guard<std::mutex> lock(m_shared->mutex);
                        if (m_loading && m_shared->finished)
                        {
                            m_loading = false;
                            m_problem = m_shared->ok ? "" : m_shared->problem;
                            build(m_shared->games, m_shared->leftovers, m_shared->leftoverProblem);
                            ctx.model.dirty = true;
                        }
                        if (m_loading || !m_shared->stale) { return; }
                    }
                    if (!ctx.worker.busy()) { load(ctx); }   // restored or deleted from here: read it again
                }

            private:
                enum class Kind { Heading, Game, Leftover, Note };
                struct Entry
                {
                    Kind kind{Kind::Game};
                    std::string title;
                    gss::carryover::TrashedGame game;
                    gss::carryover::Leftover leftover;
                };

                int selectable() const
                {
                    int n = 0;
                    for (const Entry &e : m_entries) { if (e.kind == Kind::Game || e.kind == Kind::Leftover) { ++n; } }
                    return n;
                }

                void step(int dir)
                {
                    int i = m_focus + dir;
                    while (i >= 0 && i < static_cast<int>(m_entries.size()) && (m_entries[static_cast<size_t>(i)].kind == Kind::Heading || m_entries[static_cast<size_t>(i)].kind == Kind::Note)) { i += dir; }
                    if (i >= 0 && i < static_cast<int>(m_entries.size())) { m_focus = i; }
                }

                void build(const std::vector<gss::carryover::TrashedGame> &games, const std::vector<gss::carryover::Leftover> &leftovers, const std::string &leftoverProblem)
                {
                    m_entries.clear();
                    if (!games.empty() && (!leftovers.empty() || !leftoverProblem.empty())) { Entry h; h.kind = Kind::Heading; h.title = "Games"; m_entries.push_back(h); }
                    for (const gss::carryover::TrashedGame &g : games) { Entry e; e.kind = Kind::Game; e.title = g.name; e.game = g; m_entries.push_back(e); }
                    if (!leftovers.empty() || !leftoverProblem.empty())
                    {
                        Entry h;
                        h.kind  = Kind::Heading;
                        h.title = "Leftover cloud saves" + (leftovers.empty() ? std::string() : " (" + std::to_string(leftovers.size()) + ")");
                        m_entries.push_back(h);
                    }
                    for (const gss::carryover::Leftover &l : leftovers)
                    {
                        Entry e;
                        e.kind     = Kind::Leftover;
                        e.leftover = l;
                        e.title    = l.game_name.empty() ? "Unknown game" : l.game_name;
                        if (!l.emulator_id.empty()) { e.title += "  -  " + (l.emulator_name.empty() ? std::string("Unknown emulator") : l.emulator_name); }
                        m_entries.push_back(e);
                    }
                    if (!leftoverProblem.empty()) { Entry n; n.kind = Kind::Note; n.title = leftoverProblem; m_entries.push_back(n); }
                    m_focus = std::max(0, std::min(m_focus, static_cast<int>(m_entries.size()) - 1));
                    if (!m_entries.empty() && (m_entries[static_cast<size_t>(m_focus)].kind == Kind::Heading || m_entries[static_cast<size_t>(m_focus)].kind == Kind::Note)) { step(1); if (m_entries[static_cast<size_t>(m_focus)].kind == Kind::Heading || m_entries[static_cast<size_t>(m_focus)].kind == Kind::Note) { step(-1); } }
                    // a note is drawn as a row of its own; there is nothing to choose in it
                    for (Entry &e : m_entries) { if (e.kind == Kind::Note) { e.kind = Kind::Heading; } }
                }

                static std::string detail(const Entry &e, double now)
                {
                    if (e.kind == Kind::Leftover)
                    {
                        const gss::carryover::Leftover &l = e.leftover;
                        return std::to_string(l.files) + (l.files == 1 ? " file, " : " files, ") + size_text(l.bytes) + (l.time > 0 ? "  -  last synced " + ago_text(now, l.time) : std::string()) + "  -  " + std::to_string(l.backups) + (l.backups == 1 ? " backup" : " backups");
                    }
                    const gss::carryover::TrashedGame &g = e.game;
                    return "Deleted " + ago_text(now, g.deleted_at) + "  -  settings kept until " + format_time(g.expires_at) + (g.emulators > 0 ? "  -  " + std::to_string(g.emulators) + (g.emulators == 1 ? " emulator" : " emulators") : "");
                }

                void open(Ctx &ctx, int index)
                {
                    if (index < 0 || index >= static_cast<int>(m_entries.size())) { return; }
                    const Entry entry = m_entries[static_cast<size_t>(index)];
                    if (entry.kind != Kind::Game && entry.kind != Kind::Leftover) { return; }
                    const double now = ctx.model.plat.clock ? ctx.model.plat.clock->now() : 0;
                    auto shared = m_shared;
                    // what came of it: the page is read again, and a message says what happened
                    auto finished = [shared](Ctx &c2, bool ok, const std::string &problem, const std::string &message)
                    {
                        if (ok) { std::lock_guard<std::mutex> lock(shared->mutex); shared->stale = true; }
                        c2.nav.push(make_message(ok ? "Done" : "That did not work", ok ? message : problem, ok ? Tone::Good : Tone::Bad));
                    };
                    if (entry.kind == Kind::Leftover)
                    {
                        const gss::carryover::Leftover l = entry.leftover;
                        const std::string name = entry.title;
                        ctx.nav.push(make_choice_list(name, detail(entry, now), {"Restore", "Delete..."}, -1, [l, name, finished](Ctx &c, int what)
                        {
                            if (what == 0)
                            {
                                c.nav.push(std::make_unique<WorkingScreen>("Restore", "Restoring " + name + "...",
                                    [l](Model &m, std::string &error) { std::string gameId; return carryover_restore_leftover(m, l.key, gameId, error); },
                                    [finished, name](Ctx &c2, bool ok, const std::string &problem)
                                    {
                                        finished(c2, ok, problem, name + " is back in the shared library. Its saves are still on Drive. To use it on this device, choose Set up on the Library screen.");
                                        c2.model.shared_wanted = true;
                                    }));
                                return;
                            }
                            c.nav.push(make_dialog("Delete cloud saves", "Permanently delete the cloud saves and backups of " + name + "? This cannot be undone.",
                                                   {{"Cancel", Tone::Neutral}, {"Delete", Tone::Bad}},
                                                   [l, name, finished](Ctx &c2, int choice)
                                                   {
                                                       if (choice != 1) { return; }
                                                       c2.nav.push(std::make_unique<WorkingScreen>("Delete cloud saves", "Deleting the cloud saves of " + name + "...",
                                                           [l](Model &m, std::string &error) { return carryover_delete_leftover(m, l.key, error); },
                                                           [finished, name](Ctx &c3, bool ok, const std::string &problem) { finished(c3, ok, problem, "The cloud saves and backups of " + name + " are deleted."); }));
                                                   }, Tone::Warn, 0));
                        }));
                        return;
                    }
                    const gss::carryover::TrashedGame game = entry.game;
                    ctx.nav.push(make_choice_list(game.name, detail(entry, now), {"Restore", "Delete permanently...", "Delete with its cloud saves and backups..."}, -1, [game, finished](Ctx &c, int what)
                    {
                        if (what == 0)
                        {
                            c.nav.push(std::make_unique<WorkingScreen>("Restore", "Restoring " + game.name + "...",
                                [game](Model &m, std::string &error) { return carryover_restore_game(m, game.id, error); },
                                [finished, game](Ctx &c2, bool ok, const std::string &problem)
                                {
                                    finished(c2, ok, problem, game.name + " is back in the shared library with all its settings. To use it on this device, choose Set up on the Library screen.");
                                    c2.model.shared_wanted = true;
                                }));
                            return;
                        }
                        const bool withSaves = what == 2;
                        c.nav.push(make_dialog("Delete " + game.name + " permanently?",
                                               withSaves ? "Delete " + game.name + " permanently together with its cloud saves and backups (for every emulator too)? This cannot be undone."
                                                         : "It can't be restored any more: its settings are removed for every device. Its cloud saves and backups are kept, and are listed under Leftover cloud saves until you delete them.",
                                               {{"Cancel", Tone::Neutral}, {"Delete permanently", Tone::Bad}},
                                               [game, finished, withSaves](Ctx &c2, int choice)
                                               {
                                                   if (choice != 1) { return; }
                                                   c2.nav.push(std::make_unique<WorkingScreen>("Delete permanently", "Deleting " + game.name + "...",
                                                       [game, withSaves](Model &m, std::string &error) { return carryover_delete_game_forever(m, game.id, withSaves, error); },
                                                       [finished, game, withSaves](Ctx &c3, bool ok, const std::string &problem)
                                                       {
                                                           finished(c3, ok, problem, game.name + (withSaves ? " is deleted for good, with its cloud saves and backups." : " is deleted for good. Its cloud saves and backups are still on Drive."));
                                                       }));
                                               }, Tone::Warn, 0));
                    }));
                }

                void load(Ctx &ctx)
                {
                    m_loading = true;
                    if (!m_shared) { m_shared = std::make_shared<TrashShared>(); }
                    {
                        std::lock_guard<std::mutex> lock(m_shared->mutex);
                        m_shared->finished = false; m_shared->stale = false;
                    }
                    Model *model = &ctx.model;
                    auto shared = m_shared;
                    ctx.worker.start([model, shared]()
                    {
                        std::vector<gss::carryover::TrashedGame> games;
                        std::vector<gss::carryover::Leftover> leftovers;
                        std::string problem, leftoverProblem;
                        const bool ok = carryover_read_trash(*model, games, problem);
                        if (ok && !carryover_read_leftovers(*model, leftovers, leftoverProblem)) { leftoverProblem = "The leftover cloud saves could not be looked up right now. " + leftoverProblem; }
                        std::lock_guard<std::mutex> lock(shared->mutex);
                        shared->ok = ok; shared->problem = ok ? "" : "The trash could not be read right now. " + problem;
                        shared->games = games; shared->leftovers = leftovers; shared->leftoverProblem = leftoverProblem; shared->finished = true;
                    });
                }

                bool m_loading{false};
                int m_focus{0}, m_scroll{0};
                std::string m_problem;
                std::vector<Entry> m_entries;
                std::shared_ptr<TrashShared> m_shared;
        };

        class Versions : public Screen
        {
            public:
                explicit Versions(std::string id) : m_id(std::move(id)) {}
                std::string title(const Model &m) const override { return carryover_enabled(const_cast<Model &>(m)) ? "Backups" : "Versions on Drive"; }
                bool animated() const override { return m_loading || m_restoring; }
                std::vector<Hint> hints(const Model &m) const override
                {
                    if (m_loading || m_restoring) { return {}; }
                    if (carryover_enabled(const_cast<Model &>(m))) { return {hint(m, Key::Accept, "Options"), hint(m, Key::Alt1, "Back up now"), hint(m, Key::Back, "Back")}; }
                    return {hint(m, Key::Accept, "Restore"), hint(m, Key::Back, "Back")};
                }

                void draw(Frame &f, Rect content, Ctx &) override
                {
                    Canvas &c = f.canvas;
                    const int pad = f.m.u(32);
                    if (m_loading || m_restoring)
                    {
                        draw_spinner(f, content.w / 2, content.y + content.h / 2 - f.m.u(20), f.m.u(80));
                        const std::string text = m_restoring ? m_busyText : (m_carryover ? "Loading backups..." : "Loading versions from Drive...");
                        c.text((content.w - c.text_width(text, f.m.large())) / 2, content.y + content.h / 2 + f.m.u(40), text, f.m.large(), f.theme.text);
                        return;
                    }
                    if (!m_problem.empty() || m_list.empty())
                    {
                        c.text_wrapped({pad, content.y + f.m.u(40), content.w - pad * 2, content.h}, m_problem.empty() ? (m_carryover ? "No backups yet." : "There are no versions on Drive for this game yet. Sync it first.") : m_problem, f.m.large(), f.theme.text);
                        return;
                    }
                    const int rowH = f.m.u(108), gap = f.m.u(10);
                    const int viewH = content.h - f.m.u(20);
                    const int top   = m_focus * (rowH + gap);
                    if (top < m_scroll) { m_scroll = top; }
                    if (top + rowH > m_scroll + viewH) { m_scroll = top + rowH - viewH; }
                    for (size_t i = 0; i < m_list.size(); ++i)
                    {
                        const gss::VersionInfo &v = m_list[i];
                        const Rect r{pad, content.y + f.m.u(14) + static_cast<int>(i) * (rowH + gap) - m_scroll, content.w - pad * 2 - f.m.u(16), rowH};
                        if (r.bottom() < content.y || r.y > content.bottom()) { continue; }
                        draw_card(f, r, static_cast<int>(i) == m_focus);
                        f.hit(r, static_cast<int>(i));
                        c.text(r.x + f.m.u(24), r.y + f.m.u(10), "From " + (v.device.empty() ? std::string("unknown device") : v.device) + "  -  " + format_time(v.time), f.m.large(), f.theme.text);
                        // How far the game had got: the thing that tells two versions apart.
                        const int y2 = r.y + f.m.u(10) + c.line_height(f.m.large()) + f.m.u(4);
                        c.text(r.x + f.m.u(24), y2, c.fit(v.summary.empty() ? std::to_string(v.count) + " files" : v.summary, f.m.body(), r.w - f.m.u(v.active || !v.kept_reason.empty() ? 220 : 48)), f.m.body(), f.theme.text);
                        if (!v.kept_reason.empty()) { c.text(r.x + f.m.u(24), y2 + c.line_height(f.m.body()) + f.m.u(2), c.fit("Kept safe: " + v.kept_reason, f.m.small(), r.w - f.m.u(220)), f.m.small(), f.theme.warn); }
                        int right = r.right() - f.m.u(20);
                        if (v.active) { right -= draw_badge(f, right, r.y + r.h / 2, "Active", Tone::Good) + f.m.u(10); }
                        if (!v.kept_reason.empty()) { right -= draw_badge(f, right, r.y + r.h / 2, "Kept", Tone::Accent) + f.m.u(10); }
                    }
                    draw_scrollbar(f, {content.right() - f.m.u(20), content.y + f.m.u(14), f.m.u(8), content.h - f.m.u(28)}, static_cast<int>(m_list.size()) * (rowH + gap), viewH, m_scroll);
                }

                void key(Ctx &ctx, Key k) override
                {
                    if (m_loading || m_restoring) { return; }
                    const int n = static_cast<int>(m_list.size());
                    if (k == Key::Back) { ctx.nav.pop(); }
                    else if (k == Key::Alt1 && m_carryover) { back_up_now(ctx); }
                    else if (n == 0) { return; }
                    else if (k == Key::Up) { m_focus = std::max(0, m_focus - 1); }
                    else if (k == Key::Down) { m_focus = std::min(n - 1, m_focus + 1); }
                    else if (k == Key::PageUp) { m_focus = std::max(0, m_focus - 5); }
                    else if (k == Key::PageDown) { m_focus = std::min(n - 1, m_focus + 5); }
                    else if (k == Key::Accept) { ask(ctx, m_focus); }
                }
                void hit(Ctx &ctx, int id) override { if (!m_loading && !m_restoring) { m_focus = id; ask(ctx, id); } }
                void scroll(Ctx &, int dy) override { m_scroll = std::max(0, m_scroll + dy * 40); }

                void update(Ctx &ctx, float) override
                {
                    if (!m_started && !ctx.worker.busy()) { load(ctx); }
                    if (m_shared)
                    {
                        std::lock_guard<std::mutex> lock(m_shared->mutex);
                        if (m_loading && m_shared->finished)
                        {
                            m_loading = false;
                            m_list    = m_shared->versions;
                            std::reverse(m_list.begin(), m_list.end());
                            m_problem = m_shared->ok ? "" : m_shared->problem;
                            ctx.model.dirty = true;
                        }
                        if (m_restoring && m_shared->restoreDone)
                        {
                            m_restoring = false;
                            const gss::Outcome out = m_shared->restored;
                            m_shared->restoreDone = false;
                            ctx.model.add_log((out.ok ? "Restore ok: " : "Restore failed: ") + out.message);
                            if (out.ok) { ctx.model.revision++; }
                            m_started = false;   // the list is read again: a backup was added, pinned, deleted or restored
                            ctx.nav.push(make_message(out.ok ? m_doneTitle : "That did not work", out.message, out.ok ? Tone::Good : Tone::Warn));
                        }
                    }
                }

            private:
                void load(Ctx &ctx)
                {
                    GameEntry *game = ctx.model.find(m_id);
                    if (!game) { return; }
                    m_started = true;
                    m_loading = true;
                    m_carryover = carryover_enabled(ctx.model);
                    m_job     = std::make_shared<GameJob>(make_game_job(ctx.model, *game));
                    m_shared  = std::make_shared<VersionsShared>();
                    Model *model = &ctx.model;
                    auto job = m_job;
                    auto shared = m_shared;
                    ctx.worker.start([model, job, shared]()
                    {
                        std::string problem;
                        gss::VersionInfo unused;
                        (void)unused;
                        std::vector<gss::VersionInfo> versions;
                        bool ok = true;
                        if (!model->plat.cloud->signed_in()) { ok = false; problem = "Sign in to " + model->plat.cloud->name() + " first."; }
                        else if (auto cloud = model->plat.cloud->open(problem))
                        {
                            // A game in Carryover's layout is bound to its game in the shared library first (that gives it its cloud folder and its slot).
                            shared->prepared = *job;
                            std::string prepareError;
                            if (carryover_enabled(*model) && !carryover_prepare(*model, shared->prepared, cloud.get(), prepareError)) { ok = false; problem = prepareError; }
                            else
                            {
                                gss::Sync sync(gss::Adapters{model->plat.files, cloud.get(), nullptr, model->plat.clock, model->plat.codec}, shared->prepared.dataDir, shared->prepared.settings);
                                const gss::GameTarget target{&shared->prepared.recipe, shared->prepared.recipe.find_location(shared->prepared.locationId), shared->prepared.root, shared->prepared.binding.get()};
                                sync.versions(target, versions);
                                // Copies on this device do not stand in for a list from Drive that could not be read.
                                const bool noneFromDrive = std::all_of(versions.begin(), versions.end(), [](const gss::VersionInfo &v) { return v.on_device; });
                                if (!cloud->last_error().empty() && noneFromDrive) { ok = false; problem = cloud->last_error(); }
                            }
                        }
                        else { ok = false; }
                        std::lock_guard<std::mutex> lock(shared->mutex);
                        shared->ok = ok; shared->problem = problem; shared->versions = versions; shared->finished = true;
                    });
                }

                void ask(Ctx &ctx, int index)
                {
                    if (index < 0 || index >= static_cast<int>(m_list.size())) { return; }
                    const gss::VersionInfo v = m_list[static_cast<size_t>(index)];
                    const std::string name = v.name;
                    if (m_carryover)
                    {
                        const bool pinned = v.pinned, onDevice = v.on_device;
                        std::vector<std::string> choices{"Restore it"};
                        if (!onDevice) { choices.push_back(pinned ? "Let it be pruned (unpin)" : "Keep it (pin)"); }   // as in Carryover, a copy on this device cannot be pinned
                        choices.push_back("Delete it");
                        const int deleteAt = static_cast<int>(choices.size()) - 1;
                        const std::string when = format_time(v.time);
                        ctx.nav.push(make_choice_list("The save from " + when, v.device + (onDevice ? "  -  copy kept on this device" : pinned ? "  -  kept until you remove it" : ""), choices, -1,
                            [this, name, pinned, deleteAt, when](Ctx &c, int choice)
                            {
                                if (choice == 0)
                                {
                                    c.nav.push(make_dialog("Restore backup", "Replace the saves on this device and in the cloud with the backup from " + when + "? The saves on this device are backed up first.",
                                                           {{"Cancel", Tone::Neutral}, {"Restore", Tone::Warn}}, [this, name](Ctx &c2, int pick) { if (pick == 1) { restore(c2, name); } }, Tone::Warn));
                                }
                                else if (choice == deleteAt)
                                {
                                    c.nav.push(make_dialog("Delete backup", (pinned ? "This backup is pinned. Delete the backup from " + when + " anyway?" : "Delete the backup from " + when + "?") + " It is shared with all your devices and can't be recovered.",
                                                           {{"Cancel", Tone::Neutral}, {"Delete", Tone::Warn}}, [this, name](Ctx &c2, int pick) { if (pick == 1) { remove(c2, name); } }, Tone::Warn));
                                }
                                else if (choice == 1) { change_pin(c, name, !pinned); }
                            }));
                        return;
                    }
                    if (v.active) { ctx.nav.push(make_message("Already the active save", "This version is already the one every device uses.", Tone::Neutral)); return; }
                    ctx.nav.push(make_dialog("Restore this version?", "The save from " + format_time(v.time) + " (" + v.device + ") becomes the active save on every device. A backup of the saves on this device is made first.",
                                             {{"Cancel", Tone::Neutral}, {"Restore", Tone::Warn}},
                                             [this, name](Ctx &c, int choice) { if (choice == 1) { restore(c, name); } }, Tone::Warn));
                }

                using Operation = std::function<gss::Outcome(gss::Sync &, const gss::GameTarget &)>;

                // Runs one thing against the game's cloud folder on the worker (a restore, a backup, a pin, a delete), then shows its message and reads the list again.
                void run(Ctx &ctx, const std::string &busyText, const std::string &doneTitle, Operation operation)
                {
                    GameEntry *game = ctx.model.find(m_id);
                    if (!game || ctx.worker.busy()) { return; }
                    m_restoring = true;
                    m_busyText  = busyText;
                    m_doneTitle = doneTitle;
                    auto job     = m_job;
                    auto shared  = m_shared;
                    Model *model = &ctx.model;
                    ctx.worker.start([model, job, shared, operation]()
                    {
                        gss::Outcome out;
                        std::string problem;
                        auto cloud = model->plat.cloud->open(problem);
                        if (!cloud) { out.ok = false; out.message = problem; }
                        else
                        {
                            const GameJob &use = shared->prepared.recipe.id.empty() ? *job : shared->prepared;
                            gss::Sync sync(gss::Adapters{model->plat.files, cloud.get(), nullptr, model->plat.clock, model->plat.codec}, use.dataDir, use.settings);
                            gss::GameTarget target{&use.recipe, use.recipe.find_location(use.locationId), use.root, use.binding.get()};
                            out = operation(sync, target);
                        }
                        std::lock_guard<std::mutex> lock(shared->mutex);
                        shared->restored = out; shared->restoreDone = true;
                    });
                }

                void restore(Ctx &ctx, const std::string &version)
                {
                    run(ctx, "Restoring and checking the files...", "Restored", [version](gss::Sync &sync, const gss::GameTarget &target) { return sync.restore(target, version); });
                }
                void back_up_now(Ctx &ctx)
                {
                    run(ctx, "Backing up the saves on this device...", "Backed up", [](gss::Sync &sync, const gss::GameTarget &target) { return sync.back_up_now(target); });
                }
                void change_pin(Ctx &ctx, const std::string &name, bool pinned)
                {
                    run(ctx, pinned ? "Keeping the backup..." : "Letting the backup go...", pinned ? "Kept" : "Unpinned", [name, pinned](gss::Sync &sync, const gss::GameTarget &target)
                    {
                        std::string error;
                        const bool ok = sync.set_backup_pinned(target, name, pinned, error);
                        return gss::Outcome{ok, false, false, ok ? (pinned ? "It is kept until you remove it." : "It can be pruned again, like the others.") : error, {}, {}};
                    });
                }
                void remove(Ctx &ctx, const std::string &name)
                {
                    run(ctx, "Deleting the backup...", "Deleted", [name](gss::Sync &sync, const gss::GameTarget &target)
                    {
                        std::string error;
                        const bool ok = sync.delete_backup(target, name, error);
                        return gss::Outcome{ok, false, false, ok ? std::string("Backup deleted") : error, {}, {}};
                    });
                }

                std::string m_id;
                bool m_started{false}, m_loading{false}, m_restoring{false}, m_carryover{false};
                std::string m_busyText{"Restoring and checking the files..."}, m_doneTitle{"Restored"};
                int m_focus{0}, m_scroll{0};
                std::string m_problem;
                std::vector<gss::VersionInfo> m_list;
                std::shared_ptr<GameJob> m_job;
                std::shared_ptr<VersionsShared> m_shared;
        };
    } // namespace

    std::unique_ptr<Screen> make_sync(const std::string &id) { return std::make_unique<SyncScreen>(id); }
    std::unique_ptr<Screen> make_play(const std::string &id) { return std::make_unique<SyncScreen>(id, true); }
    std::unique_ptr<Screen> make_play_finish(const std::string &id) { return std::make_unique<SyncScreen>(id, true, true); }
    std::unique_ptr<Screen> make_versions(const std::string &id) { return std::make_unique<Versions>(id); }
    std::unique_ptr<Screen> make_devices() { return std::make_unique<DevicesScreen>(); }
    std::unique_ptr<Screen> make_trash() { return std::make_unique<TrashScreen>(); }
    std::unique_ptr<Screen> make_working(const std::string &title, const std::string &text, std::function<bool(Model &, std::string &)> job, std::function<void(Ctx &, bool, const std::string &)> done)
    {
        return std::make_unique<WorkingScreen>(title, text, std::move(job), std::move(done));
    }
} // namespace gssui

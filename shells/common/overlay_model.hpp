// What the Switch overlay shows and sends, with no Switch or Tesla code in it so it can be tested anywhere.
// Inputs: the text of status.json and alive.txt written by the background job, and the current time.
// Outputs: rows of plain text, and the request documents the buttons write to request.json.
#pragma once
#include "gss/json.hpp"

#include <algorithm>
#include <ctime>
#include <string>
#include <vector>

namespace gssoverlay
{
    struct Row
    {
        std::string name;     // "Stardew Valley"
        std::string state;    // "In sync", "Waiting for the game to close", ...
        std::string detail;   // a second line, may be empty
        bool attention{false};
        std::string last;     // "this console, 3 min ago" / "Anbernic RG34XX SP, 3 min ago": who made the last save, how long ago
        std::string when;     // "22 Nov 20:25 - made here, uploaded" / "22 Nov 20:25 - from X, on this console"
        std::string flag;     // set only when something is NOT as it should be ("No internet", "Needs your decision", ...)
    };

    struct View
    {
        bool job_running{false};
        std::string job_line;     // "Background job: running" / "not running" / "no status yet"
        std::string mode_line;    // "Mode: observe (looks only, changes nothing)"
        bool paused{false};
        std::string banner;       // set when something needs the user: a conflict, a sign-in, a pause reason
        std::vector<Row> rows;
        std::vector<std::string> activity;   // "3 min ago  Stardew Valley saved to Drive", newest first (filled by activity_view)
    };

    inline std::string ago(double seconds)
    {
        if (seconds < 0) { seconds = 0; }
        if (seconds < 90) { return "just now"; }
        if (seconds < 90 * 60) { return std::to_string(static_cast<int>(seconds / 60 + 0.5)) + " min ago"; }
        if (seconds < 36 * 3600) { return std::to_string(static_cast<int>(seconds / 3600 + 0.5)) + " h ago"; }
        return std::to_string(static_cast<int>(seconds / 86400 + 0.5)) + " days ago";
    }

    inline std::string clock_text(double epoch)
    {
        const std::time_t t = static_cast<std::time_t>(epoch);
        std::tm local{};
        localtime_r(&t, &local);
        char buffer[40];
        std::strftime(buffer, sizeof(buffer), "%d %b %H:%M", &local);
        return buffer;
    }

    inline std::string state_text(const std::string &state, const std::string &mode)
    {
        if (state == "in_sync") { return "In sync"; }
        if (state == "syncing") { return "Syncing..."; }
        if (state == "checking" || state == "unknown") { return "Checking..."; }
        if (state == "upload_ready") { return mode == "observe" ? "Would upload (observe mode)" : "Ready to upload"; }
        if (state == "download_ready") { return mode == "observe" ? "Newer on Drive (observe mode)" : "Newer on Drive (downloads off)"; }
        if (state == "needs_decision") { return "Needs your decision"; }
        if (state == "waiting_for_game") { return "Waiting for the game to close"; }
        if (state == "needs_sign_in") { return "Sign in needed"; }
        if (state == "no_saves") { return "No saves yet"; }
        if (state == "unsupported") { return "Not supported here"; }
        if (state == "offline") { return "Can't reach Drive"; }
        if (state == "error") { return "Problem"; }
        return state;
    }

    inline std::string mode_text(const std::string &mode)
    {
        if (mode == "observe") { return "Mode: observe (looks only, changes nothing)"; }
        if (mode == "upload") { return "Mode: upload (sends this console's saves, applies nothing)"; }
        if (mode == "full") { return "Mode: full (uploads and applies newer saves)"; }
        return "Mode: " + mode;
    }

    /// `statusText` may be empty (no file); `aliveText` is the epoch seconds the job last wrote, or empty.
    inline View make_view(const std::string &statusText, const std::string &aliveText, double nowEpoch)
    {
        View v;
        const double alive = aliveText.empty() ? 0.0 : std::atof(aliveText.c_str());
        v.job_running = alive > 0 && nowEpoch - alive < 120;
        if (alive <= 0) { v.job_line = "Background sync is not running (it starts after the console restarts)"; }
        else if (!v.job_running) { v.job_line = "Background sync is not running (last seen " + ago(nowEpoch - alive) + "); the list above may be out of date"; }
        else { v.job_line = "Background job: running"; }

        gss::Json doc;
        if (statusText.empty() || !gss::Json::parse(statusText, doc) || !doc.is_object())
        {
            v.mode_line = "No status yet";
            return v;
        }
        const std::string mode = doc.get("mode").str();
        v.paused    = doc.get("paused").boolean(false);
        v.mode_line = mode_text(mode);
        const std::string reason = doc.get("paused_reason").str();
        if (v.paused) { v.banner = reason.empty() ? "Automatic syncing is paused." : reason; }

        for (const auto &[id, game] : doc.get("games").members())
        {
            Row row;
            row.name   = game.get("name").str().empty() ? id : game.get("name").str();
            const std::string state = game.get("state").str();
            row.state  = state_text(state, mode);
            row.attention = state == "needs_decision" || state == "needs_sign_in" || state == "error";
            std::string detail = game.get("detail").str();
            const double checked = game.get("checked").num(0);
            if (state == "error" || state == "needs_decision") { row.detail = detail; }
            else if (state == "offline") { row.detail = "will retry by itself"; }
            else if (checked > 0 && state == "in_sync") { row.detail = "checked " + ago(nowEpoch - checked); }
            // Where and when the last save was made: the line a player wants after a session.
            const double saved = game.get("last_save_time").num(0);
            if (saved > 0 && state != "error" && state != "needs_decision")
            {
                const std::string who = game.get("last_save_by_this").boolean(false) ? std::string("this console (uploaded)") : game.get("last_save_device").str();
                row.detail = "last save: " + who + ", " + ago(nowEpoch - saved) + (row.detail.empty() ? "" : "  |  " + row.detail);
            }
            // What the player wants to know: where and when the last save was made, and whether it is on this console. Said only when something is
            // wrong is there a "flag"; "in sync" is the expected state and is not announced.
            if (saved > 0)
            {
                const bool mine = game.get("last_save_by_this").boolean(false);
                const std::string who = game.get("last_save_device").str();
                row.last = (mine ? std::string("this console") : who) + ", " + ago(nowEpoch - saved);
                row.when = clock_text(saved) + (mine ? " - made here, uploaded" : " - from " + who + ", on this console");
            }
            if (state != "in_sync") { row.flag = row.state; }
            if (row.attention && v.banner.empty()) { v.banner = row.name + ": " + (state == "needs_decision" ? "open the app to choose which save to keep." : row.state); }
            v.rows.push_back(row);
        }
        return v;
    }

    /// The "recent activity" lines from activity.txt ("epoch<TAB>text" per line), newest first, at most `limit`.
    inline std::vector<std::string> activity_view(const std::string &text, double nowEpoch, size_t limit = 8)
    {
        std::vector<std::string> out;
        size_t pos = 0;
        while (pos < text.size())
        {
            size_t end = text.find('\n', pos);
            if (end == std::string::npos) { end = text.size(); }
            const std::string row = text.substr(pos, end - pos);
            pos = end + 1;
            const size_t tab = row.find('\t');
            if (tab == std::string::npos) { continue; }
            out.push_back(ago(nowEpoch - std::atof(row.substr(0, tab).c_str())) + "  " + row.substr(tab + 1));
        }
        std::reverse(out.begin(), out.end());
        if (out.size() > limit) { out.resize(limit); }
        return out;
    }

    inline std::string request_sync_now() { return "{\"cmd\":\"sync_now\"}"; }
    inline std::string request_pause() { return "{\"cmd\":\"pause\"}"; }
    inline std::string request_resume() { return "{\"cmd\":\"resume\"}"; }
    inline std::string request_diagnostics() { return "{\"cmd\":\"diagnostics\"}"; }
    inline std::string request_selftest() { return "{\"cmd\":\"selftest\"}"; }
} // namespace gssoverlay

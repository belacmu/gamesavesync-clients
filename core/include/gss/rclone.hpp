// Reading what Carryover (github.com/akfaiz/carryover) keeps about its Google Drive login, so this app can use the same login and the same folder.
//
// Carryover reaches Drive through rclone's own client: its config folder holds `rclone.conf` (the remotes, each with an OAuth token) and `settings.json` (which remote
// and which folder in it: "remote" and "remoteRoot"). Copying those two files to a device is all the "import" there is; this file only reads them. Nothing here talks to
// the network. One shared implementation for every platform.
//
// Why bother: a login made by this app has the scope drive.file, which shows an app only the files it made itself, so it can never see what Carryover's apps wrote. rclone's
// login has the scope "drive" (everything), which is what sharing a folder with Carryover needs. Using the same token also means one sign-in for the whole fleet.
#pragma once
#include <string>
#include <vector>

namespace gss
{
    /// A Google Drive remote from rclone.conf, with what is needed to use its login.
    struct RcloneRemote
    {
        std::string name;
        std::string client_id;          // the remote's own OAuth client, else rclone's shared one (the token was made for that client and no other can renew it)
        std::string client_secret;
        std::string refresh_token;
        std::string scope;              // as written ("drive", "drive.file", ...), "" meaning rclone's default, "drive"
        std::string root_folder_id;     // "" for the top of My Drive
        std::string unusable;           // "" if this remote can be used; else the reason, in words for the person
        bool full_access() const;       // the login sees every file (scope "drive"), which is what sharing with Carryover needs
    };

    /// Which remote and folder Carryover itself uses (its settings.json); empty fields when the file says nothing.
    struct CarryoverSettings
    {
        std::string remote;             // "gdrive"
        std::string root;               // "Carryover", or a path such as "Games/Carryover"; the folder inside the remote
        int backup_retention{-1};       // how many cloud backups Carryover keeps per game (0 = off, which is its default); -1 when the file does not say
    };

    /// The Google Drive remotes in the text of an rclone.conf (other kinds of remote are ignored). False, with a reason, if the text is an encrypted config or holds no Drive
    /// remote at all. A remote that cannot be used (no sign-in yet, a shared drive, a service account) is still listed, with `unusable` set.
    bool parse_rclone_conf(const std::string &text, std::vector<RcloneRemote> &out, std::string &error);

    /// Carryover's settings.json. False if the text is not that file (so another file named settings.json is not mistaken for it).
    bool parse_carryover_settings(const std::string &text, CarryoverSettings &out);

    /// The remote to use: the one Carryover names if it is there, else the first usable one, else the first. Null if the list is empty.
    const RcloneRemote *choose_remote(const std::vector<RcloneRemote> &remotes, const std::string &preferred);

    /// The folder name as the Drive client wants it: no leading or trailing slash, no empty parts; "Carryover" if empty.
    std::string clean_root(const std::string &root);
} // namespace gss

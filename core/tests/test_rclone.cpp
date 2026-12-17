// Reading Carryover's Google login out of rclone.conf and settings.json.
#include "gss/rclone.hpp"
#include "test.hpp"

using namespace gss;

namespace
{
    const char *TOKEN = "{\"access_token\":\"ya29.x\",\"token_type\":\"Bearer\",\"refresh_token\":\"1//refresh-main\",\"expiry\":\"2026-11-27T10:00:00.1+01:00\"}";

    std::string conf_with(const std::string &extra, const std::string &name = "gdrive", bool token = true)
    {
        std::string out = "[" + name + "]\ntype = drive\n";
        if (token) { out += std::string("token = ") + TOKEN + "\n"; }
        return out + extra;
    }
}

void test_rclone()
{
    std::vector<RcloneRemote> remotes;
    std::string error;

    // the common case: rclone's own client, the default scope
    CHECK(parse_rclone_conf(conf_with(""), remotes, error));
    CHECK_EQ(remotes.size(), size_t(1));
    CHECK_EQ(remotes[0].name, std::string("gdrive"));
    CHECK_EQ(remotes[0].refresh_token, std::string("1//refresh-main"));
    CHECK_EQ(remotes[0].client_id, std::string("202264815644.apps.googleusercontent.com"));   // the token can only be renewed by the client that made it
    CHECK_EQ(remotes[0].client_secret, std::string("X4Z3ca8xfWDb1Voo-F9a7ZxJ"));
    CHECK(remotes[0].full_access() && remotes[0].unusable.empty());

    // the person's own client is used as written
    CHECK(parse_rclone_conf(conf_with("client_id = my-id.apps.googleusercontent.com\nclient_secret = my-secret\nscope = drive\nroot_folder_id = 1AbCd\n"), remotes, error));
    CHECK_EQ(remotes[0].client_id, std::string("my-id.apps.googleusercontent.com"));
    CHECK_EQ(remotes[0].client_secret, std::string("my-secret"));
    CHECK_EQ(remotes[0].root_folder_id, std::string("1AbCd"));
    CHECK(remotes[0].unusable.empty());

    // Windows line ends, comments, other kinds of remote, spaces around "=", a token line containing "="
    CHECK(parse_rclone_conf("# a comment\r\n[dropbox]\r\ntype = dropbox\r\n\r\n[gd]\r\ntype=drive\r\ntoken={\"refresh_token\":\"a=b==\",\"x\":1}\r\n", remotes, error));
    CHECK_EQ(remotes.size(), size_t(1));
    CHECK_EQ(remotes[0].name, std::string("gd"));
    CHECK_EQ(remotes[0].refresh_token, std::string("a=b=="));

    // what cannot be used, and why it is said in words
    CHECK(parse_rclone_conf(conf_with("", "gdrive", false), remotes, error));
    CHECK(remotes[0].unusable.find("never finished") != std::string::npos);                    // rclone writes the remote when the sign-in starts, even if it never ends
    CHECK(parse_rclone_conf(conf_with("scope = drive.file\n"), remotes, error));
    CHECK(!remotes[0].full_access() && remotes[0].unusable.find("cannot see the files other apps made") != std::string::npos);
    CHECK(parse_rclone_conf(conf_with("scope = drive.readonly\n"), remotes, error) && !remotes[0].unusable.empty());
    CHECK(parse_rclone_conf(conf_with("scope = drive.metadata.readonly,drive\n"), remotes, error) && remotes[0].full_access() && remotes[0].unusable.empty());   // a list that includes "drive"
    CHECK(parse_rclone_conf(conf_with("team_drive = 0ABC\n"), remotes, error) && remotes[0].unusable.find("shared drive") != std::string::npos);
    CHECK(parse_rclone_conf(conf_with("service_account_file = /x/sa.json\n"), remotes, error) && remotes[0].unusable.find("service account") != std::string::npos);
    CHECK(parse_rclone_conf(conf_with("root_folder_id = appDataFolder\n"), remotes, error) && !remotes[0].unusable.empty());

    // refusals
    CHECK(!parse_rclone_conf("RCLONE_ENCRYPT_V0:\nabc\n", remotes, error) && error.find("encrypted") != std::string::npos);
    CHECK(!parse_rclone_conf("[x]\ntype = sftp\nhost = h\n", remotes, error) && error.find("no Google Drive remote") != std::string::npos);
    CHECK(!parse_rclone_conf("", remotes, error));
    CHECK(!parse_rclone_conf("not an ini file at all \x01\x02", remotes, error));

    // Carryover's settings.json (and not any other settings.json)
    CarryoverSettings settings;
    CHECK(parse_carryover_settings("{\"deviceId\":\"d\",\"deviceName\":\"PC\",\"remote\":\"gdrive\",\"remoteRoot\":\"Games/Carryover\",\"syncLibrary\":true}", settings));
    CHECK_EQ(settings.remote, std::string("gdrive"));
    CHECK_EQ(settings.root, std::string("Games/Carryover"));
    CHECK_EQ(settings.backup_retention, -1);   // the file says nothing about backups
    CarryoverSettings withBackups;
    CHECK(parse_carryover_settings("{\"deviceId\":\"d\",\"remote\":\"gdrive\",\"backupRetention\":0}", withBackups));
    CHECK_EQ(withBackups.backup_retention, 0);
    CHECK(parse_carryover_settings("{\"deviceId\":\"d\",\"remote\":\"gdrive\",\"backupRetention\":7}", withBackups));
    CHECK_EQ(withBackups.backup_retention, 7);
    CHECK(!parse_carryover_settings("{\"theme\":\"dark\"}", settings));
    CHECK(!parse_carryover_settings("[1,2]", settings));
    CHECK(!parse_carryover_settings("garbage", settings));

    // which remote: the one Carryover names, else the first that works, else the first
    std::string text = conf_with("scope = drive.file\n", "limited") + conf_with("", "good") + conf_with("", "other");
    CHECK(parse_rclone_conf(text, remotes, error) && remotes.size() == 3);
    CHECK_EQ(choose_remote(remotes, "other")->name, std::string("other"));
    CHECK_EQ(choose_remote(remotes, "")->name, std::string("good"));                    // the limited one is skipped
    CHECK_EQ(choose_remote(remotes, "missing")->name, std::string("good"));
    CHECK_EQ(choose_remote(remotes, "limited")->name, std::string("limited"));          // named on purpose: used, and then said to be unusable
    CHECK(parse_rclone_conf(conf_with("scope = drive.file\n"), remotes, error));
    CHECK_EQ(choose_remote(remotes, "")->name, std::string("gdrive"));
    CHECK(choose_remote({}, "x") == nullptr);

    // the folder name
    CHECK_EQ(clean_root(""), std::string("Carryover"));
    CHECK_EQ(clean_root("/"), std::string("Carryover"));
    CHECK_EQ(clean_root("Carryover"), std::string("Carryover"));
    CHECK_EQ(clean_root("/Games//Carryover/ "), std::string("Games/Carryover"));
}

package cloud

// Interoperability test for rclone.conf: the GameSaveSync core reads Carryover's Google login out of the same file Carryover's rclone reads and writes. rclone is the
// referee on three things: which sections are Drive remotes, what its INI reader makes of the values (spaces, comments, Windows line ends, "=" inside a value), and
// the file rclone itself writes after a sign-in. Run from a Carryover checkout:
//
//	cp <GameSaveSync>/core/tools/carryover/rclone_interop_test.go internal/cloudsync/cloud/
//	GSS_INTEROP_BIN=<GameSaveSync>/core/build/interop_driver go test ./internal/cloudsync/cloud -run TestRcloneConfInteropWithGSS -v
//
// It does not run without GSS_INTEROP_BIN.

import (
	"encoding/json"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"

	"github.com/rclone/rclone/fs/config"
	"github.com/stretchr/testify/require"
)

const rcloneDefaultClientID = "202264815644.apps.googleusercontent.com"

type oursRemote struct{ name, id, secret, token, scope, root, usable string }

func oursReads(t *testing.T, bin, path string) map[string]oursRemote {
	t.Helper()
	out, err := exec.Command(bin, "rclone-conf", path).CombinedOutput()
	require.NoError(t, err, string(out))
	got := map[string]oursRemote{}
	for _, line := range strings.Split(strings.TrimSpace(string(out)), "\n") {
		f := strings.Split(line, "\t")
		if f[0] != "REMOTE" {
			continue
		}
		require.Len(t, f, 8, line)
		got[f[1]] = oursRemote{f[1], f[2], f[3], f[4], f[5], f[6], f[7]}
	}
	return got
}

func TestRcloneConfInteropWithGSS(t *testing.T) {
	bin := os.Getenv("GSS_INTEROP_BIN")
	if bin == "" {
		t.Skip("set GSS_INTEROP_BIN to the interop_driver binary")
	}
	dir := t.TempDir()
	confPath := filepath.Join(dir, "rclone.conf")
	require.NoError(t, Init(confPath))

	// Written the way people and tools write them: other kinds of remote, comments, CRLF, no spaces around "=", a token with "=" inside, an own client, a root folder.
	conf := "# my remotes\r\n" +
		"[plain]\r\ntype = drive\r\ntoken = {\"access_token\":\"a1\",\"token_type\":\"Bearer\",\"refresh_token\":\"1//plain-refresh\",\"expiry\":\"2026-11-27T10:00:00Z\"}\r\n\r\n" +
		"[own]\ntype=drive\nclient_id = my-id.apps.googleusercontent.com\nclient_secret = my-secret\nscope = drive\nroot_folder_id = 1AbCdEf\ntoken={\"refresh_token\":\"1//own=equals==\"}\n\n" +
		"[never]\ntype = drive\n\n" +
		"[files]\ntype = drive\nscope = drive.file\ntoken = {\"refresh_token\":\"1//files\"}\n\n" +
		"[bucket]\ntype = s3\nprovider = AWS\n"
	res, err := ImportConfigData([]byte(conf)) // their reader and their writer (it saves the config file)
	require.NoError(t, err)
	require.ElementsMatch(t, []string{"plain", "own", "never", "files"}, res.Imported)

	check := func(label, path string) {
		t.Helper()
		got := oursReads(t, bin, path)
		var driveRemotes []string
		for _, r := range ListRemotes() {
			if r.Type == "drive" {
				driveRemotes = append(driveRemotes, r.Name)
			}
		}
		require.Len(t, got, len(driveRemotes), label+": the Drive remotes we found differ from rclone's")
		for _, name := range driveRemotes {
			ours, ok := got[name]
			require.True(t, ok, "%s: %s is missing", label, name)
			var token struct {
				Refresh string `json:"refresh_token"`
			}
			tok, _ := config.FileGetValue(name, "token")
			_ = json.Unmarshal([]byte(tok), &token)
			require.Equal(t, token.Refresh, ours.token, "%s: %s refresh token", label, name)
			clientID, _ := config.FileGetValue(name, "client_id")
			if clientID == "" {
				clientID = rcloneDefaultClientID // what rclone uses when the remote has none
			}
			require.Equal(t, clientID, ours.id, "%s: %s client id", label, name)
			if own, _ := config.FileGetValue(name, "client_id"); own != "" {
				secret, _ := config.FileGetValue(name, "client_secret")
				require.Equal(t, secret, ours.secret, "%s: %s client secret (stored plain)", label, name)
			}
			scope, _ := config.FileGetValue(name, "scope")
			require.Equal(t, scope, ours.scope, "%s: %s scope", label, name)
			root, _ := config.FileGetValue(name, "root_folder_id")
			require.Equal(t, root, ours.root, "%s: %s root_folder_id", label, name)
			// "unfinished" is Carryover's own word for a remote without a token: we must call the same ones unusable
			unfinished := strings.TrimSpace(tok) == ""
			if unfinished {
				require.Equal(t, "unusable", ours.usable, "%s: %s has no token", label, name)
			}
		}
		require.Equal(t, "usable", got["plain"].usable, label)
		require.Equal(t, "usable", got["own"].usable, label)
		require.Equal(t, "unusable", got["never"].usable, label)
		require.Equal(t, "unusable", got["files"].usable, label+": drive.file cannot see Carryover's folder")
	}
	// 1. the text as written by hand (CRLF and all)
	handPath := filepath.Join(dir, "by-hand.conf")
	require.NoError(t, os.WriteFile(handPath, []byte(conf), 0o644))
	check("by hand", handPath)
	// 2. the file rclone wrote after reading it: the format of a real Carryover install
	written, err := os.ReadFile(confPath)
	require.NoError(t, err)
	t.Logf("rclone wrote:\n%s", written)
	check("written by rclone", confPath)
}

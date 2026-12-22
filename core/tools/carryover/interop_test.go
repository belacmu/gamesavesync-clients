package syncer

// Interoperability test: Carryover's real sync engine and the GameSaveSync core (through core/tools/carryover/interop_driver) take turns on one
// cloud folder. Run it from a Carryover checkout:
//
//	cp <GameSaveSync>/core/tools/carryover/interop_test.go internal/cloudsync/syncer/
//	GSS_INTEROP_BIN=<GameSaveSync>/core/build/interop_driver go test ./internal/cloudsync/syncer -run TestInteropWithGSS -v
//
// It uses the helpers of engine_test.go (setupCloud, newDevice, write, read, mustSync) and does not run without GSS_INTEROP_BIN.

import (
	"archive/zip"
	"context"
	"encoding/json"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"

	"github.com/stretchr/testify/require"
)

type gssStep struct {
	action, ok, locked, lockName, msg string
}

func TestInteropWithGSS(t *testing.T) {
	bin := os.Getenv("GSS_INTEROP_BIN")
	if bin == "" {
		t.Skip("set GSS_INTEROP_BIN to the interop_driver binary")
	}
	cloudDir := setupCloud(t)
	deck, deckJob := newDevice(t, cloudDir, "deck")
	deckSaves := deckJob.Slots[0].LocalPath
	oursRoot := t.TempDir()
	oursSaves, oursState := filepath.Join(oursRoot, "saves"), filepath.Join(oursRoot, "state")

	ours := func(command string, extra ...string) gssStep {
		t.Helper()
		args := append([]string{cloudDir, oursState, "ours-1", "Switch", "game1", "saves=" + oursSaves, command}, extra...)
		out, err := exec.Command(bin, args...).CombinedOutput()
		require.NoError(t, err, string(out))
		line := strings.TrimSpace(string(out))
		var s gssStep
		for _, field := range []struct {
			key string
			dst *string
		}{{"ACTION=", &s.action}, {" OK=", &s.ok}, {" LOCKED=", &s.locked}, {" LOCKNAME=", &s.lockName}, {" MSG=", &s.msg}} {
			i := strings.Index(line, field.key)
			require.GreaterOrEqual(t, i, 0, line)
			rest := line[i+len(field.key):]
			if j := strings.Index(rest, " "); j >= 0 && field.key != " MSG=" && field.key != " LOCKNAME=" {
				rest = rest[:j]
			} else if field.key == " LOCKNAME=" {
				if j := strings.Index(rest, " MSG="); j >= 0 {
					rest = rest[:j]
				}
			}
			*field.dst = rest
		}
		t.Logf("ours %-10s -> %s", command+" "+strings.Join(extra, " "), line)
		return s
	}
	manifestFileCount := func() int {
		var m Manifest
		b, err := os.ReadFile(filepath.Join(cloudDir, "games", "game1", "manifest.json"))
		require.NoError(t, err)
		require.NoError(t, json.Unmarshal(b, &m))
		return len(m.Files)
	}
	oursRead := func(name string) string { return read(t, oursSaves, name) }
	// engine_test.go's write() does not create the folders of a nested name.
	put := func(dir, name, content string) { write(t, filepath.Join(dir, filepath.Dir(name)), filepath.Base(name), content) }
	oursWrite := func(name, content string) { put(oursSaves, name, content) }

	// 1. We create a save and upload it; Carryover accepts it and downloads it (its pull checks every hash against our manifest).
	oursWrite("Farm/Farm", "ours day 1")
	oursWrite("Farm/SaveGameInfo", "<info>1</info>")
	s := ours("sync")
	require.Equal(t, "push", s.action)
	require.Equal(t, "1", s.ok)
	mustSync(t, deck, deckJob, ResolveAuto, ActionPull)
	require.Equal(t, "ours day 1", read(t, deckSaves, "Farm/Farm"))
	require.Equal(t, "<info>1</info>", read(t, deckSaves, "Farm/SaveGameInfo"))
	mustSync(t, deck, deckJob, ResolveAuto, ActionNone)
	require.Equal(t, "none", ours("sync").action)

	// 2. Carryover plays on and uploads (a new file, a changed file, a deleted file); we download exactly that.
	put(deckSaves, "Farm/Farm", "deck day 2")
	put(deckSaves, "Farm/Extra", "new on the deck")
	require.NoError(t, os.Remove(filepath.Join(deckSaves, "Farm/SaveGameInfo")))
	mustSync(t, deck, deckJob, ResolveAuto, ActionPush)
	s = ours("sync")
	require.Equal(t, "pull", s.action)
	require.Equal(t, "1", s.ok)
	require.Equal(t, "deck day 2", oursRead("Farm/Farm"))
	require.Equal(t, "new on the deck", oursRead("Farm/Extra"))
	_, err := os.Stat(filepath.Join(oursSaves, "Farm/SaveGameInfo"))
	require.True(t, os.IsNotExist(err), "the deletion did not follow")
	require.Equal(t, "none", ours("sync").action)

	// 3. We upload a change over Carryover's files: Carryover pulls it.
	oursWrite("Farm/Farm", "ours day 3")
	require.Equal(t, "push", ours("sync").action)
	mustSync(t, deck, deckJob, ResolveAuto, ActionPull)
	require.Equal(t, "ours day 3", read(t, deckSaves, "Farm/Farm"))

	// 4. Both change. Carryover uploads first. We stop and ask (changing nothing); the player keeps ours; Carryover's copy goes to a backup
	//    that Carryover's own format (a zip with manifest.json and <slot>/<path>) can read.
	oursWrite("Farm/Farm", "ours day 4")
	put(deckSaves, "Farm/Farm", "deck day 4")
	mustSync(t, deck, deckJob, ResolveAuto, ActionPush)
	s = ours("sync")
	require.Equal(t, "conflict", s.action)
	require.Equal(t, "ours day 4", oursRead("Farm/Farm"))
	require.Equal(t, 2, manifestFileCount())
	s = ours("sync", "keep-local")
	require.Equal(t, "1", s.ok)
	require.Empty(t, readPinned(t, cloudDir), "Carryover pins nothing here")
	found := false
	archives, err := filepath.Glob(filepath.Join(cloudDir, "games", "game1", "backups", "*_cloud.zip"))
	require.NoError(t, err)
	for _, archive := range archives {
		files := readZip(t, archive)
		if files["saves/Farm/Farm"] == "deck day 4" {
			found = true
			require.Contains(t, files, "manifest.json")
			var m Manifest
			require.NoError(t, json.Unmarshal([]byte(files["manifest.json"]), &m))
			require.Contains(t, m.Files, "saves/Farm/Farm")
		}
	}
	require.True(t, found, "Carryover's losing copy is not in a backup")
	mustSync(t, deck, deckJob, ResolveAuto, ActionPull)
	require.Equal(t, "ours day 4", read(t, deckSaves, "Farm/Farm"))

	// 5. The other way round: Carryover is told to keep the cloud's copy (ours), and its own copy stays on the Deck as it always does.
	put(deckSaves, "Farm/Farm", "deck day 5")
	oursWrite("Farm/Farm", "ours day 5")
	require.Equal(t, "push", ours("sync").action)
	mustSync(t, deck, deckJob, ResolveAuto, ActionConflict)
	mustSync(t, deck, deckJob, ResolveCloud, ActionPull)
	require.Equal(t, "ours day 5", read(t, deckSaves, "Farm/Farm"))

	// 6. Locks: ours is seen by Carryover; Carryover's by ours; neither releases the other's.
	require.Equal(t, "1", ours("lock").ok)
	lock, err := deck.CheckLock(context.Background(), "game1")
	require.NoError(t, err)
	require.NotNil(t, lock, "Carryover does not see our lock")
	require.Equal(t, "Switch", lock.DeviceName)
	require.NoError(t, deck.ReleaseLock(context.Background(), "game1")) // not Carryover's lock: stays
	lock, err = deck.CheckLock(context.Background(), "game1")
	require.NoError(t, err)
	require.NotNil(t, lock)
	require.Equal(t, "1", ours("unlock").ok)
	lock, err = deck.CheckLock(context.Background(), "game1")
	require.NoError(t, err)
	require.Nil(t, lock)
	require.NoError(t, deck.AcquireLock(context.Background(), "game1"))
	s = ours("plan")
	require.Equal(t, "1", s.locked, "we do not see Carryover's lock")
	require.Equal(t, "deck", s.lockName)
	require.Equal(t, "1", ours("unlock").ok) // not ours: stays
	require.Equal(t, "1", ours("plan").locked)
	require.NoError(t, deck.ReleaseLock(context.Background(), "game1"))
	require.Equal(t, "0", ours("plan").locked)

	// 7. The folder vanishes on our side (unmounted, wiped). We must not upload "nothing" over the cloud.
	before := manifestFileCount()
	require.NoError(t, os.RemoveAll(oursSaves))
	s = ours("sync")
	require.Equal(t, "conflict", s.action)
	require.Equal(t, before, manifestFileCount())
	s = ours("sync", "keep-local")
	require.Equal(t, "0", s.ok, "an empty folder was allowed to replace the cloud's saves")
	require.Equal(t, before, manifestFileCount())
	s = ours("sync", "keep-cloud")
	require.Equal(t, "1", s.ok)
	require.Equal(t, "ours day 5", oursRead("Farm/Farm"))
	mustSync(t, deck, deckJob, ResolveAuto, ActionNone) // and Carryover still sees an unchanged cloud
}

func readPinned(t *testing.T, cloudDir string) []string {
	t.Helper()
	b, err := os.ReadFile(filepath.Join(cloudDir, "games", "game1", "pinned.json"))
	if os.IsNotExist(err) {
		return nil
	}
	require.NoError(t, err)
	var names []string
	require.NoError(t, json.Unmarshal(b, &names))
	return names
}

func readZip(t *testing.T, path string) map[string]string {
	t.Helper()
	r, err := zip.OpenReader(path)
	require.NoError(t, err, "Carryover's zip reader refuses our backup")
	defer r.Close()
	out := map[string]string{}
	for _, f := range r.File {
		rc, err := f.Open()
		require.NoError(t, err)
		b, err := io.ReadAll(rc)
		require.NoError(t, err) // also checks the CRC
		rc.Close()
		out[f.Name] = string(b)
	}
	return out
}

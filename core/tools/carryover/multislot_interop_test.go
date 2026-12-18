package syncer

// Interoperability test for a game with several save locations: Carryover's engine (Job with two Slots) and the GameSaveSync core (core/tools/carryover/interop_driver
// with "saves=<dir>|mods=<dir>") sync the same game folder in the cloud. Each location's files live under their own name (current/<slot>/..., "<slot>/<path>" in the
// manifest), a change in one location does not touch the other, and a deletion follows. Run from a Carryover checkout:
//
//	cp <GameSaveSync>/core/tools/carryover/multislot_interop_test.go internal/cloudsync/syncer/
//	GSS_INTEROP_BIN=<GameSaveSync>/core/build/interop_driver go test ./internal/cloudsync/syncer -run TestMultiSlotInteropWithGSS -v
//
// It does not run without GSS_INTEROP_BIN.

import (
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"

	"github.com/stretchr/testify/require"
)

func TestMultiSlotInteropWithGSS(t *testing.T) {
	bin := os.Getenv("GSS_INTEROP_BIN")
	if bin == "" {
		t.Skip("set GSS_INTEROP_BIN to the interop_driver binary")
	}
	cloudDir := setupCloud(t)
	deck, deckJob := newDevice(t, cloudDir, "deck")
	deckSaves := deckJob.Slots[0].LocalPath
	deckMods := filepath.Join(filepath.Dir(deckSaves), "mods")
	deckJob.Slots = append(deckJob.Slots, Slot{Key: "mods", LocalPath: deckMods})
	oursRoot := t.TempDir()
	oursSaves, oursMods, oursState := filepath.Join(oursRoot, "saves"), filepath.Join(oursRoot, "mods"), filepath.Join(oursRoot, "state")

	ours := func(command string) string {
		t.Helper()
		out, err := exec.Command(bin, cloudDir, oursState, "ours-1", "Handheld", "game1", "saves="+oursSaves+"|mods="+oursMods, command).CombinedOutput()
		require.NoError(t, err, string(out))
		line := strings.TrimSpace(string(out))
		t.Logf("ours %s -> %s", command, line)
		require.Contains(t, line, " OK=1", line)
		i := strings.Index(line, "ACTION=")
		require.GreaterOrEqual(t, i, 0, line)
		rest := line[i+len("ACTION="):]
		if j := strings.Index(rest, " "); j >= 0 {
			rest = rest[:j]
		}
		return rest
	}
	put := func(dir, name, content string) { write(t, filepath.Join(dir, filepath.Dir(name)), filepath.Base(name), content) }

	// 1. We upload both locations; Carryover downloads both, each into its own folder.
	put(oursSaves, "Farm/Farm", "ours day 1")
	put(oursMods, "settings.json", "{\"a\":1}")
	put(oursMods, "deep/other.json", "{\"b\":2}")
	require.Equal(t, "push", ours("sync"))
	mustSync(t, deck, deckJob, ResolveAuto, ActionPull)
	require.Equal(t, "ours day 1", read(t, deckSaves, "Farm/Farm"))
	require.Equal(t, "{\"a\":1}", read(t, deckMods, "settings.json"))
	require.Equal(t, "{\"b\":2}", read(t, deckMods, "deep/other.json"))
	mustSync(t, deck, deckJob, ResolveAuto, ActionNone)
	require.Equal(t, "none", ours("sync"))

	// 2. Carryover changes only the mods; we download just that.
	put(deckMods, "settings.json", "{\"a\":2}")
	mustSync(t, deck, deckJob, ResolveAuto, ActionPush)
	require.Equal(t, "pull", ours("sync"))
	require.Equal(t, "{\"a\":2}", read(t, oursMods, "settings.json"))
	require.Equal(t, "ours day 1", read(t, oursSaves, "Farm/Farm"))
	require.Equal(t, "none", ours("sync"))

	// 3. We change the saves and delete a mod file; Carryover follows both.
	put(oursSaves, "Farm/Farm", "ours day 3")
	require.NoError(t, os.Remove(filepath.Join(oursMods, "deep/other.json")))
	require.Equal(t, "push", ours("sync"))
	mustSync(t, deck, deckJob, ResolveAuto, ActionPull)
	require.Equal(t, "ours day 3", read(t, deckSaves, "Farm/Farm"))
	_, err := os.Stat(filepath.Join(deckMods, "deep/other.json"))
	require.True(t, os.IsNotExist(err), "the deletion in the second location did not follow")
	require.Equal(t, "{\"a\":2}", read(t, deckMods, "settings.json"))
	mustSync(t, deck, deckJob, ResolveAuto, ActionNone)
	require.Equal(t, "none", ours("sync"))
}

package core

// Interoperability test for leftover cloud saves: Carryover's own Core (isLeftover, Leftovers, SaveKeysOf, RestoreLeftover) against the GameSaveSync core
// (core/tools/carryover/interop_driver, commands "leftovers", "save-keys" and "restore-leftover") on the same cloud folder and library. Run from a Carryover checkout:
//
//	cp <GameSaveSync>/core/tools/carryover/leftover_interop_test.go internal/core/
//	GSS_INTEROP_BIN=<GameSaveSync>/core/build/interop_driver go test ./internal/core -run TestLeftoverInteropWithGSS -v
//
// It does not run without GSS_INTEROP_BIN.

import (
	"context"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"strings"
	"testing"

	"github.com/stretchr/testify/require"

	"github.com/akfaiz/carryover/internal/library"
)

func TestLeftoverInteropWithGSS(t *testing.T) {
	bin := os.Getenv("GSS_INTEROP_BIN")
	if bin == "" {
		t.Skip("set GSS_INTEROP_BIN to the interop_driver binary")
	}
	ctx := context.Background()
	c, id, _, cloudDir := newPlayable(t)
	uploaded(t, c, id) // a real upload: a manifest, the current save
	emu := addEmulator(t, c, id, "Eden", t.TempDir())
	mkCloudFolder(t, cloudDir, id+"."+emu)
	mkCloudFolder(t, cloudDir, id+".removed-emulator") // the game does not have this emulator
	mkCloudFolder(t, cloudDir, "stranger")             // a folder no game ever had
	only, err := c.Library.Save(library.Game{Name: "Only emu"}, c.DeviceID())
	require.NoError(t, err)
	mkCloudFolder(t, cloudDir, only.ID) // an emulator-only game has no folder of its own
	gone, err := c.Library.Save(library.Game{Name: "Forgotten game", Slots: []library.SaveSlot{{Key: "saves"}, {Key: "Settings"}}, Devices: map[string]library.DeviceConfig{c.DeviceID(): {Paths: map[string]string{}}}}, c.DeviceID())
	require.NoError(t, err)
	mkCloudFolder(t, cloudDir, gone.ID)
	require.NoError(t, c.Library.Delete(gone.ID))
	require.NoError(t, c.Library.DeleteForever(gone.ID))
	trashed, err := c.Library.Save(library.Game{Name: "Trashed game", Slots: []library.SaveSlot{{Key: "saves"}}, Devices: map[string]library.DeviceConfig{c.DeviceID(): {Paths: map[string]string{}}}}, c.DeviceID())
	require.NoError(t, err)
	mkCloudFolder(t, cloudDir, trashed.ID) // in the trash: restoring needs it, so not a leftover
	require.NoError(t, c.Library.Delete(trashed.ID))

	// Both read the same library.json and the same cloud folder.
	b, err := os.ReadFile(c.Dirs.LibraryFile())
	require.NoError(t, err)
	require.NoError(t, os.WriteFile(filepath.Join(cloudDir, "library.json"), b, 0o644))
	run := func(args ...string) map[string]string {
		t.Helper()
		full := append([]string{cloudDir, filepath.Join(t.TempDir(), "state"), "gss-1", "GSS device", "unused", "saves=" + t.TempDir()}, args...)
		out, err := exec.Command(bin, full...).CombinedOutput()
		require.NoError(t, err, string(out))
		fields := map[string]string{}
		line := strings.TrimSpace(string(out))
		require.True(t, strings.HasPrefix(line, "OK=1"), line)
		for _, part := range strings.SplitN(line, " ", 3) {
			if k, v, ok := strings.Cut(part, "="); ok {
				fields[k] = v
			}
		}
		return fields
	}
	keys := func(list string) []string {
		out := []string{}
		if list != "" {
			out = strings.Split(list, ",")
		}
		sort.Strings(out)
		return out
	}

	theirs, err := c.Leftovers(ctx)
	require.NoError(t, err)
	want := []string{}
	for _, l := range theirs {
		want = append(want, l.Key)
	}
	sort.Strings(want)
	require.Len(t, want, 4, "stranger, the removed emulator, the emulator-only game and the forgotten game")
	require.Equal(t, want, keys(run("leftovers")["KEYS"]), "ours and Carryover's disagree about which cloud folders are leftovers")

	wantKeys, err := c.SaveKeysOf(ctx, id)
	require.NoError(t, err)
	sort.Strings(wantKeys)
	require.Equal(t, wantKeys, keys(run("save-keys", id)["KEYS"]), "ours and Carryover's disagree about a game's cloud folders")

	// Restoring the forgotten game: Carryover reads what we wrote as it reads its own
	f := run("restore-leftover", gone.ID)
	require.Equal(t, gone.ID, f["GAME"])
	ours, err := library.Open(filepath.Join(cloudDir, "library.json"))
	require.NoError(t, err)
	back, err := ours.Get(gone.ID)
	require.NoError(t, err, "a game we restored from a leftover is not in Carryover's list")
	require.Equal(t, "Forgotten game", back.Name)
	require.False(t, back.Deleted)
	_, err = c.RestoreLeftover(ctx, gone.ID)
	require.NoError(t, err)
	theirsBack, err := c.Library.Get(gone.ID)
	require.NoError(t, err)
	require.Equal(t, theirsBack.Slots, back.Slots, "the slots we found in the cloud differ from the ones Carryover found")
	require.Equal(t, len(theirsBack.Devices), len(back.Devices))
	require.Empty(t, back.Devices["gss-1"].Paths, "where the saves live here is not known yet")
}

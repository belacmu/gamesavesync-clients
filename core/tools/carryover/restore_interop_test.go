package syncer

// Restoring from backups, between Carryover's real engine and the GameSaveSync core (through core/tools/carryover/interop_driver): we read the backups Carryover
// writes (deflated zip files with data descriptors), Carryover reads the backups we write, and each side accepts the cloud the other's restore leaves.
//
//	cp <GameSaveSync>/core/tools/carryover/restore_interop_test.go internal/cloudsync/syncer/
//	GSS_INTEROP_BIN=<GameSaveSync>/core/build/interop_driver go test ./internal/cloudsync/syncer -run TestRestoreInteropWithGSS -v
//
// It uses the helpers of engine_test.go (setupCloud, newDevice, write, read, mustSync) and does not run without GSS_INTEROP_BIN.

import (
	"context"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"

	"github.com/stretchr/testify/require"
)

func TestRestoreInteropWithGSS(t *testing.T) {
	bin := os.Getenv("GSS_INTEROP_BIN")
	if bin == "" {
		t.Skip("set GSS_INTEROP_BIN to the interop_driver binary")
	}
	ctx := context.Background()
	cloudDir := setupCloud(t)
	deck, deckJob := newDevice(t, cloudDir, "deck")
	deckSaves := deckJob.Slots[0].LocalPath
	oursRoot := t.TempDir()
	oursSaves, oursState := filepath.Join(oursRoot, "saves"), filepath.Join(oursRoot, "state")
	ours := func(command string, extra ...string) (ok, action, msg string) {
		t.Helper()
		args := append([]string{cloudDir, oursState, "ours-1", "Switch", "game1", "saves=" + oursSaves, command}, extra...)
		out, err := exec.Command(bin, args...).CombinedOutput()
		require.NoError(t, err, string(out))
		line := strings.TrimSpace(string(out))
		i, j := strings.Index(line, "ACTION="), strings.Index(line, " OK=")
		k, m := strings.Index(line, " LOCKED="), strings.Index(line, " MSG=")
		require.True(t, i >= 0 && j > i && k > j && m > k, line)
		t.Logf("ours %-14s -> %s", command+" "+strings.Join(extra, " "), line)
		return line[j+4 : k], line[i+7 : j], line[m+5:]
	}
	put := func(dir, name, content string) { write(t, filepath.Join(dir, filepath.Dir(name)), filepath.Base(name), content) }

	// Carryover plays two days; its second upload backs up the first (a deflated zip of the cloud's files).
	put(deckSaves, "Farm/Farm", "deck day 1")
	put(deckSaves, "Farm/Info", "<info>1</info>")
	mustSync(t, deck, deckJob, ResolveAuto, ActionPush)
	put(deckSaves, "Farm/Farm", "deck day 2 with enough text to be worth deflating, deflating, deflating, deflating")
	put(deckSaves, "Farm/Extra", "only in day 2")
	require.NoError(t, os.Remove(filepath.Join(deckSaves, "Farm/Info")))
	mustSync(t, deck, deckJob, ResolveAuto, ActionPush)
	backups, err := deck.ListBackups(ctx, "game1")
	require.NoError(t, err)
	goName := ""
	for _, b := range backups {
		if b.Kind == "cloud" && b.DeviceName == "deck" {
			goName = b.Name
			break
		}
	}
	require.NotEmpty(t, goName, "Carryover made no backup of the first day")

	// We list the same backups, with the same reading of the names.
	_, _, msg := ours("list-backups")
	require.Contains(t, msg, goName+"|cloud|deck|0")

	// We join, then restore Carryover's backup of day 1.
	ok, action, _ := ours("sync")
	require.Equal(t, "1", ok)
	require.Equal(t, "pull", action)
	ok, _, msg = ours("restore", goName)
	require.Equal(t, "1", ok, msg)
	require.Equal(t, "deck day 1", read(t, oursSaves, "Farm/Farm"))
	require.Equal(t, "<info>1</info>", read(t, oursSaves, "Farm/Info"))
	_, err = os.Stat(filepath.Join(oursSaves, "Farm/Extra"))
	require.True(t, os.IsNotExist(err), "a file the backup does not hold is still here")

	// Carryover accepts the cloud we leave (its pull checks every file against our manifest) and ends up with day 1.
	mustSync(t, deck, deckJob, ResolveAuto, ActionPull)
	require.Equal(t, "deck day 1", read(t, deckSaves, "Farm/Farm"))
	require.Equal(t, "<info>1</info>", read(t, deckSaves, "Farm/Info"))
	_, err = os.Stat(filepath.Join(deckSaves, "Farm/Extra"))
	require.True(t, os.IsNotExist(err))
	mustSync(t, deck, deckJob, ResolveAuto, ActionNone)

	// The backup we made of day 2 before replacing it is one Carryover can restore from (it lists it, opens the zip, and puts day 2 back).
	backups, err = deck.ListBackups(ctx, "game1")
	require.NoError(t, err)
	oursName := ""
	for _, b := range backups {
		if b.Kind == "cloud" && b.DeviceName == "Switch" {
			oursName = b.Name
			require.False(t, b.Pinned, "Carryover pins no backup taken before a restore")
			break
		}
	}
	require.NotEmpty(t, oursName, "we made no backup of the cloud before restoring")
	require.NoError(t, deck.RestoreBackup(ctx, deckJob, oursName))
	require.Contains(t, read(t, deckSaves, "Farm/Farm"), "deck day 2")
	require.Equal(t, "only in day 2", read(t, deckSaves, "Farm/Extra"))
	// and we follow Carryover's restore
	ok, action, _ = ours("sync")
	require.Equal(t, "1", ok)
	require.Equal(t, "pull", action)
	require.Equal(t, "only in day 2", read(t, oursSaves, "Farm/Extra"))

	// With backups on, that download first backed up what we had (day 1) as a "local" backup, as Carryover's own does: it lists it as one and can restore it.
	backups, err = deck.ListBackups(ctx, "game1")
	require.NoError(t, err)
	localName := ""
	for _, b := range backups {
		if b.Kind == "local" && b.DeviceName == "Switch" {
			localName = b.Name // newest first
			break
		}
	}
	require.NotEmpty(t, localName, "we made no backup of this device's saves before downloading")
	require.NoError(t, deck.RestoreBackup(ctx, deckJob, localName))
	require.Equal(t, "deck day 1", read(t, deckSaves, "Farm/Farm"))
}

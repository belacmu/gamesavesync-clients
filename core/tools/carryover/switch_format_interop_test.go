package syncer

// A Switch (zlib save files) and a PC (plain XML) sharing one Stardew save through Carryover's cloud folder: Carryover's real engine is the PC, the GameSaveSync
// core (core/tools/carryover/interop_driver, with the real recipes/draft/stardew-valley.v1.json doing the conversion) is the Switch. Run from a Carryover checkout:
//
//	cp <GameSaveSync>/core/tools/carryover/switch_format_interop_test.go internal/cloudsync/syncer/
//	GSS_INTEROP_BIN=<GameSaveSync>/core/build/interop_driver GSS_RECIPE=<GameSaveSync>/recipes/draft/stardew-valley.v1.json \
//	    go test ./internal/cloudsync/syncer -run TestSwitchFormatWithPC -v
//
// Uses the helpers of engine_test.go. It does not run without GSS_INTEROP_BIN and GSS_RECIPE.

import (
	"archive/zip"
	"bytes"
	"compress/zlib"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"

	"github.com/stretchr/testify/require"

	"github.com/akfaiz/carryover/internal/cloudsync/cloud"
)

func zl(s string) []byte {
	var b bytes.Buffer
	w := zlib.NewWriter(&b)
	_, _ = w.Write([]byte(s))
	_ = w.Close()
	return b.Bytes()
}

func unzl(t *testing.T, b []byte) string {
	t.Helper()
	r, err := zlib.NewReader(bytes.NewReader(b))
	require.NoError(t, err, "not a zlib stream")
	out, err := io.ReadAll(r)
	require.NoError(t, err)
	return string(out)
}

func putFile(t *testing.T, dir, name string, content []byte) {
	t.Helper()
	write(t, filepath.Join(dir, filepath.Dir(name)), filepath.Base(name), string(content))
}

// cloudFile is what the cloud's current/ folder holds for a file, unpacked if the folder is compressed.
func cloudFile(t *testing.T, path string, format int) string {
	t.Helper()
	if format == FormatRaw {
		b, err := os.ReadFile(path)
		require.NoError(t, err)
		return string(b)
	}
	in, err := os.Open(path + zstdExt)
	require.NoError(t, err)
	defer in.Close()
	dec, err := newDecoder(in)
	require.NoError(t, err)
	defer dec.Close()
	b, err := io.ReadAll(dec)
	require.NoError(t, err)
	return string(b)
}

func TestSwitchFormatWithPC(t *testing.T) {
	t.Run("raw", func(t *testing.T) { switchFormatWithPC(t, FormatRaw) })
	t.Run("compressed", func(t *testing.T) { switchFormatWithPC(t, FormatZstd) })
}

func switchFormatWithPC(t *testing.T, format int) {
	bin, recipe := os.Getenv("GSS_INTEROP_BIN"), os.Getenv("GSS_RECIPE")
	if bin == "" || recipe == "" {
		t.Skip("set GSS_INTEROP_BIN and GSS_RECIPE")
	}
	cloudDir := setupCloud(t)
	const gameID = "11111111-2222-4333-8444-555555555555"
	require.NoError(t, os.MkdirAll(cloudDir, 0o755))
	require.NoError(t, os.WriteFile(filepath.Join(cloudDir, "library.json"), []byte(`{"version":2,"games":[{"id":"`+gameID+`","name":"Stardew Valley","storeAppId":"413150",
	  "slots":[{"key":"saves","label":"Saves","exclude":["*_old"]}],"devices":{},"createdAt":"2026-11-12T10:00:00Z","updatedAt":"2026-11-12T10:00:00Z"}]}`), 0o644))

	// The PC: Carryover's own engine, with the slot's filter the way the library has it.
	pc, pcJob := newDevice(t, cloudDir, "pc")
	pcJob.GameID = gameID
	pc.WriteFormat = format
	pcJob.Slots[0].Filters = cloud.Filters{Exclude: []string{"*_old"}}
	pcSaves := pcJob.Slots[0].LocalPath

	// The Switch: our core, keeping its saves in the Switch form and converting at the edge.
	root := t.TempDir()
	switchSaves, state := filepath.Join(root, "save"), filepath.Join(root, "state")
	ours := func(command string, extra ...string) (action, ok, msg string) {
		t.Helper()
		args := append([]string{cloudDir, state, "switch-1", "Calebs Switch", gameID, "saves=" + switchSaves, command}, extra...)
		cmd := exec.Command(bin, args...)
		cmd.Env = append(os.Environ(), "GSS_RECIPE="+recipe, "GSS_FROM=switch-save", "GSS_TO=mac-steam")
		out, err := cmd.CombinedOutput()
		require.NoError(t, err, string(out))
		line := strings.TrimSpace(string(out))
		t.Logf("switch %-14s -> %s", command+" "+strings.Join(extra, " "), line)
		field := func(key, next string) string {
			i := strings.Index(line, key)
			require.GreaterOrEqual(t, i, 0, line)
			rest := line[i+len(key):]
			if j := strings.Index(rest, next); next != "" && j >= 0 {
				rest = rest[:j]
			}
			return rest
		}
		return field("ACTION=", " OK="), field(" OK=", " LOCKED="), field(" MSG=", "")
	}
	require.NoError(t, os.MkdirAll(switchSaves, 0o755))
	register := exec.Command(bin, cloudDir, state, "switch-1", "Calebs Switch", "unused", "saves="+switchSaves, "register", "Stardew Valley", "413150", switchSaves, "pc")
	out, err := register.CombinedOutput()
	require.NoError(t, err, string(out))
	require.Contains(t, string(out), "OK=1")
	require.Contains(t, string(out), "KEY="+gameID, "the Switch is not in the game's own cloud folder")

	day6 := "<SaveGame><dayOfMonth>6</dayOfMonth>" + strings.Repeat("farm data ", 400) + "</SaveGame>"
	day8 := "<SaveGame><dayOfMonth>8</dayOfMonth>" + strings.Repeat("more farm ", 400) + "</SaveGame>"

	// 1. The PC plays and uploads plain XML, a plain SaveGameInfo, and the game's own _old file (which the slot's filter keeps out of the cloud).
	putFile(t, pcSaves, "Farm_1/Farm_1", []byte(day6))
	putFile(t, pcSaves, "Farm_1/SaveGameInfo", []byte("<Farmer>day 6</Farmer>"))
	putFile(t, pcSaves, "Farm_1/Farm_1_old", []byte("pc backup"))
	mustSync(t, pc, pcJob, ResolveAuto, ActionPush)
	_, err = os.Stat(filepath.Join(cloudDir, "games", gameID, "current", "saves", "Farm_1", "Farm_1_old"))
	require.True(t, os.IsNotExist(err), "the PC uploaded a file its own filter excludes")

	// 2. The Switch takes it: a zlib stream on the Switch, plain SaveGameInfo, no _old.
	action, ok, _ := ours("sync")
	require.Equal(t, "pull", action)
	require.Equal(t, "1", ok)
	raw, err := os.ReadFile(filepath.Join(switchSaves, "Farm_1", "Farm_1"))
	require.NoError(t, err)
	require.Equal(t, byte(0x78), raw[0], "the Switch's farm file is not a zlib stream")
	require.Equal(t, day6, unzl(t, raw))
	require.Equal(t, "<Farmer>day 6</Farmer>", read(t, switchSaves, "Farm_1/SaveGameInfo"))
	_, err = os.Stat(filepath.Join(switchSaves, "Farm_1", "Farm_1_old"))
	require.True(t, os.IsNotExist(err))
	action, _, _ = ours("sync")
	require.Equal(t, "none", action, "reading the converted file back must give the cloud's hash")

	// 3. The Switch plays and uploads: the cloud holds plain XML, byte for byte what the Switch's file inflates to; Carryover pulls it as an ordinary save.
	putFile(t, switchSaves, "Farm_1/Farm_1", zl(day8))
	putFile(t, switchSaves, "Farm_1/SaveGameInfo", []byte("<Farmer>day 8</Farmer>"))
	putFile(t, switchSaves, "Farm_1/Farm_1_old", zl("the game's own backup on the Switch"))
	action, ok, _ = ours("sync")
	require.Equal(t, "push", action)
	require.Equal(t, "1", ok)
	require.Equal(t, day8, cloudFile(t, filepath.Join(cloudDir, "games", gameID, "current", "saves", "Farm_1", "Farm_1"), FormatZstd)) // our upload changes a plain folder to the compressed form, as theirs does
	mustSync(t, pc, pcJob, ResolveAuto, ActionPull)
	require.Equal(t, day8, read(t, pcSaves, "Farm_1/Farm_1"))
	require.Equal(t, "<Farmer>day 8</Farmer>", read(t, pcSaves, "Farm_1/SaveGameInfo"))
	require.Equal(t, "pc backup", read(t, pcSaves, "Farm_1/Farm_1_old"), "the Switch's _old file reached the PC")
	mustSync(t, pc, pcJob, ResolveAuto, ActionNone)
	action, _, _ = ours("sync")
	require.Equal(t, "none", action)

	// 4. Both play. The PC uploads first; the Switch stops and asks, and its own save is untouched until the player chooses. Taking the PC's converts it back.
	putFile(t, pcSaves, "Farm_1/Farm_1", []byte(day6+"pc day 9"))
	putFile(t, switchSaves, "Farm_1/Farm_1", zl(day8+"switch day 9"))
	mustSync(t, pc, pcJob, ResolveAuto, ActionPush)
	action, ok, _ = ours("sync")
	require.Equal(t, "conflict", action)
	require.Equal(t, "1", ok)
	raw, err = os.ReadFile(filepath.Join(switchSaves, "Farm_1", "Farm_1"))
	require.NoError(t, err)
	require.Equal(t, day8+"switch day 9", unzl(t, raw))
	action, ok, _ = ours("sync", "keep-cloud")
	require.Equal(t, "conflict", action)
	require.Equal(t, "1", ok)
	raw, err = os.ReadFile(filepath.Join(switchSaves, "Farm_1", "Farm_1"))
	require.NoError(t, err)
	require.Equal(t, day6+"pc day 9", unzl(t, raw))
	// and the Switch's own save was kept: with backups on, as a "local" backup in the cloud (Carryover does the same), in the PC's form so any device can restore it
	kept := false
	zips, err := filepath.Glob(filepath.Join(cloudDir, "games", gameID, "backups", "*_local.zip"))
	require.NoError(t, err)
	for _, name := range zips {
		z, err := zip.OpenReader(name)
		require.NoError(t, err)
		for _, f := range z.File {
			if f.Name != "saves/Farm_1/Farm_1" {
				continue
			}
			r, err := f.Open()
			require.NoError(t, err)
			b, err := io.ReadAll(r)
			require.NoError(t, err)
			require.NoError(t, r.Close())
			kept = kept || string(b) == day8+"switch day 9"
		}
		require.NoError(t, z.Close())
	}
	require.True(t, kept, "the Switch's own save was not kept")
}

func unzl2(b []byte) string {
	r, err := zlib.NewReader(bytes.NewReader(b))
	if err != nil {
		return ""
	}
	out, _ := io.ReadAll(r)
	return string(out)
}

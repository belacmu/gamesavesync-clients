package core

// Interoperability test for starting games: the GameSaveSync core splits a command line exactly as Carryover's launcher.SplitArgs does, and the launch settings it writes
// into library.json are read back by Carryover's own library store, with the other devices' entries untouched. Run from a Carryover checkout:
//
//	cp <GameSaveSync>/core/tools/carryover/launch_interop_test.go internal/core/
//	GSS_INTEROP_BIN=<GameSaveSync>/core/build/interop_driver go test ./internal/core -run TestLaunchInteropWithGSS -v
//
// It does not run without GSS_INTEROP_BIN.

import (
	"encoding/hex"
	"encoding/json"
	"math/rand"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/stretchr/testify/require"

	"github.com/akfaiz/carryover/internal/launcher"
	"github.com/akfaiz/carryover/internal/library"
)

func oursSplit(t *testing.T, bin, text string) ([]string, bool) {
	t.Helper()
	out, err := exec.Command(bin, "split-args", text).CombinedOutput()
	require.NoError(t, err, string(out))
	line := strings.TrimSpace(string(out))
	if strings.HasPrefix(line, "OK=0") {
		return nil, false
	}
	i := strings.Index(line, "ARGS=")
	require.GreaterOrEqual(t, i, 0, line)
	var words []string
	for _, h := range strings.Fields(line[i+len("ARGS="):]) {
		b, err := hex.DecodeString(strings.TrimPrefix(h, "_"))
		require.NoError(t, err)
		words = append(words, string(b))
	}
	return words, true
}

func TestLaunchInteropWithGSS(t *testing.T) {
	bin := os.Getenv("GSS_INTEROP_BIN")
	if bin == "" {
		t.Skip("set GSS_INTEROP_BIN to the interop_driver binary")
	}

	// 1. SplitArgs: the same words, or the same refusal, for hand-picked and random command lines.
	cases := []string{"", "   ", "a b  c", `-g "My Game.sh" --flag`, `'single quoted' x`, `say "he said \"hi\""`, `"c:\\dir\\x"`, `"a\nb"`, `'it\' s`, `'it\'s'`, `"" x`, `a"b c"d`,
		"tab\tsep\nnl", `"unterminated`, `'unterminated`, `\`, `a\ b`, `"\\"`, `"\"`, `''`, `""""`, `a'b"c'd`, `"a'b"`, `x"y`, "é \"ü ö\" ñ"}
	rng := rand.New(rand.NewSource(7))
	alphabet := []string{"a", "b", " ", " ", "\"", "'", "\\", "\t", "\n", "é"}
	for i := 0; i < 400; i++ {
		var sb strings.Builder
		for n := rng.Intn(14); n > 0; n-- {
			sb.WriteString(alphabet[rng.Intn(len(alphabet))])
		}
		cases = append(cases, sb.String())
	}
	for _, c := range cases {
		want, werr := launcher.SplitArgs(c)
		got, ok := oursSplit(t, bin, c)
		if werr != nil {
			require.False(t, ok, "Carryover refuses %q, the port accepted it as %q", c, got)
			continue
		}
		require.True(t, ok, "Carryover splits %q into %q, the port refused it", c, want)
		if len(want) == 0 {
			want = nil
		}
		require.Equal(t, want, got, "splitting %q", c)
	}

	// 2. library.json: a PC with Stardew and Mario Kart in Eden; our handheld sets how it starts each. Carryover's store reads it back and keeps the PC's own entry.
	cloudDir := filepath.Join(t.TempDir(), "cloud")
	require.NoError(t, os.MkdirAll(cloudDir, 0o755))
	libraryFile := filepath.Join(cloudDir, "library.json")
	oursRoot := t.TempDir()
	drive := func(id, name string, args ...string) string {
		t.Helper()
		full := append([]string{cloudDir, filepath.Join(oursRoot, "state-"+id), id, name, "unused", "saves=" + filepath.Join(oursRoot, "saves-"+id)}, args...)
		out, err := exec.Command(bin, full...).CombinedOutput()
		require.NoError(t, err, string(out))
		return strings.TrimSpace(string(out))
	}
	pc, err := library.Open(filepath.Join(t.TempDir(), "pc-library.json"))
	require.NoError(t, err)
	_, err = pc.RegisterDevice("pc-1", "Desktop", "linux", time.Now().UTC())
	require.NoError(t, err)
	stardew, err := pc.Save(library.Game{
		Name:       "Stardew Valley",
		StoreAppID: "413150",
		Slots:      []library.SaveSlot{{Key: "saves", Label: "Saves"}},
		Devices:    map[string]library.DeviceConfig{"pc-1": {DeviceName: "Desktop", Paths: map[string]string{"saves": "/home/me/.config/StardewValley/Saves"}, LaunchMode: library.LaunchDirect, Exe: "/games/stardew", Args: "-fast"}},
	}, "pc-1")
	require.NoError(t, err)
	eden, err := pc.SaveEmulator(library.Emulator{Name: "Eden", Preset: "eden", Devices: map[string]library.EmulatorDevice{"pc-1": {Exe: "/apps/eden", Args: "-g {rom}"}}}, "pc-1")
	require.NoError(t, err)
	kart, err := pc.Save(library.Game{
		Name:      "Mario Kart 8",
		Emulators: []library.GameEmulator{{EmulatorID: eden.ID, Slots: []library.SaveSlot{{Key: "saves", Label: "Saves"}}}},
		Devices:   map[string]library.DeviceConfig{"pc-1": {DeviceName: "Desktop", LaunchMode: library.LaunchDirect, Emulators: map[string]library.EmulatorConfig{eden.ID: {Rom: "/roms/mk8.xci", Paths: map[string]string{"saves": "/eden/save"}}}}},
	}, "pc-1")
	require.NoError(t, err)
	b, err := json.MarshalIndent(pc.Catalog(), "", "  ")
	require.NoError(t, err)
	require.NoError(t, os.WriteFile(libraryFile, b, 0o644))
	readCloud := func() library.Catalog {
		t.Helper()
		var c library.Catalog
		raw, err := os.ReadFile(libraryFile)
		require.NoError(t, err)
		require.NoError(t, json.Unmarshal(raw, &c))
		return c
	}

	// our handheld registers (so it is a device of the library), then says how it starts Stardew
	require.Contains(t, drive("handheld-1", "RG34XX SP", "register", "Stardew Valley", "413150", "/mnt/SDCARD/Saves/stardew", "pc", "", "linux"), "OK=1")
	got := drive("handheld-1", "RG34XX SP", "set-launch", stardew.ID, "-", "{home}/ports/Stardew Valley.sh", `--fullscreen "two words"`, "{home}/ports", "stardew", "-", "-", "-")
	require.Contains(t, got, "OK=1", got)
	time.Sleep(20 * time.Millisecond)
	_, err = pc.MergeCatalog(readCloud())
	require.NoError(t, err)
	game, err := pc.Get(stardew.ID)
	require.NoError(t, err)
	mine := game.Devices["handheld-1"]
	require.Equal(t, "{home}/ports/Stardew Valley.sh", mine.Exe)
	require.Equal(t, `--fullscreen "two words"`, mine.Args)
	require.Equal(t, "{home}/ports", mine.WorkDir)
	require.Equal(t, "stardew", mine.WaitProcess)
	require.Equal(t, library.LaunchDirect, mine.LaunchMode, "Carryover must read our entry as a direct launch")
	require.Equal(t, "/games/stardew", game.Devices["pc-1"].Exe, "the PC's own way of starting the game was disturbed")
	require.Equal(t, "-fast", game.Devices["pc-1"].Args)
	require.Equal(t, "/mnt/SDCARD/Saves/stardew", mine.Paths["saves"], "registering and launching share one entry")
	_, err = pc.Save(game, "pc-1") // their own validation accepts the game back with our entry in it
	require.NoError(t, err)
	words, err := launcher.SplitArgs(mine.Args)
	require.NoError(t, err)
	require.Equal(t, []string{"--fullscreen", "two words"}, words)

	// an emulator profile: the rom for this device on the game, the emulator's command for this device on the emulator
	got = drive("handheld-1", "RG34XX SP", "register", "Mario Kart 8", "", "/mnt/SDCARD/Saves/eden", "emulation", "Eden", "linux")
	require.Contains(t, got, "OK=1", got)
	got = drive("handheld-1", "RG34XX SP", "set-launch", kart.ID, eden.ID, "-", "-", "-", "-", "/roms/mk8.xci", "/apps/eden-arm", "-f -g {rom}")
	require.Contains(t, got, "OK=1", got)
	time.Sleep(20 * time.Millisecond)
	_, err = pc.MergeCatalog(readCloud())
	require.NoError(t, err)
	kart, err = pc.Get(kart.ID)
	require.NoError(t, err)
	require.Equal(t, "/roms/mk8.xci", kart.Devices["handheld-1"].Emulators[eden.ID].Rom)
	require.Equal(t, "/roms/mk8.xci", kart.Devices["pc-1"].Emulators[eden.ID].Rom, "the PC's rom was disturbed")
	emu, err := pc.Emulator(eden.ID)
	require.NoError(t, err)
	require.Equal(t, "/apps/eden-arm", emu.Devices["handheld-1"].Exe)
	require.Equal(t, "-f -g {rom}", emu.Devices["handheld-1"].Args)
	require.Equal(t, "/apps/eden", emu.Devices["pc-1"].Exe, "the PC's emulator entry was disturbed")
	require.Equal(t, "-g {rom}", emu.Devices["pc-1"].Args)

	// setting the same again does not rewrite the file
	before, err := os.ReadFile(libraryFile)
	require.NoError(t, err)
	require.Contains(t, drive("handheld-1", "RG34XX SP", "set-launch", kart.ID, eden.ID, "-", "-", "-", "-", "/roms/mk8.xci", "/apps/eden-arm", "-f -g {rom}"), "OK=1")
	after, err := os.ReadFile(libraryFile)
	require.NoError(t, err)
	require.Equal(t, string(before), string(after), "an unchanged launch setting rewrote library.json")
}

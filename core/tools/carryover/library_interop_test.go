package core

// Interoperability test for library.json: Carryover's real library store (Open, Save, SaveEmulator, MergeCatalog, Emulator, Devices, CloudKey) against games
// registered by the GameSaveSync core (core/tools/carryover/interop_driver, command "register"). Run from a Carryover checkout:
//
//	cp <GameSaveSync>/core/tools/carryover/library_interop_test.go internal/core/
//	GSS_INTEROP_BIN=<GameSaveSync>/core/build/interop_driver go test ./internal/core -run TestLibraryInteropWithGSS -v
//
// It does not run without GSS_INTEROP_BIN.

import (
	"encoding/json"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/stretchr/testify/require"

	"github.com/akfaiz/carryover/internal/library"
)

func TestLibraryInteropWithGSS(t *testing.T) {
	bin := os.Getenv("GSS_INTEROP_BIN")
	if bin == "" {
		t.Skip("set GSS_INTEROP_BIN to the interop_driver binary")
	}
	cloudDir := filepath.Join(t.TempDir(), "cloud")
	require.NoError(t, os.MkdirAll(cloudDir, 0o755))
	libraryFile := filepath.Join(cloudDir, "library.json")
	oursRoot := t.TempDir()

	// register runs the driver's "register" command as device `id` and returns its fields.
	register := func(id, deviceName string, args ...string) map[string]string {
		t.Helper()
		full := append([]string{cloudDir, filepath.Join(oursRoot, "state-"+id), id, deviceName, "unused", "saves=" + filepath.Join(oursRoot, "saves-"+id), "register"}, args...)
		out, err := exec.Command(bin, full...).CombinedOutput()
		require.NoError(t, err, string(out))
		line := strings.TrimSpace(string(out))
		fields := map[string]string{}
		for _, key := range []string{"OK", "GAME", "KEY", "SLOT", "CREATED", "EMULATOR", "MSG"} {
			i := strings.Index(line, key+"=")
			require.GreaterOrEqual(t, i, 0, line)
			rest := line[i+len(key)+1:]
			if key != "MSG" {
				if j := strings.Index(rest, " "); j >= 0 {
					rest = rest[:j]
				}
			}
			fields[key] = rest
		}
		t.Logf("ours register %v -> %s", args, line)
		return fields
	}
	writeCloud := func(c library.Catalog) {
		t.Helper()
		b, err := json.MarshalIndent(c, "", "  ")
		require.NoError(t, err)
		require.NoError(t, os.WriteFile(libraryFile, b, 0o644))
	}
	readCloud := func() library.Catalog {
		t.Helper()
		var c library.Catalog
		b, err := os.ReadFile(libraryFile)
		require.NoError(t, err)
		require.NoError(t, json.Unmarshal(b, &c))
		return c
	}

	// 1. Carryover's side: a PC with Stardew (Steam id 413150) and Mario Kart played in Eden, as its own store writes them.
	pc, err := library.Open(filepath.Join(t.TempDir(), "pc-library.json"))
	require.NoError(t, err)
	_, err = pc.RegisterDevice("pc-1", "Desktop", "linux", time.Now().UTC())
	require.NoError(t, err)
	stardew, err := pc.Save(library.Game{
		Name:       "Stardew Valley",
		StoreAppID: "413150",
		Slots:      []library.SaveSlot{{Key: "saves", Label: "Saves", Exclude: []string{"*_old"}}},
		Devices:    map[string]library.DeviceConfig{"pc-1": {DeviceName: "Desktop", Paths: map[string]string{"saves": "/home/me/.config/StardewValley/Saves"}, LaunchMode: library.LaunchDirect}},
	}, "pc-1")
	require.NoError(t, err)
	eden, err := pc.SaveEmulator(library.Emulator{Name: "Eden", Preset: "eden", Devices: map[string]library.EmulatorDevice{"pc-1": {Exe: "/apps/eden"}}}, "pc-1")
	require.NoError(t, err)
	kart, err := pc.Save(library.Game{
		Name:      "Mario Kart 8",
		Emulators: []library.GameEmulator{{EmulatorID: eden.ID, Slots: []library.SaveSlot{{Key: "saves", Label: "Saves"}}}},
		Devices:   map[string]library.DeviceConfig{"pc-1": {DeviceName: "Desktop", LaunchMode: library.LaunchDirect, Emulators: map[string]library.EmulatorConfig{eden.ID: {Paths: map[string]string{"saves": "/eden/save"}}}}},
	}, "pc-1")
	require.NoError(t, err)
	writeCloud(pc.Catalog())
	merge := func() {
		t.Helper()
		_, err := pc.MergeCatalog(readCloud())
		require.NoError(t, err)
	}

	// 2. PC-compatible group: the Switch is a device of the game itself. It is found by store id, not duplicated, and no emulator is involved.
	f := register("switch-1", "Calebs Switch", "Stardew Valley", "413150", "nxsave:0100E65002BB8000", "pc")
	require.Equal(t, "1", f["OK"])
	require.Equal(t, "0", f["CREATED"])
	require.Equal(t, stardew.ID, f["GAME"])
	require.Equal(t, stardew.ID, f["KEY"], "the PC group must be the game's own cloud folder")
	merge()
	game, err := pc.Get(stardew.ID)
	require.NoError(t, err)
	require.Equal(t, "nxsave:0100E65002BB8000", game.Devices["switch-1"].Paths["saves"])
	require.Equal(t, "Calebs Switch", game.Devices["switch-1"].DeviceName)
	require.Empty(t, game.Emulators, "the PC group must not create an emulator profile")
	require.Equal(t, "/home/me/.config/StardewValley/Saves", game.Devices["pc-1"].Paths["saves"], "the PC's own entry was disturbed")
	require.Equal(t, []library.SaveSlot{{Key: "saves", Label: "Saves", Exclude: []string{"*_old"}}}, game.Slots, "the game's slots were disturbed")
	require.Equal(t, stardew.ID, CloudKey(game, ""))
	require.Len(t, pc.Emulators(), 1, "an emulator was added") // Eden only
	var found bool
	for _, d := range pc.Devices() {
		if d.ID == "switch-1" {
			found = true
			require.Equal(t, "Calebs Switch", d.Name)
		}
	}
	require.True(t, found, "our device is not in Carryover's device list")
	_, err = pc.Save(game, "pc-1") // Carryover's own validation accepts the game back
	require.NoError(t, err)

	// 3. Registering again changes nothing: the file is not rewritten.
	writeCloud(pc.Catalog())
	before, err := os.ReadFile(libraryFile)
	require.NoError(t, err)
	require.Equal(t, "1", register("switch-1", "Calebs Switch", "Stardew Valley", "413150", "nxsave:0100E65002BB8000", "pc")["OK"])
	after, err := os.ReadFile(libraryFile)
	require.NoError(t, err)
	require.Equal(t, string(before), string(after), "an unchanged registration rewrote library.json")

	// 4. The PC renames the game and publishes; then ours changes its path. The rename survives our write.
	renamed := game
	renamed.Name = "Stardew Valley (PC copy)"
	_, err = pc.Save(renamed, "pc-1")
	require.NoError(t, err)
	writeCloud(pc.Catalog())
	time.Sleep(20 * time.Millisecond)
	require.Equal(t, "1", register("switch-1", "Calebs Switch", "Stardew Valley (PC copy)", "413150", "nxsave:0100E65002BB8001", "pc")["OK"])
	merge()
	game, err = pc.Get(stardew.ID)
	require.NoError(t, err)
	require.Equal(t, "Stardew Valley (PC copy)", game.Name, "our write undid the PC's rename")
	require.Equal(t, "nxsave:0100E65002BB8001", game.Devices["switch-1"].Paths["saves"])

	// 5. Emulation group, the default for anything not marked PC-compatible: the console's own profile, a folder of its own.
	f = register("switch-1", "Calebs Switch", "Some Retail Game", "", "nxsave:0100AAAA00000000", "emulation", "Nintendo Switch (console)")
	require.Equal(t, "1", f["OK"])
	require.Equal(t, "1", f["CREATED"])
	merge()
	fresh, err := pc.Get(f["GAME"])
	require.NoError(t, err)
	require.Len(t, fresh.Emulators, 1)
	require.Equal(t, f["EMULATOR"], fresh.Emulators[0].EmulatorID)
	require.Equal(t, f["KEY"], CloudKey(fresh, f["EMULATOR"]))
	consoleEmu, err := pc.Emulator(f["EMULATOR"])
	require.NoError(t, err)
	require.Equal(t, "Nintendo Switch (console)", consoleEmu.Name)
	require.False(t, consoleEmu.RunsOn("linux"), "a PC would be asked to set up the console profile")
	require.False(t, consoleEmu.RunsOn("android"))
	_, err = pc.Save(fresh, "pc-1")
	require.NoError(t, err)

	// 6. The override: the Switch save joins the Eden profile that already syncs on the PC. Same folder as Eden's; Eden's record is not touched.
	edenBefore, err := pc.Emulator(eden.ID)
	require.NoError(t, err)
	f = register("switch-1", "Calebs Switch", "Mario Kart 8", "", "nxsave:0100152000022000", "emulation", "Eden")
	require.Equal(t, "1", f["OK"])
	require.Equal(t, "0", f["CREATED"])
	require.Equal(t, kart.ID, f["GAME"])
	require.Equal(t, eden.ID, f["EMULATOR"])
	merge()
	kart, err = pc.Get(kart.ID)
	require.NoError(t, err)
	require.Equal(t, kart.ID+"."+eden.ID, f["KEY"])
	require.Equal(t, f["KEY"], CloudKey(kart, eden.ID), "ours and Carryover disagree about Eden's folder")
	require.Equal(t, "nxsave:0100152000022000", kart.Devices["switch-1"].Emulators[eden.ID].Paths["saves"])
	require.Equal(t, "/eden/save", kart.Devices["pc-1"].Emulators[eden.ID].Paths["saves"])
	edenAfter, err := pc.Emulator(eden.ID)
	require.NoError(t, err)
	require.Equal(t, len(edenBefore.Devices), len(edenAfter.Devices), "we claimed to have Eden installed")
	require.True(t, edenBefore.UpdatedAt.Equal(edenAfter.UpdatedAt))

	// 7. Moving a game between the groups changes only this device's entry; the other group's cloud folder stays.
	require.Equal(t, "1", register("switch-1", "Calebs Switch", "Stardew Valley (PC copy)", "413150", "nxsave:0100E65002BB8001", "emulation", "Nintendo Switch (console)", "", "move")["OK"])
	merge()
	game, err = pc.Get(stardew.ID)
	require.NoError(t, err)
	require.Empty(t, game.Devices["switch-1"].Paths, "still in the PC group after a move")
	require.NotEmpty(t, game.Devices["switch-1"].Emulators, "not in the emulation group after a move")
	require.Equal(t, "/home/me/.config/StardewValley/Saves", game.Devices["pc-1"].Paths["saves"])
	require.Equal(t, "1", register("switch-1", "Calebs Switch", "Stardew Valley (PC copy)", "413150", "nxsave:0100E65002BB8001", "pc", "Nintendo Switch (console)", "", "move")["OK"])
	merge()
	game, err = pc.Get(stardew.ID)
	require.NoError(t, err)
	require.Equal(t, "nxsave:0100E65002BB8001", game.Devices["switch-1"].Paths["saves"])
	for _, ec := range game.Devices["switch-1"].Emulators {
		require.Empty(t, ec.Paths, "an emulation path was left behind")
	}

	// 8. A second device of ours (a handheld) lands in the same folders.
	f2 := register("handheld-1", "RG34XX SP", "Stardew Valley (PC copy)", "413150", "/mnt/SDCARD/Saves/stardew", "pc", "", "linux")
	require.Equal(t, stardew.ID, f2["KEY"])
	merge()
	game, err = pc.Get(stardew.ID)
	require.NoError(t, err)
	require.Equal(t, "/mnt/SDCARD/Saves/stardew", game.Devices["handheld-1"].Paths["saves"])
	require.Equal(t, "nxsave:0100E65002BB8001", game.Devices["switch-1"].Paths["saves"])
}

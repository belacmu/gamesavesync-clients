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
	"math/rand"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/stretchr/testify/require"

	"github.com/akfaiz/carryover/internal/cloudsync/cloud"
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

	// 9. The trash. Our delete is a tombstone Carryover's store understands: the game leaves its list and appears in its trash with every setting kept,
	// and its restore brings it back as it was. Deleting for good leaves only what identifies the game. Expiry strips what is past the retention.
	trash := func(op, id string) map[string]string {
		t.Helper()
		full := []string{cloudDir, filepath.Join(oursRoot, "state-handheld-1"), "handheld-1", "RG34XX SP", "unused", "saves=" + filepath.Join(oursRoot, "saves-handheld-1"), "trash", op, id}
		out, err := exec.Command(bin, full...).CombinedOutput()
		require.NoError(t, err, string(out))
		fields := map[string]string{}
		line := strings.TrimSpace(string(out))
		require.True(t, strings.HasPrefix(line, "OK="), line)
		for _, part := range strings.SplitN(line, " ", 3) {
			if k, v, ok := strings.Cut(part, "="); ok {
				fields[k] = v
			}
		}
		t.Logf("ours trash %s -> %s", op, line)
		return fields
	}
	merge()
	before9, err := pc.Get(stardew.ID)
	require.NoError(t, err)
	require.Equal(t, "1", trash("delete", stardew.ID)["OK"])
	merge()
	_, err = pc.Get(stardew.ID)
	require.ErrorIs(t, err, library.ErrNotFound, "a game we deleted is still in Carryover's list")
	for _, g := range pc.List() {
		require.NotEqual(t, stardew.ID, g.ID)
	}
	var inTrash *library.Game
	for _, g := range pc.Trash() {
		if g.ID == stardew.ID {
			g := g
			inTrash = &g
		}
	}
	require.NotNil(t, inTrash, "a game we deleted is not in Carryover's trash")
	require.True(t, inTrash.Restorable())
	require.WithinDuration(t, time.Now(), inTrash.DeletedTime(), time.Minute)
	require.Equal(t, before9.Devices["pc-1"].Paths, inTrash.Devices["pc-1"].Paths, "deleting lost the PC's settings")
	require.Equal(t, before9.Slots, inTrash.Slots)
	require.Equal(t, "1", trash("delete", stardew.ID)["OK"], "deleting twice is not an error")
	merge()
	require.Equal(t, "1", trash("restore", stardew.ID)["OK"])
	merge()
	back, err := pc.Get(stardew.ID)
	require.NoError(t, err, "a game we restored is not back in Carryover's list")
	require.Equal(t, before9.Devices["pc-1"].Paths, back.Devices["pc-1"].Paths)
	require.Equal(t, before9.Devices["switch-1"].Paths, back.Devices["switch-1"].Paths)
	require.False(t, back.Deleted)
	// deleted for good: Carryover sees a tombstone it can't restore
	require.Equal(t, "1", trash("delete", stardew.ID)["OK"])
	merge()
	require.Equal(t, "1", trash("forever", stardew.ID)["OK"])
	merge()
	gone, err := pc.GetAny(stardew.ID)
	require.NoError(t, err)
	require.True(t, gone.Deleted)
	require.False(t, gone.Restorable(), "a game we deleted for good can still be restored")
	require.Empty(t, gone.Devices)
	require.Equal(t, "Stardew Valley (PC copy)", gone.Name, "the tombstone lost the name")
	_, err = pc.Restore(stardew.ID)
	require.ErrorIs(t, err, library.ErrNotRestorable)
	require.Equal(t, "0", trash("restore", stardew.ID)["OK"], "restoring a game that is gone must be refused")
	// expiry: a game Carryover deleted 40 days ago is stripped by ours exactly as its own ExpireTrash would
	old, err := pc.Save(library.Game{Name: "Hades", Slots: []library.SaveSlot{{Key: "saves", Label: "Saves"}},
		Devices: map[string]library.DeviceConfig{"pc-1": {DeviceName: "Desktop", Paths: map[string]string{"saves": "/hades"}, LaunchMode: library.LaunchDirect}}}, "pc-1")
	require.NoError(t, err)
	require.NoError(t, pc.Delete(old.ID))
	catalog := pc.Catalog()
	for i := range catalog.Games {
		if catalog.Games[i].ID == old.ID {
			catalog.Games[i].DeletedAt = time.Now().UTC().Add(-40 * 24 * time.Hour)
		}
	}
	writeCloud(catalog)
	require.Equal(t, "1", trash("expire", "-")["CHANGED"])
	merge()
	stripped, err := pc.GetAny(old.ID)
	require.NoError(t, err)
	require.True(t, stripped.Deleted)
	require.False(t, stripped.Restorable(), "an expired game can still be restored")
	require.Equal(t, "0", trash("expire", "-")["CHANGED"], "nothing more to expire")
}

// Library sharing turned on again after a while without: our merge of two copies of the library is Carryover's own (MergeCatalog), over many made-up pairs.
func TestLibraryMergeInteropWithGSS(t *testing.T) {
	bin := os.Getenv("GSS_INTEROP_BIN")
	if bin == "" {
		t.Skip("set GSS_INTEROP_BIN to the interop_driver binary")
	}
	base := time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC)
	for seed := int64(0); seed < 150; seed++ {
		r := rand.New(rand.NewSource(seed))
		at := func() time.Time { return base.Add(time.Duration(r.Intn(12)) * time.Hour) }
		ids := []string{"a", "b", "c", "d"}
		// Created and shared settings belong to a game, so the two copies only differ where someone changed something at another time.
		catalog := func(side string) library.Catalog {
			c := library.Catalog{Version: 2, Devices: map[string]library.Device{}}
			for _, id := range []string{"pc", "deck", "sw"} {
				if r.Intn(4) == 0 {
					continue
				}
				d := library.Device{Name: side + "-" + id, Platform: "linux", UpdatedAt: at()}
				if r.Intn(4) == 0 {
					d.ForgottenAt = at()
					c.Version = library.CatalogVersion
				}
				c.Devices[id] = d
			}
			for _, id := range ids {
				if r.Intn(4) == 0 {
					continue
				}
				g := library.Game{ID: id, Name: side + " " + id, CreatedAt: at(), UpdatedAt: at(), Devices: map[string]library.DeviceConfig{}, Slots: []library.SaveSlot{{Key: "saves", Label: side}}}
				e := library.Emulator{ID: "e" + id, Name: side + " " + id, CreatedAt: at(), UpdatedAt: at(), Devices: map[string]library.EmulatorDevice{}}
				if r.Intn(4) == 0 {
					g.Deleted, g.DeletedAt = true, g.UpdatedAt
					if r.Intn(2) == 0 { // for good
						g.Slots = nil
						e.Deleted = true
					}
				}
				for _, dev := range []string{"pc", "deck", "sw"} {
					if r.Intn(2) == 0 && len(g.Slots) > 0 {
						g.Devices[dev] = library.DeviceConfig{DeviceName: side, UpdatedAt: at()}
					}
					if r.Intn(2) == 0 && !e.Deleted {
						e.Devices[dev] = library.EmulatorDevice{UpdatedAt: at()}
					}
				}
				c.Games = append(c.Games, g)
				c.Emulators = append(c.Emulators, e)
			}
			return c
		}
		dir := t.TempDir()
		save := func(name string, c library.Catalog) string {
			b, err := json.Marshal(c)
			require.NoError(t, err)
			p := filepath.Join(dir, name)
			require.NoError(t, os.WriteFile(p, b, 0o644))
			return p
		}
		mine, theirs := catalog("mine"), catalog("theirs")
		store, err := library.Open(filepath.Join(dir, "store.json"))
		require.NoError(t, err)
		_, err = store.MergeCatalog(mine)
		require.NoError(t, err)
		_, err = store.MergeCatalog(theirs)
		require.NoError(t, err)
		cmd := exec.Command(bin, "merge-library", save("mine.json", mine), save("theirs.json", theirs))
		cmd.Stderr = os.Stderr
		out, err := cmd.Output()
		require.NoError(t, err)
		// Read back by Carryover's own store, so both are in its words.
		var merged library.Catalog
		require.NoError(t, json.Unmarshal(out, &merged))
		ours, err := library.Open(filepath.Join(dir, "ours.json"))
		require.NoError(t, err)
		_, err = ours.MergeCatalog(merged)
		require.NoError(t, err)
		want, err := json.MarshalIndent(store.Catalog(), "", " ")
		require.NoError(t, err)
		got, err := json.MarshalIndent(ours.Catalog(), "", " ")
		require.NoError(t, err)
		require.Equal(t, string(want), string(got), "seed %d", seed)
	}
}

// The pictures to upload and to download: Carryover's imageFiles and coverDelta against ours, over folders that differ at random.
func TestCoverDeltaInteropWithGSS(t *testing.T) {
	bin := os.Getenv("GSS_INTEROP_BIN")
	if bin == "" {
		t.Skip("set GSS_INTEROP_BIN to the interop_driver binary")
	}
	base := time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC)
	for seed := int64(0); seed < 60; seed++ {
		r := rand.New(rand.NewSource(seed))
		dir := t.TempDir()
		local, remote := filepath.Join(dir, "local"), filepath.Join(dir, "cloud", "covers")
		require.NoError(t, os.MkdirAll(local, 0o755))
		require.NoError(t, os.MkdirAll(remote, 0o755))
		names := []string{"a.png", "a_hero.jpg", "b.png", "c.webp", "d.png", "gone.png", "../out.png", "x/y.png"}
		cat := library.Catalog{Version: 2}
		for i, n := range names {
			g := library.Game{ID: string(rune('a' + i)), Name: n, Deleted: n == "gone.png"}
			if r.Intn(3) == 0 {
				g.Art = map[string]string{"hero": n}
			} else {
				g.Cover = n
			}
			cat.Games = append(cat.Games, g)
			for _, d := range []string{local, remote} {
				if strings.Contains(n, "/") || r.Intn(3) == 0 {
					continue
				}
				p := filepath.Join(d, n)
				require.NoError(t, os.WriteFile(p, make([]byte, 1+r.Intn(3)), 0o644))
				at := base.Add(time.Duration(r.Intn(3)) * time.Hour)
				require.NoError(t, os.Chtimes(p, at, at))
			}
		}
		b, err := json.Marshal(cat)
		require.NoError(t, err)
		file := filepath.Join(dir, "library.json")
		require.NoError(t, os.WriteFile(file, b, 0o644))
		listed := map[string]cloud.FileStat{}
		entries, err := os.ReadDir(remote)
		require.NoError(t, err)
		for _, e := range entries {
			fi, err := e.Info()
			require.NoError(t, err)
			listed[e.Name()] = cloud.FileStat{Size: fi.Size(), ModTime: fi.ModTime()}
		}
		up, down, _, _ := coverDelta(imageFiles(cat.Games), local, listed)
		want := ""
		for _, n := range up {
			want += "up " + n + "\n"
		}
		for _, n := range down {
			want += "down " + n + "\n"
		}
		out, err := exec.Command(bin, "cover-delta", file, local, filepath.Join(dir, "cloud")).Output()
		require.NoError(t, err)
		require.Equal(t, want, string(out), "seed %d", seed)
	}
}

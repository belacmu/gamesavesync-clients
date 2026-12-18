package core

// Interoperability test for forgetting a device and taking over an earlier install's settings: Carryover's library store (ForgetDevice, MoveDevice, Devices, Get,
// the catalog version) against the GameSaveSync core (core/tools/carryover/interop_driver, commands "forget-device" and "take-over"), on the same catalog. Run from a
// Carryover checkout:
//
//	cp <GameSaveSync>/core/tools/carryover/devices_interop_test.go internal/core/
//	GSS_INTEROP_BIN=<GameSaveSync>/core/build/interop_driver go test ./internal/core -run TestDevicesInteropWithGSS -v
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

func TestDevicesInteropWithGSS(t *testing.T) {
	bin := os.Getenv("GSS_INTEROP_BIN")
	if bin == "" {
		t.Skip("set GSS_INTEROP_BIN to the interop_driver binary")
	}
	base := time.Now().UTC().Truncate(time.Second).Add(-48 * time.Hour)
	build := func(path string) *library.Store {
		s, err := library.Open(path)
		require.NoError(t, err)
		for i, d := range []struct{ id, name, platform string }{{"old-hh", "Handheld", "linux"}, {"new-hh", "Handheld", "linux"}, {"pc-1", "Desktop", "windows"}} {
			_, err = s.RegisterDevice(d.id, d.name, d.platform, base.Add(time.Duration(i)*time.Minute))
			require.NoError(t, err)
		}
		stardew, err := s.Save(library.Game{Name: "Stardew", CreatedAt: base, Slots: []library.SaveSlot{{Key: "saves", Label: "Saves"}}, Devices: map[string]library.DeviceConfig{
			"old-hh": {DeviceName: "Handheld", Paths: map[string]string{"saves": "/old"}, LaunchMode: library.LaunchDirect},
			"pc-1":   {DeviceName: "Desktop", Paths: map[string]string{"saves": "/pc"}, LaunchMode: library.LaunchDirect},
		}}, "old-hh")
		require.NoError(t, err)
		_, err = s.Save(library.Game{Name: "Celeste", CreatedAt: base, Slots: []library.SaveSlot{{Key: "saves", Label: "Saves"}}, Devices: map[string]library.DeviceConfig{
			"old-hh": {DeviceName: "Handheld", Paths: map[string]string{"saves": "/celeste"}, LaunchMode: library.LaunchDirect},
		}}, "old-hh")
		require.NoError(t, err)
		_ = stardew
		_, err = s.SaveEmulator(library.Emulator{Name: "Eden", Devices: map[string]library.EmulatorDevice{"old-hh": {Exe: "/e"}, "pc-1": {Exe: "/p"}}}, "old-hh")
		require.NoError(t, err)
		return s
	}
	run := func(cloudDir, id, command, arg string) {
		t.Helper()
		out, err := exec.Command(bin, cloudDir, filepath.Join(t.TempDir(), "state"), id, "Handheld", "unused", "saves="+t.TempDir(), command, arg).CombinedOutput()
		require.NoError(t, err, string(out))
		require.True(t, strings.HasPrefix(strings.TrimSpace(string(out)), "OK=1"), string(out))
	}
	// what a client shows of the catalog: which devices each game and emulator has settings for, with the paths
	shape := func(path string) map[string]any {
		var doc struct {
			Version int `json:"version"`
		}
		b, err := os.ReadFile(path)
		require.NoError(t, err)
		require.NoError(t, json.Unmarshal(b, &doc))
		s, err := library.Open(path)
		require.NoError(t, err)
		out := map[string]any{"version": doc.Version}
		for _, g := range s.List() {
			paths := map[string]string{}
			for id, d := range g.Devices {
				paths[id] = d.Paths["saves"]
			}
			out["game:"+g.Name] = paths
		}
		for _, e := range s.Emulators() {
			exes := map[string]string{}
			for id, d := range e.Devices {
				exes[id] = d.Exe
			}
			out["emulator:"+e.Name] = exes
		}
		ids := []string{}
		for _, d := range s.Devices() {
			ids = append(ids, d.ID)
		}
		out["devices"] = len(ids)
		for _, id := range ids {
			out["listed:"+id] = true
		}
		return out
	}

	// Forgetting a device: ours and Carryover's leave the same catalog
	{
		ours := filepath.Join(t.TempDir(), "cloud")
		require.NoError(t, os.MkdirAll(ours, 0o755))
		theirs := build(filepath.Join(ours, "library.json"))
		theirsCopy := filepath.Join(t.TempDir(), "library.json")
		b, err := os.ReadFile(filepath.Join(ours, "library.json"))
		require.NoError(t, err)
		require.NoError(t, os.WriteFile(theirsCopy, b, 0o644))
		run(ours, "new-hh", "forget-device", "pc-1")
		other, err := library.Open(theirsCopy)
		require.NoError(t, err)
		require.NoError(t, other.ForgetDevice("pc-1", time.Now().UTC()))
		_ = theirs
		require.Equal(t, shape(theirsCopy), shape(filepath.Join(ours, "library.json")), "forgetting a device leaves a different catalog from Carryover's")
		require.Equal(t, 3, shape(filepath.Join(ours, "library.json"))["version"])
		// and Carryover still opens, lists and writes what we left
		s, err := library.Open(filepath.Join(ours, "library.json"))
		require.NoError(t, err)
		for _, d := range s.Devices() {
			require.NotEqual(t, "pc-1", d.ID)
		}
		_, err = s.RegisterDevice("new-hh", "Handheld renamed", "linux", time.Now().UTC())
		require.NoError(t, err)
	}
	// Taking over an earlier install: ours and Carryover's end with the same settings on the new id
	{
		ours := filepath.Join(t.TempDir(), "cloud")
		require.NoError(t, os.MkdirAll(ours, 0o755))
		build(filepath.Join(ours, "library.json"))
		theirsCopy := filepath.Join(t.TempDir(), "library.json")
		b, err := os.ReadFile(filepath.Join(ours, "library.json"))
		require.NoError(t, err)
		require.NoError(t, os.WriteFile(theirsCopy, b, 0o644))
		run(ours, "new-hh", "take-over", "old-hh")
		other, err := library.Open(theirsCopy)
		require.NoError(t, err)
		require.NoError(t, other.MoveDevice("old-hh", "new-hh", time.Now().UTC()))
		require.Equal(t, shape(theirsCopy), shape(filepath.Join(ours, "library.json")), "taking over a device's settings leaves a different catalog from Carryover's")
		got := shape(filepath.Join(ours, "library.json"))
		require.Equal(t, map[string]string{"new-hh": "/celeste"}, got["game:Celeste"], "the settings moved to the new id")
	}
}

// The Saves card: a slot's label and filters, and removing a slot, leave the same catalog as Carryover's editor (Store.Save with the edited slots).
func TestSlotsInteropWithGSS(t *testing.T) {
	bin := os.Getenv("GSS_INTEROP_BIN")
	if bin == "" {
		t.Skip("set GSS_INTEROP_BIN to the interop_driver binary")
	}
	base := time.Now().UTC().Truncate(time.Second).Add(-48 * time.Hour)
	slotsOf := func(g library.Game) []library.SaveSlot { return g.Slots }
	build := func(path string) (*library.Store, library.Game) {
		s, err := library.Open(path)
		require.NoError(t, err)
		_, err = s.RegisterDevice("me", "Handheld", "linux", base)
		require.NoError(t, err)
		g, err := s.Save(library.Game{Name: "Stardew", CreatedAt: base,
			Slots: []library.SaveSlot{{Key: "saves", Label: "Saves"}, {Key: "mods", Label: "Mods", Include: []string{"*.json"}}},
			Devices: map[string]library.DeviceConfig{
				"me": {DeviceName: "Handheld", Paths: map[string]string{"saves": "/s", "mods": "/m"}, LaunchMode: library.LaunchDirect},
				"pc": {DeviceName: "PC", Paths: map[string]string{"saves": "/pcs", "mods": "/pcm"}, LaunchMode: library.LaunchDirect},
			}}, "me")
		require.NoError(t, err)
		return s, g
	}
	run := func(cloudDir string, args ...string) {
		t.Helper()
		all := append([]string{cloudDir, filepath.Join(t.TempDir(), "state"), "me", "Handheld", "unused", "saves=" + t.TempDir()}, args...)
		out, err := exec.Command(bin, all...).CombinedOutput()
		require.NoError(t, err, string(out))
		require.True(t, strings.HasPrefix(strings.TrimSpace(string(out)), "OK=1"), string(out))
	}
	shape := func(path string) any {
		s, err := library.Open(path)
		require.NoError(t, err)
		out := map[string]any{}
		for _, g := range s.List() {
			paths := map[string]map[string]string{}
			for id, d := range g.Devices {
				paths[id] = d.Paths
			}
			out[g.Name] = map[string]any{"slots": slotsOf(g), "paths": paths}
		}
		return out
	}
	oursDir := filepath.Join(t.TempDir(), "cloud")
	require.NoError(t, os.MkdirAll(oursDir, 0o755))
	_, g := build(filepath.Join(oursDir, "library.json"))
	theirsPath := filepath.Join(t.TempDir(), "library.json")
	b, err := os.ReadFile(filepath.Join(oursDir, "library.json"))
	require.NoError(t, err)
	require.NoError(t, os.WriteFile(theirsPath, b, 0o644))
	theirs, err := library.Open(theirsPath)
	require.NoError(t, err)

	// edit the label and filters of "saves"
	run(oursDir, "edit-slot", g.ID, "saves", "Farm saves", "*.sav,*.xml", "*.log")
	edited := g
	edited.Slots = []library.SaveSlot{{Key: "saves", Label: "Farm saves", Include: []string{"*.sav", "*.xml"}, Exclude: []string{"*.log"}}, g.Slots[1]}
	_, err = theirs.Save(edited, "me")
	require.NoError(t, err)
	require.Equal(t, shape(theirsPath), shape(filepath.Join(oursDir, "library.json")), "editing a save location leaves a different catalog from Carryover's")

	// remove "mods": this device's folder for it goes, the PC's stays
	run(oursDir, "remove-slot", g.ID, "mods")
	got, err := theirs.Get(g.ID)
	require.NoError(t, err)
	got.Slots = got.Slots[:1]
	paths := map[string]string{}
	for k, v := range got.Devices["me"].Paths {
		if k != "mods" {
			paths[k] = v
		}
	}
	d := got.Devices["me"]
	d.Paths = paths
	got.Devices["me"] = d
	_, err = theirs.Save(got, "me")
	require.NoError(t, err)
	require.Equal(t, shape(theirsPath), shape(filepath.Join(oursDir, "library.json")), "removing a save location leaves a different catalog from Carryover's")
}

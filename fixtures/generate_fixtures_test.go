package syncer

// Makes the fixture cases in fixtures/cases/ with Carryover's own engine and library store. Nothing here is our code: every file in a case's cloud/ folder
// was written by Carryover, and every value in expect.json was read back by Carryover (or computed from the text this file wrote), never by a GameSaveSync
// client. A client is correct when it reads each case and reports what expect.json says.
//
//	cp fixtures/generate_fixtures_test.go <carryover>/internal/cloudsync/syncer/
//	GSS_FIXTURE_OUT=<GameSaveSync>/fixtures/cases go test ./internal/cloudsync/syncer -run TestGenerateFixtures -count=1
//
// It does not run without GSS_FIXTURE_OUT. It replaces the cases it writes, so running it again changes every name, revision and time inside them:
// regenerate only when Carryover's layout changes, and commit the whole folder.

import (
	"archive/zip"
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"math/rand"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"testing"
	"time"

	"github.com/stretchr/testify/require"

	"github.com/akfaiz/carryover/internal/cloudsync/cloud"
	"github.com/akfaiz/carryover/internal/library"
)

// fixText is XML-ish text that compresses well, the same for the same seed.
func fixText(seed int64, size int) string {
	r := rand.New(rand.NewSource(seed))
	var b strings.Builder
	for b.Len() < size {
		fmt.Fprintf(&b, "<item><id>%d</id><name>Parsnip %d</name><stack>%d</stack></item>", r.Intn(100000), r.Intn(60), r.Intn(999))
	}
	return b.String()[:size]
}

func fixHash(s string) string { h := sha256.Sum256([]byte(s)); return hex.EncodeToString(h[:]) }

// fixFiles maps "<slot>/<path>" to the text the file was written with.
type fixFiles map[string]string

type fixDevice struct {
	e    *Engine
	job  Job
	root string // its saves folder
}

func fixNewDevice(t *testing.T, cloudDir, id, name string, retention, format int) *fixDevice {
	t.Helper()
	c, err := cloud.NewClient(cloudDir)
	require.NoError(t, err)
	root := t.TempDir()
	e := &Engine{Client: c, States: &StateStore{Dir: filepath.Join(root, "state")}, Device: Device{ID: id, Name: name}, Retention: retention, WriteFormat: format}
	require.NoError(t, os.MkdirAll(e.States.Dir, 0o755))
	saves := filepath.Join(root, "saves")
	return &fixDevice{e, Job{GameID: "game1", Slots: []Slot{{Key: "saves", LocalPath: saves}}}, saves}
}

func (d *fixDevice) put(t *testing.T, name, content string) {
	t.Helper()
	write(t, filepath.Join(d.root, filepath.Dir(name)), filepath.Base(name), content)
}

func (d *fixDevice) sync(t *testing.T, res Resolution, want Action) {
	t.Helper()
	_, got, err := d.e.Sync(context.Background(), d.job, res)
	if got != ActionConflict {
		require.NoError(t, err)
	}
	require.Equal(t, want, got)
}

func fixJSON(t *testing.T, path string, v any) {
	t.Helper()
	b, err := json.MarshalIndent(v, "", "  ")
	require.NoError(t, err)
	require.NoError(t, os.MkdirAll(filepath.Dir(path), 0o755))
	require.NoError(t, os.WriteFile(path, append(b, '\n'), 0o644))
}

// fixSaveExpect is what a reader must find in the cloud's current save: the files with the size and hash of their plain text.
func fixSaveExpect(files fixFiles, m Manifest) map[string]any {
	out := map[string]any{}
	for k, v := range files {
		out[k] = map[string]any{"size": len(v), "sha256": fixHash(v)}
	}
	return map[string]any{"format": m.Format, "device": m.Device, "deviceName": m.DeviceName, "files": out}
}

func fixManifest(t *testing.T, e *Engine) Manifest {
	t.Helper()
	var m Manifest
	found, err := e.Client.ReadJSON(context.Background(), "games/game1/manifest.json", &m)
	require.NoError(t, err)
	require.True(t, found)
	return m
}

// fixBackups lists the backups as Carryover reads them, newest first, with what each zip holds (entry name -> sha256 of its content).
func fixBackups(t *testing.T, e *Engine, cloudDir string) []map[string]any {
	t.Helper()
	list, err := e.ListBackups(context.Background(), "game1")
	require.NoError(t, err)
	out := []map[string]any{}
	for _, b := range list {
		entries := map[string]string{}
		zr, err := zip.OpenReader(filepath.Join(cloudDir, "games", "game1", "backups", b.Name+".zip"))
		require.NoError(t, err)
		for _, f := range zr.File {
			if f.FileInfo().IsDir() {
				continue
			}
			rc, err := f.Open()
			require.NoError(t, err)
			data, err := io.ReadAll(rc)
			require.NoError(t, err)
			rc.Close()
			entries[f.Name] = fixHash(string(data))
		}
		zr.Close()
		out = append(out, map[string]any{"name": b.Name, "kind": b.Kind, "deviceName": b.DeviceName, "pinned": b.Pinned, "entries": entries})
	}
	return out
}

func fixCopy(t *testing.T, from, to string) {
	t.Helper()
	require.NoError(t, filepath.Walk(from, func(p string, i os.FileInfo, err error) error {
		if err != nil {
			return err
		}
		rel, _ := filepath.Rel(from, p)
		if i.IsDir() {
			return os.MkdirAll(filepath.Join(to, rel), 0o755)
		}
		b, err := os.ReadFile(p)
		if err != nil {
			return err
		}
		return os.WriteFile(filepath.Join(to, rel), b, 0o644)
	}))
}

func fixLibraryExpect(t *testing.T, path string) map[string]any {
	t.Helper()
	s, err := library.Open(path)
	require.NoError(t, err)
	games := []map[string]any{}
	for _, g := range s.List() {
		slots := []string{}
		for _, sl := range g.Slots {
			slots = append(slots, sl.Key)
		}
		devices := map[string]any{}
		for id, d := range g.Devices {
			devices[id] = map[string]any{"deviceName": d.DeviceName, "paths": d.Paths, "exe": d.Exe, "args": d.Args, "workDir": d.WorkDir, "env": d.Env, "launchMode": string(d.LaunchMode)}
		}
		games = append(games, map[string]any{"id": g.ID, "name": g.Name, "storeAppId": g.StoreAppID, "slots": slots, "devices": devices})
	}
	sort.Slice(games, func(i, j int) bool { return games[i]["id"].(string) < games[j]["id"].(string) })
	devices := []map[string]any{}
	for _, d := range s.Devices() { // most recently seen first; a forgotten device is left out
		devices = append(devices, map[string]any{"id": d.ID, "name": d.Name, "platform": d.Platform, "lastSeen": d.LastSeen.UTC().Format(time.RFC3339), "games": d.Games, "emulators": d.Emulators})
	}
	trash := func(list []library.Game) []map[string]any {
		out := []map[string]any{}
		for _, g := range list { // newest deletion first; only what can still be restored
			out = append(out, map[string]any{"id": g.ID, "name": g.Name, "deletedAt": g.DeletedTime().UTC().Format(time.RFC3339), "expiresAt": g.DeletedTime().Add(library.TrashRetention).UTC().Format(time.RFC3339)})
		}
		return out
	}
	return map[string]any{"games": games, "devices": devices, "trash": trash(s.Trash())}
}

func TestGenerateFixtures(t *testing.T) {
	out := os.Getenv("GSS_FIXTURE_OUT")
	if out == "" {
		t.Skip("set GSS_FIXTURE_OUT to the folder the cases go in")
	}
	ctx := context.Background()
	require.NoError(t, cloud.Init(filepath.Join(t.TempDir(), "rclone.conf")))
	require.NoError(t, os.MkdirAll(out, 0o755))
	caseDir := func(name string) (dir, cloudDir string) {
		dir = filepath.Join(out, name)
		require.NoError(t, os.RemoveAll(dir))
		cloudDir = filepath.Join(dir, "cloud")
		require.NoError(t, os.MkdirAll(cloudDir, 0o755))
		return
	}

	// ---- raw-two-days: a PC plays two days; the second upload backs up the first. Plain files, a nested folder, a name with spaces and a non-ASCII letter ----
	day1 := fixFiles{"saves/Farm 1/Farm 1": "<SaveGame>day 1</SaveGame>", "saves/Farm 1/SaveGameInfo": "<info>1</info>"}
	day2 := fixFiles{"saves/Farm 1/Farm 1": "<SaveGame>day 2, a longer text so the two days differ in size</SaveGame>", "saves/Fårm 2/slot (2).xml": "<x/>", "saves/empty.txt": ""}
	{
		_, cloudDir := caseDir("raw-two-days")
		pc := fixNewDevice(t, cloudDir, "pc-1", "Desktop", 3, FormatRaw)
		for k, v := range day1 {
			pc.put(t, strings.TrimPrefix(k, "saves/"), v)
		}
		pc.sync(t, ResolveAuto, ActionPush)
		for _, k := range []string{"saves/Farm 1/SaveGameInfo"} {
			require.NoError(t, os.Remove(filepath.Join(pc.root, strings.TrimPrefix(k, "saves/"))))
		}
		for k, v := range day2 {
			pc.put(t, strings.TrimPrefix(k, "saves/"), v)
		}
		pc.sync(t, ResolveAuto, ActionPush)
		current := fixFiles{}
		for k, v := range day2 {
			current[k] = v
		}
		m := fixManifest(t, pc.e)
		fixJSON(t, filepath.Join(filepath.Dir(cloudDir), "expect.json"), map[string]any{
			"about":   "A PC (Carryover 0.8.2) plays two days. The cloud holds day 2 as plain files; the first upload was backed up before the second replaced it.",
			"game":    "game1",
			"current": fixSaveExpect(current, m),
			"backups": fixBackups(t, pc.e, cloudDir),
		})
		// ---- first-sync: what Carryover decides for a device that has never synced this game, by what is on it ----
		scenarios := []struct {
			name  string
			local fixFiles
		}{
			{"nothing on the device", fixFiles{}},
			{"the same files as the cloud", current},
			{"one file different", fixFiles{"saves/Farm 1/Farm 1": "<SaveGame>another farm</SaveGame>", "saves/Fårm 2/slot (2).xml": "<x/>", "saves/empty.txt": ""}},
			{"only a file the cloud does not have", fixFiles{"saves/Other/file": "x"}},
		}
		results := []map[string]any{}
		for i, sc := range scenarios {
			copyDir := filepath.Join(t.TempDir(), "cloud")
			fixCopy(t, cloudDir, copyDir)
			dev := fixNewDevice(t, copyDir, "deck-1", "Steam Deck", 3, FormatRaw)
			for k, v := range sc.local {
				dev.put(t, strings.TrimPrefix(k, "saves/"), v)
			}
			_, action, err := dev.e.Sync(ctx, dev.job, ResolveAuto)
			if action != ActionConflict {
				require.NoError(t, err, sc.name)
			}
			results = append(results, map[string]any{"scenario": i + 1, "what": sc.name, "local": sc.local, "action": string(action)})
		}
		fixJSON(t, filepath.Join(filepath.Dir(cloudDir), "first-sync.json"), map[string]any{
			"about":     "For each scenario: a device that has never synced game1 holds exactly these files (keys as in the cloud's manifest, \"saves/...\"); the action Carryover takes with the cloud in this case's cloud/ folder and no choice made.",
			"scenarios": results,
		})
	}

	// ---- zstd: Carryover 0.8 writes every object as <name>.zst ----
	{
		_, cloudDir := caseDir("zstd")
		pc := fixNewDevice(t, cloudDir, "pc-1", "Desktop", 3, FormatZstd)
		big := fixText(7, 400000) // compresses well; large enough that Carryover's encoder uses its 8 MiB window setting
		files := fixFiles{"saves/Farm 1/Farm 1": big, "saves/Farm 1/SaveGameInfo": "<info>small</info>", "saves/empty.txt": "", "saves/Fårm 2/slot (2).xml": fixText(8, 3000)}
		for k, v := range files {
			pc.put(t, strings.TrimPrefix(k, "saves/"), v)
		}
		pc.sync(t, ResolveAuto, ActionPush)
		m := fixManifest(t, pc.e)
		require.Equal(t, FormatZstd, m.Format)
		exp := fixSaveExpect(files, m)
		stored := map[string]any{}
		for k, f := range m.Files {
			stored[k] = f.StoredSize
		}
		exp["storedSize"] = stored
		fixJSON(t, filepath.Join(filepath.Dir(cloudDir), "expect.json"), map[string]any{
			"about":   "Every object under current/ is <name>.zst (manifest format 1). size and sha256 are of the plain file; storedSize is the object's size (0 or absent: the same as size).",
			"game":    "game1",
			"current": exp,
			"backups": fixBackups(t, pc.e, cloudDir),
		})
	}

	// ---- backups: one of each kind, a pinned one, and a conflict kept on this side with backups off ----
	{
		_, cloudDir := caseDir("backups")
		pc := fixNewDevice(t, cloudDir, "pc-1", "Desktop", 5, FormatRaw)
		deck := fixNewDevice(t, cloudDir, "deck-1", "Steam Deck", 5, FormatRaw)
		pc.put(t, "slot.sav", "pc day 1")
		pc.sync(t, ResolveAuto, ActionPush)
		pc.put(t, "slot.sav", "pc day 2, longer")
		pc.sync(t, ResolveAuto, ActionPush) // backup kind cloud
		// the deck has its own different save: a conflict, and the deck takes the cloud's: its own is backed up (kind local)
		deck.put(t, "slot.sav", "deck's own save")
		deck.sync(t, ResolveAuto, ActionConflict)
		deck.sync(t, ResolveCloud, ActionPull)
		// a backup on request (kind manual, pinned)
		_, err := deck.e.BackupNow(ctx, deck.job)
		require.NoError(t, err)
		// the PC pins its first backup by hand
		first, err := pc.e.ListBackups(ctx, "game1")
		require.NoError(t, err)
		var cloudBackup string
		for _, b := range first {
			if b.Kind == "cloud" {
				cloudBackup = b.Name
			}
		}
		require.NotEmpty(t, cloudBackup)
		require.NoError(t, pc.e.SetBackupPinned(ctx, "game1", cloudBackup, true))
		// a third device with backups off keeps its own save over the cloud's: the cloud's is kept as kind conflict
		third := fixNewDevice(t, cloudDir, "phone-1", "Phone", 0, FormatRaw)
		third.put(t, "slot.sav", "phone's own")
		third.sync(t, ResolveAuto, ActionConflict)
		third.sync(t, ResolveLocal, ActionPush)
		current := fixFiles{"saves/slot.sav": "phone's own"}
		fixJSON(t, filepath.Join(filepath.Dir(cloudDir), "expect.json"), map[string]any{
			"about":   "Backups of every kind (cloud, local, manual, conflict), one pinned by hand and the manual one pinned by Carryover. entries are the files each zip holds (name -> sha256 of the content).",
			"game":    "game1",
			"current": fixSaveExpect(current, fixManifest(t, pc.e)),
			"backups": fixBackups(t, pc.e, cloudDir),
		})
	}

	// ---- lock: another device is playing ----
	{
		_, cloudDir := caseDir("lock")
		pc := fixNewDevice(t, cloudDir, "pc-1", "Desktop", 3, FormatRaw)
		pc.put(t, "slot.sav", "x")
		pc.sync(t, ResolveAuto, ActionPush)
		since := time.Date(2026, 12, 1, 10, 0, 0, 0, time.UTC)
		require.NoError(t, pc.e.Client.WriteJSON(ctx, "games/game1/lock.json", Lock{Device: "deck-1", DeviceName: "Steam Deck", Since: since}))
		fixJSON(t, filepath.Join(filepath.Dir(cloudDir), "expect.json"), map[string]any{
			"about": "The Steam Deck holds the lock since 2026-12-01T10:00:00Z. A lock is honoured for 12 hours; the device that took it is never blocked by it.",
			"game":  "game1",
			"lock":  map[string]any{"device": "deck-1", "deviceName": "Steam Deck", "since": since.Format(time.RFC3339)},
			"lockChecks": []map[string]any{
				{"device": "pc-1", "atHoursAfterSince": 1, "blocked": true},
				{"device": "pc-1", "atHoursAfterSince": 11.9, "blocked": true},
				{"device": "pc-1", "atHoursAfterSince": 12.1, "blocked": false},
				{"device": "deck-1", "atHoursAfterSince": 1, "blocked": false},
			},
			"current": fixSaveExpect(fixFiles{"saves/slot.sav": "x"}, fixManifest(t, pc.e)),
		})
	}

	// ---- libraries: version 2, version 3 (a device was forgotten), version 4 (made up: Carryover has none; a reader must look and never write) ----
	mkLibrary := func(name string, forget bool) string {
		_, cloudDir := caseDir(name)
		path := filepath.Join(cloudDir, "library.json")
		s, err := library.Open(path)
		require.NoError(t, err)
		now := time.Now().UTC().Truncate(time.Second)
		_, err = s.RegisterDevice("pc-1", "Desktop", "linux", now)
		require.NoError(t, err)
		_, err = s.RegisterDevice("deck-1", "Steam Deck", "linux", now.Add(-time.Minute)) // a minute apart, so the order of the Devices page is not a tie
		require.NoError(t, err)
		_, err = s.Save(library.Game{
			ID: "11111111-1111-4111-8111-111111111111", Name: "Stardew Valley", StoreAppID: "413150", CreatedAt: now,
			Slots: []library.SaveSlot{{Key: "saves", Label: "Saves", Exclude: []string{"*.bak"}}},
			Devices: map[string]library.DeviceConfig{"pc-1": {DeviceName: "Desktop", Paths: map[string]string{"saves": "{home}/.config/StardewValley/Saves"}, LaunchMode: library.LaunchDirect,
				Exe: "/usr/bin/stardew", Args: "-windowed -nolog", WorkDir: "/opt/stardew", Env: map[string]string{"SDL_VIDEODRIVER": "x11", "LANG": "C"}}},
		}, "pc-1")
		require.NoError(t, err)
		_, err = s.Save(library.Game{
			ID: "22222222-2222-4222-8222-222222222222", Name: "Celeste", CreatedAt: now,
			Slots:   []library.SaveSlot{{Key: "Saves", Label: "Saves"}, {Key: "Settings", Label: "Settings"}},
			Devices: map[string]library.DeviceConfig{"deck-1": {DeviceName: "Steam Deck", Paths: map[string]string{"Saves": "{home}/celeste/Saves", "Settings": "{home}/celeste/settings"}, LaunchMode: library.LaunchSteamWrap}},
		}, "deck-1")
		require.NoError(t, err)
		if forget {
			require.NoError(t, s.ForgetDevice("deck-1", now.Add(time.Minute)))
		}
		return path
	}
	{
		path := mkLibrary("library-v2", false)
		exp := fixLibraryExpect(t, path)
		exp["version"], exp["readOnly"], exp["about"] = 2, false, "A catalog as Carryover 0.8.2 writes it while no device was forgotten: version 2, two games, launch settings and environment variables on the PC's entry."
		fixJSON(t, filepath.Join(filepath.Dir(filepath.Dir(path)), "expect.json"), map[string]any{"about": exp["about"], "library": exp})
	}
	{
		path := mkLibrary("library-v3", true)
		exp := fixLibraryExpect(t, path)
		exp["version"], exp["readOnly"], exp["about"] = 3, false, "The same catalog after the Steam Deck was forgotten in Carryover's Devices page: version 3. The forgotten device's game settings are gone; its record stays (forgottenAt). A reader still reads it and may write it."
		fixJSON(t, filepath.Join(filepath.Dir(filepath.Dir(path)), "expect.json"), map[string]any{"about": exp["about"], "library": exp})
	}
	{
		// ---- library-trash: deleted games. Celeste was just deleted, Hades 40 days ago (past the retention, still holding its settings until someone expires it),
		// Zelda was deleted for good; Stardew is live. Carryover's ExpireTrash then strips Hades ----
		path := mkLibrary("library-trash", false)
		s, err := library.Open(path)
		require.NoError(t, err)
		now := time.Now().UTC().Truncate(time.Second)
		require.NoError(t, s.Delete("22222222-2222-4222-8222-222222222222")) // Celeste
		hades, err := s.Save(library.Game{Name: "Hades", CreatedAt: now, Slots: []library.SaveSlot{{Key: "saves", Label: "Saves"}},
			Devices: map[string]library.DeviceConfig{"pc-1": {DeviceName: "Desktop", Paths: map[string]string{"saves": "{home}/hades"}, LaunchMode: library.LaunchDirect}}}, "pc-1")
		require.NoError(t, err)
		zelda, err := s.Save(library.Game{Name: "Zelda", CreatedAt: now, Slots: []library.SaveSlot{{Key: "saves", Label: "Saves"}},
			Devices: map[string]library.DeviceConfig{"pc-1": {DeviceName: "Desktop", Paths: map[string]string{"saves": "{home}/zelda"}, LaunchMode: library.LaunchDirect}}}, "pc-1")
		require.NoError(t, err)
		require.NoError(t, s.Delete(hades.ID))
		require.NoError(t, s.Delete(zelda.ID))
		require.NoError(t, s.DeleteForever(zelda.ID))
		var doc map[string]any
		b, err := os.ReadFile(path)
		require.NoError(t, err)
		require.NoError(t, json.Unmarshal(b, &doc))
		for _, g := range doc["games"].([]any) { // a deletion 40 days ago (the store can only delete "now")
			if m := g.(map[string]any); m["id"] == hades.ID {
				m["deletedAt"] = now.Add(-40 * 24 * time.Hour).Format(time.RFC3339)
				m["updatedAt"] = m["deletedAt"]
			}
		}
		fixJSON(t, path, doc)
		exp := fixLibraryExpect(t, path)
		exp["version"], exp["readOnly"], exp["now"] = 2, false, now.Format(time.RFC3339)
		// what is left after Carryover's own ExpireTrash(now)
		copyPath := filepath.Join(t.TempDir(), "library.json") // expiry writes the file: do it on a copy, the case keeps Hades with its settings
		raw, err := os.ReadFile(path)
		require.NoError(t, err)
		require.NoError(t, os.WriteFile(copyPath, raw, 0o644))
		s2, err := library.Open(copyPath)
		require.NoError(t, err)
		_, err = s2.ExpireTrash(now)
		require.NoError(t, err)
		afterExpiry := []map[string]any{}
		for _, g := range s2.Trash() {
			afterExpiry = append(afterExpiry, map[string]any{"id": g.ID, "name": g.Name})
		}
		exp["trashAfterExpiry"] = afterExpiry
		exp["about"] = "Deleted games as Carryover 0.8.2 writes them: Celeste is in the trash (its settings kept), Hades was deleted 40 days ago (still there until something expires it), Zelda was deleted for good (a tombstone with only its name), Stardew is live. After ExpireTrash(now) only Celeste is left in the trash."
		fixJSON(t, filepath.Join(filepath.Dir(filepath.Dir(path)), "expect.json"), map[string]any{"about": exp["about"], "library": exp})
	}
	{
		path := mkLibrary("library-v4", false)
		var doc map[string]any
		b, err := os.ReadFile(path)
		require.NoError(t, err)
		require.NoError(t, json.Unmarshal(b, &doc))
		doc["version"] = 4
		doc["somethingNewerThanTheseFixtures"] = map[string]any{"note": "a field no 0.8.2 client knows"}
		fixJSON(t, path, doc)
		exp := fixLibraryExpect(t, filepath.Join(t.TempDir(), "none.json")) // placeholder, replaced below
		_ = exp
		// Carryover itself refuses version 4 (ErrNewerCatalog), so what a reader should show is what the version 2 file showed.
		v2 := fixLibraryExpect(t, mkLibraryCopyAsV2(t, path))
		v2["version"], v2["readOnly"] = 4, true
		fixJSON(t, filepath.Join(filepath.Dir(filepath.Dir(path)), "expect.json"), map[string]any{
			"about":   "SYNTHETIC: version 4 does not exist yet. Carryover 0.8.2 refuses to open it. A reader must still list the games, must never write the file, and must keep it byte for byte.",
			"library": v2,
		})
	}
}

// mkLibraryCopyAsV2 writes the v4 document with its version set back to 2, so that Carryover's store can read it to produce the expected games.
func mkLibraryCopyAsV2(t *testing.T, path string) string {
	t.Helper()
	var doc map[string]any
	b, err := os.ReadFile(path)
	require.NoError(t, err)
	require.NoError(t, json.Unmarshal(b, &doc))
	doc["version"] = 2
	delete(doc, "somethingNewerThanTheseFixtures")
	tmp := filepath.Join(t.TempDir(), "library.json")
	fixJSON(t, tmp, doc)
	return tmp
}

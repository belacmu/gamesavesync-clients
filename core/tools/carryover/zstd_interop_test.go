package syncer

// Compressed cloud saves (Carryover 0.8 writes them) between Carryover's real engine and the GameSaveSync core: we unpack what it compresses, in plenty of
// memory and in as little as the Switch job has, and what we upload into a compressed folder is something its engine accepts, file by file.
//
//	GSS_INTEROP_BIN=<GameSaveSync>/core/build/interop_driver go test ./internal/cloudsync/syncer -run TestZstdInteropWithGSS -v

import (
	"archive/zip"
	"context"
	"encoding/json"
	"fmt"
	"io"
	"math/rand"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"strings"
	"testing"

	"github.com/stretchr/testify/require"
)

func gssText(seed int64, size int) string {
	r := rand.New(rand.NewSource(seed))
	var b strings.Builder
	for b.Len() < size {
		fmt.Fprintf(&b, "<item><id>%d</id><name>Parsnip %d</name><stack>%d</stack></item>", r.Intn(100000), r.Intn(60), r.Intn(999))
		if r.Intn(40) == 0 && b.Len() > 300000 { // something seen long ago comes back
			s := b.String()
			at := r.Intn(len(s) - 5000)
			b.WriteString(s[at : at+r.Intn(4000)])
		}
	}
	return b.String()[:size]
}

func gssTree(t *testing.T, dir string) map[string]string {
	out := map[string]string{}
	_ = filepath.Walk(dir, func(p string, i os.FileInfo, err error) error {
		if err == nil && !i.IsDir() {
			rel, _ := filepath.Rel(dir, p)
			b, e := os.ReadFile(p)
			require.NoError(t, e)
			out[filepath.ToSlash(rel)] = string(b)
		}
		return nil
	})
	return out
}

func gssSame(t *testing.T, want, got map[string]string, what string) {
	t.Helper()
	names := func(m map[string]string) []string {
		var l []string
		for k, v := range m {
			l = append(l, fmt.Sprintf("%s(%d)", k, len(v)))
		}
		sort.Strings(l)
		return l
	}
	require.Equal(t, names(want), names(got), what)
	for k := range want {
		require.True(t, want[k] == got[k], "%s: %s differs", what, k)
	}
}

func TestZstdInteropWithGSS(t *testing.T) {
	bin := os.Getenv("GSS_INTEROP_BIN")
	if bin == "" {
		t.Skip("set GSS_INTEROP_BIN to the interop_driver binary")
	}
	ctx := context.Background()
	cloudDir := setupCloud(t)
	deck, deckJob := newDevice(t, cloudDir, "deck")
	deck.WriteFormat = FormatZstd
	// The PC also keeps a second save location in this game which our device does not have.
	extraDir := filepath.Join(t.TempDir(), "extra")
	require.NoError(t, os.MkdirAll(extraDir, 0o755))
	deckJob.Slots = append(deckJob.Slots, Slot{Key: "extra", LocalPath: extraDir})
	deckSaves := deckJob.Slots[0].LocalPath
	game := filepath.Join(cloudDir, "games", "game1")

	type device struct{ saves, state, id, memory string }
	newOurs := func(id, memory string) device {
		root := t.TempDir()
		return device{filepath.Join(root, "saves"), filepath.Join(root, "state"), id, memory}
	}
	run := func(d device, command string, extra ...string) (action, ok, msg string) {
		t.Helper()
		args := append([]string{cloudDir, d.state, d.id, d.id, "game1", "saves=" + d.saves, command}, extra...)
		cmd := exec.Command(bin, args...)
		cmd.Env = os.Environ()
		if d.memory != "" {
			cmd.Env = append(cmd.Env, "GSS_UNPACK_MEMORY="+d.memory)
		}
		out, err := cmd.CombinedOutput()
		require.NoError(t, err, string(out))
		line := strings.TrimSpace(string(out))
		i, j := strings.Index(line, "ACTION="), strings.Index(line, " OK=")
		k, m := strings.Index(line, " LOCKED="), strings.Index(line, " MSG=")
		require.True(t, i >= 0 && j > i && k > j && m > k, line)
		t.Logf("%s %-16s -> %s", d.id, command+" "+strings.Join(extra, " "), line)
		return line[i+7 : j], line[j+4 : k], line[m+5:]
	}
	put := func(dir, name, content string) { write(t, filepath.Join(dir, filepath.Dir(name)), filepath.Base(name), content) }
	manifest := func() Manifest {
		var m Manifest
		b, err := os.ReadFile(filepath.Join(game, "manifest.json"))
		require.NoError(t, err)
		require.NoError(t, json.Unmarshal(b, &m))
		return m
	}
	// Every object of a compressed folder is "<file>.zst", of the size the manifest says, and nothing the manifest lists is missing.
	compressedFolder := func(what string) {
		t.Helper()
		m := manifest()
		require.Equal(t, FormatZstd, m.Format, what)
		objects := gssTree(t, filepath.Join(game, "current"))
		var want, got []string
		for k, f := range m.Files {
			want = append(want, fmt.Sprintf("%s.zst %d", k, f.stored()))
		}
		for k, v := range objects {
			got = append(got, fmt.Sprintf("%s %d", k, len(v)))
		}
		sort.Strings(want)
		sort.Strings(got)
		require.Equal(t, want, got, what)
	}

	// 1. The PC uploads compressed: a save far longer than the 8 MiB window, mid-sized ones, tiny ones, an empty one, and a file in the other location.
	put(deckSaves, "Farm/Big", gssText(1, 13<<20))
	put(deckSaves, "Farm/Farm", gssText(2, 3500000))
	put(deckSaves, "Farm/Mid", gssText(3, 200000))
	put(deckSaves, "Farm/Info", "<info>1</info>")
	put(deckSaves, "Farm/Empty", "")
	put(extraDir, "Other", gssText(4, 700000))
	mustSync(t, deck, deckJob, ResolveAuto, ActionPush)
	compressedFolder("after the PC's upload")

	// 2. We download it, with memory to spare and with as little as the Switch job.
	a := newOurs("ours", "")
	small := newOurs("little", "262144")
	for _, d := range []device{a, small} {
		action, ok, msg := run(d, "sync")
		require.Equal(t, "pull", action)
		require.Equal(t, "1", ok, msg)
		gssSame(t, gssTree(t, deckSaves), gssTree(t, d.saves), d.id+" after its first download")
		for name := range gssTree(t, d.state) {
			require.NotContains(t, name, "unpack-", "a scratch file was left behind")
		}
		action, _, _ = run(d, "sync")
		require.Equal(t, "none", action)
	}

	// 3. We upload into the compressed folder: a change, a new file, a deletion. The folder stays compressed, the other location's file is untouched,
	//    and the PC takes it all.
	put(a.saves, "Farm/Farm", gssText(5, 3600000))
	put(a.saves, "Farm/New", gssText(6, 131072))
	require.NoError(t, os.Remove(filepath.Join(a.saves, "Farm/Empty")))
	action, ok, msg := run(a, "sync")
	require.Equal(t, "push", action)
	require.Equal(t, "1", ok, msg)
	compressedFolder("after our upload")
	mustSync(t, deck, deckJob, ResolveAuto, ActionPull)
	gssSame(t, gssTree(t, a.saves), gssTree(t, deckSaves), "the PC after our upload")
	require.True(t, gssText(4, 700000) == gssTree(t, extraDir)["Other"], "the other location's file changed")
	mustSync(t, deck, deckJob, ResolveAuto, ActionNone)

	// 4. The little-memory device follows our upload (part compressed by the PC, part stored by us).
	action, ok, msg = run(small, "sync")
	require.Equal(t, "pull", action)
	require.Equal(t, "1", ok, msg)
	gssSame(t, gssTree(t, a.saves), gssTree(t, small.saves), "little memory after our upload")

	// 5. Both change; we keep ours. The backup of the PC's side holds plain files, and the PC can restore it.
	put(a.saves, "Farm/Info", "<info>ours</info>")
	put(deckSaves, "Farm/Info", "<info>the PC's</info>")
	mustSync(t, deck, deckJob, ResolveAuto, ActionPush)
	action, ok, _ = run(a, "sync")
	require.Equal(t, "conflict", action)
	_, ok, msg = run(a, "sync", "keep-local")
	require.Equal(t, "1", ok, msg)
	compressedFolder("after keeping ours")
	require.Empty(t, readPinned(t, cloudDir), "Carryover pins nothing here")
	archives, err := filepath.Glob(filepath.Join(game, "backups", "*_cloud.zip"))
	require.NoError(t, err)
	losing := ""
	for _, archive := range archives {
		name := strings.TrimSuffix(filepath.Base(archive), ".zip")
		z, err := zip.OpenReader(filepath.Join(game, "backups", name+".zip"))
		require.NoError(t, err)
		for _, f := range z.File {
			if f.Name == "saves/Farm/Info" {
				r, err := f.Open()
				require.NoError(t, err)
				b, err := io.ReadAll(r)
				require.NoError(t, err)
				if string(b) == "<info>the PC's</info>" {
					losing = name
				}
			}
		}
		_ = z.Close()
	}
	require.NotEmpty(t, losing, "the PC's losing side is not in a backup as a plain file")
	mustSync(t, deck, deckJob, ResolveAuto, ActionPull)
	require.Equal(t, "<info>ours</info>", gssTree(t, deckSaves)["Farm/Info"])
	require.NoError(t, deck.RestoreBackup(ctx, deckJob, losing))
	require.Equal(t, "<info>the PC's</info>", gssTree(t, deckSaves)["Farm/Info"])

	// 6. We restore a backup the PC made, into the compressed folder.
	action, ok, msg = run(a, "sync")
	require.Equal(t, "pull", action)
	require.Equal(t, "1", ok, msg)
	backups, err := deck.ListBackups(ctx, "game1")
	require.NoError(t, err)
	older := ""
	for _, b := range backups {
		z, err := zip.OpenReader(filepath.Join(game, "backups", b.Name+".zip"))
		require.NoError(t, err)
		differs := ""
		for _, f := range z.File {
			if f.Name == "saves/Farm/Info" {
				r, err := f.Open()
				require.NoError(t, err)
				body, err := io.ReadAll(r)
				require.NoError(t, err)
				differs = string(body)
			}
		}
		_ = z.Close()
		t.Logf("backup %s pinned=%v Info=%q", b.Name, b.Pinned, differs)
		if older == "" && differs != "" && differs != gssTree(t, a.saves)["Farm/Info"] && b.DeviceName == "deck" {
			older = b.Name
		}
	}
	require.NotEmpty(t, older, "no backup by the PC that differs from what is current")
	t.Logf("before: ours Info=%q manifest rev %s", gssTree(t, a.saves)["Farm/Info"], manifest().Revision)
	_, ok, msg = run(a, "restore", older)
	t.Logf("after: ours Info=%q PC Info=%q manifest rev %s by %s", gssTree(t, a.saves)["Farm/Info"], gssTree(t, deckSaves)["Farm/Info"], manifest().Revision, manifest().DeviceName)
	require.Equal(t, "1", ok, msg)
	compressedFolder("after our restore")
	mustSync(t, deck, deckJob, ResolveAuto, ActionPull)
	gssSame(t, gssTree(t, a.saves), gssTree(t, deckSaves), "the PC after our restore")

	// 7. A run of random turns, each side uploading and the other following.
	r := rand.New(rand.NewSource(11))
	sizes := []int{0, 10, 5000, 140000, 400000, 1200000}
	for step := 0; step < 40; step++ {
		fromDeck := r.Intn(2) == 0
		dir := a.saves
		if fromDeck {
			dir = deckSaves
		}
		name := fmt.Sprintf("Farm/R%d", r.Intn(6))
		if _, err := os.Stat(filepath.Join(dir, name)); err == nil && r.Intn(4) == 0 {
			require.NoError(t, os.Remove(filepath.Join(dir, name)))
		} else {
			put(dir, name, gssText(int64(100+step), sizes[r.Intn(len(sizes))]+step))
		}
		if fromDeck {
			_, _, err := deck.Sync(ctx, deckJob, ResolveAuto)
			require.NoError(t, err)
			_, ok, msg = run(a, "sync")
			require.Equal(t, "1", ok, msg)
		} else {
			_, ok, msg = run(a, "sync")
			require.Equal(t, "1", ok, msg)
			_, _, err := deck.Sync(ctx, deckJob, ResolveAuto)
			require.NoError(t, err)
		}
		gssSame(t, gssTree(t, a.saves), gssTree(t, deckSaves), fmt.Sprintf("step %d", step))
		compressedFolder(fmt.Sprintf("step %d", step))
	}
}

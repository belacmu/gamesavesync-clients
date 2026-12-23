package syncer

// Differential test: Carryover's real sync engine is the referee for the GameSaveSync port.
//
// The same random story is played twice. In both universes device X is Carryover's own engine. Device Y is Carryover's engine in the first universe and the GameSaveSync
// core (core/tools/carryover/interop_driver) in the second. After every step the two universes must agree: what Y's sync decided (push, pull, none, conflict), the files on
// Y, the files on X, and what the cloud holds (the manifest's file set and hashes). Any difference is either a bug in the port or a difference somebody chose on purpose
// (see UPSTREAM.md); either way it is found the day it appears, which is the point: when Carryover changes how it syncs, this test says so.
//
//	cp <GameSaveSync>/core/tools/carryover/differential_test.go internal/cloudsync/syncer/
//	GSS_INTEROP_BIN=<GameSaveSync>/core/build/interop_driver [GSS_DIFF_SEEDS=60] go test ./internal/cloudsync/syncer -run TestDifferentialWithGSS -v
//
// Uses the helpers of engine_test.go. It does not run without GSS_INTEROP_BIN.

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"math/rand"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"testing"
	"time"

	"github.com/stretchr/testify/require"
)

var diffNames = []string{"a.sav", "b.sav", "dir/c.sav", "dir/d.sav", "deep/er/e.sav"}

type diffUniverse struct {
	t        *testing.T
	oursY    bool // Y is the GameSaveSync core
	cloudDir string
	x, y     *Engine
	xJob     Job
	yJob     Job
	xSaves   string
	ySaves   string
	// for the GameSaveSync side
	bin        string
	state      string
	clockTicks int64
	deletes    bool // this step's "keep this device" answers a device with no saves
}

func newDiffUniverse(t *testing.T, bin string, oursY bool) *diffUniverse {
	cloudDir := setupCloud(t)
	u := &diffUniverse{t: t, oursY: oursY, cloudDir: cloudDir, bin: bin}
	u.x, u.xJob = newDevice(t, cloudDir, "x")
	u.x.WriteFormat = FormatZstd // what every Carryover writes since 0.8
	u.xSaves = u.xJob.Slots[0].LocalPath
	if oursY {
		root := t.TempDir()
		u.ySaves, u.state = filepath.Join(root, "saves"), filepath.Join(root, "state")
		require.NoError(t, os.MkdirAll(u.ySaves, 0o755))
	} else {
		u.y, u.yJob = newDevice(t, cloudDir, "y")
		u.y.WriteFormat = FormatZstd
		u.ySaves = u.yJob.Slots[0].LocalPath
	}
	return u
}

// put writes a file whose modification time always moves forward, so no engine can mistake a new content for an old one by its time.
func (u *diffUniverse) put(dir, name, content string, tick int64) {
	full := filepath.Join(dir, filepath.FromSlash(name))
	require.NoError(u.t, os.MkdirAll(filepath.Dir(full), 0o755))
	require.NoError(u.t, os.WriteFile(full, []byte(content), 0o644))
	when := time.Unix(1_900_000_000+tick*7, 0)
	require.NoError(u.t, os.Chtimes(full, when, when))
}

func (u *diffUniverse) remove(dir, name string) { _ = os.Remove(filepath.Join(dir, filepath.FromSlash(name))) }

// syncX runs Carryover's own engine on device X and returns what it planned.
func (u *diffUniverse) syncX(res Resolution) string {
	p, _, err := u.x.Sync(context.Background(), u.xJob, res)
	if err != nil && !errors.Is(err, ErrConflict) {
		return "refused" // the wording of a refusal is not behaviour
	}
	return string(p.Action)
}

// syncY runs Y's engine (theirs, or the GameSaveSync core) and returns what it planned.
func (u *diffUniverse) syncY(res Resolution) string {
	if !u.oursY {
		p, _, err := u.y.Sync(context.Background(), u.yJob, res)
		if err != nil && !errors.Is(err, ErrConflict) {
			return "refused"
		}
		return string(p.Action)
	}
	args := []string{u.cloudDir, u.state, "y-device", "Y", "game1", "saves=" + u.ySaves, "sync"}
	switch res {
	case ResolveLocal:
		if u.deletes {
			args = append(args, "delete-cloud")
			break
		}
		args = append(args, "keep-local")
	case ResolveCloud:
		args = append(args, "keep-cloud")
	}
	out, err := exec.Command(u.bin, args...).CombinedOutput()
	require.NoError(u.t, err, string(out))
	line := strings.TrimSpace(string(out))
	i := strings.Index(line, "ACTION=")
	require.GreaterOrEqual(u.t, i, 0, line)
	rest := line[i+len("ACTION="):]
	action := rest[:strings.Index(rest, " ")]
	if strings.Contains(line, "OK=0") {
		return "refused"
	}
	return action
}

func filesOf(t *testing.T, dir string) map[string]string {
	out := map[string]string{}
	_ = filepath.Walk(dir, func(p string, info os.FileInfo, err error) error {
		if err != nil || info.IsDir() {
			return nil
		}
		b, _ := os.ReadFile(p)
		if strings.HasSuffix(p, zstdExt) { // a compressed object: what it holds counts, two compressors never write the same bytes
			dec, derr := newDecoder(bytes.NewReader(b))
			require.NoError(t, derr)
			b, derr = io.ReadAll(dec)
			dec.Close()
			require.NoError(t, derr, p)
		}
		sum := sha256.Sum256(b)
		rel, _ := filepath.Rel(dir, p)
		out[filepath.ToSlash(rel)] = hex.EncodeToString(sum[:])[:12]
		return nil
	})
	return out
}

// cloudState: what the cloud holds, without anything that legitimately differs between two runs (revisions, times, device names).
func (u *diffUniverse) cloudState() string {
	b, err := os.ReadFile(filepath.Join(u.cloudDir, "games", "game1", "manifest.json"))
	if os.IsNotExist(err) {
		return "no manifest"
	}
	require.NoError(u.t, err)
	var m struct {
		Files map[string]struct {
			Size int64  `json:"size"`
			Hash string `json:"sha256"`
		} `json:"files"`
	}
	require.NoError(u.t, json.Unmarshal(b, &m))
	keys := make([]string, 0, len(m.Files))
	for k := range m.Files {
		keys = append(keys, k)
	}
	sort.Strings(keys)
	var sb strings.Builder
	for _, k := range keys {
		sb.WriteString(fmt.Sprintf("%s=%s ", k, m.Files[k].Hash[:12]))
	}
	// the files in current/ must be exactly what the manifest lists (a half-done push would show here)
	cur := filesOf(u.t, filepath.Join(u.cloudDir, "games", "game1", "current"))
	ck := make([]string, 0, len(cur))
	for k := range cur {
		ck = append(ck, k)
	}
	sort.Strings(ck)
	sb.WriteString("| current: ")
	for _, k := range ck {
		sb.WriteString(fmt.Sprintf("%s=%s ", k, cur[k]))
	}
	return sb.String()
}

func (u *diffUniverse) snapshot() string {
	return fmt.Sprintf("X%v Y%v cloud[%s]", filesOf(u.t, u.xSaves), filesOf(u.t, u.ySaves), u.cloudState())
}

func TestDifferentialWithGSS(t *testing.T) {
	bin := os.Getenv("GSS_INTEROP_BIN")
	if bin == "" {
		t.Skip("set GSS_INTEROP_BIN to the interop_driver binary")
	}
	seeds := 40
	if v := os.Getenv("GSS_DIFF_SEEDS"); v != "" {
		seeds, _ = strconv.Atoi(v)
	}
	const steps = 16
	deleteChoices := 0
	disagreements := 0
	for seed := 0; seed < seeds; seed++ {
		rng := rand.New(rand.NewSource(int64(seed) * 7919))
		theirs := newDiffUniverse(t, bin, false)
		ours := newDiffUniverse(t, bin, true)
		var story []string
		tick := int64(0)
	stepsLoop:
		for step := 0; step < steps; step++ {
			tick++
			who := rng.Intn(2) // 0 = X, 1 = Y
			var what string
			switch rng.Intn(6) {
			case 0, 1: // write a file
				name := diffNames[rng.Intn(len(diffNames))]
				content := fmt.Sprintf("seed %d step %d %s", seed, step, strings.Repeat("x", rng.Intn(40)))
				what = fmt.Sprintf("%s writes %s", []string{"X", "Y"}[who], name)
				for _, u := range []*diffUniverse{theirs, ours} {
					dir := u.xSaves
					if who == 1 {
						dir = u.ySaves
					}
					u.put(dir, name, content, tick)
				}
			case 2: // delete a file
				name := diffNames[rng.Intn(len(diffNames))]
				what = fmt.Sprintf("%s deletes %s", []string{"X", "Y"}[who], name)
				for _, u := range []*diffUniverse{theirs, ours} {
					dir := u.xSaves
					if who == 1 {
						dir = u.ySaves
					}
					u.remove(dir, name)
				}
			default: // a sync; a conflict is sometimes settled by the player, the same way in both universes
				res := ResolveAuto
				switch rng.Intn(5) {
				case 0:
					res = ResolveLocal
				case 1:
					res = ResolveCloud
				}
				// "keep this device's saves" with nothing on the device: the port offers it only for a conflict, as its own choice ("Delete the cloud saves"), so that nothing
				// else can empty the cloud. Elsewhere it refuses on purpose, so that step is an ordinary sync instead.
				deletes := false
				if res == ResolveLocal && len(filesOf(t, map[int]string{0: theirs.xSaves, 1: theirs.ySaves}[who])) == 0 {
					engine, job := theirs.x, theirs.xJob
					if who == 1 {
						engine, job = theirs.y, theirs.yJob
					}
					plan, err := engine.Plan(context.Background(), job)
					if err == nil && plan.Action == ActionConflict {
						deletes = true
						deleteChoices++
					} else {
						res = ResolveAuto
					}
				}
				ours.deletes = deletes
				label := map[Resolution]string{ResolveAuto: "auto", ResolveLocal: "keep-local", ResolveCloud: "keep-cloud"}[res]
				if deletes {
					label = "delete-cloud"
				}
				what = fmt.Sprintf("%s syncs (%s)", []string{"X", "Y"}[who], label)
				var a, b string
				if who == 0 {
					a, b = theirs.syncX(res), ours.syncX(res)
				} else {
					a, b = theirs.syncY(res), ours.syncY(res)
				}
				if a != b {
					disagreements++
					t.Errorf("seed %d step %d (%s): Carryover decided %q, the port decided %q\n  story: %s", seed, step, what, a, b, strings.Join(append(story, what), "; "))
					break stepsLoop
				}
				what += " -> " + a
			}
			story = append(story, what)
			if sa, sb := theirs.snapshot(), ours.snapshot(); sa != sb {
				disagreements++
				t.Errorf("seed %d step %d (%s): the two universes differ\n  Carryover: %s\n  the port:  %s\n  story: %s", seed, step, what, sa, sb, strings.Join(story, "; "))
				break stepsLoop
			}
		}
	}
	t.Logf("%d seeds of %d steps; %d disagreements; \"delete the cloud saves\" chosen %d times", seeds, steps, disagreements, deleteChoices)
}

// The random stories above almost never make the one case where the port asks differently: the saves are gone from a device while the cloud has changed. Here it is made on
// purpose: Carryover's "keep this device" and the port's "Delete the cloud saves" must leave the two universes the same, and the other device must then agree too.
func TestDifferentialDeleteCloudWithGSS(t *testing.T) {
	bin := os.Getenv("GSS_INTEROP_BIN")
	if bin == "" {
		t.Skip("set GSS_INTEROP_BIN to the interop_driver binary")
	}
	theirs := newDiffUniverse(t, bin, false)
	ours := newDiffUniverse(t, bin, true)
	both := []*diffUniverse{theirs, ours}
	agree := func(what string, y bool, res Resolution) string {
		t.Helper()
		var a, b string
		if y {
			a, b = theirs.syncY(res), ours.syncY(res)
		} else {
			a, b = theirs.syncX(res), ours.syncX(res)
		}
		if a != b {
			t.Fatalf("%s: Carryover decided %q, the port decided %q", what, a, b)
		}
		if sa, sb := theirs.snapshot(), ours.snapshot(); sa != sb {
			t.Fatalf("%s: the two universes differ\n  Carryover: %s\n  the port:  %s", what, sa, sb)
		}
		return a
	}
	for _, u := range both {
		u.put(u.xSaves, "a.sav", "day one", 1)
		u.put(u.xSaves, "deep/er/e.sav", "day one too", 1)
	}
	agree("X uploads", false, ResolveAuto)
	agree("Y downloads", true, ResolveAuto)
	for _, u := range both {
		u.put(u.xSaves, "a.sav", "day two, a longer one", 2)
	}
	agree("X uploads again", false, ResolveAuto)
	for _, u := range both {
		u.remove(u.ySaves, "a.sav")
		u.remove(u.ySaves, "deep/er/e.sav")
	}
	if got := agree("Y, emptied, looks", true, ResolveAuto); got != string(ActionConflict) {
		t.Fatalf("expected a conflict, got %q", got)
	}
	ours.deletes = true
	agree("Y deletes the cloud saves", true, ResolveLocal)
	if left := filesOf(t, ours.ySaves); len(left) != 0 {
		t.Fatalf("the emptied device got files back: %v", left)
	}
	agree("X follows", false, ResolveAuto)
	if left := filesOf(t, ours.xSaves); len(left) != 0 {
		t.Fatalf("X still has files: %v", left)
	}
}

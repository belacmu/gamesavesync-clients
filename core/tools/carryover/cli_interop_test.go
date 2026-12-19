package main

// Command-line referee: Carryover's real `carryover sync` (and `sync --dry-run`) is compared with the GameSaveSync core.
//
// Why another test, when differential_test.go already compares the engines: that test calls the engine directly with a hand-built Job. The command line is the layer
// a user (or the handheld, if it ever ran Carryover's binary) really goes through: it reads the game out of library.json, builds the job and its slots from it, picks
// the action, and `--dry-run` reports the plan before anything moves. This test checks that layer too, and that "what --dry-run says" is "what the sync then does".
//
// The same random story is played in two universes. Device X is always Carryover's command line. Device Y is Carryover's command line in the first universe and the
// GameSaveSync core (core/tools/carryover/interop_driver) in the second. At every sync of Y:
//   - Carryover's --dry-run must say what its real sync then does (self-consistency of the command line);
//   - with nobody forcing a side, Carryover's --dry-run must say what the port's plan says (the port agrees with the command line before it acts);
//   - after the sync both universes must hold the same files on X, on Y and in the cloud manifest, and (when nobody forced a side) have decided the same action.
//
//	cp <GameSaveSync>/core/tools/carryover/cli_interop_test.go <carryover checkout>/
//	GSS_INTEROP_BIN=<GameSaveSync>/core/build/interop_driver [GSS_CLI_SEEDS=20] go test -run TestCLIInteropWithGSS -v .
//
// It is in the main package (the command line is). It does not run without GSS_INTEROP_BIN.

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"log"
	"math/rand"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"testing"
	"time"

	"github.com/rclone/rclone/fs/config"
	"github.com/stretchr/testify/require"

	"github.com/akfaiz/carryover/internal/app/appdir"
	"github.com/akfaiz/carryover/internal/core"
	"github.com/akfaiz/carryover/internal/library"
)

var cliNames = []string{"a.sav", "b.sav", "dir/c.sav", "dir/d.sav", "deep/er/e.sav"}

// cliDev is one Carryover data directory (one device) with its own library and one game, "game1", whose only save location is `saves`.
type cliDev struct{ home, saves string }

func newCLIDev(t *testing.T, cloudDir, name string) *cliDev {
	t.Helper()
	home := t.TempDir()
	t.Setenv(appdir.EnvHome, home)
	c, err := core.New()
	require.NoError(t, err)
	config.FileSetValue("cloud", "type", "local")
	st := c.Settings.Get()
	st.Remote, st.RemoteRoot, st.DeviceName = "cloud", filepath.ToSlash(cloudDir), name
	require.NoError(t, c.Settings.Update(st))
	saves := filepath.Join(home, "saves")
	require.NoError(t, os.MkdirAll(saves, 0o755))
	_, err = c.Library.Save(library.Game{
		ID:      "game1",
		Name:    "Game 1",
		Slots:   []library.SaveSlot{{Key: "saves"}},
		Devices: map[string]library.DeviceConfig{c.DeviceID(): {Paths: map[string]string{"saves": saves}, Exe: "x", LaunchMode: library.LaunchDirect}},
	}, c.DeviceID())
	require.NoError(t, err)
	return &cliDev{home: home, saves: saves}
}

// runSync runs `carryover sync <args>` in this process, as the command line tests of Carryover do, and returns what it printed and its exit code.
func (d *cliDev) runSync(t *testing.T, args ...string) (string, int) {
	t.Helper()
	t.Setenv(appdir.EnvHome, d.home)
	log.SetOutput(io.Discard)
	r, w, err := os.Pipe()
	require.NoError(t, err)
	old := os.Stdout
	os.Stdout = w
	done := make(chan string)
	go func() { b, _ := io.ReadAll(r); done <- string(b) }()
	code := cmdSync(args)
	_ = w.Close()
	os.Stdout = old
	out := <-done
	closeLogFile()
	return out, code
}

func cliFlags(force string) []string {
	switch force {
	case "keep-local":
		return []string{"--push"}
	case "keep-cloud":
		return []string{"--pull"}
	}
	return nil
}

// dry is what `sync game1 --dry-run` says it would do, as the engine's action word.
func (d *cliDev) dry(t *testing.T, force string) string {
	out, code := d.runSync(t, append(append([]string{"--dry-run"}, cliFlags(force)...), "game1")...)
	if code == 3 {
		return "conflict"
	}
	if code != 0 {
		return "refused"
	}
	for _, line := range strings.Split(out, "\n") {
		line = strings.TrimSpace(line)
		switch {
		case strings.HasPrefix(line, "would upload"):
			return "push"
		case strings.HasPrefix(line, "would download"):
			return "pull"
		case strings.HasPrefix(line, "would report a conflict"):
			return "conflict"
		case strings.HasPrefix(line, "would do nothing"):
			return "none"
		}
	}
	return "unreadable: " + strings.TrimSpace(out)
}

// real is what `sync game1` then does.
func (d *cliDev) real(t *testing.T, force string) string {
	out, code := d.runSync(t, append(cliFlags(force), "game1")...)
	if code == 3 {
		return "conflict"
	}
	if code != 0 {
		return "refused"
	}
	lines := strings.Split(strings.TrimSpace(out), "\n")
	return strings.TrimSpace(lines[len(lines)-1])
}

type cliUniverse struct {
	t        *testing.T
	oursY    bool
	cloudDir string
	x, y     *cliDev // y is nil when Y is the port
	xSaves   string
	ySaves   string
	bin      string
	state    string
}

func newCLIUniverse(t *testing.T, bin string, oursY bool) *cliUniverse {
	cloudDir := filepath.Join(t.TempDir(), "cloud")
	u := &cliUniverse{t: t, oursY: oursY, cloudDir: cloudDir, bin: bin}
	u.x = newCLIDev(t, cloudDir, "x")
	u.xSaves = u.x.saves
	if oursY {
		root := t.TempDir()
		u.ySaves, u.state = filepath.Join(root, "saves"), filepath.Join(root, "state")
		require.NoError(t, os.MkdirAll(u.ySaves, 0o755))
	} else {
		u.y = newCLIDev(t, cloudDir, "y")
		u.ySaves = u.y.saves
	}
	return u
}

func (u *cliUniverse) put(dir, name, content string, tick int64) {
	full := filepath.Join(dir, filepath.FromSlash(name))
	require.NoError(u.t, os.MkdirAll(filepath.Dir(full), 0o755))
	require.NoError(u.t, os.WriteFile(full, []byte(content), 0o644))
	when := time.Unix(1_900_000_000+tick*7, 0)
	require.NoError(u.t, os.Chtimes(full, when, when))
}

func (u *cliUniverse) remove(dir, name string) { _ = os.Remove(filepath.Join(dir, filepath.FromSlash(name))) }

// driver runs the port: plan only (command "check") or plan and apply ("sync").
func (u *cliUniverse) driver(command, force string) string {
	args := []string{u.cloudDir, u.state, "y-device", "Y", "game1", "saves=" + u.ySaves, command}
	if command == "sync" && force != "" {
		args = append(args, force)
	}
	out, err := exec.Command(u.bin, args...).CombinedOutput()
	require.NoError(u.t, err, string(out))
	line := strings.TrimSpace(string(out))
	i := strings.Index(line, "ACTION=")
	require.GreaterOrEqual(u.t, i, 0, line)
	rest := line[i+len("ACTION="):]
	if strings.Contains(line, "OK=0") {
		return "refused"
	}
	return rest[:strings.Index(rest, " ")]
}

func cliFilesOf(dir string) map[string]string {
	out := map[string]string{}
	_ = filepath.Walk(dir, func(p string, info os.FileInfo, err error) error {
		if err != nil || info.IsDir() {
			return nil
		}
		b, _ := os.ReadFile(p)
		sum := sha256.Sum256(b)
		rel, _ := filepath.Rel(dir, p)
		out[filepath.ToSlash(rel)] = hex.EncodeToString(sum[:])[:12]
		return nil
	})
	return out
}

// cloudState is the manifest's file set and hashes. The raw files under current/ are left out on purpose: Carryover's command line writes compressed cloud saves
// (since 0.8), and how the port packs them is checked by zstd_interop_test.go, not here.
func (u *cliUniverse) cloudState() string {
	b, err := os.ReadFile(filepath.Join(u.cloudDir, "games", "game1", "manifest.json"))
	if os.IsNotExist(err) {
		return "no manifest"
	}
	require.NoError(u.t, err)
	var m struct {
		Files map[string]struct {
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
	return sb.String()
}

func (u *cliUniverse) snapshot() string {
	return fmt.Sprintf("X%v Y%v cloud[%s]", cliFilesOf(u.xSaves), cliFilesOf(u.ySaves), u.cloudState())
}

// checkDevice is what one sync of X or of Carryover's Y does: its --dry-run first, then the real thing, which must agree.
func (u *cliUniverse) checkDevice(d *cliDev, who, force string) string {
	dry := d.dry(u.t, force)
	real := d.real(u.t, force)
	if dry != real {
		u.t.Errorf("Carryover's own %s: --dry-run said %q, the sync then did %q", who, dry, real)
	}
	return real
}

func TestCLIInteropWithGSS(t *testing.T) {
	bin := os.Getenv("GSS_INTEROP_BIN")
	if bin == "" {
		t.Skip("set GSS_INTEROP_BIN to the interop_driver binary")
	}
	seeds := 20
	if v := os.Getenv("GSS_CLI_SEEDS"); v != "" {
		seeds, _ = strconv.Atoi(v)
	}
	const steps = 14
	disagreements, dryChecks := 0, 0
	for seed := 0; seed < seeds; seed++ {
		rng := rand.New(rand.NewSource(int64(seed)*104729 + 13))
		theirs := newCLIUniverse(t, bin, false)
		ours := newCLIUniverse(t, bin, true)
		var story []string
		tick := int64(0)
	stepsLoop:
		for step := 0; step < steps; step++ {
			tick++
			who := rng.Intn(2) // 0 = X, 1 = Y
			whoName := []string{"X", "Y"}[who]
			var what string
			switch rng.Intn(6) {
			case 0, 1:
				name := cliNames[rng.Intn(len(cliNames))]
				content := fmt.Sprintf("seed %d step %d %s", seed, step, strings.Repeat("x", rng.Intn(40)))
				what = fmt.Sprintf("%s writes %s", whoName, name)
				for _, u := range []*cliUniverse{theirs, ours} {
					dir := u.xSaves
					if who == 1 {
						dir = u.ySaves
					}
					u.put(dir, name, content, tick)
				}
			case 2:
				name := cliNames[rng.Intn(len(cliNames))]
				what = fmt.Sprintf("%s deletes %s", whoName, name)
				for _, u := range []*cliUniverse{theirs, ours} {
					dir := u.xSaves
					if who == 1 {
						dir = u.ySaves
					}
					u.remove(dir, name)
				}
			default:
				force := ""
				switch rng.Intn(5) {
				case 0:
					force = "keep-local"
				case 1:
					force = "keep-cloud"
				}
				// as in the differential test: "keep this device's saves" with nothing on the device is where the port deliberately refuses
				if force == "keep-local" && len(cliFilesOf(map[int]string{0: theirs.xSaves, 1: theirs.ySaves}[who])) == 0 {
					force = ""
				}
				what = fmt.Sprintf("%s syncs (%s)", whoName, map[string]string{"": "auto", "keep-local": "keep-local", "keep-cloud": "keep-cloud"}[force])
				var a, b string
				if who == 0 {
					a, b = theirs.checkDevice(theirs.x, "X", force), ours.checkDevice(ours.x, "X", force)
				} else {
					// Carryover's command line: --dry-run, then the sync. The port: its plan, then its sync.
					dry := theirs.y.dry(t, force)
					if force == "" {
						dryChecks++
						if plan := ours.driver("check", ""); plan != dry {
							disagreements++
							t.Errorf("seed %d step %d (%s): Carryover's --dry-run says %q, the port's plan says %q\n  story: %s", seed, step, what, dry, plan, strings.Join(append(story, what), "; "))
							break stepsLoop
						}
					}
					a = theirs.y.real(t, force)
					if dry != a {
						t.Errorf("seed %d step %d (%s): Carryover's --dry-run said %q, its sync then did %q", seed, step, what, dry, a)
					}
					b = ours.driver("sync", force)
				}
				// A forced sync (--push, --pull) reports the side that was chosen ("keep local -> push" even when nothing differed), while the port reports what it planned:
				// for those the files and the cloud, compared below, are the behaviour.
				if force == "" && a != b {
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
	t.Logf("%d seeds of %d steps; %d plans of the port compared with Carryover's --dry-run; %d disagreements", seeds, steps, dryChecks, disagreements)
}

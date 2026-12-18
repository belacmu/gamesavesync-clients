# Shared fixtures

Cloud folders written by Carryover's own engine and library store (v0.8.2, commit `44597c5`), each with an `expect.json` that says what a client must read in it. Nothing in `cases/` was written by a GameSaveSync client, and every expected value was read back by Carryover's code (or computed from the text the generator wrote). A client agrees with Carryover on a case when it reports what `expect.json` says.

| Case | What it holds |
|---|---|
| `raw-two-days` | A PC plays two days; the second upload backs up the first. Plain files, a nested folder, names with spaces and a non-ASCII letter, an empty file. `first-sync.json`: what Carryover does on a first sync for four different states of the device (nothing, same files, one file different, only an extra file) |
| `zstd` | Format 1: every object is `<name>.zst`. A 400 KB file, small files, an empty one. `storedSize` per file |
| `backups` | One backup of each kind (`cloud`, `local`, `manual`, `conflict`), one pinned by hand, the manual one pinned by Carryover. Note: a device name in a backup's file name has its spaces turned into `_` (`Steam_Deck`), and that is how Carryover lists it |
| `lock` | A lock held by another device since a fixed time. `lockChecks`: who is blocked at which time (honoured 12 hours; the device that took it is never blocked) |
| `library-v2` | A catalog as written while no device was forgotten: two games, a slot filter, launch settings, arguments, environment variables, a Steam-wrap game |
| `library-v3` | The same after a device was forgotten (version 3, `forgottenAt` in the device record) |
| `library-trash` | Deleted games: one just deleted (settings kept), one deleted 40 days ago (still holds its settings until something expires it), one deleted for good (a bare tombstone). `trash` lists what can be restored; `trashAfterExpiry` what is left after Carryover's own `ExpireTrash` at `now` |
| `library-v4` | **Made up**: Carryover has no version 4. Version number changed and an unknown field added. A client must list the games, never write the file and keep it byte for byte |

## `expect.json`

- `game`: the cloud folder under `games/`.
- `current`: the manifest's `format`, `device`, `deviceName`, and each file as `saves/<path>` with the `size` and `sha256` **of the plain file**; for `zstd` also `storedSize`. A client that pulls the case onto an empty device must end up with files of exactly those sizes and hashes.
- `backups`: newest first. `name` (without `.zip`), `kind`, `deviceName` as it appears in the name, `pinned`, and `entries`: every file in the zip with the sha256 of its content (`manifest.json` included; its hash differs per case).
- `lock` / `lockChecks`: `atHoursAfterSince` is the time the check is made, relative to the lock's `since`.
- `library`: `version`, `readOnly` (a client that does not know the version must read, never write), and per game `id`, `name`, `storeAppId`, `slots` (keys), and per device the paths and launch settings. `devices` is what Carryover's Devices page lists, most recently seen first (forgotten devices left out): `id`, `name`, `platform`, `lastSeen`, and the number of `games` and `emulators` set up on it.

## Regenerating

The generator, `generate_fixtures_test.go`, is a Go test that runs inside a Carryover checkout (it uses the helpers of `engine_test.go`):

```sh
cp fixtures/generate_fixtures_test.go <carryover>/internal/cloudsync/syncer/
cd <carryover> && GSS_FIXTURE_OUT=<GameSaveSync>/fixtures/cases go test ./internal/cloudsync/syncer -run TestGenerateFixtures -count=1
```

Every name, revision and time inside a case changes on each run, so regenerate the whole folder only when Carryover's layout changes, and commit all of it. `RUN=1 sh tools/upstream-check.sh` runs the generator against the Carryover version it checks and has our core read the fresh cases.

Our own check is `core/tests/test_fixtures.cpp` (`cd core && make test`).

# payload/

The resident watcher ELF that delivers the patched frontend on the console. Contains the HTTP
capture server (on-TV and phone token setup), the on-console seed-driven patch generator, and the
`nullfs` overlay/mount machinery. Ships no Apple code; design derives from spotless (GPL-3.0).

## Source layout

- `src/ps5apple.c` — watcher main: launch detection, overlay mount/unmount, staging, auto-restart.
- `src/http_server.{c,h}` — LAN-bound HTTP capture server (`0.0.0.0:19210`) that serves the
  setup page and receives the owner's `media-user-token`. `POST /seed` takes the browser form
  (top-level submit → 303 `/success`) and, when the request sets `Accept: application/json`,
  answers `200 {"ok":true}` / `400 {"ok":false,"error":...}` so the iOS Shortcut
  (`docs/IOS_SHORTCUT.md`) gets a clean result. Routes: `GET /`, `/success`, `/qrcode.min.js`,
  `/status`; `POST`/`DELETE /seed`.
- `src/setup_html.c`, `src/success_html.c` — embedded setup / success pages, templated with the
  PS5 host and the per-boot nonce at request time. The setup page is platform-aware (an iPhone/iPad
  callout points to the Shortcut) and shows a QR of the setup URL.
- `src/qrcode_js.c` — the MIT `qrcode-generator` library (unmodified, attribution preserved),
  embedded and served at `GET /qrcode.min.js` so the setup page can draw the QR offline.
- `src/seed_patch.{c,h}` — C port of `tools/build_patch.py`: faithful anchor-based find/replace
  for the four `launcher.js` / `Metrics.js` edits, driven by `seed.json`. Byte-identical to the
  Python reference (verified in `tests/test_seed_patch.c`).
- `src/sha256.{c,h}` — self-contained SHA-256 (no external crypto library).
- `src/cookie_jar.{c,h}` — optional **no-phone** setup path. Reads the owner's
  `media-user-token` directly out of the PS5 WebKit shell cookie jar (SQLite WAL mode,
  `/user/home/<uid>/webkit/shell/NKCookie.jar.db`) after an on-TV Apple sign-in in the
  restricted web card. The watcher's poll loop invokes `cj_read_mut_auto()` every ~2 s while
  the setup wizard is up and no seed exists; on hit, feeds the value through the same
  `on_seed_captured()` path the phone flow uses. Match is BY NAME ONLY
  (`name='media-user-token'`, `domain LIKE '%apple.com%'`); the value is never logged, only
  written to `/data/ps5apple/seed.json` (0600). Foreground user is resolved via
  `sceUserServiceGetForegroundUser`.
- `src/third_party/sqlite3/` — vendored SQLite 3.45.1 amalgamation (public domain; used by
  `cookie_jar.c` for WAL-aware read). Compiled with trimming flags that disable load-extension,
  authorization, progress callbacks, shared-cache, deprecated APIs and trace to keep the ELF
  small. See `third_party/sqlite3/README.md`.
- `src/amunmount.c` — emergency unmount helper (a separate tiny ELF), for clearing a mount if
  the main watcher ever dies holding one.

## What the watcher does

1. On startup, binds the HTTP capture server to `0.0.0.0:19210`, generates a 6-character nonce
   from `/dev/urandom`, discovers the LAN IP, and posts a top-right toast with the setup URL.
2. Watches for the Apple Music title (`PPSA03622`) launching (`kqueue` `NOTE_EXEC` on
   SceSysCore, so it wins the race with the app's first read of `launcher.js`), with a poll loop
   as backup.
3. On first launch, if `/data/ps5apple/seed.json` exists: harvests the stock `launcher.js` and
   `Metrics.js` to `/data/ps5apple/originals/`, then regenerates the patched files in C via
   `seed_patch` and copies the stock `app0` tree plus the regenerated files into
   `/data/ps5apple/app0_overlay/`.
4. On every launch where the overlay is staged, `nullfs`-mounts
   `/data/ps5apple/app0_overlay/` over `/mnt/sandbox/PPSA03622_000/app0`, and verifies the
   patched flip-byte reads back through the sandbox view.
5. Unmounts on the app's `NOTE_EXIT` (which fires before SceShellCore's `ProcessTerm`), so the
   overlay is always gone before the system tears the sandbox down.
6. **First-run auto-restart.** The launch that stages the overlay is itself unpatched (the app
   already read stock `launcher.js` before staging finished). The watcher then closes it via
   `sceLncUtilKillApp` and relaunches it via `sceSystemServiceLaunchApp` with a launch context
   carrying the foreground user, so the first-time user never has to close and reopen by hand.
7. Posts PS5 system toasts at each stage: setup URL, token imported, staging, patch active,
   errors, and a manual close-and-reopen prompt as fallback.
8. **No-phone capture (companion path).** While the setup wizard is up and no seed has been
   captured, the poll loop reads the PS5 WebKit shell cookie jar (SQLite WAL mode, read-only)
   every ~2 s via `cookie_jar.c`. The wizard page shows a "Sign in on this TV instead" button
   that navigates the card to `https://music.apple.com`; the owner signs in with the controller,
   Apple sets its session cookie on `.apple.com`, and the next poll tick lifts the
   `media-user-token` out of the jar and feeds it to `on_seed_captured()` exactly like the
   phone path. The jar is bind-mounted into the card's sandbox, world-readable (0644), and
   writes survive card close (verified on fw 12.00; the sign-in half is experimental until
   R5 is confirmed with a real Apple account).

Staging **gates on the installed `launcher.js` hash** (`SP_LAUNCHER_ORIG_SHA`) — it refuses to
touch a build whose SHA-256 is not the expected original, so an app update cannot be silently
mis-patched. The post-mount check is a single content-invariant byte (the first-party-auth
flip at `PATCH_OFF`): because every seeded build flips the same byte regardless of which
token or user, a compile-time full-file hash would be architecturally wrong.

### Safety (why it can't crash the console)

A `nullfs` overlay left on the live `app0` at app exit makes SceShellCore `abort()` (fatal to the
whole system). The watcher is written so a mount is never left behind:

- The fast `NOTE_EXIT` unmount is armed on **every** mount (both the kqueue and poll paths); a mount
  whose watcher fails to arm is unmounted immediately.
- The **staging run is never mounted** — the first launch only stages (unpatched but safe); the next
  launch mounts a ready overlay.
- The **first-run auto-restart is gated**: it runs at most once per install (an in-memory latch plus
  a persistent marker, `/data/ps5apple/autorestart.done`, keyed on the build hash) and only when
  nothing is mounted — the guards are re-checked immediately before the close, so a run with an
  overlay is never auto-closed. The relaunch is issued only after the old sandbox is completely gone,
  so nothing can be mounted onto a sandbox that is being torn down. The auto-restart code never
  mounts or unmounts anything itself: the relaunched process is detected by the normal launch path
  and mounted with `NOTE_EXIT` armed. Any failure degrades to a toast asking for a manual
  close/reopen; the file `/data/ps5apple/no_autorestart` disables the feature without a rebuild.
  These calls have no SDK header (declared by hand) and link via
  `-lSceSystemService -lSceUserService`.
- On a payload reload the new watcher **adopts** an overlay already mounted (checked with `statfs`)
  instead of stacking a second layer; unmount pops every layer, retries transient failures, and never
  unmounts the stock `app0`.
- Teardown is keyed on the tracked app pid, `SIGPIPE` is ignored, and staging is attempted once per
  app instance.

## Per-build values

None. The watcher is universal across users on app `01.000.035`: the owner's token is captured
on-console at runtime (never baked into the ELF), the patch is regenerated per-seed in C, and
the post-mount check is content-invariant. An app update to a different frontend version
re-anchors the offsets; `SP_LAUNCHER_ORIG_SHA` in `seed_patch.c` gates this and refuses
anything else.

## Build

With the [ps5-payload-dev SDK](https://github.com/ps5-payload-dev/sdk) on `PS5_PAYLOAD_SDK`:

```
cd payload
make
```

The SDK must be current enough to carry the firmware 14.x kernel offsets and
`kernel_get_fw_version()` — build it from source at commit `ca939c8` or newer. The tagged SDK
releases up to **v0.50** predate the 14.23/14.40/14.42 offsets, so a release tarball is **not**
enough for a 14.x-capable build.

Produces `ps5apple.elf` (the resident watcher + HTTP capture server) and `amunmount.elf` (the
emergency unmount helper), both git-ignored. Send `ps5apple.elf` with your ELF loader; the
first-run flow (sign in on the TV, or from a phone) is described in the top-level
[README](../README.md#install-and-use).

## Host regression test (optional, for developers)

Verifies that the on-console C port of `tools/build_patch.py` stays byte-identical to the
Python reference, with ASan + UBSan on top:

```
cc -std=gnu11 -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
   -DSP_TESTING -Isrc \
   -o /tmp/test_seed_patch \
   tests/test_seed_patch.c src/seed_patch.c src/sha256.c
/tmp/test_seed_patch       # should print "all 161 checks passed"
```

Cross-check against the Python reference on your own dump (never committed): see the top
comment in `tests/test_seed_patch.c`.

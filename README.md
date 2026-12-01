# ps5apple

Apple Music on a PlayStation 5 that is signed out of PlayStation Network — using **your own**
Apple ID and **your own** paid Apple Music subscription.

The PS5 Apple Music app couples sign-in to a PSN account link. On a console that is signed out of
PSN (or where the link flow dead-ends — "You've already linked your account", WS-121420-0), the app
is stuck on a "sign in / start free trial" screen and will not play your library. ps5apple is a
small homebrew payload for a jailbroken console, modeled on
[spotless](https://github.com/abhi245y/spotless) (the Spotify equivalent). It patches the app's
locally cached web frontend so Apple's own sign-in path is used, your existing subscription is
recognised, and playback runs through the console's native player — with no PSN link.

**Status:** working on firmware **12.00**, Apple Music app **01.000.035**. Signs in, loads the real
library and playlists, recognises an active subscription, and plays — console signed out of PSN. An
earlier build could crash the whole console on app close (a delivery-watcher unmount race); that is
**fixed and validated on-console** (2026-11-30). The first launch after install is unpatched by design
while the overlay stages; the watcher then closes and reopens Apple Music for you, patched; see
[Known quirks](#known-quirks) and [Delivery notes](#delivery-notes).

This is **not** a way to get Apple Music for free. You must already have an active, paid
subscription; Apple's servers still authorise every library and playback request against your own
token. ps5apple only works around the PS5 app's PSN coupling so your real subscription is usable
offline-from-PSN.

## How it works

The app's frontend is a bundled web app at `app0/app/`. ps5apple makes five small edits to two files
and serves the patched copies over the app's read-only mount at launch:

1. **first-party-auth** — flip `Config.supportsFirstPartyAuth()` from false to true, so the app uses
   Apple's own in-app sign-in instead of the Sony PSN-link dialog (which fails offline).
2. **account-seed** — write a signed-in account record plus a cookie jar carrying **your**
   `media-user-token` into the app's own local storage at startup. `account.isSignedIn` then becomes
   true with no PSN broker. The app mints its own developer token (offline, Apple-only network) and
   authorises `/me` calls on your token — the same shape the stock "third-party" path uses.
3. **subscription-gate** — report the subscription as active (your subscription is real; Apple still
   enforces it on your token — this only works around the app's unreliable offline capability probe).
4. **metrics-null-guard** (`Metrics.js`) — a one-token null-guard that fixes a boot-time `TypeError`
   this configuration otherwise hits.
5. **delivery** — a resident watcher ELF detects the app launching and `nullfs`-mounts a patched copy
   of the app's `app0` tree over the read-only sandbox mount, then unmounts on exit. It verifies the
   installed build against known-good hashes and refuses anything it does not recognise, and posts
   on-screen toast notifications so you know what it is doing (see [Delivery notes](#delivery-notes)).

On the **first** launch after install the watcher stages the patched overlay (~65 MB copied from the
app's own files) while the app runs, so that first run is unpatched. This is now **automatic**: once
staging finishes the watcher closes Apple Music and reopens it patched, with toasts telling you what
is happening — you do not close and reopen it by hand. It does this once per install; from then on
every launch is patched from the start. If the automatic reopen cannot run, a toast asks you to open
Apple Music yourself.

Full detail and the reverse-engineering notes are in [docs/PLAN.md](docs/PLAN.md). The exact edits
are in [frontend/patches/](frontend/patches/) and the hash gate in [hashes/](hashes/).

## What it does not do

- **Ship any Apple code.** This repository holds only patch logic, short anchor signatures used to
  locate edits, and hashes. You supply the frontend by dumping it from your own console.
- Provide a jailbreak, an ELF loader, an Apple ID, or a subscription.
- Give you Apple Music for free, or bypass a trial — it makes an existing paid subscription usable.
- Work on an unmodified console.

## Build and install (outline)

You need: a jailbroken PS5 (fw 12.00) with an ELF loader, the Apple Music app installed, the
[ps5-payload-dev SDK](https://github.com/ps5-payload-dev/sdk), and your own `media-user-token`
(from a signed-in `music.apple.com` session on your own account).

1. **Dump** your app's `app0/app/` frontend (e.g. over FTP) into
   `dumps/applemusic-frontend-01.000.035/app/`. Nothing in `dumps/` is ever committed.
2. **Build the patched frontend** (your token is read from a file and only ever written into the
   git-ignored `out/`):
   ```
   python -I tools/build_patch.py \
     --launcher dumps/applemusic-frontend-01.000.035/app/launcher.js \
     --metrics  dumps/applemusic-frontend-01.000.035/app/Metrics.js \
     --mut-file /path/to/your.media-user-token \
     --outdir out
   ```
   It prints the `PATCHED_SHA256` and `LAUNCHER_SIZE` for the next step.
3. **Build the payload**: set those two values in `payload/src/ps5apple.c`, then `make` in `payload/`
   with the SDK on `PS5_PAYLOAD_SDK`.
4. **Stage + run**: place the patched `out/launcher.js` and `out/Metrics.js` as the overlay's patch
   sources, send the payload with your loader, and launch Apple Music. See
   [payload/README.md](payload/README.md).

## Security and privacy

- Your `media-user-token` is a secret. It is passed to the build tool at build time and written only
  into `out/` (git-ignored). **Never** commit `out/`, your token, your dump, or your account details.
- `.gitignore` excludes dumps, build output, logs, tokens and cookies. Keep it that way.

## Delivery notes

The overlay is a `nullfs` mount stacked on the app's live `app0` sandbox. When Apple Music exits,
SceShellCore unmounts `app0`, and if the overlay is still mounted on top that unmount fails and
SceShellCore calls `abort()` — which would take the whole system down. The watcher is built so that
can never happen:

- **The overlay is unmounted on the app's `NOTE_EXIT`** (which fires at the app's kill, before
  SceShellCore's `ProcessTerm`), and that fast unmount is armed on **every** mount, by either the
  kqueue launch path or the poll loop.
- **The staging run is never mounted.** The first launch after install stages the overlay while the
  app runs and leaves that run unpatched; it does not mount an overlay it would then have to race to
  remove.
- **The first run restarts itself, safely.** After that one-time staging the watcher closes Apple
  Music (a clean system-side close, `sceLncUtilKillApp`), waits until its sandbox is completely gone,
  and relaunches it (`sceSystemServiceLaunchApp`). Because the staging run has nothing mounted,
  closing it cannot trip the abort; the relaunch is an ordinary launch, mounted with the `NOTE_EXIT`
  unmount armed like any other. It happens at most once per install and never touches a run that has
  an overlay mounted. If any step fails, the watcher falls back to a toast asking you to close and
  reopen (or just open) Apple Music manually; creating the file `/data/ps5apple/no_autorestart`
  turns the automatic restart off.
- **No stacking on reload.** If you reload the payload while a mount is live, the new watcher adopts
  the existing overlay (checked with `statfs`) instead of stacking a second layer, and the unmount
  pops every layer and retries transient failures — it never force-unmounts the stock `app0`.
- It verifies the patched byte reads back through the sandbox view before trusting a mount, refuses a
  build whose `launcher.js` hash is not the expected original, and ignores `SIGPIPE` so a dead loader
  socket can't kill it mid-mount.

An earlier build armed the fast unmount only on the pre-staged path, so a lazily-staged first launch
could lose the race and crash; that, and a reload path that stacked a second overlay, were fixed and
validated on-console.

**Toast notifications.** The watcher posts the PS5 system toast (top-right) at each stage so setup is
self-explanatory: *ready* on load, *setting up patch (first run)…*, *patch ready — restarting Apple
Music…*, *patch active — sign in*, and failure / unrecognised-version messages (including a *close &
reopen* / *open Apple Music* prompt if the automatic restart cannot run). It uses
`sceKernelSendNotificationRequest` from libkernel (no SDK header; the request struct is declared in
the source).

## Known quirks

- **The first launch after install restarts once.** The watcher has to stage a ~65 MB overlay the
  first time the app runs, and the app reads its `launcher.js` before staging finishes — so that first
  run briefly shows the stock "sign in / free trial" screen (and "can't connect" if Apple hosts are
  sinkholed). After roughly ten seconds of staging the watcher closes Apple Music and reopens it
  automatically, and it comes up patched; you do not have to do anything. If the automatic reopen
  can't run, a toast asks you to open Apple Music manually — the overlay is already staged, so that
  launch is patched. Either way it is safe: the first run does not crash on close.
- The first 2–3 playback attempts after a cold boot can fail with "the content can't be played… you
  don't have access or it's no longer available", then succeed. This is a native FairPlay/auth
  warm-up race (the auth hand-off is a one-shot startup message with no retry on failure), not an
  entitlement problem; it self-heals once the session warms up. Optional robustness edits are
  documented in [docs/PLAN.md](docs/PLAN.md) but not applied by default pending verification.

## Legal

Independent community project, not affiliated with or endorsed by Apple Inc. or Sony Interactive
Entertainment. Patching the on-console app and altering its sign-in flow runs against both companies'
terms of service. Use it at your own risk, on hardware you own, and only with your own paid Apple
Music subscription. You are responsible for how you use it.

Licensed under **GPL-3.0** (see [LICENSE](LICENSE)); the design is modeled on
[spotless](https://github.com/abhi245y/spotless) (GPL-3.0).

## Layout

| Path | Role |
|---|---|
| `payload/` | The resident watcher ELF: detect launch → verify hash → overlay-mount the patched app0 → unmount on exit |
| `frontend/` | The patch definitions applied to the cached frontend (no Apple code) |
| `hashes/` | Known-good hashes of supported Apple Music app builds |
| `tools/` | Host-side helpers: `build_patch.py` (build the patched frontend), `merge_pkg.py` (join a split retail package) |
| `tests/` | Tests for the host-side tools |
| `docs/` | Research notes and the plan |

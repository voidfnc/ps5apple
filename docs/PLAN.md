# How ps5apple works

A reference for users and contributors: what the patch does, how the delivery payload stays safe,
the setup flows, and the firmware / app-version support story. For installation steps see the
[README](../README.md); for the Apple Music prerequisite see
[INSTALL_APPLE_MUSIC.md](INSTALL_APPLE_MUSIC.md).

---

## 1. The problem

The PS5 Apple Music app ties sign-in to a PlayStation Network account link. On a console that is
signed out of PSN — or where the link flow dead-ends ("You've already linked your account",
`WS-121420-0`) — the app is stuck on a "sign in / start free trial" screen and will not play your
library, even with a valid, paid Apple Music subscription.

ps5apple makes the app usable with **your own Apple ID and your own paid subscription** while the
console stays signed out of PSN. It does this by patching the app's locally cached web frontend so
Apple's own sign-in path is used instead of the Sony PSN-link dialog. Playback still runs through the
console's native player, and Apple's servers still authorise every library and playback request
against your real token — this is not a way to get Apple Music for free.

The design is modeled on [spotless](https://github.com/abhi245y/spotless), the equivalent project for
Spotify. Both apps are web/JS frontends in the same family, so the approach ports directly: locate
the cached bundle, verify it against a known hash, apply a small, fixed set of edits, and let the
native player run unchanged.

---

## 2. What the app actually is

The PS5 Apple Music app is a locally cached MusicKit-JS web frontend (the same lineage as
`music.apple.com`) wrapped around the console's native music core. The two files the patch touches:

- `app/launcher.js` (~1.27 MB, minified) — the main bundle, including the platform config, the
  account store, and the AMSKit bootstrap.
- `app/Metrics.js` (~13 KB, minified) — telemetry setup, which has a boot-time null dereference in
  this configuration.

On the console these live in the app's WebKit disk cache under its sandbox
(`/mnt/sandbox/<TITLE>_000/download0/webkit/diskcache/…`). They are fetched on first launch, so the
app must be installed and opened once, online, before there is anything to patch.

---

## 3. The patch — five edits

The patch is a small, fixed set of edits located by **anchor strings** (short signatures in the
minified bundle). Each anchor must match exactly once; an ambiguous or unrecognised bundle is refused
rather than mis-patched. No Apple code is redistributed — only the anchors (used to find each edit)
and hashes. The reference implementation is [tools/build_patch.py](../tools/build_patch.py); the
on-console patcher [payload/src/seed_patch.c](../payload/src/seed_patch.c) produces byte-identical
output.

1. **first-party-auth** — flip `Config.supportsFirstPartyAuth()` from `false` to `true`, so the app
   uses Apple's in-app sign-in instead of the Sony PSN-link dialog.
2. **account-seed** — inject, at AMSKit bootstrap, a signed-in account record plus a cookie jar
   carrying **your** `media-user-token` into the app's local storage. `account.isSignedIn` becomes
   true with no PSN broker; the app then mints its own developer token and authorises `/me` calls on
   your token (the stock third-party model). The AMSKit storage version is set so the legacy
   migration is skipped.
3. **subscription-gate** — report the subscription as active. Your subscription is real; Apple's
   servers still enforce it on the token for every request. This only works around the app's offline
   subscription probe, which is unreliable on non-Apple hardware.
4. **metrics-null-guard** — a one-token null-guard in `Metrics.js` that fixes a boot-time
   `TypeError` (otherwise surfaced as a generic "couldn't connect to Apple Music" dialog).
5. **delivery** — not a file edit but the mechanism that applies the above: the resident watcher
   detects the app launching, mounts the patched overlay, and unmounts on exit (§4).

Only the `account-seed` edit carries per-owner data (your token and a per-seed UUID), so each user's
patched `launcher.js` is unique. The hash gate therefore pins only the **original** bundle's SHA-256;
post-mount integrity is confirmed by one content-invariant byte (the first-party-auth flip).

---

## 4. Delivery — the resident payload

`ps5apple.elf` is a resident C payload (built with the
[ps5-payload-dev SDK](https://github.com/ps5-payload-dev/sdk), which binds system calls at runtime).
It watches for the Apple Music title launching and overlays a patched copy of the app's `app0` tree:

- On launch it stages a patched overlay (generated on-console from your seed and the stock bundle)
  and `nullfs`-mounts it over the live, read-only `app0` sandbox. The app's `app0/app` subdirectory
  cannot be mounted over directly, so the overlay replaces the `app0` root.
- The patched byte is verified through the sandbox view before the mount is trusted. A build whose
  `launcher.js` hash is not the expected original is refused.

### Why it is safe on app close

The overlay is a `nullfs` mount stacked on the app's live `app0`. When Apple Music exits, SceShellCore
unmounts `app0`; if the overlay is still mounted on top, that unmount fails and SceShellCore calls
`abort()` — which would take the whole system down. The watcher is built so that cannot happen:

- **Fast unmount on `NOTE_EXIT`.** The overlay is unmounted on the app's `kqueue` `NOTE_EXIT` (which
  fires at the app's kill, before SceShellCore's `ProcessTerm`), and that unmount is armed on **every**
  mount — whether the mount came from the early launch-detection path or the poll loop.
- **The staging run is never mounted.** The first launch after install stages the overlay while the
  app runs but leaves that run unpatched, so there is no overlay to race on close.
- **No stacking on reload.** If the payload is reloaded while a mount is live, the new watcher adopts
  the existing overlay (checked with `statfs`) instead of stacking a second layer. The unmount pops
  every layer and retries transient failures; it never force-unmounts the stock `app0`.
- `SIGPIPE` is ignored so a dead loader socket cannot kill the watcher mid-mount.

### Automatic first run

Because the first (staging) launch is intentionally unpatched, the watcher closes Apple Music cleanly
(`sceLncUtilKillApp`), waits until its sandbox is completely gone, and relaunches it
(`sceSystemServiceLaunchApp` with the foreground user). The relaunched run is an ordinary launch,
mounted with the `NOTE_EXIT` unmount armed. This happens at most once per install and never touches a
run that has an overlay mounted. If any step fails, the watcher falls back to a toast asking you to
close and reopen (or just open) Apple Music; creating `/data/ps5apple/no_autorestart` disables the
automatic restart.

Status is reported with PS5 system toasts (`sceKernelSendNotificationRequest`, from libkernel) at each
stage. An emergency helper, `amunmount.elf`, clears a leftover overlay mount in the unlikely event the
main payload dies while the app is running.

---

## 5. Getting your token onto the console

The patch needs your `media-user-token`, which Apple's web MusicKit sign-in mints with no device
attestation (just Apple ID + password + 2FA). It is captured **on the console, from your own signed-in
session**, written to `/data/ps5apple/seed.json` (mode 0600), and never leaves the console. There are
several ways to capture it; all feed the same code path.

- **Phone bookmarklet (desktop/Android browsers).** Sign in at `music.apple.com`, tap a saved
  `ps5apple import` bookmarklet, and the token is sent to the console's LAN HTTP server with a
  top-level form submit (which sidesteps mixed-content and CORS).
- **iOS Shortcut (iPhone/iPad).** iOS Safari blocks `javascript:` bookmarklets, so an Apple Shortcut
  reads the token from an open `music.apple.com` tab and POSTs it. See
  [IOS_SHORTCUT.md](IOS_SHORTCUT.md).
- **On-TV wizard.** If you open Apple Music before capturing a token, the payload opens a full-screen
  setup wizard on the TV in the PS5's own web browser, with a QR code and a live status line.
- **On-TV sign-in (no phone).** The wizard offers a *Sign in on this TV instead* button: the same card
  navigates to `music.apple.com`, you sign in with the controller, and the payload reads the
  `media-user-token` straight from the PS5 WebKit cookie jar
  (`/user/home/<uid>/webkit/shell/NKCookie.jar.db`, a SQLite database read in WAL mode, read-only,
  matched by cookie name only). It is written to `seed.json` exactly as the phone flow writes it.
- **Paste the token.** A fallback box on the setup page accepts the `media-user-token` value directly.

A state-changing request must carry the 6-character nonce shown in the setup toast. Full step-by-step
setup is in the [README](../README.md#install-and-use).

---

## 6. Firmware and app-version support

Two independent questions decide whether ps5apple runs for you: **what firmware the console is on**
(a payload question) and **what Apple Music app version is installed** (a patch question).

### Firmware (the payload)

The payload is built to run across the current jailbreak window, **fw 7.00–14.42**: Relapse on
7.00–13.60 and ElNino on 14.00–14.42, both covering PS5 Slim and Pro. It uses the updated
ps5-payload-dev SDK, whose runtime carries the kernel offsets for 14.00, 14.10, 14.20, 14.22, 14.23,
14.40 and 14.42. The SDK binds system functions at runtime, so **one prebuilt `ps5apple.elf` is
meant to run across that whole range** — there are no per-firmware builds. Sandbox and mount
handling is written defensively: the app sandbox is discovered by scanning `/mnt/sandbox`, and the
live mount is checked with `statfs` rather than assuming a fixed layout.

Only firmware **12.00** has actually been tested. The parts most likely to need attention on another
firmware are the overlay mount onto the live app sandbox and the app-relaunch launch-context ABI; both
are guarded and fall back safely, but only a real test on a given firmware confirms them. Reports from
other firmwares are welcome.

### App version (the patch)

Only Apple Music **01.000.035** is supported — the payload refuses any other build by hash. App
versions map to a *minimum* firmware (`.035`→12.00, `.036`→12.40, `.037`→12.70, `.038`→13.00,
`.039`→14.00), and PlayStation's required firmware is a floor, not an exact match, so **01.000.035 is
expected to install and run on firmware newer than 12.00 and the patch applies unchanged** — tested
only on 12.00 and expected across 12.00–14.42, with the open risk **above firmware 12.40**, where a
reported online media-app license check (`CE-100096-6`) could interfere. See
[COMPATIBILITY.md](COMPATIBILITY.md) for the full version→firmware table and the per-firmware install
ceiling.

Supporting a newer app version needs a fresh dump of that version's bundle and its own patch
definition: the *named* anchors (`supportsFirstPartyAuth`, `isSubscribed`, the AMSKit keys) tend to
survive point releases, but the surrounding minified bytes re-flow on every build, so anchors are
re-validated per version against the original-bundle hash. An unknown bundle is refused, never
corrupted.

---

## 7. Security model

- Your `media-user-token` is a secret. It is captured on the console, written to
  `/data/ps5apple/seed.json` (mode 0600), never logged, never shown in a toast, and never sent
  anywhere except from your own device to your own console over your LAN.
- The capture server is LAN-bound (so a phone can reach it) and protected by a 6-character nonce
  generated at startup. The threat model is accidental cross-device posts on a home network; a
  determined attacker on the same LAN who knew the nonce could at worst inject their own token, giving
  you their Apple Music — no credential is leaked.
- Response headers set `X-Frame-Options: DENY`, `X-Content-Type-Options: nosniff`,
  `Cache-Control: no-store`, `Referrer-Policy: no-referrer`, and a Host-header allowlist blocks
  DNS-rebinding.
- `.gitignore` excludes dumps, build output, logs, tokens, cookies, and `seed.json`.

---

## 8. Known quirks

- **The first launch after install restarts once.** The watcher stages a ~65 MB overlay on the first
  run, and the app reads `launcher.js` before staging finishes, so that run briefly shows the stock
  sign-in screen. After about ten seconds the watcher closes and reopens the app automatically, patched.
  If the automatic reopen cannot run, a toast asks you to open the app manually — the overlay is already
  staged, so that launch is patched.
- **Playback warm-up after a cold boot — FIXED in v0.1.2.** Earlier builds could fail the first two or
  three plays after a cold boot with "the content can't be played… you don't have access or it's no
  longer available", then succeed — a native FairPlay/auth warm-up race (a one-shot startup hand-off
  with no retry). The default patch now re-sends the hand-off at 1.5/4/9 s after music-service init and
  always attaches the music-user-token header (`auth-warmup-retry` + `unconditional-mut-header` edits);
  validated on-console (fw 12.00), plays first try.

---

## 9. License and credits

GPL-3.0. The design is modeled on [spotless](https://github.com/abhi245y/spotless) (GPL-3.0), and that
project's own credits (Spot5, librespot-ps5, PS5Upload) are preserved. The setup page's QR code uses
the bundled [qrcode-generator](https://github.com/kazuhikoarase/qrcode-generator) by Kazuhiko Arase
(MIT, unmodified). The on-TV cookie-jar reader vendors the public-domain
[SQLite](https://www.sqlite.org/) amalgamation.

Independent community project, not affiliated with or endorsed by Apple Inc. or Sony Interactive
Entertainment. Patching the on-console app and altering its sign-in flow runs against both companies'
terms of service. Use it at your own risk, on hardware you own, and only with your own paid Apple Music
subscription.

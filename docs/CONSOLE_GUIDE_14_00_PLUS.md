# ps5apple console guide: firmware 14.00 to 14.42

This guide covers running `ps5apple.elf` on a PlayStation 5 jailbroken with **ElNino** on firmware
**14.00, 14.10, 14.20, 14.22, 14.23, 14.40 or 14.42**. The same build runs on the older Relapse range
(7.00 to 13.60): the payload picks the kernel offsets at runtime, so there is no per-firmware ELF.
For the installation of the Apple Music app itself and for the firmware compatibility matrix see
[INSTALL_APPLE_MUSIC.md](INSTALL_APPLE_MUSIC.md) and [COMPATIBILITY.md](COMPATIBILITY.md).

ps5apple is **not** a jailbreak and does not provide an ELF loader. It assumes the console is already
exploited and that `elfldr` (or Payload Manager) can receive an ELF over the network or from a USB
list. It also assumes an active, paid Apple Music subscription on your own Apple ID. It does not
provide Apple Music for free and does not sign the console in to PlayStation Network.

## 1. What the payload does on the console

`ps5apple.elf` is a resident watcher. Once started it never returns:

- It starts a small HTTP server on the console's LAN address, port `19210`, used for the setup page,
  the on-TV wizard and the token hand-over. Mutating requests require the six-character setup code
  generated at every load.
- It watches for the Apple Music title (`PPSA03622`) launching, detects the app's live sandbox under
  `/mnt/sandbox`, and stages a patched copy of the app's `app0` tree under
  `/data/ps5apple/app0_overlay`.
- On a normal launch (overlay already staged) it `nullfs`-mounts that overlay over
  `/mnt/sandbox/PPSA03622_000/app0`, verifies the patched byte through the sandbox view, and arms an
  unmount on the app's `NOTE_EXIT`. The unmount runs before SceShellCore tears the sandbox down.
- It reports each stage with PlayStation system toasts in the top right corner and writes a log to
  `/data/ps5apple/watcher.log`.

The payload never writes your token into a log or a toast. The seed is stored on the console only,
in `/data/ps5apple/seed.json`, mode 0600.

## 2. Requirements

Before starting, confirm all of the following on the console:

1. Firmware is one of **14.00, 14.10, 14.20, 14.22, 14.23, 14.40 or 14.42**, and the console is
   jailbroken through ElNino. `elfldr` listens on TCP port `9021`; Payload Manager is also fine.
2. The console is **signed out of PlayStation Network**.
3. **Apple Music `01.000.035`** is installed and the tile shows **Play**. The payload refuses any
   other app build by hash. Do not install `.036`, `.037`, `.038` or `.039` on this console for use
   with ps5apple.
4. The app has been opened **once with Internet access** and reached its stock sign-in screen, so
   the web frontend is present under the app sandbox.
5. Automatic app updates are off, so the app cannot be replaced by a newer build.
6. You have an Apple ID with an active, paid Apple Music subscription.
7. You have a phone or a computer on the same LAN only if you intend to use the phone capture path.
   The on-TV path needs nothing but the console and its controller.

## 3. Step 1: load the payload

1. Run the ElNino jailbreak from the console's web browser and wait for the completion message and
   for the ELF loader to come up.
2. Send `ps5apple.elf` to the console. From a PC on the same LAN:

   ```
   nc <ps5-ip> 9021 < ps5apple.elf
   ```

   or add `ps5apple.elf` to the payload list you load through Payload Manager or your autoloader.

3. Expected result on a fresh load with no token and no overlay yet:
   - the watcher starts and logs `ps5apple watcher starting (title PPSA03622)` in
     `/data/ps5apple/watcher.log`;
   - the HTTP server binds port `19210`; if the port is busy the toast
     `ps5apple: setup port 19210 busy. Remote setup unavailable.` appears and the setup pages and
     the on-TV wizard are unavailable for this load;
   - a toast shows the phone setup address and code
     (`ps5apple: prefer a phone or computer? Open http://<ps5-ip>:19210/ (code XXXXXX).`);
   - the last toast stays on screen:
     `ps5apple ready. Open Apple Music to start setup (sign in on your TV).`

If no toast appears at all, the payload did not reach `main`. Check that the ELF loader accepted the
file and that the SDK runtime in the ELF recognises the console firmware; this build carries offsets
for every firmware listed in section 2.

## 4. Step 2: capture your token

You need one `media-user-token` from your own signed-in Apple Music web session. There are two
paths; both end in the same seed file and the same toast
`ps5apple: token imported. Launch Apple Music to sign in.`

### Path A: sign in on the TV (recommended, no phone)

1. Open Apple Music on the console. With no token yet, the watcher opens its setup wizard in the
   console's own browser on the TV at `http://<ps5-ip>:19210/wizard`. This happens once per payload
   load.
2. On the wizard press **Sign in on this TV instead**. The same browser card navigates to
   `https://music.apple.com`.
3. Sign in with your Apple ID and complete two-factor authentication using the controller. Do not
   sign in to PlayStation Network.
4. Apple sets its session cookie in the console browser's cookie jar. The watcher reads the jar at
   `/user/home/<uid>/webkit/shell/NKCookie.jar.db` in read-only mode, matches the cookie by name
   (`media-user-token`, domain containing `apple.com`), and writes `/data/ps5apple/seed.json`.
5. The console toasts `ps5apple: token imported. Launch Apple Music to sign in.` Close the browser
   card.

The cookie jar read is a SQLite WAL-aware read; it does not modify the jar. The token is never
printed, logged, or sent off the console.

### Path B: capture from a phone or computer (alternative)

1. On a phone or computer on the same LAN, open `http://<ps5-ip>:19210/#code=XXXXXX` using the code
   shown in the setup toast. The setup page shows a QR code for the same address.
2. Save the `ps5apple import` bookmarklet.
3. In the same browser, sign in at `https://music.apple.com` with your Apple ID and two-factor
   authentication.
4. Run the `ps5apple import` bookmarklet on the Apple Music page. The page submits the token to the
   console and lands on the success page; the console toasts `ps5apple: token imported. Launch Apple
   Music to sign in.`
5. If the bookmarklet is not available (iOS Safari blocks `javascript:` bookmarklets), use the iOS
   Shortcut described in [IOS_SHORTCUT.md](IOS_SHORTCUT.md), the on-TV path above, or paste the token
   into the setup page.

Re-seeding works the same way at any time; the token lasts roughly 180 days. Re-seeding resets the
first-run staging state so the next Apple Music launch stages a fresh overlay.

## 5. Step 3: first launch, staging and automatic restart

With a seed present and no overlay yet, the first Apple Music launch after seeding works as follows:

1. The watcher detects the title launch and reports
   `ps5apple: setting up patch (first run, ~15s). Please wait...`
2. It reads the stock `launcher.js` and `Metrics.js` from the app sandbox, regenerates the patched
   files in C from the stock originals and the seed, and copies the rest of the `app0` tree into
   `/data/ps5apple/app0_overlay`. The original files are kept under `/data/ps5apple/originals/`.
   The `launcher.js` hash gate refuses any build other than `01.000.035`.
3. This staging run is **never mounted**. The app has already read the stock frontend, so the run
   stays on the stock sign-in screen (safe, just unpatched).
4. When staging completes, the watcher closes the app cleanly with `sceLncUtilKillApp` after a short
   toast (`ps5apple: patch ready - restarting Apple Music...`), waits for the process and its sandbox
   to disappear, then relaunches the title with `sceSystemServiceLaunchApp` using the foreground
   user.
5. The relaunched app is an ordinary launch: the watcher mounts the overlay over
   `/mnt/sandbox/PPSA03622_000/app0`, verifies the patched byte through the sandbox view, arms the
   `NOTE_EXIT` unmount, and toasts
   `ps5apple: patch active - sign in with your Apple ID.` The app starts with Apple's own sign-in and
   recognises your existing subscription.

The automatic restart runs at most once per install and seed. If it cannot run (for example the
`/data/ps5apple/no_autorestart` file exists, or a safety guard fails), the watcher falls back to a
toast asking you to close and reopen Apple Music; the next launch is then mounted normally. If the
installed app is not `01.000.035`, the hash gate refuses to stage and posts
`ps5apple: patch not applied (version not recognized)...`, and a token-free diagnostics report is
written to `/data/ps5apple/diag/latest.txt` (also served at `http://<ps5-ip>:19210/diagnostics`).

## 6. Step 4: everyday use

- Keep the watcher loaded while you use the app. On every launch of the staged overlay the watcher
  mounts `app0_overlay` and unmounts it on the app's exit. Nothing is left mounted when Apple Music
  is closed.
- Reloading `ps5apple.elf` while a mount is live adopts the existing overlay (checked with `statfs`)
  instead of stacking a second one; the unmount removes every layer and never unmounts the stock
  `app0`.
- Reopen the app as often as you like. No staging happens again until the seed changes or the app
  is reinstalled.
- The payload is not persistent across a console reboot. After a reboot, run ElNino again and resend
  `ps5apple.elf`, or add it to your autoloader list.
- A full-screen message or an error dialog from the app about playback means the app could not use
  the token; re-seed and relaunch. If a launch ever fails before mount, wait a few seconds, close
  Apple Music, and open it again.

## 7. Verifying the 14.00 to 14.42 port on the console

Use these checks to confirm the payload is running natively on the new firmware:

1. After loading `ps5apple.elf`, a system toast must appear. This proves the SDK runtime initialised
   the payload on this firmware and the entry point ran.
2. `http://<ps5-ip>:19210/` must answer with the setup page, and `/status` must return HTTP 200 with
   the JSON status (`seeded`, `expiresAt`). The on-TV wizard is at `/wizard` and the diagnostics
   page at `/diagnostics`.
3. `/data/ps5apple/watcher.log` must contain the watcher start line, the HTTP server line with the
   setup code, and later the staging and mount lines (`mount attempt`, `patch active`).
4. Open the diagnostics page or read `/data/ps5apple/diag/latest.txt`. In this build the report
   carries the console firmware in the `[console]` section as `fw=<version>`, for example `fw=14.42`;
   earlier builds reported `unknown`.
5. While Apple Music is running with the overlay mounted, `statfs` on
   `/mnt/sandbox/PPSA03622_000/app0` reports `f_mntfromname` equal to `/data/ps5apple/app0_overlay`.
   After closing Apple Music the mount must be gone and SceShellCore must not abort.
6. After the first staged restart, the app must show the signed-in library and an active
   subscription, and play a track on the first attempt.

## 8. Troubleshooting on the console

- **No toast after sending the ELF.** The payload did not start. Confirm the ELF loader accepted the
  file and that the firmware is on the list in section 2. Reload the ELF and watch for the first
  toast.
- **`patch not applied (version not recognized)`.** The installed Apple Music build is not
  `01.000.035`. Install that exact build, open it once online, and relaunch the payload. Newer
  builds (`.036` up to `.039`) are not patched.
- **`setup port 19210 busy`.** Another process holds the port, so the setup pages cannot be served
  for this load. Close it and reload the payload. The on-TV wizard is served by the same port, so it
  needs the port free as well.
- **`patch setup failed`.** Staging failed; the toast points at the diagnostics page. The report in
  `/data/ps5apple/diag/latest.txt` lists file sizes, hashes and anchor offsets without any token.
- **The overlay is still mounted and the watcher died.** Load `amunmount.elf` once to clear the
  leftover mount. Do not let Apple Music exit while an overlay is mounted on top of `app0`.
- **`CE-100096-6` when launching the app.** Community reports describe an online media-app licence
  check starting at firmware 12.60. Apple Music is not named in those reports and the behaviour is
  unverified; if it blocks the app on your firmware, ps5apple cannot work around it.
- **Setup code changed.** The six-character code and the setup URL are regenerated at every payload
  load. Reload the setup page on the phone and update the saved bookmarklet.

## 9. Current limitations

- Only Apple Music **`01.000.035`** is supported. The `01.000.039` build, which requires firmware
  14.00, has a different web frontend and is refused by the hash gate; supporting it needs a dump of
  that bundle and its own patch anchors.
- Firmware 14.00 to 14.42 support is built into the packaged ELF through the updated
  ps5-payload-dev SDK, whose runtime carries the kernel offsets for those builds. Hardware
  validation in the project was performed on firmware 12.00; on 14.x use the checks in section 7
  and report the diagnostics output if anything fails.
- The staging run is unpatched by design and the first launch after seeding restarts once. This is
  expected behaviour, not a fault.
- The payload does not bypass a subscription, does not add a PSN login and does not provide a
  jailbreak or an ELF loader.

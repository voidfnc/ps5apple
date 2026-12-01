# payload/

The resident watcher ELF that delivers the patched frontend on the console. It contains no Apple
code; the design derives from spotless (GPL-3.0).

## What it does

1. Watches for the Apple Music title (`PPSA03622`) launching (a `kqueue` `NOTE_EXEC` watch on
   SceSysCore, so it wins the race with the app's first read of `launcher.js`), with a poll loop as
   a backup detector.
2. When the overlay is already staged, `nullfs`-mounts the patched copy of the app's `app0` tree over
   the read-only sandbox mount `/mnt/sandbox/PPSA03622_000/app0`, and verifies the patched byte reads
   back through the sandbox view.
3. Unmounts when the app exits — on the app's `NOTE_EXIT` (which fires at the app's kill, before
   SceShellCore's `ProcessTerm`), so the overlay is always gone before the system tears the sandbox
   down.
4. On the **first run** (the launch that stages the overlay, which is itself unpatched), closes the
   app via `sceLncUtilKillApp` and relaunches it via `sceSystemServiceLaunchApp` with a launch
   context carrying the foreground user (`sceUserServiceGetForegroundUser`), so the user never has to
   close and reopen by hand. The relaunch is picked up by the normal launch path in step 1 and
   mounted like any other launch.
5. Posts PS5 system toasts at each stage (ready / setting-up / restarting / patch-active / errors,
   plus a manual close-and-reopen prompt as the fallback) via `sceKernelSendNotificationRequest`.

The overlay is staged once (the app's `app0` must be populated, i.e. the app has run at least once).
Staging **gates on the installed `launcher.js` hash** — it refuses to touch a build whose SHA-256 is
not the expected original, so an app update cannot be silently mis-patched. Staging copies the stock
`app0`, then overwrites `app/launcher.js` and `app/Metrics.js` from the patch sources under
`/data/ps5apple/real_upper/app/`, so both edits survive a re-stage.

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

`src/ps5apple.c` pins the target build. The defaults are the minimal first-party-flip build. For the
full offline-subscription build, run `tools/build_patch.py`, then set the `PATCHED_SHA256` and
`LAUNCHER_SIZE` it prints:

```
#define PATCHED_SHA256 "<from build_patch.py>"
#define LAUNCHER_SIZE  <from build_patch.py>LL
```

## Build

With the [ps5-payload-dev SDK](https://github.com/ps5-payload-dev/sdk) on `PS5_PAYLOAD_SDK`:

```
cd payload
make
```

Produces `ps5apple.elf` (git-ignored). Send it with your ELF loader after staging the patched
`out/launcher.js` and `out/Metrics.js` as the overlay's patch sources.

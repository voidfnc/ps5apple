# ps5apple payload — delivery design

How the one-byte `launcher.js` patch (see `frontend/patches/applemusic-PPSA03622-01.000.035.json`)
gets applied on a jailbroken PS5 (fw 12.00). The app's JS lives in a **read-only** PFS mount
(`/mnt/sandbox/PPSA03622_NNN/app0/app`) that the app loads directly — there is no writable cached
copy to swap (the key divergence from spotless, which swaps a file in Spotify's writable WebKit
download cache). So we overlay the patched file at launch rather than editing in place.

No Apple code ships in this repo. The patched `launcher.js` is built on the user's machine from
their own dump and staged to the console; the payload verifies it against the manifest hashes.

## Recommended: launch-triggered unionfs overlay (BackPork / ShadowMountPlus pattern)

Both BackPork and ShadowMountPlus (SMP) do exactly this class of mount and are documented working
on 12.00. Evidence is from their source (see Sources).

### Staging (console `/data/ps5apple/`)
- `overlay/launcher.js`  — the patched file (upper layer; dir 0755, file 0644 so the sandboxed app can read it).
- `original.launcher.js` — backup of the genuine file.
- `manifest`             — sha256 + length of original and patched, and expected app version `01.000.035`.
- `watcher.log`.

### Lifecycle (copy spotless `payload/watcher.c`)
- Hash-gate: refuse unknown versions (sha256 of the live `launcher.js` must equal the manifest original).
- Back up before changing anything; atomic writes (temp + rename); single-instance guard; user notify; separate restore path.
- Rename the process (`thr_set_name`, as BackPork does); kill any previous instance at startup.

### Launch detection (BackPork `main.c`, SMP `sm_game_lifecycle.c`)
1. Find `SceSysCore.elf` pid by scanning the process list (`sysctl {1,14,8,0}`).
2. kqueue `EVFILT_PROC` on it with `NOTE_FORK|NOTE_EXEC|NOTE_TRACK`; on `NOTE_CHILD` record the child pid;
   on that child's `NOTE_EXEC` call `sceKernelGetAppInfo(pid,&info)` and read the 9-char `title_id`.
3. Also run a redundant poll thread over `/mnt/sandbox` for `PPSA03622_*` so a missed kqueue event
   doesn't leave us unpatched.

### Mount sequence on a PPSA03622 exec
1. Resolve the highest-index `/mnt/sandbox/PPSA03622_NNN` (BackPork/SMP both scan upward).
2. If sandbox / `app0/app` not present yet, retry with short backoff (1–2 ms steps, ~2 s cap).
3. Confirm `app0/app/launcher.js` sha256 == manifest original; refuse otherwise.
4. `statfs` the target; if already `unionfs` (f_mntfromname shows `<above>:path`), skip.
5. nmount (iov): `fstype=unionfs`, `from=/data/ps5apple/overlay`,
   `fspath=/mnt/sandbox/PPSA03622_NNN/app0/app`, `copymode=transparent`, flag `MNT_RDONLY`.
   - FreeBSD unionfs: `from` = upper layer, mount point = lower; lookup is upper-first. A read-only
     upper and a read-only lower both work (SMP uses a read-only PFS path as `from`, and passes
     `MNT_RDONLY` when the lower is read-only).
   - **Directory-only**: mount over the *directory* containing `launcher.js`; the upper dir holds
     only `launcher.js`, everything else falls through. No source mounts over a single file.
6. Read back `.../app0/app/launcher.js`; confirm it equals the patched hash; notify user.
7. Register `NOTE_EXIT` on the app pid.
8. On exit: `unmount(fspath, MNT_FORCE)`; treat `ENOENT`/`EINVAL` as success; on `EBUSY` use
   BackPork's wait-for-`app0`-to-disappear (≤30 s) then retry, with recursive `rmdir` cleanup ready.

### Load order
- The overlay is a pure kernel VFS op; it does not need kstuff.
- Order: ELF loader / jailbreak → kstuff (only if the app needs it) → this watcher. Anything before
  the app launches is fine.
- Do NOT run alongside ShadowMountPlus (their fakelib mounts conflict; both only touch titles with a
  `fakelib`, so they should stay clear of Apple Music, but don't run both). Mind SMP's
  `kstuff_game_auto_toggle`.

## Fallback: run the app from writable storage (ShadowMountPlus)
- SMP folder install: a folder with `sce_sys/param.json` + `eboot.bin` is nullfs-mounted at
  `/system_ex/app/<TITLE>`; being plain writable storage, edit `launcher.js` once and the problem
  is gone (no race, no runtime hook).
- For image-backed titles, SMP's `<scanpath>/backports/<TITLE_ID>/` unions a dir over the image
  mount before the nullfs link — a zero-race overlay with no custom code (images only, `sm_filesystem.c`).
- Cost: full app extraction + re-registration (`app_install_all` on 12.00+), and the PSN-free fake
  activation must still hold for a folder-registered title.

## Rejected
- Fake PKG repack: needs a new PFS image (`mkpfs`) + fake-signed container + kstuff fpkg support
  (unreliable here). Overkill vs the fallback.
- Runtime WebProcess heap patch: cross-process write + precise timing before JSC compiles
  `supportsFirstPartyAuth`; brittle. No prior art.

## Open risks — must test on console before trusting the overlay
1. Teardown of a union **inside `app0`** (novel; BackPork's sits in `common/lib`): may `EBUSY` and
   leak `/mnt/sandbox/PPSA03622_000` (next launch becomes `_001`). Test unmount timing; keep cleanup ready.
2. What `app0` really is (nullfs over PFS?) — run SDK `mntinfo` with the app open; find which pid
   opens `launcher.js` and the exec→read gap.
3. Directory-only mount requirement; measure the real race window.
4. Does the app integrity-check `launcher.js` / its bundle? (If yes, overlay is detected — pivot to fallback.)
5. Unknown iov flags SMP uses (`notime`/`noatime`): start with BackPork's minimal iov + `copymode`.
6. No reboot persistence / breaks on app update past 01.000.035: payload must be resident each boot.

## Licence
BackPork, ShadowMountPlus and the ps5-payload-dev SDK samples are GPL-3.0; code lifted from them
carries GPL-3.0 attribution. This project is already GPL-3.0 (derives from spotless).

## Sources
- BackPork: README, `main.c` (github.com/BestPig/BackPork)
- ShadowMountPlus: `sm_fakelib.c`, `sm_game_lifecycle.c`, `sm_filesystem.c` (`mount_backport_overlay`,
  `mount_title_nullfs`), README (github.com/drakmor/ShadowMountPlus)
- spotless: `payload/watcher.c`, `docs/DEVELOPMENT.md`, `INSTALL.md` (github.com/abhi245y/spotless)
- FreeBSD `mount_unionfs(8)`
- ps5-payload-dev SDK samples: `install_app`, `mntinfo` (github.com/ps5-payload-dev/sdk)

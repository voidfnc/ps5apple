# ps5apple — research & plan

_Started 2026-11-30. This is the working plan; it gets revised as findings land._

> **STATUS — SOLVED + DELIVERY HARDENED (2026-11-30).** The frontend patch works AND the delivery
> watcher is safe and validated on-console: fresh first launch stages the overlay and stays
> unpatched but closes clean, the second launch is patched and closes clean, zero `abort` in klog,
> and the watcher posts on-screen toasts at each stage. The crash was SceShellCore `abort()` on app
> close when our overlay was still stacked on `app0`; the fix arms the fast `NOTE_EXIT` unmount on
> every mount. A fable code review then closed a second crash path (payload reload stacking a second
> nullfs layer) and other gaps: adopt-don't-stack via `statfs`, looping/verified unmount with retry,
> pid-keyed teardown, true stage-only first run (no mount on the staging run), stage-once guards,
> `SIGPIPE` ignore, plus the toast notifications.
>
> **(patch) SOLVED (2026-11-30).** Working on fw 12.00 / Apple Music 01.000.035: the console signs
> in with the owner's Apple ID, recognises the active paid subscription, loads the real library and
> playlists, and plays — signed out of PSN. The solution was not the single "PSN-link gate" flip this
> plan first assumed. The real blocker was that the in-app QR sign-in never persists an account
> offline (`account.isSignedIn` stays false, the master gate), so the fix **seeds** a signed-in
> account plus a cookie jar carrying the owner's `media-user-token` directly into the app's local
> storage, flips `supportsFirstPartyAuth`, reports the subscription active, and guards a boot-time
> `Metrics.js` TypeError. The app then mints its own developer token offline and authorises `/me` on
> the token (Bearer + `media-user-token` cookie). Edits: `frontend/patches/`. Build: `tools/build_patch.py`.
> Delivery: the `payload/` watcher. Known quirk: a native FairPlay/auth cold-start race makes the
> first 2–3 plays fail, then self-heals. Sections below are the original research trail, kept intact.

## 1. Goal, stated precisely

Make the PS5 Apple Music app usable while the console is **signed out of PlayStation Network**, signed
in with the owner's **own Apple ID and paid subscription**, with playback still going through the
console's native player.

Two patch variants exist and they are not the same thing:

| Variant | What it fixes | Who it helps |
|---|---|---|
| **A. Decouple from PSN** | Apple's own sign-in completes with no PSN link required at all | Anyone running the console PSN-offline — **this is the target** |
| B. Repair the link bug | The "already linked" / WS-121420-0 dead end for people who have both accounts | Still signed in to PSN; a smaller goodwill patch |

Variant A is the goal. B may fall out of A for free, since both live in the same gate; treat it as
a bonus, not a requirement.

## 2. Why spotless is the template

spotless patches the on-console Spotify app, which runs a web frontend out of the app's local cache.
Its whole pipeline is reusable because the Apple Music PS5 app is built the same way — a web/JS
app in the MusicKit JS family (same lineage as music.apple.com):

```
wait for cache  →  verify against known hashes  →  back up  →  minimal JS edit  →  native player runs
```

No Spotify code lives in the spotless repo or payload; only edits and hashes. ps5apple mirrors that
exactly. Forking its scaffolding means staying GPL-3.0 and crediting it.

spotless's own tagline is "Your music. Your console. No PSN required." — that is variant A, already
shipped for Spotify. ps5apple is therefore a **re-targeting of a proven design**, not a new idea.
The function-by-function read of its payload is written up in §6.

## 3. Console reality (read from the test console, 2026-11-30)

The plan ps5apple started from assumed a 12.00 console "cannot run or even be used to build this".
Reading the actual hardware says otherwise.

- **Payload capability is confirmed on 12.00** (live read 2026-11-30, kernel `12.00`, helper
  running with elevated credentials). Payload Manager v0.6.3 is present with a working autoload
  chain (kstuff, klogsrv, nanoDNS), alongside WebKit Autoloader v0.8.4 and Patch Manager. The
  usual "no public 12.00 exploit" caveat does not apply to this hardware, and the ELF loader
  spotless expects is exactly what is here.
- **Apple Music is NOT installed.** Confirmed from the filesystem, not just the helper's title
  list: no Apple Music entry in `/user/app`, `/system_ex/app`, or `/mnt/sandbox`. This makes the
  §5 dependency concrete — and **this console cannot sign into the PS Store**, so it has to be
  installed via the PSN-free path in §10 and launched once (with internet) before its cache can be
  read.
- **Title ID: `PPSA03622`** (ProsperoPatches listing: publisher Apple Inc., content ID
  `EP6365-PPSA03622_00-1110386640607292`). That is an **EU** listing; media apps usually share one
  PPSA across regions, but other stores are **unconfirmed** — verify against whatever the console
  actually installs. **Version to install: `01.000.035`** — the highest build that runs on 12.00
  (§10). Projected cache root, to confirm once installed:
  `/mnt/sandbox/PPSA03622_000/download0/webkit/diskcache/Version N/`.

## 4. Mechanism hypothesis

1. The PS5 Apple Music app is a locally cached MusicKit-JS web frontend.
2. The blocker is a **PSN-link gate**: the app insists the console account be linked before (or as
   part of) the Apple sign-in, and that gate is where the "already linked" / WS-121420-0 failure
   path throws.
3. Apple's actual authentication (QR / device sign-in handing back a media-user-token) is
   independent of PSN and works on its own.
4. Therefore the smallest useful patch is: **neutralise the PSN-link requirement in the cached JS so
   the normal Apple sign-in completes**, and let the native player run unchanged.

Everything in §5 is about confirming or killing this hypothesis before writing a byte of patch.

## 5. Build path

1. **Dissect spotless.** Read `payload/`, `frontend/`, `tools/`, `tests/`. The valuable part is how
   the payload locates the cache, hash-checks it, backs it up and applies edits safely. → §6.
2. **Orient in the public bundle first (no console needed).** Study the public music.apple.com
   bundle to learn the auth flow: MusicKit JS, the QR/device sign-in handoff, the
   media-user-token. This can start right now.
3. **Dump the console's copy.** On the test console, dump the Apple Music app's cached frontend
   (HTML/JS) and diff it against the public bundle to find the console-specific PSN-link gate and
   the exact spot the "already linked" path throws.
   - **Dependency:** Apple Music must be installed, and this console **cannot sign into the PS
     Store** — so the PS Store route is closed. The PSN-free install path is §10.
   - Dumps are **untrusted, proprietary data**: keep them out of the repo (gitignored), in their
     own directory, and never run tooling from inside that directory.
4. **Design the minimal patch.** The smallest edit that disables the gate. Surgical on purpose —
   a small, fixed edit set is what makes the hash-verify-and-restore model safe.
5. **Wrap as an ELF payload** reusing spotless's wait → hash → back up → apply logic, with our own
   hash set for the Apple Music builds we support.
6. **Tests + known-hash list**, so the payload refuses an unexpected app build instead of corrupting
   it.

## 6. Port target — from the spotless deep-read (2026-11-30)

Source: <https://github.com/abhi245y/spotless> — author `abhi245y`, GPL-3.0, a C payload plus
Python tooling. Ships no Spotify code: patch logic, its own injected JS shim, and a hash list.

The pipeline splits cleanly into **app-agnostic machinery** and **a handful of app-specific pins**.
That split *is* the port: keep the machinery, swap the pins.

### Machinery — reuse unchanged (the real engineering value)

- **Watcher loop** (`payload/watcher.c`): ~1 pass/s for up to 600 s. Each pass reads the salt,
  scans the cache, classifies. Already patched → exit; ambiguous or unrecognised → abort. Then it
  requires the app's native backend process to be alive and enforces a ~5 s stability settle before
  acting (`ready_state.h`).
- **SHA-256 everywhere** (`digest.h`): the original bundle must match a pinned source digest; the
  rebuilt record must match a pinned patched digest — checked **before and after** writing. The
  build tool refuses an unknown frontend version outright.
- **Exclusive backups**: `original.record`, `patched.record` and `record-path` in a working dir
  (`/data/spotless`), each opened `O_CREAT|O_EXCL|O_NOFOLLOW` mode 0600 and fsynced. An existing
  backup must byte-match or the run fails — an interrupted backup is kept for inspection, never
  silently adopted.
- **Atomic swap** (`atomic_cache.h`): write a `.tmp` beside the record, copy in 8 KiB chunks, clone
  uid/gid/mode, fsync, verify the live record's dev/inode/mode are unchanged since the first
  `lstat`, `rename()` into place, verify. Temp unlinked on any failure.
- **Watchdog**: a forked child SIGKILLs the parent after 25 s if a cache op hangs.
- **Mirror Restore ELF** (built with `-DSPOTLESS_RESTORE`): re-derives the patched record from
  `original.record`, demands a byte-for-byte match, then restores the original.
- **Host tests** compile the core with ASan/UBSan; a **release guard** refuses to package any ELF
  that embeds vendor frontend code.

### App-specific pins — everything ps5apple changes

1. **Cache root.** Spotify: `/mnt/sandbox/PPSA05688_000/download0/webkit/diskcache/Version 16/`,
   with an 8-byte `salt` file, partition dirs `Records/<40-hex>/`, and record files
   `Resource/<40-hex>`. `cache_format.h` is a parser for WebKit disk-cache **"Version 16"**.
2. **Backend-alive probe.** Spotify: `/mnt/sandbox/NPXS40201_000/app0/eboot2.bin` must exist AND
   exactly one running process named `CustomMusicCore` must be found via `sysctl`.
   **CONFIRMED 2026-11-30:** Apple Music uses the **same `CustomMusicCore`** process (it is the
   shared PS5 music core), running under **NPXS40186** on this firmware (Spotify's was NPXS40201).
   So swap #2 is just: re-point the eboot path to the NPXS40186 sandbox; the process name is
   unchanged. Confirmed live (`CustomMusicCore` pid 111, title NPXS40186, while Apple Music ran).
3. **Resource identifiers.** Three pinned CDN URLs — main JS, vendor JS, CSS — on `tv.scdn.co`,
   pinned to one Spotify build.
4. **Two SHA-256 pins.** The original bundle's digest and the patched bundle's digest.
5. **The edits.** `payload/ui_patch.h` is **generated**: an `sp_edits[]` table of
   `{offset, length, insert_length, insert}` byte-splices of injected JS (Spotify has six: five
   insertions, one replacement), produced by `frontend/standalone/build_patch.py` from
   anchor-based find/replace rules where each anchor must match **exactly once**, with overlap
   rejected and edits applied in reverse offset order by plain string slicing — no JS parser.
   Spotify's six set a standalone-auth flag, inject `standalone-shim.js`, and skip the Sony/PSN
   account-linking scope. Native playback is untouched.

### Design fact that shapes everything: edits are byte-splices, not diff files

The patch is a table of exact byte offsets plus inserted JS, pinned to one bundle's SHA-256. That
is *why* the hash gate is load-bearing — a different bundle shifts every offset — and it means the
hash list **rots on every Apple Music frontend update** until the edits are regenerated (§8).

### Build / run

- **Toolchain:** `ps5-payload-dev/sdk` (env `PS5_PAYLOAD_SDK`) + LLVM/Clang (env
  `SPOTLESS_LLVM_BINDIR`, see `tools/sdk_llvm_config.sh`). `sh tools/build_payload.sh` →
  `Spotless.elf` + `Spotless-Restore.elf`. Host tests need Clang with ASan/UBSan, Node.js, Firefox.
- **Launch:** install the pinned app version → load the ELF once per jailbroken session via Payload
  Manager → wait on the app's login screen for the "patch installed" notification → fully close and
  reopen the app → sign in. Persists across reboots because it edits the on-disk cache.
- **Firmware:** tested on FW 13.00 with Spotify 01.017.000. Community: 13.60 / 12.70 / 9.60 work;
  13.40 / 13.20 / 11.20 / 9.00 do not. **12.00 is in neither list** — untested territory for
  spotless itself. The on-disk-cache mechanism is not firmware-specific; what matters is the
  exploit chain (we have one) and which app version runs on 12.00.

### What ps5apple does differently — the five swaps

1. **Re-point cache discovery** to the Apple Music app's own title-ID sandbox and its WebKit
   `diskcache/Version N/`. **Verify Apple Music uses the same "Version 16" layout first**; if it
   does not, re-port `cache_format.h` / `frontend/cache-analysis/` before anything else.
2. **Re-point the backend-alive probe** to Apple Music's native backend eboot path and process name.
3. **Re-pin identifiers and hashes** — the MusicKit-JS app's cached bundle URLs
   (music.apple.com-family CDN) and fresh source/patched SHA-256 digests for one pinned build.
4. **Rewrite the edits** as MusicKit-JS anchors plus our own shim: the authorize() / user-token flow
   and whatever gates sign-in on the PSN link. New anchor rules in a ported `build_patch.py` and
   our own shim; regenerate `ui_patch.h`.
5. **Keep machinery, licence and build env; rebrand.** Reuse the loop / SHA / backups / watchdog /
   atomic swap / Restore ELF untouched; keep GPL-3.0 with attribution and dated change notes; keep
   the vendor-code release guard; rename the working dir (e.g. `/data/ps5apple/`). Ship patch
   logic, our JS and the hash list — nothing of Apple's.

### Licence obligations (GPL-3.0 derivative)

Stay GPL-3.0 (check the file headers for an "or later" clause); ship the complete corresponding
source; preserve all copyright and licence notices plus `LICENSE`; state significant changes with
dates; keep the no-warranty disclaimer; add no further restrictions; preserve spotless's own credits
(Spot5, librespot-ps5, PS5Upload). It is GPL, not AGPL: distributing our ELF triggers the duties,
console use alone does not.

## 7. Clean-hands posture

- Ship **no Apple code** — patch logic and hashes only. Dumps stay local and gitignored.
- No accounts or subscriptions distributed. Test with the owner's own paid subscription.
- GPL-3.0 (inherits from spotless); credit spotless.
- Be clear-eyed: patching the on-console app and altering the link flow runs against both Sony's
  and Apple's terms. The GPL + no-proprietary-code + own-subscription combination is the
  clean-hands version of this, not a loophole. Independent project, not affiliated with Apple or
  Sony Interactive Entertainment; use at your own risk.
- **Document the grey honestly.** Fetching Sony's own CDN copy of a free app for your own console
  is clean; mirroring or rehosting it, or shipping "No-PSN"/modified packages, keys or a licence
  bypass, is not — this project does none of that. Fake account activation, though, *is* a
  circumvention of Sony's entitlement check even for a free app, and Sony's terms prohibit it. We
  describe it because it is the only way the app runs on a PSN-offline console; we do not ship it,
  and a jailbroken console should stay off PSN.

## 8. Open questions

**Must answer before any patch work (all live reads on the console):**

1. ~~Apple Music's title ID, and is it installed?~~ **Answered 2026-11-30:** `PPSA03622` (EU
   listing; other regions unconfirmed), and it is **not installed** — see §3.
2. **Does its WebKit disk cache use the same "Version 16" layout** spotless parses? Check
   `/mnt/sandbox/PPSA03622_000/download0/webkit/diskcache/` after one launch. A different version
   means `cache_format.h` is re-ported before anything else.
3. **Its native backend**: the eboot path and the process name to use as the alive-probe (Spotify's
   is `CustomMusicCore`). Needs the app running.
4. **Is the PSN-link gate JS-only**, or also enforced natively / server-side? If any of it is
   native or server-side, a JS-only patch is insufficient and the scope changes. **This is the
   make-or-break question.**
5. Does Apple's QR/device sign-in actually complete with the gate removed, or fail later — e.g. a
   token exchange that expects a PSN identity?

**Operational:**

6. **Firmware.** ~~Which Apple Music version runs on 12.00?~~ **Answered:** `01.000.035` is the
   12.00 ceiling (§10). Still open: does its cached frontend differ from the newer builds' (which
   decides whether a hash list for .035 is long-lived)? 12.00 remains untested for spotless itself.
7. **Hash-list rot.** Edits are byte-offset splices pinned to one bundle's SHA-256, so every Apple
   Music frontend update breaks the pin until regenerated. How often does it update?
8. ~~Does the standalone patch PKG register with no base?~~ **RESOLVED 2026-11-30 — YES.** Preflight
   read `not_installed`, category `gd` (full app, not a patch), no `base_missing`. The merged pkg
   installed cleanly as `PS5GD`, `verdict: installed`, Sony rc 0, full 136,249,344 B delivered.
   Lands at `/user/app/PPSA03622/app.pkg` (+ app.json/xml/pbm) with metadata in
   `/user/appmeta/PPSA03622/`. **Risk #1 is retired.**
9. **Fake-activation reliability on 12.00.** Does the standalone activator take on the first try,
   and does the app launch to Play rather than "View product"?

## 9. Next steps, in order

1. **Install Apple Music `01.000.035` via the PSN-free path (§10)**, then launch it once *with
   internet* so it fetches its frontend into the cache. Concretely:
   1. In a normal browser open `prosperopatches.com/PPSA03622`, expand **Patch 01.000.035**
      (FW 12.00.00.43), copy the manifest `.json` / `_sc.pkg` link. **Confirmed 2026-11-30:** the
      automated in-app browser trips Turnstile ("Verification failed"), so this must be done in the
      owner's own Chrome, or with `fetchpkg-gui` (which embeds the site in a real browser window so
      the human clears Turnstile once, then auto-downloads + merges from Sony's CDN). The 035 entry
      on the page: 129.9 MB, Required FW 12.00.00.43, added 2025-09-25 — matches the research.
   2. **DONE 2026-11-30.** User cleared Turnstile in their own Chrome and pasted the Sony CDN
      links. Pieces downloaded to `C:\Users\v\Downloads\AppleMusic-PPSA03622\` (outside the repo):
      main `.pkg` 110,755,840 B (`\x7fFIH`, sha `7c47e19b…`), `_sc.pkg` 25,493,504 B (`\x7fCNT`,
      sha `60f3ae68…`), `.crc` 8,316 B (= 2079 × 4). `sgst` host's TLS cert is untrusted by
      Windows schannel → fetched cert-unverified, which is safe because every byte is then checked
      against the `.crc` and param.json. `tools/merge_pkg.py` merged + verified all 2079 CRC32C
      blocks → **`C:\Users\v\Downloads\AppleMusic-PPSA03622-merged.pkg`** (136,249,344 B, sha
      `f3fa0468…`), version 01.000.035, required FW 0x1200…. **DELTA CAVEAT:** the main `.pkg` sha
      equals the stated `-DP.pkg` sha and Target Content Version is 01.000.008 → this is a patch
      keyed to base 008, so the install may demand a base (Risk #1 / §8 Q8). The install is the
      test.
   3. Account: **already satisfied.** Use the activated local account (slot 1) — verified activated
      via a real PSN link (`/api/profile/info`: `activated=true`, `offline_activated=false`), so installed apps
      show Play, not "View product", with no activation workaround needed. Just set Auto-Download
      off.
   4. Install via Debug Settings → Package Installer (USB exFAT root) or ps5upload. If it shows
      "View product", the activation didn't take — redo step 3 and reboot. If it installs nothing,
      §8 Q8 has bitten and we stop to rethink.
   5. Confirm the installed version is 01.000.035, launch once, then the live reads below.
   (The console cannot sign into the PS Store; nanoDNS is verified clear for Apple's hosts — §10.)

   **RESULT (2026-11-30): INSTALLED & VERIFIED.** readiness ready → install_pkg host_file stream →
   `verdict: installed`, PS5GD, rc 0, 8.2 MB/s. `games_installed` shows "Apple Music"; app.pkg on
   disk matches the merged file; appmeta (icons, param.json) present. Next: launch once on the
   activated account (with internet) to populate the WebKit cache, then dump + locate the frontend (§5 step 3).
   Then the live reads: list `/mnt/sandbox/PPSA03622_000/download0/webkit/diskcache/` for the
   cache version (§8 Q2); with the app running, identify its backend process (§8 Q3); confirm the
   title ID the console actually installed matches.

   **LAUNCH ATTEMPT (2026-11-30): crashed CE-108255-1. ROOT CAUSE (klog forensics) = `ps-patch-system`
   (patch-server.elf) hook race — NOT kstuff (my first read, wrong), NOT our package, NOT
   delta-without-base.** The `CustomMusicCore` helper (`/app0/eboot2.bin`, NPXS40186) SIGSEGVs at
   `0x80004c2fa`, which is patch-server's per-process libkernel hook target (it sets a code cave RWX
   and writes `jmp 0x800001f20→0x80004c2fa`). The FIRST helper (pid 111) is patched and runs; it is
   KillApp'd, then relaunched helpers (pids 114/119/124) fault ~265 ms after EXEC, before
   patch-server re-hooks them — the jmp persists in shared libkernel text but RWX is per-process, so
   the un-rehooked relaunch jumps into a non-exec page → SIGSEGV. After 3 helper crashes the main
   `eboot.bin` abort()s → CE-108255-1. kstuff/PFAuthClient lines = background noise (2216 of them
   across the whole 5-hr boot, outside the 08:43–08:45 window). Delta REFUTED: PFS mounts OK, 489
   files, all modules load from /app0, no missing-content/decrypt errors. patch-server has no cheat
   XML for PPSA03622 anyway. **FIX TO TEST: unload `patch-server.elf` + `patch-web.elf` and relaunch
   Apple Music (the direct test). Helper coredumps at devlog/system/sce_coredumps.0/NPXS40186_* if
   needed.** The paragraph below was my wrong first read, kept for the record.

   **RECONCILED with the 2nd (research) subagent (2026-11-30):** it argued delta-without-base, but
   that is REFUTED by hard evidence — the installed main `.pkg` is `\x7fFIH` (valid full container),
   merge verified all 2079 CRC blocks + param.json v01.000.035, and the forensics saw PFS mount 489
   files with every `/app0` module loading; an incomplete/delta install fails all of those. The
   main == `-DP.pkg` hash is a prosperopatches labelling quirk, not a wrong install (by the research
   agent's own test: FIH magic ⇒ "problem is elsewhere"). Useful from it: every prospero PPSA03622
   entry is a FULL app, so there is no separate base 01.000.008 to chase. **FALLBACK if unloading
   patch-server does NOT fix it:** local account activation (spotless issue #8 — a media app can
   reach Play then abort on a PSN-offline console without local activation), though the account's real PSN
   link makes this less likely.
   `games_launch` accepted; `eboot.bin` (PPSA03622) ran to 365 MB / 39 threads, then the console
   showed "Game or App Error CE-108255-1". The kernel log gives the cause, repeated all through this
   boot: `[kstuff.elf] Failed to get libSceNpTrophy handle, patch_shellui failed` + hundreds of
   `[PFAuthClient][ERROR] pf_auth_client_request_for_ppr.cpp Failed(ret=0x8041013d)`. That is an
   **intermittent kstuff PPR / ShellUI-patch failure** on this console — it fails *any* content
   launch this boot, not Apple Music specifically. **Package/install vindicated again.**
   Positives before the crash: launched to **Play** (account entitlement works — licensing settled);
   `CustomMusicCore` confirmed (swap #2); sandbox `/mnt/sandbox/PPSA03622_000/` created with an
   empty `download0/` (frontend never fetched — app died first — so `webkit/diskcache` not created).
   **Next: clear the kstuff PPR state (reboot → payload chain re-autoloads, or reload kstuff), then
   relaunch; it is intermittent, so a fresh kstuff load should give a good boot.** Only then does
   the frontend populate and §5 step 3 proceed.
2. **Clone spotless locally** — into its own directory, *outside* this repo — to study and fork
   `cache_format.h`, `atomic_cache.h`, `watcher.c` and `build_patch.py`. Add `LICENSE` (GPL-3.0)
   and attribution the moment any of it is pulled in.
3. **Set up the build env**: `ps5-payload-dev/sdk` + LLVM/Clang, mirroring
   `tools/sdk_llvm_config.sh`.
4. **Study the public music.apple.com bundle** (no console needed; runs in parallel) for the
   MusicKit authorize() / user-token flow — the anchors the edits will target.
5. **Decide §8 Q4 (JS-only or not) before writing a single edit.**
6. Dump the console's cached frontend into gitignored `dumps/`, diff against the public bundle,
   find the gate.

## 10. Getting the app onto a PSN-offline console (2026-11-30)

The test console **cannot sign into the PS Store**, so the Store route is closed. This section is
how the app gets installed at all.

### What spotless does — confirmed from its docs

spotless treats installation as the user's own problem: it ships no installer, names no Sony CDN
and gives no download URL. Its documented path (`docs/PACKAGES.md`, `INSTALL.md`):

1. Obtain the app as the **retail split package** — the main `.pkg` (FIH container), the
   `_sc.pkg` (CNT), and a `.crc` file — from "PROSPEROPatches or another source", under their
   original filenames, one folder per version, never mixed. (An optional `-DP.pkg` is ignored.)
2. `tools/merge_pkg.py <folder> --output <out.pkg> [--expect-version X]` joins the two pieces
   **byte-for-byte** into one installable PKG. It checks the FIH/CNT magic, that the 8-byte
   offset at header `0x58` equals the main file's size and is a 64 KiB multiple, that the
   `param.json` embedded in the SC file carries the expected title and content ID, and one CRC32C
   per 64 KiB block. It writes temp → fsync → publish, refuses to overwrite, rejects symlinks and
   stray `.pkg`s, and emits a `.json` report (SHA-256s, sizes, block count, `"modified": false`).
   **No patching, signing or decrypting; no vendor code** — only the pinned title/content ID.
   Their own caveat: a CRC match proves the pieces are internally consistent, not authentic.
3. Install the merged PKG "with your usual package installer" — deliberately unnamed.
4. **First launch downloads the web frontend over the internet.** Then load the ELF and reopen.

spotless says **nothing** about licensing, RIF, kstuff or how a retail app runs without a PSN
licence — that is left to the user's jailbreak setup. (`tools/cleanup_console.py` is also
reusable: it uninstalls the app and wipes its data + backups over FTP 2121 and the PS5Upload
engine at `127.0.0.1:19113` — the same engine we run.)

### What this means for ps5apple

- **Source.** prosperopatches.com already lists Apple Music as `PPSA03622` — the very site spotless
  names. Expect the same split FIH + SC (+ `.crc`) form.
- **Swap #6 — `merge_pkg.py`. DONE (2026-11-30), verified: 24 tests pass (Python 3.12 + 3.14).**
  `tools/merge_pkg.py` + `tests/test_merge_pkg.py`, ported from spotless, re-pinned to `PPSA03622` /
  `EP6365-PPSA03622_00-1110386640607292` (both overridable via `--title-id` / `--content-id` /
  `--expect-version`). Joins the split package byte-for-byte and verifies: `\x7fFIH` main magic,
  `\x7fCNT` sc magic, the u64 at header `0x58` == main size and a 64 KiB multiple, `param.json`
  title/content id in the sc file's first 4 MiB, and CRC32C (Castagnoli poly `0x82F63B78`, pure
  Python) per 64 KiB block. Temp→fsync→hardlink publish, refuses overwrite/symlink/stray-pkg/
  output-inside-input, emits a `<out>.json` report (sizes, SHA-256s, block count, `"modified":
  false`). GPL-3.0 header crediting spotless; no AI attribution. **Caveat: pure-Python CRC32C is a
  few MB/s, so verifying a ~130 MB package takes a while (tolerable; a multi-GB one would not be).**
  **Assumptions to confirm against the REAL package** (flagged by the port, not verifiable from
  spotless's Spotify-shaped source): that the Apple Music sc file embeds an unencrypted `param.json`
  in its first 4 MiB (spotless anchors on the string `"addcont"` — may be absent; fallback anchors
  added, but this is the likeliest failure point); the piece filenames; that the main piece is
  64 KiB-aligned; the param.json key names; and that `-DP.pkg` is excluded from the `.crc`.
- **VALIDATED ON THE REAL PACKAGE (2026-11-30).** Ran against the actual Apple Music 01.000.035
  pieces: the sc file **does** embed a readable `param.json` (the flagged likeliest-failure
  assumption held) — title/content id and version 01.000.035 read out of it; both pieces are exact
  64 KiB multiples (1690 + 389 = 2079 blocks); the `.crc` is exactly 2079 × 4 B and all blocks
  verified; the `0x58` offset check passed. The merger is proven on real input, not just fixtures.
- **Internet without PSN is a hard requirement — and this console meets it.** The frontend is
  fetched at first launch, so a DNS payload that over-blocks would leave the app with no frontend
  (spotless's `WV-109144-9` / `NW-102261-2` errors are exactly that). This console autoloads
  **nanoDNS**; its live config (`/data/nanodns/nanodns.ini`, read 2026-11-30) blocks **only**
  `*.playstation.com`, `*.playstation.net` and `*.psndl.net` (→ `0.0.0.0`, with a few PSN
  exceptions) and resolves everything else via 1.1.1.1 / 8.8.8.8 / 77.88.8.8. **Apple's hosts are
  untouched — the app can fetch its frontend.** Side-effect: Sony's download CDN is blocked *from
  the console*, which is fine because the package is fetched on the PC.
- **Updates.** spotless has no auto-update block. An update replaces the frontend and with it the
  patch; you reload the payload. On a PSN-offline console no Store update can arrive — but an
  in-app frontend refresh still can, since it is a plain web download. The hash gate covers it
  (an unknown build is refused, never corrupted).

### Install + licensing mechanics (researched 2026-11-30)

Legend: **[C]** confirmed from a primary source · **[R]** community-reported · **[U]** unconfirmed.

**Where the package comes from — Sony's CDN, no authentication [C].** PS5 updates are discovered
through each app's `versionFileUri` on `sgst.prod.dl.playstation.net` (a per-title UUID, not
derivable from the title ID), whose `version.xml` points at a manifest JSON; the `_sc.pkg` sits
beside it and the pieces live under `/app/pkg/…`. None of these URLs need a PSN sign-in.
**prosperopatches.com is the discovery layer**: it archives every version and redirects to Sony's
servers (no mirroring), but its download links sit behind Cloudflare Turnstile — **a human copies
the manifest link in a browser**; automated clients get "Verification failed" [C, observed].
Fetch + merge tools: `ps5-payload-dev/fetchpkg` (GPL-3 CLI, takes the manifest URL),
`drakmor/fetchpkg-gui` (Windows, embeds prosperopatches and intercepts the link),
`knutwurst/ps5-patchdl` (on-console ELF, but only for *already installed* titles).

**Version pin for 12.00 — `01.000.035` [C].** Apple Music's EU patch history runs 01.000.009 →
01.000.039. **01.000.035 (129.9 MB, Required FW 12.00.00.43) is the highest build that runs on
12.00.** 01.000.036 needs 12.40, .037 → 12.70, .038 → 13.00, .039 → 14.00; any of those refuses to
install or launch here. Only the EU `PPSA03622` entry exists on the site; no US/other-region
listing was found [U].

**Base vs. patch — the first thing to test [R].** The CDN exposes only the *patch* channel; the
base-app download goes through the Store entitlement flow, which no tool exposes. Each Apple Music
"patch" is ~118–133 MB, i.e. the whole app, and both spotless and PatchDL install straight from
the patch pieces — but ps5upload's own FAQ warns the installer can accept an update without its
base and "install nothing" [C, conflicting]. Treat *"the patch installs standalone"* as unproven
for this app until it is tried.

**Installing [C].** Retail Sony-signed PKGs install natively on an exploited console — Settings →
Debug Settings → Game → Package Installer (USB root, exFAT), or via ps5upload. No conversion to a
fake PKG is needed (nor possible without the content key). Debug Settings need the kernel-exploit
flag, which this console has.

**Licensing on THIS console — resolved.** The account we use is activated via a real
PSN link (verified `/api/profile/info`), so it holds normal entitlements and installed free apps
launch to Play. No activation workaround is needed here; the general notes below are kept for
reference and for anyone without a linked account.

**Licensing in general — the correction.** Installing is not licensing: a title without an
entitlement shows **"View product"** instead of Play [C]. **kstuff is not the mechanism** — it provides fSELF/fPKG
(debug fake-package) support and is irrelevant to launching a Sony-signed free app. What unlocks
retail free media apps offline is **fake / offline account activation** [R, several independent
sources: Y2JB, Netflix-N-Hack, offact, AIO-Activator]: create a fresh *offline* user, then run a
standalone activator ELF from Payload Manager (`Epinorr/ps5-account-activator` "AIO-Activator.elf",
or `ps5-payload-dev/offact`) — or etaHEN's toolbox → Remote Play — so the account is activated. If
the app still lands on "View product", the activation did not take: redo it and reboot. Prefer the
standalone activator: etaHEN is reported flaky on 12.xx [R].

**Firmware line not to cross [R].** Community analysis says media apps ran on a simple local
activation *before* 12.60; **12.60+ reportedly enforces online licence checks (CE-100096-6)**. This
console's 12.00 is below that line — **never update it.** No 12.00-specific blocker for a retail
install was reported.

**Region [U].** Netflix shows separate US/EU title IDs, so per-region PPSAs are a real pattern; no
source says PS5 app PKGs are locked to the console's region, but nothing confirms EU `PPSA03622` on
a non-EU console either. Content availability inside the app follows the Apple ID's storefront,
not the package.

**Auto-update [C].** Settings → Saved Data and Game/App Settings → Automatic Updates →
Auto-Download off; Rest Mode → Stay Connected to the Internet off. On this console nanoDNS already
blocks `*.playstation.net`, which includes the `sgst.prod.dl` manifest host, so update discovery is
dead before the setting matters. Keep the 01.000.035 pieces archived; if it ever updates, reinstall
the pin (prosperopatches keeps every version). The hash gate covers the rest.

**kstuff status (ground truth, still relevant for the homebrew stack, not for licensing):**
`kstuff.elf` is live and its loader log for this boot shows a clean load — `ppr_power_start rc=0`,
`app.db` patched, ShellUI patch started — on a unit whose loader is known to fail intermittently.

### Posture

Mirror spotless exactly: ps5apple never includes, downloads, or links a copy of the app, Sony's or
anyone's. The user supplies their own package. We ship the generic merger/verifier and the payload.

## Roadmap

Two improvements toward a seamless, download-and-go experience: A is implemented and validated, B is
planned. Both preserve the delivery safety invariant (no nullfs overlay is ever left on `app0` to race
ShellCore's `ProcessTerm`).

### A. Hands-off first run (auto close + relaunch)

> **STATUS — IMPLEMENTED + VALIDATED on-console (2026-11-30, fw 12.00, app 01.000.035).**

The first launch after install only *stages* the overlay (that run stays unpatched). Previously a
toast asked the user to close and reopen Apple Music manually; the watcher now does that itself.

**Validated.** One full cycle on real hardware, hands-off and crash-safe:

1. The user opens Apple Music once. The watcher stages the ~65 MB overlay (482 files, patched hash
   verified); that run is unpatched and nothing is mounted on it.
2. **Auto-close:** `sceLncUtilKillApp(app_id)` returned 0 and the app exited cleanly — the kernel log
   shows a graceful, non-forced kill with no coredump, and ShellCore's `EndAppMount` returned.
3. **Auto-relaunch:** `sceSystemServiceLaunchApp(title, argv, &ctx)` with an empty argv
   (`argv[0] = NULL`) and a launch context whose `user_id` comes from
   `sceUserServiceGetForegroundUser`. On success it returns the **new app's id** (a positive value),
   not 0. Passing NULL for argv/context is rejected with `0x80940005` (invalid argument) — the
   foreground-user context is required.
4. The relaunched run is detected by the normal launch path and auto-mounted (`nmount` nullfs ok,
   patched byte verified through the sandbox view) — it comes up **patched**.
5. Closing the patched run: the watcher's `NOTE_EXIT` unmount ran **before** ShellCore's
   `ProcessTerm`/`EndAppMount`, which then returned in ~47 ms.

Across the kernel log of the whole cycle: **zero aborts, zero panics, zero unmount failures.** The
APIs are header-less in the SDK (declared by hand in the source) and linked via
`-lSceSystemService -lSceUserService`.

- **Mechanism (on-console, in the watcher ELF).** After staging completes on the first launch, a
  one-shot detached thread: toast → cleanly close Apple Music → wait until the old sandbox is fully
  gone → relaunch it → the existing mount path patches the fresh run. APIs (all present in the SDK
  stubs, declared by hand since no headers ship): `sceLncUtilKillApp` (app id from
  `sceKernelGetAppInfo`) for the close; `sceUserServiceGetForegroundUser` +
  `sceSystemServiceLaunchApp` for the relaunch. Link `-lSceSystemService -lSceUserService`.
- **Why it's safe.** The staging run has nothing mounted, so closing it cannot trip the ShellCore
  abort. The one new hazard is mounting onto a *dying* sandbox if the relaunch is detected before the
  old sandbox finishes tearing down — closed by a mandatory "no `PPSA03622_*` sandbox exists"
  gate (stable for N checks + settle delay) before any relaunch. The relaunched run mounts with the
  fast `NOTE_EXIT` unmount armed exactly as today.
- **Exactly once.** An in-memory latch plus a persistent spent marker (`/data/ps5apple/autorestart.done`,
  keyed on the build hash) means at most one auto-restart per install/build; normal patched runs and
  user-initiated sessions are never auto-closed.
- **Fallbacks.** Any failure (close fails, sandbox won't clear, relaunch refused — including this
  console's intermittent kstuff PPR boot failure that fails *any* content launch) degrades to a
  manual toast ("close & reopen" or, once the app is already closed, "open Apple Music to sign in").
  Never hangs, never loops, never crashes.
- **Toasts.** "setting up patch (first run)…" → "patch ready — restarting Apple Music…" → "patch
  active — sign in". **Knobs.** Default on (`AUTO_RESTART 1`); kill-switch file
  `/data/ps5apple/no_autorestart` restores the manual flow with no rebuild.

### B. Universal, download-and-go release — phone-first self-seed (LOCKED 2026-12-01)

> **STATUS — VALIDATED END-TO-END on hardware (desktop browser), 2026-11-30.** Live-sign-in proved
> unachievable (attestation wall; details in `run-logs/am-probe/`). We pivoted to
> **owner-supplied, on-console captured** token: owner signs into `music.apple.com`, taps a
> bookmarklet, the PS5 receives the token on a LAN HTTP endpoint and self-seeds. All on-console, no
> PC build, no pre-baked token. Confirmed on a **desktop/laptop browser** with a real Apple ID:
> bookmarklet → `token imported` → Apple Music stages → auto-restarts → **signed in**. Fixed one
> on-console bug found during this test: `access(2)` tests the real uid but the payload runs with an
> elevated effective uid, so `access()` on the 0600 `seed.json` wrongly returned EACCES and the
> watcher refused to stage; replaced with a `stat()`-based `path_exists()` (commit `5c4dec4`).
>
> **Known limitation — iOS Safari blocks the bookmarklet** ("JavaScript is not allowed to be used
> this way"). It is an Apple restriction on `javascript:` bookmarklets, not a ps5apple bug, with no
> reliable workaround on iOS 17/18; iOS Chrome/Brave/Edge/Firefox share WebKit and the same wall.
> The desktop path is the verified route today. Mobile-capture research (2026-11-30) ranked the
> fixes — see [§B.1 Mobile capture](#b1-mobile-capture-making-the-iphone-path-work) below.

**Goal.** A first-time user downloads **one** prebuilt `ps5apple.elf` from a GitHub Release, loads
it in Payload Manager, opens the setup URL on their phone, signs into Apple Music with their own
Apple ID, taps a bookmarklet, launches Apple Music on the PS5. Signed in. Done.

**Three pivots from the initial design (user-approved 2026-12-01):**
1. **Phone-first, not ProsperoWeb-first.** The user's phone is a capable browser with keyboard,
   Apple ID autofill and 2FA push notifications. ProsperoWeb installation is dropped as a prereq
   — the user's own phone is the capture device. ProsperoWeb stays as an optional fallback for
   users without a phone.
2. **HTML form submit, not fetch.** The bookmarklet builds a hidden `<form method="POST">` and
   submits it, navigating the phone to the PS5 success page. Top-level navigation sidesteps
   mixed-content blocking and CORS entirely — classic web mechanic that works in every browser.
3. **One combined ELF.** The HTTP capture server is folded into the resident watcher (`ps5apple.elf`).
   One ELF to load, one setup URL, one on-screen dashboard.

**Why this is release-grade for the community.** No ProsperoWeb install, no FTP, no TV typing, no
PC build step, no silent failure modes (form submit either navigates successfully or fails
loudly). Eight steps from "downloaded the ELF" to "playing music."

**First-time user flow (eight steps).**
1. Install Apple Music `01.000.035` (prereq — see §10; `fetchpkg-gui` is the recommended tool).
2. Download **one** `ps5apple.elf` from the GitHub Release; load via Payload Manager.
3. PS5 toast: `Setup: open http://192.168.x.y:19210/ on your phone — code X7K2`.
4. Phone: open the URL, enter the code on the page, save the bookmarklet to Safari/Chrome bookmarks.
5. Phone: sign into `music.apple.com` with Apple ID + 2FA (keyboard, biometric autofill, push 2FA
   on the same device — the easiest step).
6. Phone: tap the saved bookmarklet.
7. Phone navigates to the PS5 success page; PS5 toast: `token imported`.
8. Launch Apple Music on the PS5 → stages → auto-restarts → signed in.

Re-seed every ~180 days (or when the token expires): repeat steps 3–7.

**Engineering changes from the current (per-user prebuilt-overlay) build:**

1. **On-console patch instead of shipping patched files.** The payload reads the user's own
   installed `launcher.js` and `Metrics.js` from the live `app0`, patches them in C against the
   seed read from `/data/ps5apple/seed.json`, and writes the result to the overlay staging tree.
   Zero Apple code shipped, zero secrets in the ELF.
2. **New C module `payload/src/seed_patch.c`** — faithful port of `tools/build_patch.py`:
   anchor-based find/replace for `supportsFirstPartyAuth` flip, seed block injection,
   `isSubscribed` gate, and the `Metrics.js` null-guard. Gated on the known-good original hash;
   refuses an unknown build. Deterministic UUID from `sha256(mut)` so a re-stage of the same seed
   produces an identical patched launcher.
3. **New HTTP server module `payload/src/http_server.c`** — LAN-bound (`0.0.0.0:19210`), serves
   the setup page and `/success` page, handles `POST /seed` (form-encoded, CSRF-protected by a
   6-char nonce generated at startup and shown in the setup toast). `GET /status` reports seeded
   state and expiry (never the token). `DELETE /seed` lets the owner start over.
4. **Watcher changes in `ps5apple.c`.** The compile-time `PATCHED_SHA256` constant is dropped —
   every user's patched `launcher.js` is now content-variable (unique token, unique UUID), so a
   fixed SHA gate is architecturally wrong. The existing single-byte `sandbox_shows_patch()`
   check at `PATCH_OFF` is content-invariant (every seeded build flips the same byte) and takes
   over as the post-mount verification. Auto-restart marker is re-keyed on `sha256(mut)[0..16]`
   so a re-seed re-arms exactly once.

**Security.**
- The HTTP server is LAN-bound by design (phones live on the LAN, not on loopback). A 6-char
  nonce generated at startup from `/dev/urandom` protects `POST /seed` and `DELETE /seed` from
  other LAN devices. Threat model is accidental cross-device POSTs on a home LAN; a determined
  attacker on the same LAN with the nonce value could inject their own token, which would just
  give the user someone else's Apple Music. No credential loss.
- `/data/ps5apple/seed.json` is mode 0600. The MUT is never logged, never toasted, never
  committed. The HTTP server and watcher log only metadata (sizes, hashes, outcomes).
- Nothing leaves the PS5. All token motion is phone → PS5 LAN → `/data`.

**Version lock.** Offsets are specific to app `01.000.035`; a store update re-anchors them. The
on-console hash gate already refuses anything else.

**Historical research (kept for context):**
- The attested native sign-in path is walled by FairPlay/anisette/Mescal attestation on
  non-Apple silicon; a live on-console probe (2026-11-30) confirmed this behaviorally.
- The `music.apple.com` web/MusicKit login mints the same `media-user-token` with ZERO device
  attestation — just Apple ID + password + 2FA. This is the token the phone-first flow captures.
- Static RE revealed the stock app accepts a token via a Mescal-free `accountControl` luna
  bridge; driving that bridge directly (instead of patching launcher.js) is a potential future
  "no-patch" injection, kept as a research direction for v2.
- Details in `run-logs/am-probe/progress-2026-11-30-onconsole-login-probe.md` and
  `-onconsole-login-research.md`.

### B.1 Mobile capture — making the iPhone path work

The desktop bookmarklet works end-to-end. iOS Safari refuses the bookmarklet and there is no
reliable workaround, so a phone-only owner has no capture method today. Research (2026-11-30)
evaluated the options; ranked best-first:

1. **iOS Shortcut (recommended iPhone path).** Apple's own *Shortcuts* app has a sanctioned
   "Run JavaScript on Webpage" action that runs from Safari's share sheet on `music.apple.com`.
   It can read `document.cookie`, return the `media-user-token`, and POST it to the console's
   `:19210/seed` endpoint. Yields the **identical cookie token already proven end-to-end** — no
   developer token, no HTTPS, no gray area (Shortcuts JS-on-webpage is an Apple feature). Cost: a
   one-time shortcut install (import link or build steps) and a per-site permission prompt. This is
   the clean fix for the iPhone majority.
2. **Desktop/Android browser + QR code (ship now, zero cost).** The desktop bookmarklet is the
   verified route. Add a QR code to the setup page (and consider one in a toast/on-screen) so the
   owner reaches `http://<ps5-ip>:19210/` without typing an IP, then runs the bookmarklet on a
   computer. Document "use a computer for setup" as the baseline. No code risk.
3. **MusicKit `authorize()` embed (experiment, gated on one test).** A single "Sign in with Apple
   Music" button on our own page, Apple's own login popup, token handed to JS — the best UX *if it
   works*. Secure-context is **not** a blocker (the live `musickit.js` has no `isSecureContext`
   check; `authorize()` is just `window.open` of an HTTPS popup). The blocker is the **developer
   token**: without a $99 Apple Developer account we'd reuse `music.apple.com`'s web-player JWT,
   which Apple **origin-locks** (`root_https_origin:["apple.com"]`, added 2022 specifically to stop
   reuse) and whose ToS says "any other method may be blocked at any time." Whether `authorize()`
   accepts that token from our `http://<lan-ip>` origin is **unverified and expected to be
   refused**. Decision gate: one desktop test loading our page over the LAN IP with the fetched
   web-player token — if the popup completes, promote to the universal path; if refused, drop it.
   The console can fetch the JWT server-side (two plain HTTPS GETs, no CORS) if we pursue it.
4. **ProsperoWeb cookie-jar read (fallback, no phone).** Owner signs in inside the on-console
   homebrew browser; the payload reads `cookie.jar.db` directly. Needs an extra install and an
   Apple ID + 2FA typed on a controller. Kept as the no-phone fallback.
5. **Self-signed HTTPS for the bookmarklet — rejected.** HTTPS on the console does nothing for the
   iOS bookmarklet block and only adds certificate warnings.

**Recommended sequence:** ship the QR + documented desktop path now (2); add the iOS Shortcut as
the iPhone fix (1); treat the MusicKit embed as an experiment gated on one desktop test (3).
Research detail and sources: `run-logs/am-probe/` (mobile-capture brief, 2026-11-30).

**STATUS — (1) iOS Shortcut + (2) QR BUILT and host-validated (2026-11-30).**
- **QR on the setup page.** The embedded, offline QR library (`payload/src/qrcode_js.c`, the
  MIT `qrcode-generator` served at `GET /qrcode.min.js`) renders a scannable QR of the setup URL
  (`http://<ip>:19210/#code=<code>`) on a white tile; the page is now platform-aware (an
  iPhone/iPad callout points to the Shortcut and the paste fallback and notes the bookmarklet is
  blocked). Verified live in a browser: QR encodes the correct URL (29 modules), SVG renders,
  iOS callout shows only on iOS.
- **iOS Shortcut.** The `/seed` endpoint now returns `200 {"ok":true}` (and
  `400 {"ok":false,"error":"nonce"|"token"}`) when the request sets `Accept: application/json`, so
  an iOS Shortcut gets a clean result instead of the browser's 303/HTML; the browser form flow is
  unchanged (still 303 → `/success`). Host-tested with curl: good POST → `{"ok":true}`, bad code →
  `error:nonce`, bad token → `error:token`, browser POST → 303. The Shortcut itself (Run JavaScript
  on Webpage reads the cookie → Get Contents of URL POSTs `nonce`+`mut`) is documented in
  `docs/IOS_SHORTCUT.md` (build-it-yourself is the canonical path; an optional iCloud link is a
  convenience the maintainer generates from a built Shortcut). Real-device run is the owner's to do.
- **Not done:** the on-iPhone end-to-end run (needs the owner's device + the iCloud link the
  maintainer publishes). The MusicKit embed (3) remains an un-started gated experiment.

### B.2 On-TV setup wizard (own HTTP page in the system browser)

Toasts are transient; to give the owner a persistent, live status surface **on the TV**, the
watcher serves a full-screen wizard page and opens it in the PS5's **own system browser**
(`sceSystemServiceLaunchWebBrowser`, `-lSceSystemService` which we already link). Because it is
**our own HTTP page**, none of the Apple Music WebView limits apply (no mixed-content, no native
allowlist) — the system WebView reaching our `:19210` listener is normal (websrv does the same).
It also **avoids the first-run overlay-mount crash path** entirely: the wizard is a separate
surface, not an overlay on the live `app0`.

- **BUILT + host-validated (2026-11-30, commit f7ace8a):** `payload/src/wizard_html.c` served at
  `GET /wizard` (templated with `{{PS5_HOST}}`/`{{NONCE}}`, non-CORS). 10-foot layout: a big QR of
  the phone setup URL (reuses the embedded QR lib), the three capture steps, and a status line that
  polls `GET /status` and flips from "Waiting for your token…" to a "Token received — launch Apple
  Music" panel (shows token validity days). Verified in a browser: both states render, QR encodes
  the right URL, the poll drives the transition.
- **"Must see before proceeding"** is enforced in our own logic (the app isn't usable until the
  token lands and we re-stage), not by a modal — the system browser is not modal.
- **Watcher wizard-auto-open — BUILT + ON-CONSOLE VALIDATED (2026-12-01, .28, fw 12.00):** when
  Apple Music launches with no token yet, the poll loop calls
  `sceSystemServiceLaunchWebBrowser("http://<ip>:19210/wizard", 0)` once (a `g_wizard_opened`
  one-shot latch). Minimal + additive: declared the symbol by hand (prototype from the SDK
  `samples/browser/main.c`: `int sceSystemServiceLaunchWebBrowser(const char*, void*)`), stored the
  LAN IP discovered in `main()`, gated on `!overlay_complete() && !g_wizard_opened &&
  !path_exists(SEED_PATH)`. It never touches the overlay/mount path, so it adds no teardown surface.
  Links against the already-present `-lSceSystemService`. **Validated via a reversible first-run
  simulation** (token + `app0_overlay` + `autorestart.done` moved aside with a verified SHA-256
  backup, then restored byte-identical): the watcher logged
  `wizard: sceSystemServiceLaunchWebBrowser(...) ret=0x00000000`, fired exactly once, the stage step
  refused safely (no seed), `mounted=0` throughout, and **klog showed 0 aborts** across open + AM
  launch + AM close + restore. The browser-after-close focus question is moot here: the trigger is
  on AM *launch* (system UI up), not close.
- **Richer live phase status (not built, optional):** `waiting → staging → ready` via a watcher-set
  shared variable the HTTP server's `/status` reports (the server runs as a watcher thread, so no
  IPC needed). The current two states (waiting ⇄ token received) already drive the wizard correctly.
- **Updating toast — DROPPED (not merely deferred).** It was never a user ask; it is the one piece
  that pulls in the richer `sceNotificationSend`/`libSceNotification` overwrite API, whose
  cross-firmware behavior is the biggest wide-fw symbol risk, and the current
  `sceKernelSendNotificationRequest` toasts (libkernel, universal) are already validated and good.
  Trading validated wide-fw safety for a cosmetic single-line update is a bad deal; not building it.

**Code audit (2026-11-30):** the watcher's sandbox/mount handling is already the FW-defensive shape
the research called for — `resolve_sandbox` scans `/mnt/sandbox/PPSA03622_*` (highest index) rather
than assuming a layout, and `overlay_mounted_on` checks the live mount via `statfs`/`f_mntfromname`.
No 12.00-specific hardcoding to fix; the residual cross-fw risk (mount-geometry *behavior*, the
launch-context ABI) is already guarded and only confirmable per-fw on hardware.

### C. No-phone setup — on-TV cookie-jar read (R2 passed 2026-12-01)

The lightest possible setup is one where the owner does not need a phone at all: the
payload opens the PS5 system web browser directly at `https://music.apple.com`, the owner
signs in on the TV, and the payload lifts `media-user-token` out of the PS5 web-view's
on-disk cookie store. R2 — the make-or-break test — passed; R5 (actual Apple sign-in)
is still unverified.

**What the on-TV browser actually is.** `sceSystemServiceLaunchWebBrowser(uri, 0)` opens
a **restricted web card** (SceCdlgApp / `NPXS40093`), not a full browser. The user sees
the page plus a *close card* button and *page information*. No address bar, no bookmarks.
That blocks any on-device-bookmarklet trick — the only hook left is reading cookies the
card writes to disk.

**The cookie store.** On the test console the WebKit shell jar is at

```text
/user/home/<uid>/webkit/shell/NKCookie.jar.db
                                              -wal
                                              -shm
```

SQLite WAL mode, **mode 0644** (readable by the elevated payload), long-lived writer =
**SceNKNetworkProcess** (`NPXS40087`, started at boot, keeps the handle open across the
whole card lifecycle). Table layout, as it is on 12.00 — discover at runtime because
nothing stops Sony from renaming on a future fw:

```sql
CREATE TABLE Cookie (
  name TEXT NOT NULL, value TEXT, domain TEXT NOT NULL, path TEXT NOT NULL,
  expires INTEGER NOT NULL, size INTEGER NOT NULL, session INTEGER NOT NULL,
  httponly INTEGER NOT NULL DEFAULT 0, secure INTEGER NOT NULL DEFAULT 0,
  lastupdated INTEGER NOT NULL DEFAULT CURRENT_TIMESTAMP,
  UNIQUE(name, domain, path))
```

Extraction query (match by NAME only — never read the value except to write seed.json):

```sql
SELECT value FROM Cookie
 WHERE name='media-user-token'
   AND domain LIKE '%apple.com%'
 LIMIT 1;
```

The jar is nullfs/bind-mounted into every system app that uses WebKit, including the
card host NPXS40093 — so card writes land on the real on-disk path and survive the
card's sandbox being torn down.

**R2 proof (2026-12-01, fw 12.00).** A temporary `Set-Cookie: r2test=hello; Path=/`
header was attached to the watcher's own `/status` endpoint (which the live wizard card
polls every two seconds). After ~15 s the shell jar's `-wal` grew from 0 → 428 KB and a
SQLite WAL-mode read found exactly one row: `name='r2test'`, `path='/'`, `session=0`
(persistent). It survived the card close. The patch was reverted before commit; the
clean watcher is back to the stock `/status`. Details and the exact bytes are in
`run-logs/progress-2026-12-01-cookie-jar-r2.md` (outside this repo).

**Open end (R5 — the only remaining make-or-break for this path).** On 12.00 we
confirmed: card persists HTTP cookies to the shell jar; the file is readable; the data
survives card close. **Not yet verified**: that the card can navigate to and sign in on
`https://music.apple.com`, and that Apple's cookie is actually named `media-user-token`
with a matchable `.apple.com` domain on this console. That requires the owner's real
sign-in on the TV; by rule we match the row by NAME ONLY and never read or log `value`
during recon.

**Implementation (shipped 2026-12-01, R5-gated for user-facing reality).**

The reader lives at `payload/src/cookie_jar.{c,h}` and uses a vendored SQLite 3.45.1
amalgamation at `payload/src/third_party/sqlite3/` (public domain, trimmed with
`SQLITE_OMIT_*` flags; see that dir's README). Shape:

1. **Active-user discovery** — `cj_active_uid()` calls `sceUserServiceInitialize(0)` then
   `sceUserServiceGetForegroundUser(&uid)` and renders the 32-bit uid as lowercase hex
   (that's the `/user/home/<hex>/` directory name). Fallback: scan the hex directories
   in `/user/home/` and pick the lexically-latest one that has a `username.dat`. Verified
   end-to-end against a known foreground user on fw 12.00.
2. **Jar path** — `cj_jar_path()` builds `/user/home/<uid>/webkit/shell/NKCookie.jar.db`.
3. **WAL-aware read** — `cj_read_mut()` opens the jar with
   `file:...?mode=ro` via `sqlite3_open_v2(SQLITE_OPEN_READONLY|SQLITE_OPEN_URI|SQLITE_OPEN_NOMUTEX)`
   so SQLite reads `-wal` and `-shm` beside the main file; the writer
   (SceNKNetworkProcess) stays live and uncheckpoint is fine. The query is strictly
   `SELECT value FROM Cookie WHERE name='media-user-token' AND domain LIKE '%apple.com%' ORDER BY lastupdated DESC LIMIT 1`.
   Match is BY NAME ONLY; the value is written straight into `seed.json` and never logged.
4. **Watcher integration** — the main poll loop (`ps5apple.c::poll_loop`) calls
   `try_cookie_jar_mut()` every N ticks while Apple Music is alive, the wizard card is up,
   and no `seed.json` exists. On a hit it feeds the value through the same
   `on_seed_captured()` path the phone flow uses, so seed writing, staging invalidation and
   the *token imported* toast are shared with zero divergence. The stack buffer holding the
   cookie value is scrubbed with `memset(0)` before the function returns.
5. **Wizard entry point** — `payload/src/wizard_html.c` grows a *Sign in on this TV instead*
   button beneath the QR. Click → `location.href='https://music.apple.com'` replaces the
   wizard page with Apple's site in the same card (no extra server endpoints needed, no
   restart). The owner signs in on the TV with the controller, closes the card themselves,
   and the next poll tick captures the token.
6. **Fallback stays unconditional** — the phone path (QR, iOS Shortcut, desktop bookmarklet,
   paste-the-token) is unchanged. A failed or skipped TV sign-in degrades silently to the
   phone flow; the jar poll finds nothing and loops.

Smoke-tested on fw 12.00: `cj_read_mut_auto` correctly identifies the active profile's uid,
opens the jar with WAL/SHM, finds the earlier R2 probe cookie (`r2test`), reports zero rows
for `media-user-token` (expected until R5), and never prints or logs any value. The
clean watcher ELF (3.9 MB, with SQLite bundled) deploys and runs without crashes;
`sceUserServiceInitialize ret=0x00000000` in the watcher log.

**R5 end-to-end result (2026-12-01, fw 12.00).**

Confirmed on the real owner's Apple account:

- Clicking *Sign in on this TV instead* set `location.href='https://music.apple.com'` and
  the same restricted card navigated across origins without being refused — JS-driven
  cross-origin navigation ✅.
- Apple sign-in on the TV (controller + on-screen keyboard + 2FA) completed; after card
  close, the next ~2 s poll tick captured `media-user-token` straight from the shell jar:

  ```
  [11:22:02] cookie-jar: captured media-user-token (len=246)
  [11:22:02] on_seed: token captured (mut_len=246) -> seed.json
  ```

  Length 246 matches the user's known MUT size from the phone flow; the value was
  written to `/data/ps5apple/seed.json` (0600) and never logged.

- Apple's `media-user-token` is HttpOnly+Secure; it landed in the shell jar fine, so
  those flags don't block persistence through the nullfs bind ✅.

**Mid-session staging race (fixed 2026-12-01).**

After the first R5 capture, staging + autorestart never fired; the poll loop stayed at
`alive=1 staged=0 mounted=0`. Root cause: when Apple Music launches without a seed the
watcher records its pid in `g_no_mount_pid` as a "stage once, never mount this run"
guard. The phone flow is safe because the owner reopens Apple Music after seeding (new
pid clears the guard); the on-TV flow captures the seed while the SAME AM session is
still alive, so `cur_app != g_no_mount_pid` stays false forever. Fix: `on_seed_captured`
now also clears `g_no_mount_pid = -1` under `g_lock` alongside the existing stage/autorestart
marker unlink and `g_stage_blocked = 0` reset. The staging + autorestart branch then
fires on the next poll tick, stages the overlay against the live app, closes it via
`sceLncUtilKillApp`, waits for the sandbox to clear, and relaunches via
`sceSystemServiceLaunchApp` with the foreground user — the new pid gets the nullfs
mount with `NOTE_EXIT` armed and boots patched.

**Remaining before community release.**

- Confirm staging + autorestart + patched boot end-to-end after the fix on a real device
  (in progress — fresh watcher deployed, log watcher armed).
- Light telemetry in the `source` field of `seed.json` so future readers can tell
  TV-captured vs phone-captured seeds apart (today both write `"source": "phone-browser"`).

**Non-goals for this track.** The phone/QR wizard stays unconditional — a design-level
fallback for the owner who can't or doesn't want to sign into Apple on a shared TV, and
a safety net if the card ever refuses an Apple origin on a future fw. The on-TV
cookie-jar read is an ADDITION to the phone-first flow, not a replacement.

## Wide firmware support (research 2026-11-30; detail run-logs/am-probe/)

The scene moved to **Relapse** (released Sep 2026): a WebKit→kernel chain covering **fw 7.00–13.60**
(PS5, Slim, Pro), running etaHEN/Payload Manager/elfldr. **14.00+ is a hard ceiling (no public
jailbreak).** So the real addressable window is **7.00–13.60**, far wider than our current "12.00"
framing — we should not pin ourselves to 12.00 in claims.

**What is / isn't firmware-dependent in our stack:**
- **The ELF is largely FW-portable by construction.** The ps5-payload-dev SDK binds every `sceXxx`
  at runtime via `dlsym` from libkernel, so **one prebuilt ELF** runs across the range — no per-fw
  builds. (Verified on 12.00; the spotless lineage runs 9.60–13.60.)
- **Two things may need per-fw *runtime code paths* (not per-fw binaries):**
  1. **Sandbox/mount geometry** — the `/mnt/sandbox` layout and whether `app0` is nullfs-over-PFS
     can differ across fw; our mount onto the live `app0` is the novel part and is only proven on
     12.00. Mitigation: probe `/mnt/sandbox` + `statfs` at runtime and branch (our hardening already
     uses statfs/adopt-don't-stack). **Confirmable only by a real mount test per fw band.**
  2. **The hand-declared launch-context ABI** for `sceSystemServiceLaunchApp` (the `user_id` field,
     the `0x80940005`-on-NULL-ctx behavior) is reverse-engineered; guard it and fall back to the
     manual "close & reopen" toast on any non-success return — which we already do.
- **Notifications:** `sceKernelSendNotificationRequest` (libkernel, what we use) is the **universal
  base** and is validated on-console. `sceNotificationSend`/libSceNotification is **undocumented in
  the homebrew corpus** and its overwrite behavior is unverified off-12.00 — which is exactly why the
  "updating toast" idea was **dropped** (see §B.2): keeping the universal libkernel call is the
  wide-fw-safe choice, and a cosmetic single-line-overwrite toast is not worth the symbol risk.
- **Browser launch:** `sceSystemServiceLaunchWebBrowser` (libSceSystemService) is used for the
  wizard auto-open and returned `0x0` on 12.00; it is a core system-service symbol in the same lib as
  `sceSystemServiceLaunchApp`, so it is expected to be as FW-portable as the rest of the ELF.

**The app-version pivot (the make-or-break):** Apple Music app versions map to a **minimum** FW
(.035→12.00, .036→12.40, .037→12.70, .038→13.00, .039→14.00), and PlayStation's required-FW is a
*floor*, not an exact match — so **01.000.035 should install and launch on higher firmware**, and
**our existing patch applies unchanged** (the anchors target the app bundle, not the FW). If that
holds, "wide FW support" means **"everyone installs 01.000.035 — one app version, one patch,
7.00–13.60."** The caveat: a community-reported online media-app license check at **12.60+**
(surfacing as **CE-100096-6**) *might* refuse an older app version on newer FW — unverified. **The
one test that collapses the uncertainty: install 01.000.035 on a 12.70/13.xx jailbroken console and
launch it.** (Our consoles are 12.00, so this needs a community tester or a higher-fw console.)

**Patch portability across app versions:** the *named* anchors (`supportsFirstPartyAuth`,
`isSubscribed`, AMSKit identifiers) are not minified and tend to survive point releases, but the
*surrounding* minified bytes re-flow on every build — so a byte offset or a minified-local anchor
breaks between versions. Strategy for supporting more app versions later: a **per-version registry
keyed on the original bundle SHA-256**, each entry carrying its own anchor set (written against
unminified names, each matching exactly once) + hash gate, so an unknown bundle is **refused, never
corrupted**. Each new app version requires a **fresh dump + anchor re-validation** before it's
declared supported; don't assume survival.

**Recommended strategy:** (1) one prebuilt ELF for 7.00–13.60 (dlsym); (2) per-fw *runtime* branches
only for sandbox geometry + the launch-context fallback; (3) toasts: libkernel base + optional
`sceNotificationSend`; (4) default install target **01.000.035** for everyone; (5) keep the hash
gate load-bearing; a version registry when a second dumped version exists.

**Honest support matrix:** ELF loads 7.00–13.60 (**high confidence**); overlay/mount on 12.00
(**verified**); overlay/mount on the rest of the range (**plausible, unverified** — geometry probe +
real test needed); toasts across range (**medium-high**, overwrite unverified off-12.00); .035
installs on fw ≥12.60 because req-FW is a minimum (**plausible, unverified** — the CE-100096-6 risk);
patch applies unchanged to .035 on any fw *if .035 runs* (**high**); supporting .036–.039
(**requires a per-version dump each**; .039 moot = needs 14.00 = no JB). **Open unknowns:** the exact
CE-100096-6 trigger, whether kstuff-NG for 13.xx shipped (affects offline activation on 13.xx), and
notification overwrite behavior off-12.00.

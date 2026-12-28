# Apple Music on PS5 — version & firmware compatibility

Which Apple Music app versions exist, what firmware each needs, and which are worth ps5apple
supporting. Source data was read from the public **prosperopatches.com** archive (the per-version
list renders only in a real browser; a plain HTTP fetch sees "Loading patches…") and cross-checked
against PlayStation's firmware list and PS5 jailbreak references on **2026-12-01**.

## TL;DR

- **Install Apple Music `01.000.035` whatever your jailbroken firmware is (12.00 – 14.42).** It only
  *requires* firmware 12.00, so it installs across the whole modern jailbreak range, and its frontend
  is the exact build ps5apple already patches — **one app version, one patch, the whole range**. Do
  **not** install a newer build just because your firmware allows it; a newer frontend would fail the
  patch's hash check.
- The newest version on the archive is `01.000.039`, which needs fw 14.00 and is installable on
  14.00 – 14.42 (ElNino). ps5apple still only patches `01.000.035`, so install `.035` there too.
- **Open risk above fw 12.40:** community sources report an online media-app licence check
  (`CE-100096-6`) starting at firmware **12.60**. Apple Music is not named in those reports, but it is
  unverified — a signed-out console on 12.60 – 14.42 needs a real test before we promise it works.

## Full version → firmware map (PPSA03622, EU, `EP6365-PPSA03622_00-1110386640607292`)

Required firmware is a **minimum**. Apple Music launched on PS5 on **2021-10-27**
([PlayStation Blog](https://blog.playstation.com/2021/10/27/apple-music-launches-on-ps5-today/)).
Latest build is `01.000.039`.

| Version | Min firmware | PKG size | Date added | On a jailbroken console? |
|---|---|---|---|---|
| 01.000.039 | 14.00.00.39 | 91.7 MB | 2026-10-02 | ⚠️ installable on fw 14.00 – 14.42 (ElNino); not patched — use `.035` |
| 01.000.038 | 13.00.00.40 | 130.3 MB | 2026-03-30 | ✅ newest installable on fw 13.00 – 13.60 |
| 01.000.037 | 12.70.00.01 | 130.9 MB | 2026-02-26 | ✅ |
| 01.000.036 | 12.40.00.09 | 130.1 MB | 2026-01-14 | ✅ |
| **01.000.035** | **12.00.00.43** | 129.9 MB | 2025-09-25 | ✅ **ps5apple's supported build** |
| 01.000.034 | 11.60.00.05 | 129.1 MB | 2025-07-30 | ✅ |
| 01.000.033 | 11.20.00.05 | 129.3 MB | 2025-06-02 | ✅ |
| 01.000.032 | 10.60.00.06 | 128.2 MB | 2025-03-27 | ✅ |
| 01.000.031 | 10.40.00.07 | 127.3 MB | 2025-01-14 | ✅ |
| 01.000.030 | 09.60.00.04 | 127.2 MB | 2024-09-26 | ✅ |
| 01.000.029 | 09.40.00.08 | 126.4 MB | 2024-07-24 | ✅ |
| 01.000.028 | 09.20.00.05 | 126.1 MB | 2024-06-03 | ✅ |
| 01.000.027 | 09.20.00.05 | 125.8 MB | 2024-05-21 | ✅ |
| 01.000.026 | 09.00.00.45 | 124.4 MB | 2024-03-26 | ✅ |
| 01.000.025 | 08.40.00.05 | 121.3 MB | 2024-01-08 | ✅ |
| 01.000.024 | 08.00.00.44 | 122.3 MB | 2023-11-15 | ✅ |
| 01.000.023 | 08.00.00.44 | 121.8 MB | 2023-09-25 | ✅ |
| 01.000.022 | 07.40.00.06 | 119.1 MB | 2023-07-26 | ✅ |
| 01.000.021 | 07.20.00.05 | 118.9 MB | 2023-06-05 | ✅ |
| 01.000.020 | 07.01.00.00 | 118.8 MB | 2023-03-27 | ✅ (at the JB floor) |
| 01.000.019 | 06.02.00.04 | 117.9 MB | 2023-01-05 | ✅ (below the 7.00 JB floor) |
| 01.000.018 | 06.00.00.00 | 117.1 MB | 2022-10-05 | ✅ (below the JB floor) |
| 01.000.016 | 05.50.00.00 | 125.5 MB | 2022-08-02 | ✅ (below the JB floor) |
| 01.000.015 | 05.10.00.00 | 125.2 MB | 2022-06-02 | ✅ (below the JB floor) |
| 01.000.011 | 05.00.00.00 | 122.8 MB | 2022-04-05 | ✅ (below the JB floor) |
| 01.000.010 | 04.03.00.00 | 132.9 MB | 2021-11-29 | ✅ (below the JB floor) |
| 01.000.009 | 04.00.00.00 | 132.9 MB | 2021-10-31 | ✅ (below the JB floor) |

Versions `.017`, `.014`, `.013`, `.012`, and `.008` and below are not on the archive (never ingested).

## How firmware gates which version you can install

A PS5 installs any app whose **minimum** required firmware is **≤ the console's current firmware**,
and PS5 firmware cannot be downgraded. So your firmware sets a *ceiling* on the newest Apple Music
you can install, but you can always install an older build:

| Console firmware | Newest Apple Music it can install |
|---|---|
| 12.00 – 12.3x | `01.000.035` |
| 12.40 – 12.6x | `01.000.036` |
| 12.70 | `01.000.037` |
| 13.00 – 13.60 | `01.000.038` |
| 14.00 – 14.42 | `01.000.039` (ps5apple still expects `.035`) |

The jailbreak window is **fw 7.00 – 14.42**: the Relapse chain covers 7.00 – 13.60 (published
2026-09-29, PS5 Slim and Pro included), and ElNino covers 14.00, 14.10, 14.20, 14.22, 14.23, 14.40
and 14.42 (December 2026). The ps5apple payload is built with the updated ps5-payload-dev SDK, whose
runtime carries the kernel offsets for all of those builds.

## Why `01.000.035` is the right single target

Two facts combine in our favour:

1. `01.000.035` requires only firmware **12.00**, so **every** console in the 12.00 – 14.42 jailbreak
   range can install it.
2. Apple Music ships its MusicKit-JS **frontend inside the package** (it is not fetched from a CDN at
   runtime), and that frontend is identical for a given app version. So a user on firmware 13.00 who
   installs `01.000.035` is running the **same frontend bytes** ps5apple already patches.

Together that means **our existing single patch covers the entire modern jailbreak range for free** —
as long as users install `.035` rather than the newest build their firmware would allow. The only
thing that changes across firmwares is the *runtime environment* (the sandbox mount and the relaunch
call), which the payload already handles defensively; see [Firmware support](../README.md#firmware-support).

## The `CE-100096-6` online-licence risk (above fw 12.40)

This is the one real threat to broad firmware support, and it is **unverified for Apple Music**:

- **Official:** Sony documents `CE-100096-6` only as a generic "problem loading the application,"
  with no mention of licences or media apps
  ([Sony support](https://www.playstation.com/en-us/support/error-codes/ps5/ce-100096-6/)).
- **Community claim:** the PS5 Developer Wiki states that since firmware **12.60**, media apps that
  used to be DRM-free now require a **network licence** or throw `CE-100096-6`
  ([psdevwiki Vulnerabilities](https://www.psdevwiki.com/ps5/Vulnerabilities)). It ties the block to
  the specific **exploited** builds (Netflix and YouTube, used by Y2JB / Netflix-N-Hack) — **Apple
  Music is not named**, and it has no known exploit use, so it may not be targeted.
- **Documented-safe range:** firmware **12.00 – 12.4x** is the only range where community sources
  describe media apps running on a signed-out console with local account activation alone.
- **Open question:** whether `01.000.035` launches offline on firmware 12.60 – 14.42. Our own
  console is on 12.00, so **we cannot test this** — it needs a community tester with a higher-firmware
  jailbroken console signed out of PSN. No workaround is documented beyond staying below 12.60;
  [`offact`](https://github.com/ps5-payload-dev/offact) makes no claim about media-app licences.

## Compatibility roadmap

Ordered by value vs. effort:

1. **Document the universal `.035` guidance (done in this release).** Tell every user to install
   `.035` whatever their firmware. No code, biggest reach.
2. **Verify the 12.60 – 14.42 licence question.** Get a tester to confirm `.035` launches offline on
   a > 12.40 console. If it does, we genuinely cover 12.00 – 14.42; if not, the honest ceiling is
   12.40.
3. **Downward support for sub-12.00 jailbroken consoles.** Users on fw 7.00 – 11.60 cannot install
   `.035`; they need an older build (`.034` at 11.60 down to `.020` at 7.01). Each target needs its
   **own** frontend dump, anchor signatures, and hashes. Real breadth, real work.
4. **Upward support.** Only `.036` (needs fw 12.40) sits in the documented-safe range. `.037` / `.038`
   live in the `CE-100096-6` risk zone and are not worth a dump until that check is ruled out for
   Apple Music.

## What supporting another version actually costs

ps5apple refuses any build but `01.000.035` by hash, on purpose — it will not blind-patch an unknown
frontend. Adding a version is therefore a deliberate port, per version:

1. Obtain that version's package (same prosperopatches → Sony-CDN → `tools/merge_pkg.py` route as the
   install guide) and dump its frontend from a console.
2. Record its `launcher.js` / `Metrics.js` hashes in `hashes/`.
3. Re-locate the sign-in anchors in the new frontend — they are **not** assumed to survive between
   versions — and add a per-version patch definition.
4. Validate on hardware at a firmware that can run that build.

See [PLAN.md](PLAN.md) for the patch internals and [INSTALL_APPLE_MUSIC.md](INSTALL_APPLE_MUSIC.md)
for the package route.

## Sources

- prosperopatches.com — `PPSA03622` patch list (read in a browser 2026-12-01): version, required
  firmware, PKG size, date per build.
- PlayStation firmware list — <https://www.playstation.com/support/hardware/ps5/system-software-info/>
  (fw 12.00, 12.40, 12.60, 12.70, 13.00, 13.60, 14.x all exist).
- Apple Music PS5 launch — <https://blog.playstation.com/2021/10/27/apple-music-launches-on-ps5-today/>.
- PS5 jailbreak firmware window: Relapse (7.00 – 13.60) and ElNino (<https://github.com/BreadJS/elnino>,
  14.00, 14.10, 14.20, 14.22, 14.23, 14.40, 14.42) — community jailbreak references, December 2026.
- ps5-payload-dev SDK (<https://github.com/ps5-payload-dev/sdk>) — runtime kernel offsets through 14.42.
- `CE-100096-6` — Sony support page (generic) and psdevwiki Vulnerabilities (the media-app licence
  claim, single-sourced, unverified for Apple Music).

*Firmware/version figures are from a community archive and secondary sources except where an official
link is given; treat the `CE-100096-6` behaviour as unverified until tested on hardware.*

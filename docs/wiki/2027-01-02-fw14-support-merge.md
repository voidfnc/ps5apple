# Firmware 14.00–14.42 support — merge & release record

**Date:** 2027-01-02 · **Outcome:** PR #15 merged, console guide cherry-picked, **v0.1.4 released**.
**Release:** <https://github.com/voidfnc/ps5apple/releases/tag/v0.1.4>

---

## 1. Context

After v0.1.2 (2026-12-02) the project docs said *"14.00+ has no public jailbreak"*. In December
2026 that stopped being true: the **ElNino** jailbreak
([BreadJS/elnino](https://github.com/BreadJS/elnino)) shipped for firmware **14.00, 14.10, 14.20,
14.22, 14.23, 14.40 and 14.42**, and the ps5-payload-dev SDK picked up kernel offsets for exactly
the same seven builds (last one: 14.42 on 2026-12-18).

On 2026-12-28 **@Andrew-dll** opened PR [#15](https://github.com/voidfnc/ps5apple/pull/15)
"Add firmware 14.00 to 14.42 support" (PR #14 was an earlier closed duplicate) and published a
fork (Andrew-dll/ps5apple) with a pre-release tagged v0.1.3 that parts of the community installed.
Issues [#12](https://github.com/voidfnc/ps5apple/issues/12) (a hash-gate diagnostics report) and
[#13](https://github.com/voidfnc/ps5apple/issues/13) ("update for 14.42 ElNino JB?") were open
and waiting on this work.

## 2. What the contribution actually was

The fork was **3 commits** ahead of v0.1.2; PR #15 carried only the first:

| Commit | Content | Disposition |
|---|---|---|
| `ca02474b` | `kernel_get_fw_version()` in the diagnostics report + docs updated to the 7.00–14.42 window | **merged via PR #15** (`7c85145`) |
| `6fb4d645` | `docs/CONSOLE_GUIDE_14_00_PLUS.md` (216-line 14.x console walkthrough) + README link | **cherry-picked** (`c875077`), authorship preserved |
| `ece2457f` | Fork-branded README rewrite | **rejected** — dropped upstream content (badges, demo video, build docs, security/legal sections) and redirected issues to the fork |

The entire code change was: one `#include <ps5/kernel.h>`, ~10 lines in `write_diag_report`
(report real firmware via `kernel_get_fw_version()`, BCD-formatted as `%x.%02x`), and a comment
in `diag.h`. No changes to any token-handling path (`seed_patch.c`, `http_server.c`,
`cookie_jar.c`).

## 3. Verification performed before merging

Independent checks, not just the contributor's claims:

- **SDK verified against upstream source.** `ps5-payload-dev/sdk@ca939c8` (HEAD, 2026-12-27)
  contains `kernel_get_fw_version()` in `include/ps5/kernel.h` and `__kernel_init` offset cases
  for exactly 14.00/14.10/14.20/14.22/14.23/14.40/14.42 — matching ElNino's coverage one-for-one.
- **Firmware-version encoding verified.** `sdk_ps5_ver` is BCD (14.42 → `0x14420000`), so the
  PR's `%x.%02x` formatting of the top two bytes prints `14.42` correctly for every valid
  firmware. The `char fw[8]` buffer is bounded in all cases and consumed synchronously by
  `diag_build` — no stack escape.
- **Contributor's fork binary analyzed.** His v0.1.3 `ps5apple.elf` (sha256 `283be05a…`) was
  downloaded and scanned: all seven 14.x BCD constants cluster in the `__kernel_init` switch
  region and the `%x.%02x` string is present — the binary was genuinely the new build, not a
  relabeled v0.1.2. (Our v0.1.2 ELF lacked the 14.23/14.40/14.42 cases.)
- **ElNino is a real, current project** (1.6k+ stars) covering exactly the seven firmwares.
- **Contributor is a scene developer**, not a drive-by: Andrew-dll authored the galberik userland
  exploit repos, ps5-blu-point, AniketosHEN — the toolchain ps5apple runs on.
- **Community testing existed but informal**: multiple reports of the fork build working on
  14.00–14.42 (issue #13 thread + Discord). No structured test matrix; docs keep the honest
  "hardware-tested on 12.00 only" framing.

**Supply-chain decision:** official release binaries are built by the maintainer from merged
source in a controlled environment — never adopted from third-party build artifacts. The fork's
binary was used only as verification evidence.

## 4. Gaps found and fixed at merge time

- `docs/TROUBLESHOOTING.md` still said the firmware field is "currently reported as `unknown`" —
  updated (fixed in `da05743`).
- `PS5APPLE_VERSION` had been stuck at `"0.1.0"` since the first release — every diagnostics
  report (including issue #12's) misreported the payload version. Bumped to `"0.1.4"`.
- `payload/README.md` gained a minimum-SDK note: the tagged SDK releases up to **v0.50**
  (2026-11-19) predate the 14.23/14.40/14.42 offsets; building for 14.x requires SDK source at
  `ca939c8` or newer.
- **Version skipped 0.1.3**: the fork's pre-release already circulated as "v0.1.3", so the
  official release is **v0.1.4** to avoid two different binaries sharing one version number.

## 5. Release build & verification (2027-01-02)

- SDK cloned from source at `ca939c8`, built in WSL (Ubuntu 24.04, clang-18), installed to a
  fresh prefix. Its `crt1.o` was scanned and confirmed to carry all seven 14.x offset cases plus
  `kernel_get_fw_version`.
- `ps5apple.elf` (4,039,760 bytes) and `amunmount.elf` (115,800 bytes) rebuilt clean with
  `-Wall -Wextra`, no warnings.
- **Host regression tests:** `test_seed_patch` — all 161 checks passed; `test_diag` — all checks
  passed (both under ASan/UBSan).
- **Binary scan of the shipped ELF:** all seven 14.x cases present in the switch region,
  `%x.%02x` format string present, `0.1.4` version string present.
- Release assets (SHA-256):
  - `ps5apple.elf` — `6aa182d64a6abf04d4362dab833b9edb7efa150a0ea0d0ed66943ae3413e014b`
  - `amunmount.elf` — `83e85aeed2d77105993fe6df55a08bf38995cd913cdb0d02a5c0b6b062ed312f`

## 6. Issue resolution

- **#13** — answered and closed: v0.1.4 adds 14.00–14.42 support.
- **#12** — answered: the reporter's `launcher.js` (1,076,149 bytes vs. the expected 1,268,865)
  is not `01.000.035` — almost certainly `01.000.039`. Guidance: install `.035` (installs on every
  jailbreakable firmware since required-fw is a floor), disable auto-updates, use v0.1.4. Asked
  which region their storefront is, in case a regional `.035` variant exists — left open pending
  their confirmation.

## 7. Answered questions worth remembering

- **"Which Apple Music version on 14.x?"** — `01.000.035`, same as everywhere. `.039` (the fw-14
  build) is **not** patched and is refused by the hash gate; supporting it would need a fresh
  frontend dump, new anchors and hashes (see [COMPATIBILITY.md](../COMPATIBILITY.md)).
- **`CE-100096-6` licence-check risk (fw 12.60+):** community reports of `.035` working signed-out
  on 14.x are encouraging but informal. The caveat stays until someone documents a real test.

## 8. Open items carried forward

- Structured on-hardware validation of 12.60–14.42 (needs testers; reporter outreach in the
  release notes).
- `CE-100096-6` verification for Apple Music above fw 12.40.
- `.036`–`.039` frontend ports and sub-12.00 downward support — each needs its own dump + anchors
  (roadmap in COMPATIBILITY.md).
- iOS Shortcut on-device end-to-end confirmation (host-validated only).
- Undocumented known limitations from the 2026-12-01 stability investigation (Control Center
  "Music" card showing stock sign-in; music videos audio-only — confirmed native protected-video
  wall, not frontend-fixable). Still to be written into TROUBLESHOOTING.md / release notes.

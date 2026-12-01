# tools/

Host-side helpers, run on a PC, never on the console.

- **`build_patch.py`** — build the patched Apple Music frontend from your own dump and your own
  `media-user-token`. Emits `out/launcher.js` and `out/Metrics.js` (git-ignored) and prints the
  `PATCHED_SHA256` / `LAUNCHER_SIZE` to set in `payload/src/ps5apple.c`. Your token is written only
  into `out/`; never commit it.
- **`merge_pkg.py`** — join a split retail package (main `.pkg` + `_sc.pkg` + `.crc`) into a single
  installable `.pkg`, verifying every CRC32C block. Used to obtain the app for a PSN-free install;
  see [docs/INSTALL_APPLE_MUSIC.md](../docs/INSTALL_APPLE_MUSIC.md).

Dumps are untrusted proprietary data: keep them in their own directory (`dumps/`, git-ignored) and
pass paths as arguments — never run a tool from inside the dump directory. Run with `python -I` so
the dump directory is not on the import path.

# frontend/

The patch definitions applied to the Apple Music app's cached web frontend. **Our edits only —
never a copy of the Apple Music frontend itself.**

- [`patches/applemusic-PPSA03622-01.000.035.json`](patches/) describes every edit for the supported
  build: the four `launcher.js` edits (first-party auth flip, account seed, subscription gate) and
  the `Metrics.js` boot-crash guard. Each edit carries a short minified *anchor* used only to locate
  it; the injected code is original, and the owner's `media-user-token` appears only as a
  `<MEDIA_USER_TOKEN>` placeholder.

The patch is applied **on-console** by the payload's `seed_patch.c` module (which reads the
owner's token from `/data/ps5apple/seed.json` and regenerates the patched files in C before
each stage). The host-side tool [`tools/build_patch.py`](../tools/) is the reference
implementation and is byte-identical to the on-console port; it's kept for developer
cross-checks (see [`payload/tests/`](../payload/tests/)) and is no longer part of the user-facing
install flow. See the top-level [README](../README.md) and [docs/PLAN.md](../docs/PLAN.md).

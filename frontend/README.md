# frontend/

The patch definitions applied to the Apple Music app's cached web frontend. **Our edits only —
never a copy of the Apple Music frontend itself.**

- [`patches/applemusic-PPSA03622-01.000.035.json`](patches/) describes every edit for the supported
  build: the four `launcher.js` edits (first-party auth flip, account seed, subscription gate) and
  the `Metrics.js` boot-crash guard. Each edit carries a short minified *anchor* used only to locate
  it; the injected code is original, and the owner's `media-user-token` appears only as a
  `<MEDIA_USER_TOKEN>` placeholder.

The host-side tool [`tools/build_patch.py`](../tools/) reads this logic, takes your own dump plus
your own token, and produces the patched files in the git-ignored `out/`. See the top-level
[README](../README.md) and [docs/PLAN.md](../docs/PLAN.md).

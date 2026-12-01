# hashes/

Known-good hashes of the Apple Music app builds ps5apple supports. The payload refuses to touch a
cache whose hash is not listed here, so an unexpected app update is left alone rather than
corrupted.

One entry per supported build: app version, the files hashed, and their digests. The approach
(hash-gate before patching) follows spotless; see [docs/PLAN.md](../docs/PLAN.md) for how it works.

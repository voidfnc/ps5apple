# tests/

Tests for the parts that can be wrong without a console:

- the hash gate: a known build passes, an unknown or altered build is refused;
- patch application: the edits land exactly where intended on a known build and nowhere else;
- backup and restore round-trip to byte-identical originals.

Fixtures are synthetic or derived from our own patch definitions — no Apple frontend is checked in.

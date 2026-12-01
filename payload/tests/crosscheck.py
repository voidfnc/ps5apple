#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
#
# ps5apple - byte-compare payload/src/seed_patch.c against tools/build_patch.py.
#
# Copyright (C) 2026 voidfnc
#
# This program is free software: you can redistribute it and/or modify it under
# the terms of the GNU General Public License as published by the Free Software
# Foundation, either version 3 of the License, or (at your option) any later
# version. See <https://www.gnu.org/licenses/>.
#
# Reads the set written by `test_seed_patch --emit DIR` (synthetic input) or
# `test_seed_patch --real LAUNCHER METRICS DIR` (your own stock dump), runs the
# UNMODIFIED build_patch.build_launcher / build_metrics on the .orig files with
# the same mut / account id / storefront, and compares with the C output.
#
# build_patch.py draws a random uuid4 for the account id; here that one call is
# pinned (in this process only) to the id the C side used, so the two outputs
# are comparable. With --synthetic the pinned stock digest is likewise pointed
# at the synthetic input, mirroring the C test hook. Nothing on disk changes.
#
#   python3 -I payload/tests/crosscheck.py --dir /tmp/spx --synthetic
#   python3 -I payload/tests/crosscheck.py --dir /tmp/spr
#
# Exit 0 = byte-identical.
import argparse
import hashlib
import importlib.util
import os
import sys


def rd(d, name):
    with open(os.path.join(d, name), "rb") as f:
        return f.read()


def first_diff(a, b):
    n = min(len(a), len(b))
    for i in range(n):
        if a[i] != b[i]:
            return i
    return n


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", required=True)
    ap.add_argument("--synthetic", action="store_true",
                    help="input is test_seed_patch's synthetic buffer, not a real dump")
    a = ap.parse_args()

    sys.dont_write_bytecode = True  # leave tools/__pycache__ alone
    here = os.path.dirname(os.path.abspath(__file__))
    bp_path = os.path.normpath(os.path.join(here, "..", "..", "tools", "build_patch.py"))
    spec = importlib.util.spec_from_file_location("build_patch", bp_path)
    bp = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(bp)

    l_orig = rd(a.dir, "launcher.orig.js")
    m_orig = rd(a.dir, "Metrics.orig.js")
    mut = rd(a.dir, "mut.txt").decode("ascii")
    acct = rd(a.dir, "uuid.txt").decode("ascii")
    storefront = rd(a.dir, "storefront.txt").decode("ascii")

    class _PinnedUuid:
        @staticmethod
        def uuid4():
            return acct

    bp.uuid = _PinnedUuid
    if a.synthetic:
        bp.LAUNCHER_ORIG_SHA = hashlib.sha256(l_orig).hexdigest()

    ok = True
    for name, py, c in (
        ("launcher.js", bp.build_launcher(l_orig, mut, storefront), rd(a.dir, "launcher.c.js")),
        ("Metrics.js", bp.build_metrics(m_orig), rd(a.dir, "Metrics.c.js")),
    ):
        same = py == c
        ok = ok and same
        print("%-11s python size=%d sha256=%s" % (name, len(py), hashlib.sha256(py).hexdigest()))
        print("%-11s C      size=%d sha256=%s  %s" % (
            name, len(c), hashlib.sha256(c).hexdigest(), "IDENTICAL" if same else "DIFFERENT"))
        if not same:
            print("  first difference at byte %d" % first_diff(py, c))
    print("RESULT: %s" % ("byte-identical" if ok else "MISMATCH"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

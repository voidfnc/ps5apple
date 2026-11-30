# ps5apple - tests for tools/merge_pkg.py
#
# Copyright (C) 2026 the ps5apple project. Licensed under the GNU General
# Public License, version 3.0 or later. See tools/merge_pkg.py.
"""Tests for merge_pkg using synthetic fixtures only (no real package data)."""
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))

import merge_pkg  # noqa: E402

BLOCK = merge_pkg.BLOCK
TITLE = merge_pkg.DEFAULT_TITLE_ID
CONTENT = merge_pkg.DEFAULT_CONTENT_ID
VERSION = '01.002.000'
FIRMWARE = '0x0900000000000000'
STEM = CONTENT


def build_main(blocks=2, offset=None):
    size = blocks * BLOCK
    data = bytearray(os.urandom(size))
    data[:4] = merge_pkg.FIH_MAGIC
    struct.pack_into('<Q', data, merge_pkg.OFFSET_POS, size if offset is None else offset)
    return bytes(data)


def build_sc(title=TITLE, content=CONTENT, version=VERSION, size=BLOCK + 12345):
    param = {
        'titleId': title,
        'contentId': content,
        'contentVersion': version,
        'requiredSystemSoftwareVersion': FIRMWARE,
        'addcont': {'enabled': False},
    }
    body = json.dumps(param).encode('utf-8')
    data = bytearray(os.urandom(size))
    data[:4] = merge_pkg.CNT_MAGIC
    data[0x200:0x200 + len(body)] = body
    return bytes(data)


def build_crc(main, sc):
    whole = main + sc
    out = bytearray()
    for pos in range(0, len(whole), BLOCK):
        out += struct.pack('<I', merge_pkg.crc32c(whole[pos:pos + BLOCK]))
    return bytes(out)


class MergeTestBase(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.root = Path(self._tmp.name)
        self.inp = self.root / 'in'
        self.inp.mkdir()
        self.out_dir = self.root / 'out'
        self.out = self.out_dir / 'merged.pkg'

    def write_inputs(self, main=None, sc=None, crc=None):
        self.main = main if main is not None else build_main()
        self.sc = sc if sc is not None else build_sc()
        self.crc = crc if crc is not None else build_crc(self.main, self.sc)
        (self.inp / (STEM + '.pkg')).write_bytes(self.main)
        (self.inp / (STEM + '_sc.pkg')).write_bytes(self.sc)
        (self.inp / (STEM + '.crc')).write_bytes(self.crc)

    def assert_no_output(self):
        self.assertFalse(self.out.exists())
        self.assertFalse(Path(str(self.out) + '.json').exists())
        if self.out_dir.exists():
            self.assertEqual([], list(self.out_dir.iterdir()), 'temp files left behind')


class CleanMerge(MergeTestBase):
    def test_clean_merge_and_report(self):
        self.write_inputs()
        report = merge_pkg.merge(self.inp, self.out)
        merged = self.out.read_bytes()
        self.assertEqual(self.main + self.sc, merged)
        sidecar = json.loads(Path(str(self.out) + '.json').read_text(encoding='utf-8'))
        self.assertEqual(report, sidecar)
        self.assertEqual(TITLE, sidecar['title_id'])
        self.assertEqual(CONTENT, sidecar['content_id'])
        self.assertEqual(VERSION, sidecar['version'])
        self.assertEqual(FIRMWARE, sidecar['required_system_software'])
        self.assertIs(False, sidecar['modified'])
        self.assertEqual(len(merged), sidecar['bytes'])
        self.assertEqual(hashlib.sha256(merged).hexdigest(), sidecar['sha256'])
        self.assertEqual(4, sidecar['crc32c_blocks_verified'])
        self.assertEqual(4, len(self.crc) // 4)
        by_name = {p['file']: p for p in sidecar['pieces']}
        self.assertEqual(len(self.main), by_name[STEM + '.pkg']['bytes'])
        self.assertEqual(hashlib.sha256(self.main).hexdigest(), by_name[STEM + '.pkg']['sha256'])
        self.assertEqual(len(self.sc), by_name[STEM + '_sc.pkg']['bytes'])
        self.assertEqual(hashlib.sha256(self.sc).hexdigest(), by_name[STEM + '_sc.pkg']['sha256'])
        # Inputs are untouched and the output is plain LF JSON.
        self.assertEqual(self.main, (self.inp / (STEM + '.pkg')).read_bytes())
        self.assertNotIn(b'\r', Path(str(self.out) + '.json').read_bytes())
        self.assertEqual([self.out.name, self.out.name + '.json'], sorted(p.name for p in self.out_dir.iterdir()))

    def test_delta_piece_is_ignored(self):
        self.write_inputs()
        (self.inp / (STEM + '-DP.pkg')).write_bytes(b'not part of the stream')
        merge_pkg.merge(self.inp, self.out)
        self.assertEqual(self.main + self.sc, self.out.read_bytes())

    def test_flags_override_pins_and_expect_version(self):
        self.write_inputs(sc=build_sc(title='PPSA00001', content='EP0000-PPSA00001_00-TESTCONTENT00000'))
        with self.assertRaises(ValueError):
            merge_pkg.merge(self.inp, self.out)
        report = merge_pkg.merge(self.inp, self.out, expected_version=VERSION,
                                 title_id='PPSA00001', content_id='EP0000-PPSA00001_00-TESTCONTENT00000')
        self.assertEqual('PPSA00001', report['title_id'])

    def test_wrong_expected_version_rejected(self):
        self.write_inputs()
        with self.assertRaisesRegex(ValueError, 'version mismatch'):
            merge_pkg.merge(self.inp, self.out, expected_version='99.999.000')
        self.assert_no_output()


class Rejections(MergeTestBase):
    def test_corrupted_block_fails_crc(self):
        self.write_inputs()
        crc = build_crc(self.main, self.sc)  # computed over the clean bytes
        bad = bytearray(self.main)
        bad[BLOCK + 100] ^= 0xFF  # flip a byte in the second block
        (self.inp / (STEM + '.pkg')).write_bytes(bytes(bad))
        with self.assertRaisesRegex(ValueError, r'CRC32C mismatch at block 1'):
            merge_pkg.merge(self.inp, self.out)
        self.assertEqual(crc, (self.inp / (STEM + '.crc')).read_bytes())
        self.assert_no_output()

    def test_corrupted_sc_block_fails_crc(self):
        self.write_inputs()
        bad = bytearray(self.sc)
        bad[-1] ^= 0x01  # final partial block
        (self.inp / (STEM + '_sc.pkg')).write_bytes(bytes(bad))
        with self.assertRaisesRegex(ValueError, 'CRC32C mismatch'):
            merge_pkg.merge(self.inp, self.out)
        self.assert_no_output()

    def test_wrong_crc_length_rejected(self):
        self.write_inputs()
        (self.inp / (STEM + '.crc')).write_bytes(self.crc[:-4])
        with self.assertRaisesRegex(ValueError, 'CRC file length'):
            merge_pkg.merge(self.inp, self.out)
        self.assert_no_output()

    def test_wrong_title_id_rejected(self):
        self.write_inputs(sc=build_sc(title='PPSA99999'))
        with self.assertRaisesRegex(ValueError, 'title/content ID'):
            merge_pkg.merge(self.inp, self.out)
        self.assert_no_output()

    def test_wrong_content_id_rejected(self):
        self.write_inputs(sc=build_sc(content='EP6365-PPSA03622_00-0000000000000000'))
        with self.assertRaisesRegex(ValueError, 'title/content ID'):
            merge_pkg.merge(self.inp, self.out)
        self.assert_no_output()

    def test_refuses_to_overwrite_existing_output(self):
        self.write_inputs()
        self.out_dir.mkdir()
        self.out.write_bytes(b'precious')
        with self.assertRaisesRegex(ValueError, 'already exists'):
            merge_pkg.merge(self.inp, self.out)
        self.assertEqual(b'precious', self.out.read_bytes())
        self.assertEqual([self.out.name], [p.name for p in self.out_dir.iterdir()])

    def test_refuses_to_overwrite_existing_report(self):
        self.write_inputs()
        self.out_dir.mkdir()
        report = Path(str(self.out) + '.json')
        report.write_text('keep', encoding='utf-8')
        with self.assertRaisesRegex(ValueError, 'already exists'):
            merge_pkg.merge(self.inp, self.out)
        self.assertFalse(self.out.exists())
        self.assertEqual('keep', report.read_text(encoding='utf-8'))

    def test_misaligned_offset_rejected(self):
        main = build_main(offset=2 * BLOCK + 1)
        self.write_inputs(main=main)
        with self.assertRaisesRegex(ValueError, 'offset'):
            merge_pkg.merge(self.inp, self.out)
        self.assert_no_output()

    def test_offset_not_matching_size_rejected(self):
        # Aligned to 64 KiB but not equal to the main piece's length.
        self.write_inputs(main=build_main(offset=3 * BLOCK))
        with self.assertRaisesRegex(ValueError, 'offset'):
            merge_pkg.merge(self.inp, self.out)
        self.assert_no_output()

    def test_size_matches_but_unaligned_rejected(self):
        # Offset equals the file size, but the size is not a 64 KiB multiple.
        data = bytearray(build_main(blocks=2) + b'\0' * 10)
        struct.pack_into('<Q', data, merge_pkg.OFFSET_POS, len(data))
        self.write_inputs(main=bytes(data))
        with self.assertRaisesRegex(ValueError, 'offset'):
            merge_pkg.merge(self.inp, self.out)
        self.assert_no_output()

    def test_bad_magic_rejected(self):
        main = bytearray(build_main())
        main[:4] = b'NOPE'
        self.write_inputs(main=bytes(main))
        with self.assertRaisesRegex(ValueError, 'FIH and CNT'):
            merge_pkg.merge(self.inp, self.out)
        sc = bytearray(build_sc())
        sc[:4] = b'NOPE'
        self.write_inputs(main=build_main(), sc=bytes(sc))
        with self.assertRaisesRegex(ValueError, 'FIH and CNT'):
            merge_pkg.merge(self.inp, self.out)
        self.assert_no_output()

    def test_stray_extra_pkg_rejected(self):
        self.write_inputs()
        (self.inp / 'stray.pkg').write_bytes(b'x')
        with self.assertRaisesRegex(ValueError, 'extra PKGs'):
            merge_pkg.merge(self.inp, self.out)
        self.assert_no_output()

    def test_missing_piece_rejected(self):
        self.write_inputs()
        (self.inp / (STEM + '.crc')).unlink()
        with self.assertRaisesRegex(ValueError, 'Missing input'):
            merge_pkg.merge(self.inp, self.out)
        self.assert_no_output()

    def test_output_inside_input_folder_rejected(self):
        self.write_inputs()
        with self.assertRaisesRegex(ValueError, 'outside the input folder'):
            merge_pkg.merge(self.inp, self.inp / 'merged.pkg')
        with self.assertRaisesRegex(ValueError, 'outside the input folder'):
            merge_pkg.merge(self.inp, self.inp / 'sub' / 'merged.pkg')
        self.assertEqual(3, len(list(self.inp.iterdir())))

    def test_symlinked_input_rejected(self):
        self.write_inputs()
        target = self.root / 'real.crc'
        link = self.inp / (STEM + '.crc')
        target.write_bytes(link.read_bytes())
        link.unlink()
        try:
            os.symlink(target, link)
        except (OSError, NotImplementedError, AttributeError):
            self.skipTest('symlinks not available on this system')
        with self.assertRaisesRegex(ValueError, 'symlink'):
            merge_pkg.merge(self.inp, self.out)
        self.assert_no_output()

    def test_symlinked_output_rejected(self):
        self.write_inputs()
        self.out_dir.mkdir()
        target = self.root / 'elsewhere.pkg'
        target.write_bytes(b'x')
        try:
            os.symlink(target, self.out)
        except (OSError, NotImplementedError, AttributeError):
            self.skipTest('symlinks not available on this system')
        with self.assertRaisesRegex(ValueError, 'symlink'):
            merge_pkg.merge(self.inp, self.out)
        self.assertEqual(b'x', target.read_bytes())


class Crc32c(unittest.TestCase):
    def test_known_vectors(self):
        self.assertEqual(0xE3069283, merge_pkg._crc32c_table(b'123456789'))
        self.assertEqual(0, merge_pkg._crc32c_table(b''))
        self.assertEqual(0x8A9136AA, merge_pkg._crc32c_table(b'\0' * 32))
        self.assertEqual(0xE3069283, merge_pkg.crc32c(b'123456789'))


class Cli(MergeTestBase):
    def run_cli(self, *args):
        return subprocess.run([sys.executable, str(ROOT / 'tools' / 'merge_pkg.py'), *map(str, args)],
                              capture_output=True, text=True)

    def test_cli_success(self):
        self.write_inputs()
        result = self.run_cli(self.inp, '--output', self.out, '--expect-version', VERSION)
        self.assertEqual(0, result.returncode, result.stderr)
        self.assertEqual(self.main + self.sc, self.out.read_bytes())

    def test_cli_failure_exit_code_and_message(self):
        self.write_inputs(sc=build_sc(title='PPSA99999'))
        result = self.run_cli(self.inp, '--output', self.out)
        self.assertNotEqual(0, result.returncode)
        self.assertIn('Merge stopped', result.stderr)
        self.assert_no_output()

    def test_cli_pin_flags(self):
        self.write_inputs(sc=build_sc(title='PPSA99999', content='X-PPSA99999_00-Y'))
        result = self.run_cli(self.inp, '--output', self.out, '--title-id', 'PPSA99999',
                              '--content-id', 'X-PPSA99999_00-Y')
        self.assertEqual(0, result.returncode, result.stderr)


if __name__ == '__main__':
    unittest.main()

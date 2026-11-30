#!/usr/bin/env python3
# ps5apple - join the pieces of a PS5 Apple Music retail package.
#
# Copyright (C) 2026 the ps5apple project
#
# This file is a derivative work of tools/merge_pkg.py from spotless by
# abhi245y (https://github.com/abhi245y/spotless), which is licensed under the
# GNU General Public License, version 3.0. Significant changes, dated
# 2026-11-30: re-pinned for the PS5 Apple Music app (PPSA03622); title id,
# content id and input file names are taken from command-line options and
# defaults instead of constants; the piece files are recognized by suffix;
# param.json lookup is made tolerant of nesting; the output and input paths
# are checked for symlinks and overlap; the report gains a content id field.
#
# This program is free software: you can redistribute it and/or modify it
# under the terms of the GNU General Public License as published by the Free
# Software Foundation, either version 3 of the License, or (at your option)
# any later version.
#
# This program is distributed in the hope that it will be useful, but WITHOUT
# ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
# FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for
# more details.
#
# You should have received a copy of the GNU General Public License along
# with this program. If not, see <https://www.gnu.org/licenses/>.
"""Verify and join the FIH + SC pieces of a PS5 retail package byte for byte.

The input folder holds one version of the package: the main .pkg (FIH
container), the _sc.pkg (CNT container) and the .crc file. The pieces are
checked, concatenated and written as one .pkg. Nothing is patched, signed or
decrypted, and no vendor code is included.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import tempfile

DEFAULT_TITLE_ID = 'PPSA03622'
DEFAULT_CONTENT_ID = 'EP6365-PPSA03622_00-1110386640607292'
BLOCK = 65536
PARAM_SCAN_BYTES = 4 * 1024 * 1024
FIH_MAGIC = b'\x7fFIH'
CNT_MAGIC = b'\x7fCNT'
OFFSET_POS = 0x58
HEADER_LEN = 0x60
CRC32C_CHECK = (b'123456789', 0xE3069283)

# CRC32C (Castagnoli), reflected polynomial 0x82F63B78, built the same way as
# the reference tool: a 256-entry table and a byte-at-a-time loop.
TABLE = []
for _value in range(256):
    for _ in range(8):
        _value = (_value >> 1) ^ (0x82F63B78 if _value & 1 else 0)
    TABLE.append(_value)


def _crc32c_table(data):
    value = 0xffffffff
    for byte in data:
        value = TABLE[(value ^ byte) & 255] ^ (value >> 8)
    return value ^ 0xffffffff


def _pick_crc32c():
    # Use a compiled CRC32C module when one happens to be installed, but only
    # if it agrees with the table implementation on the standard check value.
    # It is never required: the table version is always available.
    for name in ('crc32c', 'google_crc32c'):
        try:
            module = __import__(name)
            func = getattr(module, 'crc32c', None) or getattr(module, 'value')
            if func(CRC32C_CHECK[0]) == CRC32C_CHECK[1]:
                return func
        except Exception:
            continue
    return _crc32c_table


crc32c = _pick_crc32c()


def read_param(path, title_id, content_id):
    """Find the plaintext param.json in the first 4 MiB of the SC piece."""
    with path.open('rb') as stream:
        prefix = stream.read(PARAM_SCAN_BYTES)
    text = prefix.decode('utf-8', errors='replace')
    anchor = -1
    for key in ('"addcont"', '"contentId"', '"titleId"'):
        anchor = text.find(key)
        if anchor >= 0:
            break
    if anchor < 0:
        raise ValueError('Unsupported SC metadata: param.json not found in first 4 MiB')
    decoder = json.JSONDecoder()
    param = None
    start = anchor
    for _ in range(64):
        start = text.rfind('{', 0, start)
        if start < 0:
            break
        try:
            candidate, _ = decoder.raw_decode(text[start:])
        except ValueError:
            continue
        if isinstance(candidate, dict) and 'titleId' in candidate and 'contentId' in candidate:
            param = candidate
            break
    if param is None:
        raise ValueError('Unsupported SC metadata: param.json could not be parsed')
    if param.get('titleId') != title_id or param.get('contentId') != content_id:
        raise ValueError('Package title/content ID does not match %s / %s (found %s / %s)' % (
            title_id, content_id, param.get('titleId'), param.get('contentId')))
    if not isinstance(param.get('contentVersion'), str) or not param['contentVersion']:
        raise ValueError('Missing package version metadata')
    return param


def find_pieces(folder):
    """Recognize the main .pkg, _sc.pkg and .crc by name. Returns (main, sc, crc)."""
    mains, scs, crcs = [], [], []
    for entry in sorted(folder.iterdir()):
        lower = entry.name.lower()
        if lower.endswith('-dp.pkg'):
            continue  # Delta companion: not part of the FIH+SC stream, ignored.
        if lower.endswith('_sc.pkg'):
            bucket = scs
        elif lower.endswith('.pkg'):
            bucket = mains
        elif lower.endswith('.crc'):
            bucket = crcs
        else:
            continue
        if entry.is_symlink():
            raise ValueError('Input is a symlink, refusing: ' + str(entry))
        if not entry.is_file():
            raise ValueError('Input is not a regular file: ' + str(entry))
        bucket.append(entry)
    for label, bucket in (('main .pkg', mains), ('_sc.pkg', scs), ('.crc', crcs)):
        if not bucket:
            raise ValueError('Missing input: no %s in %s' % (label, folder))
    if len(mains) > 1 or len(scs) > 1:
        raise ValueError('Folder contains extra PKGs. Use one clean folder per version')
    if len(crcs) > 1:
        raise ValueError('Folder contains more than one .crc file')
    main, sc, crc = mains[0], scs[0], crcs[0]
    stem = main.name[:-len('.pkg')]
    if sc.name[:-len('_sc.pkg')] != stem or crc.name[:-len('.crc')] != stem:
        raise ValueError('Piece names do not share one stem: %s, %s, %s' % (main.name, sc.name, crc.name))
    return main, sc, crc


def _publish_exclusive(temp_path, final_path):
    """Move temp_path to final_path without ever replacing an existing file."""
    try:
        os.link(temp_path, final_path)  # Atomic and fails if final_path exists.
        temp_path.unlink()
    except FileExistsError:
        raise ValueError('Output already exists: ' + str(final_path))
    except OSError:
        # Hard links unsupported on this filesystem. os.rename fails on
        # Windows if the target exists; elsewhere the pre-check covers it.
        if final_path.exists() or final_path.is_symlink():
            raise ValueError('Output already exists: ' + str(final_path))
        os.rename(temp_path, final_path)


def _fsync_dir(path):
    if os.name != 'posix':
        return
    try:
        fd = os.open(str(path), os.O_RDONLY)
    except OSError:
        return
    try:
        os.fsync(fd)
    except OSError:
        pass
    finally:
        os.close(fd)


def merge(folder, output, expected_version=None, title_id=DEFAULT_TITLE_ID, content_id=DEFAULT_CONTENT_ID):
    folder, output = Path(folder), Path(output)
    if not folder.is_dir():
        raise ValueError('Input folder not found: ' + str(folder))
    main, sc, checksums = find_pieces(folder)

    report_path = output.with_name(output.name + '.json')
    for path in (output, report_path):
        if path.is_symlink():
            raise ValueError('Output path is a symlink, refusing: ' + str(path))
        if path.exists():
            raise ValueError('Output or report already exists; choose another output path')
    out_dir = output.parent.resolve()
    in_dir = folder.resolve()
    if out_dir == in_dir or in_dir in out_dir.parents:
        raise ValueError('Output must be outside the input folder')

    with main.open('rb') as stream:
        header = stream.read(HEADER_LEN)
    with sc.open('rb') as stream:
        magic = stream.read(4)
    if len(header) != HEADER_LEN or header[:4] != FIH_MAGIC or magic != CNT_MAGIC:
        raise ValueError('Unsupported package layout; expected FIH and CNT pieces')
    offset = struct.unpack_from('<Q', header, OFFSET_POS)[0]
    main_size = main.stat().st_size
    if offset != main_size or offset % BLOCK:
        raise ValueError('FIH SC offset does not match an aligned main-piece length')
    param = read_param(sc, title_id, content_id)
    version = param['contentVersion']
    if expected_version and version != expected_version:
        raise ValueError('Package version mismatch: ' + version)
    firmware = param.get('requiredSystemSoftwareVersion')
    size = main_size + sc.stat().st_size
    blocks = (size + BLOCK - 1) // BLOCK
    if checksums.stat().st_size != blocks * 4:
        raise ValueError('CRC file length does not match the complete package')

    output.parent.mkdir(parents=True, exist_ok=True)
    digest = hashlib.sha256()
    pieces = []
    temp_path = None
    report_temp = None
    try:
        with tempfile.NamedTemporaryFile(prefix='.' + output.name + '.', suffix='.tmp',
                                         dir=output.parent, delete=False) as dest:
            temp_path = Path(dest.name)
            with checksums.open('rb') as crc_file:
                index = 0
                for path in (main, sc):
                    piece_hash = hashlib.sha256()
                    count = 0
                    with path.open('rb') as source:
                        while True:
                            data = source.read(BLOCK)
                            if not data:
                                break
                            expected = crc_file.read(4)
                            if len(expected) != 4 or crc32c(data) != struct.unpack('<I', expected)[0]:
                                raise ValueError('CRC32C mismatch at block %d; redownload inputs' % index)
                            dest.write(data)
                            digest.update(data)
                            piece_hash.update(data)
                            count += len(data)
                            index += 1
                    pieces.append({'file': path.name, 'bytes': count, 'sha256': piece_hash.hexdigest()})
                if index != blocks or crc_file.read(1) or dest.tell() != size:
                    raise ValueError('Input changed or CRC block count mismatch')
            dest.flush()
            os.fsync(dest.fileno())
        report = {
            'title_id': title_id,
            'content_id': content_id,
            'version': version,
            'required_system_software': firmware if isinstance(firmware, str) else None,
            'bytes': size,
            'sha256': digest.hexdigest(),
            'crc32c_blocks_verified': blocks,
            'pieces': pieces,
            'modified': False,
        }
        with tempfile.NamedTemporaryFile('w', encoding='utf-8', newline='\n',
                                         prefix='.' + report_path.name + '.', suffix='.tmp',
                                         dir=output.parent, delete=False) as stream:
            report_temp = Path(stream.name)
            json.dump(report, stream, indent=2)
            stream.write('\n')
            stream.flush()
            os.fsync(stream.fileno())
        # Exclusive publish: never overwrite an existing package or report.
        _publish_exclusive(temp_path, output)
        try:
            _publish_exclusive(report_temp, report_path)
        except Exception:
            output.unlink()
            raise
        _fsync_dir(output.parent)
        return report
    finally:
        for leftover in (temp_path, report_temp):
            if leftover is not None:
                leftover.unlink(missing_ok=True)


def main_cli(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.strip().splitlines()[0])
    parser.add_argument('folder', type=Path, help='One version: main .pkg, _sc.pkg and .crc')
    parser.add_argument('--output', type=Path, required=True, help='New merged .pkg path')
    parser.add_argument('--expect-version', help='Refuse a different content version, e.g. 01.017.000')
    parser.add_argument('--title-id', default=DEFAULT_TITLE_ID,
                        help='Expected title id (default: %(default)s)')
    parser.add_argument('--content-id', default=DEFAULT_CONTENT_ID,
                        help='Expected content id (default: %(default)s)')
    args = parser.parse_args(argv)
    report = merge(args.folder, args.output, args.expect_version, args.title_id, args.content_id)
    print(json.dumps(report, indent=2))
    print('Created:', args.output)
    print('Metadata minimum firmware is not a runtime compatibility guarantee.')


if __name__ == '__main__':
    try:
        main_cli()
    except (ValueError, OSError) as exc:
        raise SystemExit('Merge stopped: ' + str(exc))

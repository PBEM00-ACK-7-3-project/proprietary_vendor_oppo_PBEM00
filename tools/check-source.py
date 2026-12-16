#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check device and vendor inputs for artifacts and enforce the vendor source layout."""

import argparse
from pathlib import Path
import re
import subprocess
import sys

ARTIFACT = re.compile(
    r'\.(?:so(?:\.\d+)*|o|a|ko|elf|bin|img|apk|apex|jar|dex|class|zip|tar|gz|xz|zst|7z|pyc)$',
    re.IGNORECASE,
)


VENDOR_ROOT = {
    'Android.bp', 'Android.mk', 'BoardConfigVendor.mk', 'PBEM00-vendor.mk', 'display.mk',
    'README.md', 'CONTRIBUTING.md', 'LICENSE', 'NOTICE', '.gitignore', '.gitattributes',
}


def vendor_path_ok(name):
    path = Path(name)
    if len(path.parts) == 1:
        return name in VENDOR_ROOT
    directory, *rest = path.parts
    if directory == 'opensource':
        return len(rest) >= 2 and re.fullmatch(r'[a-z0-9][a-z0-9._+-]*', rest[0]) is not None
    if directory == 'tools':
        return path.suffix in {'.py', '.sh', '.md'}
    if directory == 'docs':
        return path.suffix in {'.md', '.rst'}
    # Existing extraction inputs can contain text configuration, not new implementations.
    return directory == 'proprietary' and path.suffix.lower() in {
        '.cfg', '.conf', '.ini', '.json', '.prop', '.rc', '.txt', '.xml',
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--repo', type=Path, default=Path.cwd(), help='device or vendor checkout')
    parser.add_argument('--base', help='compare HEAD to this commit instead of checking the index')
    args = parser.parse_args()
    root = subprocess.check_output(['git', '-C', str(args.repo), 'rev-parse', '--show-toplevel'],
                                   text=True).rstrip('\n')
    git = ['git', '-C', root]
    revisions = ['--cached']
    if args.base:
        base = subprocess.check_output(git + ['rev-parse', '--verify', '--end-of-options',
                                               args.base + '^{commit}'], text=True).strip()
        revisions = [base, 'HEAD']
    # Use blob IDs from the diff: neither unstaged files nor rename detection
    # should affect the result. Removing legacy binaries is always allowed.
    raw = subprocess.check_output(git + ['diff', '--raw', '-z', '--no-abbrev', '--no-renames',
                                         '--diff-filter=ACMT', *revisions, '--'])
    # Inspect both sides: a change may also remove a generated vendor makefile.
    markers = ['--', 'PBEM00-vendor.mk', 'BoardConfigVendor.mk']
    snapshot = ['ls-tree', '--name-only', 'HEAD'] if args.base else ['ls-files', '--cached']
    vendor = bool(subprocess.check_output(git + snapshot + markers))
    if not vendor and raw:
        deleted = ['diff', '--name-only', '--no-renames', '--diff-filter=D', *revisions]
        vendor = bool(subprocess.check_output(git + deleted + markers))
    records = iter(raw.split(b'\0')[:-1])
    rejected = []
    misplaced = []
    with subprocess.Popen(git + ['cat-file', '--batch'], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE) as batch:
        for header, path in zip(records, records):
            _, mode, _, oid, _ = header.split()
            name = path.decode('utf-8', 'surrogateescape')
            if vendor and not vendor_path_ok(name):
                misplaced.append(name)
            if mode not in (b'100644', b'100755', b'120000') or ARTIFACT.search(name):
                rejected.append(name)
                continue
            batch.stdin.write(oid + b'\n')
            batch.stdin.flush()
            actual, kind, size = batch.stdout.readline().split()
            if actual != oid or kind != b'blob':
                raise ValueError(f'Unexpected Git object for {name}')
            data = batch.stdout.read(int(size))
            if len(data) != int(size) or batch.stdout.read(1) != b'\n':
                raise ValueError(f'Incomplete Git object for {name}')
            if b'\0' in data or data.startswith((b'\x7fELF', b'!<arch>\n', b'PK\x03\x04',
                                                   b'version https://git-lfs.github.com/spec/')):
                rejected.append(name)
        batch.stdin.close()
        if batch.wait():
            raise SystemExit('git cat-file failed')
    for name in rejected:
        print(f'Source required, not an artifact: {name!r}', file=sys.stderr)
    for name in misplaced:
        print(f'Invalid vendor layout: {name!r}; see CONTRIBUTING.md', file=sys.stderr)
    return int(bool(rejected or misplaced))


if __name__ == '__main__':
    sys.exit(main())

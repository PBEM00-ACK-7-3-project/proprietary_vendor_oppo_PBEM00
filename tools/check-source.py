#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check new and replaced vendor inputs, including executables without suffixes."""

import argparse
from pathlib import Path
import re
import subprocess
import sys

ARTIFACT = re.compile(
    r'\.(?:so(?:\.\d+)*|o|a|ko|elf|bin|img|apk|apex|jar|dex|class|zip|tar|gz|xz|zst|7z|pyc)$',
    re.IGNORECASE,
)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--repo', type=Path, default=Path.cwd(), help='device or vendor checkout')
    parser.add_argument('--base', help='compare HEAD to this commit instead of checking the index')
    args = parser.parse_args()
    git = ['git', '-C', str(args.repo)]
    revisions = ['--cached']
    if args.base:
        base = subprocess.check_output(git + ['rev-parse', '--verify', '--end-of-options',
                                               args.base + '^{commit}'], text=True).strip()
        revisions = [base, 'HEAD']
    # Use blob IDs from the diff: neither unstaged files nor rename detection
    # should affect the result. Removing legacy binaries is always allowed.
    raw = subprocess.check_output(git + ['diff', '--raw', '-z', '--no-abbrev', '--no-renames',
                                         '--diff-filter=ACMT', *revisions, '--'])
    records = iter(raw.split(b'\0')[:-1])
    rejected = []
    with subprocess.Popen(git + ['cat-file', '--batch'], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE) as batch:
        for header, path in zip(records, records):
            _, mode, _, oid, _ = header.split()
            name = path.decode('utf-8', 'surrogateescape')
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
    return int(bool(rejected))


if __name__ == '__main__':
    sys.exit(main())

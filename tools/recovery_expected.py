#!/usr/bin/env python3
"""Describe the resident installer that this XiaoZhi build keeps on the card.

The website serves the same file at /assets/firmwares/xiaozhi/recovery-<sha12>.bin.
Without an installer path the header disables the background refresh.
"""
import hashlib
from pathlib import Path
import sys


def header(path):
    if not path:
        return ('#pragma once\n#define XZ_RECOVERY_SIZE 0u\n#define XZ_RECOVERY_PATH ""\n'
                'static const unsigned char xz_recovery_sha[32] = {0};\n'
                'static const unsigned char xz_recovery_tail[32] = {0};\n')
    data = Path(path).read_bytes()
    if len(data) < 4096 or len(data) % 16 or data[0] != 0xe9 or data[80:100] != b'AI-Passport-Recovery':
        raise SystemExit(f'{path} is not an AI-Passport-Recovery image')
    digest = hashlib.sha256(data).digest()
    # The ESP image ends with SHA-256 of everything before it.
    if hashlib.sha256(data[:-32]).digest() != data[-32:]:
        raise SystemExit(f'{path} does not end with its appended image digest')
    array = lambda b: ', '.join(f'0x{x:02x}' for x in b)
    return (f'#pragma once\n#define XZ_RECOVERY_SIZE {len(data)}u\n'
            f'#define XZ_RECOVERY_PATH "/assets/firmwares/xiaozhi/recovery-{digest.hex()[:12]}.bin"\n'
            f'static const unsigned char xz_recovery_sha[32] = {{{array(digest)}}};\n'
            f'static const unsigned char xz_recovery_tail[32] = {{{array(data[-32:])}}};\n')


if __name__ == '__main__':
    source, destination = sys.argv[1], Path(sys.argv[2])
    source = '' if source == '-' else source
    text = header(source)
    if not destination.exists() or destination.read_text() != text:
        destination.write_text(text)

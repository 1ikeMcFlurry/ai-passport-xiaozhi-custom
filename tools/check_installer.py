#!/usr/bin/env python3
"""Read the card's installer layout, bootloader and Recovery slot without writing Flash."""
import argparse
import hashlib
from pathlib import Path
import shlex
import struct
import subprocess
import sys
import tempfile

SECTOR = 4096
JOURNAL = 0x6b8000
PROTECTED = {"netcfg": (1, 2, 0x6bc000, 0x4000),
             "recovery": (0, 0x20, 0x6c0000, 0x140000)}


def check(ok, message):
    if not ok:
        raise ValueError(message)


def partitions(table):
    check(len(table) == 0xc00, "Incomplete partition table")
    parts = {}
    last_end = 0x9000
    for at in range(0, len(table), 32):
        tag, kind, subtype, start, size, label, flags = struct.unpack_from("<HBBII16sI", table, at)
        if tag == 0xebeb:
            check(table[at+16:at+32] == hashlib.md5(table[:at]).digest(), "Partition table MD5")
            check(all(parts.get(k) == v for k, v in PROTECTED.items()), "Recovery partitions changed")
            return parts
        name = label.split(b"\0")[0].decode("ascii")
        check(tag == 0x50aa and flags == 0 and kind in (0, 1) and name and name not in parts,
              "Unsupported partition entry or flags")
        check(size and not (start % SECTOR or size % SECTOR) and start >= last_end,
              "Unaligned or overlapping partition")
        check(name in PROTECTED or start + size <= JOURNAL, "Overlaps Recovery workspace")
        parts[name] = kind, subtype, start, size
        last_end = start + size
    raise ValueError("Missing partition MD5")


def verify_esp(blob):
    """Check the ESP32-C3 image's segment bounds, XOR checksum and appended SHA."""
    check(len(blob) > 56 and blob[0] == 0xe9 and blob[12:14] == b'\x05\x00' and blob[23] == 1,
          "Expected hash-appended ESP32-C3 image")
    check(1 <= blob[1] <= 16, "Invalid ESP segment count")
    pos, checksum = 24, 0xef
    for _ in range(blob[1]):
        check(pos + 8 <= len(blob), "Truncated ESP segment")
        length = int.from_bytes(blob[pos+4:pos+8], "little")
        pos += 8
        check(pos + length <= len(blob), "Truncated ESP payload")
        for byte in memoryview(blob)[pos:pos+length]:
            checksum ^= byte
        pos += length
    end = (pos + 16) & ~15
    check(end + 32 == len(blob) and blob[end-1] == checksum, "ESP image checksum")
    check(hashlib.sha256(blob[:end]).digest() == blob[end:], "ESP image SHA-256")


def image_in_slot(slot):
    check(len(slot) >= 24 and slot[0] == 0xe9 and 1 <= slot[1] <= 16, "ESP image header")
    pos = 24
    for _ in range(slot[1]):
        check(pos + 8 <= len(slot), "Truncated ESP segment header")
        pos += 8 + struct.unpack_from("<I", slot, pos + 4)[0]
        check(pos <= len(slot), "Truncated ESP image")
    end = ((pos + 16) & ~15) + 32
    check(end <= len(slot), "Missing ESP image digest")
    image = slot[:end]
    verify_esp(image)
    return image


def recovery_version(image):
    check(image[32:36] == bytes.fromhex("3254cdab") and
          image[80:112].rstrip(b'\0') == b'AI-Passport-Recovery', "Unknown installer application")
    return image[48:80].rstrip(b'\0').decode('ascii')


def load_kit(directory):
    sums = {}
    for line in (directory/'SHA256SUMS').read_text().splitlines():
        checksum, name = line.split('  ', 1)
        sums[name] = checksum
    data = {}
    for name in ('bootloader.bin', 'partition-table.bin', 'mobile-recovery.bin'):
        blob = (directory/name).read_bytes()
        check(hashlib.sha256(blob).hexdigest() == sums.get(name), f"Kit checksum mismatch: {name}")
        data[name] = blob
    partitions(data['partition-table.bin'])
    verify_esp(data['bootloader.bin'])
    verify_esp(data['mobile-recovery.bin'])
    recovery_version(data['mobile-recovery.bin'])
    return data


# Community play 592, protocol 4. Hash excludes mutable flash parameters and the final digest.
STOCK_BOOT_CODE_HASH = "e374d66a5312c5e2c26313cc886209df9fd4bae695ff9e0d3914abf753c2d42f"
# Published XiaoZhi traditional six-segment USB layout.
LEGACY_TABLE_HASH = "4ecc3d74d3b464788682300edb9b53364bf938f3792edb1c9d4dc8f4ea13a5f2"


def examine(read, kit):
    prefix = read(0, 0x8c00)  # Stop before the NVS partition.
    check(len(prefix) == 0x8c00, "Incomplete bootloader or partition table")
    table = prefix[0x8000:]
    try:
        partitions(table)
    except ValueError:
        if hashlib.sha256(table).hexdigest() == LEGACY_TABLE_HASH:
            return 'legacy', '已识别小智传统六段分区。启用手机换装需通过 USB 首刷整包迁移，迁移会清除原有配置。'
        return 'layout', '当前分区表无法验证。请先核对原烧录包和分区表，保留卡上的现有数据。'
    known_boot = False
    try:
        boot = image_in_slot(prefix[:0x8000])
        # esptool may rewrite only flash mode/frequency/size and the appended
        # digest. The validated executable payload must still match our kit.
        reference = kit['bootloader.bin']
        known_boot = boot[:2] == reference[:2] and boot[4:-32] == reference[4:-32]
        known_boot |= hashlib.sha256(boot[4:-32]).hexdigest() == STOCK_BOOT_CODE_HASH
    except ValueError:
        pass
    _, _, at, size = PROTECTED['recovery']
    slot = read(at, size)
    check(len(slot) == size, "Incomplete installer slot")
    try:
        version = recovery_version(image_in_slot(slot))
    except ValueError:
        reason = '安装器分区为空。' if slot == b'\xff' * size else '安装器镜像无效。'
        if known_boot:
            return 'repair', reason + '分区和引导已核对。可以只补写安装器，保留玩法和配置。'
        return 'boot', reason + '当前引导与已验证版本不同，请先核对引导。'
    if not known_boot:
        return 'boot', f'安装器 {version} 完整。当前引导与已验证版本不同，请先核对引导。'
    return 'ready', f'已验证手机安装器 {version}。在小智安装页按住上键，看到安装界面再松手。'


def main():
    parser = argparse.ArgumentParser(description="只读检查。通过 USB 检查会短暂重启卡片。")
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument('--port', help='卡片的 USB 串口')
    group.add_argument('--flash-image', type=Path, help='检查完整的 8 MiB 镜像文件')
    args = parser.parse_args()
    directory = Path(__file__).resolve().parent
    kit = load_kit(directory)
    with tempfile.TemporaryDirectory() as tmp:
        def read(at, size):
            if args.flash_image:
                with args.flash_image.open('rb') as file:
                    file.seek(at)
                    return file.read(size)
            output = Path(tmp)/'part.bin'
            # esptool 4 and 5 both accept the underscored command spelling.
            subprocess.run([sys.executable, '-m', 'esptool', '--chip', 'esp32c3', '--port',
                            args.port, 'read_flash', hex(at), hex(size), str(output)], check=True)
            return output.read_bytes()
        state, message = examine(read, kit)
    print(message)
    if state == 'repair' and args.port:
        cmd = [sys.executable, '-m', 'esptool', '--chip', 'esp32c3', '--port', args.port,
               'write_flash', '0x6c0000', str(directory/'mobile-recovery.bin')]
        print('以下是可选的补写命令，检查工具仅显示这条命令。')
        print(shlex.join(cmd))


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as err:
        sys.exit(f'检查未完成。{err}')

#!/usr/bin/env python3
"""One-time USB enablement for XiaoZhi cards already on the matched mobile layout."""
import argparse
import csv
import hashlib
from pathlib import Path
import re
import runpy
import subprocess
import sys
import tempfile

directory = Path(__file__).resolve().parent
checker = directory / "check-installer.py"
helpers = runpy.run_path(str(checker if checker.is_file() else directory / "check_installer.py"))
check = helpers["check"]
CAPABILITY = b"XIAOZHI-SELF-UPDATE/1\0"


def revision(header):
    check(len(header) >= 112 and header[:1] == b"\xe9" and header[12:14] == b"\x05\x00"
          and header[32:36] == b"\x32\x54\xcd\xab" and header[80:112].rstrip(b"\0") == b"trae_card",
          "此卡当前不是已支持的小智固件。")
    match = re.fullmatch(rb"(\d+)\.(\d+)\.(\d+)-xiaozhi\.(\d+)", header[48:80].rstrip(b"\0"))
    check(match is not None, "无法识别当前小智版本。")
    return tuple(map(int, match.groups()))


def plan(folder, read):
    kit = helpers["load_kit"](folder)
    table = kit["partition-table.bin"]
    parts = helpers["partitions"](table)
    prefix = read(0, 0x8c00)
    check(len(prefix) == 0x8c00 and prefix[0x8000:] == table,
          "分区布局与本包不同。保留配置启用仅适用于相同手机布局的小智卡。")
    boot = helpers["image_in_slot"](prefix[:0x8000])
    own = kit["bootloader.bin"]
    check((boot[:2] == own[:2] and boot[4:-32] == own[4:-32]) or
          hashlib.sha256(boot[4:-32]).hexdigest() in (helpers["STOCK_BOOT_CODE_HASH"],
          "30f89147a730394bcaff0a0f5422b4631f82638020e3e639dffa2f09ff251344"),
          "当前引导程序未通过核对。")
    check(read(helpers["JOURNAL"], 4) == b"\xff" * 4, "卡上已有未完成的安装。请先用原安装器完成恢复。")
    current = revision(read(0x10000, 112))
    check(kit["mobile-recovery.bin"][288:288+len(CAPABILITY)] == CAPABILITY, "此包中的常驻安装器不含在线更新。")
    image_names = {"factory": "trae_card.bin", "petart": "petart.bin", "companion": "companion.bin",
                   "imgava": "imgava.bin", "recovery": "mobile-recovery.bin"}
    allowed = {parts[part][2]: (parts[part][3], filename) for part, filename in image_names.items()}
    sums = dict(line.split("  ", 1)[::-1] for line in (folder/"SHA256SUMS").read_text().splitlines())
    files = {}
    for row in csv.DictReader((folder/"FLASH-ADDRESSES.csv").read_text().splitlines()):
        at = int(row["offset_hex"], 0)
        if at not in allowed:
            continue
        name = row["file"]
        capacity, expected = allowed[at]
        check(name == expected and at not in files, "分区名称或地址与本包不匹配。")
        data = (folder/name).read_bytes()
        check(0 < len(data) <= capacity and len(data) == int(row["size_bytes"])
              and hashlib.sha256(data).hexdigest() == sums.get(name) == row["sha256"],
              "分区文件校验失败。")
        if at == 0x10000:
            helpers["verify_esp"](data)
            check(revision(data) >= current, "设备上已有较高版本，已停止降级。")
        files[at] = folder/name
    check(files.keys() == allowed.keys(), "缺少匹配的固件文件。")
    return sorted(files.items())


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    group = ap.add_mutually_exclusive_group(required=True)
    group.add_argument("--port", help="核对并写入这张卡，例如 /dev/cu.usbmodem1101 或 COM3")
    group.add_argument("--flash-image", type=Path, help="仅离线核对镜像，显示计划")
    args = ap.parse_args()
    if args.flash_image:
        with args.flash_image.open("rb") as f:
            def read(at, size):
                f.seek(at)
                return f.read(size)
            files = plan(directory, read)
        for at, path in files:
            print(hex(at), path.name)
        return
    cli = [sys.executable, "-m", "esptool", "--chip", "esp32c3", "--port", args.port, "--baud", "460800"]
    with tempfile.TemporaryDirectory() as tmp:
        piece = Path(tmp)/"part.bin"
        def read(at, size):
            subprocess.run([*cli, "--after", "no_reset", "read_flash", hex(at), hex(size), str(piece)], check=True)
            return piece.read_bytes()
        files = plan(directory, read)
    print("开始写入小智、配套素材和在线更新安装器。请保持 USB 连接。", flush=True)
    subprocess.run([*cli, "write_flash", "--flash_mode", "keep", "--flash_freq", "keep", "--flash_size", "keep",
                    *[arg for at, path in files for arg in (hex(at), str(path))]], check=True)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as err:
        sys.exit(f"启用未完成。{err}")

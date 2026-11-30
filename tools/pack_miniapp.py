#!/usr/bin/env python3
"""Create the merged playable BIN downloaded by FoloToy Recovery protocol 4."""
import argparse
import hashlib
import json
from pathlib import Path
import struct

from body_font_pack import split as split_fonts
from pet_art_pack import validate_pack
from compact_faces import STRIPS
from companion_pack import validate as validate_companion

from check_installer import JOURNAL, PROTECTED, SECTOR, check, partitions, verify_esp

APP_OFFSET = 0x10000
MAX_DOWNLOAD = 6_000_000  # Also fits clients that interpret MB as decimal.


def build(directory):
    flash = json.loads((directory / "flasher_args.json").read_text())
    table = (directory / flash["partition-table"]["file"]).read_bytes()
    parts = partitions(table)
    expected = {"bootloader":0, "partition-table":0x8000, "app":APP_OFFSET,
                **{name:parts[name][2] for name in ("petart", "companion", "imgava")}}
    check({int(k, 0) for k in flash["flash_files"]} == set(expected.values()), "Unexpected flash inputs")
    check(parts["factory"][:3] == (0,0,APP_OFFSET) and parts["factory"][3] <= 0x600000,
          "Invalid factory application slot")
    image = bytearray()
    payloads = {}
    for name, start in sorted(expected.items(), key=lambda item:item[1]):
        entry = flash[name]
        check(int(entry["offset"], 0) == start and flash["flash_files"][hex(start)] == entry["file"],
              "Manifest disagreement for " + name)
        data = (directory / entry["file"]).read_bytes()
        if name in ("app", "bootloader"):
            verify_esp(data)
        if name == "bootloader":
            check(b"UP held: booting permanent recovery" in data, "Missing permanent Recovery hook")
        if name == "imgava":
            end = int.from_bytes(data[8:12], "little")
            check(data[:4] == b"AVA1" and 16 <= end <= len(data) and data[end:] == b'\xff'*(len(data)-end),
                  "Invalid avatar length or padding")
            data = data[:end]
        partition_name = "factory" if name == "app" else name
        if partition_name in parts:
            check(len(data) <= parts[partition_name][3], name + " exceeds its partition")
        check(len(image) <= start, "Overlapping inputs")
        image.extend(b'\xff' * (start - len(image)))
        image.extend(data)
        payloads[name] = data
    faces = payloads["companion"]
    entries = validate_companion(faces)
    check(int.from_bytes(faces[4:8], "little") == 4, "Expected compact face pack")
    for at, size in entries[2:]:
        frame = faces[at:at+size]
        offsets = struct.unpack_from(f"<{STRIPS+1}H", frame, 4)
        check(offsets[0] == 4 + 2*(STRIPS+1) and offsets[-1] == len(frame) and
              all(x < y for x,y in zip(offsets, offsets[1:])), "Invalid face strip index")
    face_sha = hashlib.sha256(faces).hexdigest()
    check(("COMPANION-SHA256:" + face_sha).encode() in payloads["app"], "Mismatched face pack")
    body = (directory / "companion/body_font.bin").read_bytes()
    catalog = json.loads((directory / "petart_catalog.json").read_text())
    sprites, bundled_font = split_fonts(payloads["petart"], catalog)
    validate_pack(sprites, catalog)
    check(catalog["capacity"] == parts["petart"][3] and
          (catalog["body_font"]["offset_in_partition"] == 0x10000 or catalog["offset"] == parts["petart"][2]),
          "Mismatched sprite partition")
    check(bundled_font == body and
          ("BODYFONT-SHA256:" + hashlib.sha256(body).hexdigest()).encode() in payloads["app"],
          "Mismatched body font")
    check(len(image) < MAX_DOWNLOAD, "Mini-program download exceeds the size goal")
    return image


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=Path("build-miniapp"))
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    image = build(args.build_dir)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(image)
    print(f"{len(image)} bytes, SHA-256 {hashlib.sha256(image).hexdigest()}  {args.output.name}")

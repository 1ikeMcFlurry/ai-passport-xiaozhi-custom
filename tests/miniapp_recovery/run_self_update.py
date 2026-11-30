"""Exercise the shipped self-update writer with full images and fault injection."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from check_installer import image_in_slot, verify_esp


def test_offer(image):
    """Create a host-only later-version fixture and recompute the valid ESP checksums."""
    start = 0x10000
    app = bytearray(image_in_slot(image[start:]))
    current = app[48:80].rstrip(b'\x00').decode("ascii")
    prefix, rev = current.rsplit(".", 1)
    later = f"{prefix}.{int(rev) + 1}"
    app[48:80] = later.encode().ljust(32, b'\x00')
    pos, checksum = 24, 0xef
    for _ in range(app[1]):
        n = int.from_bytes(app[pos+4:pos+8], "little")
        pos += 8
        for byte in app[pos:pos+n]:
            checksum ^= byte
        pos += n
    end = (pos + 16) & ~15
    app[end-1] = checksum
    app[end:] = hashlib.sha256(app[:end]).digest()
    verify_esp(app)
    merged = image[:start] + app + image[start+len(app):]
    return merged, current, later


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--factory", type=Path, required=True)
    parser.add_argument("--image", type=Path, required=True)
    args = parser.parse_args()
    test_image = args.image.read_bytes()
    def version(image):
        app = image_in_slot(image[0x10000:])
        return app[48:80].rstrip(b'\x00').decode("ascii")

    base, target = version(args.factory.read_bytes()), version(test_image)
    synthetic = base == target
    if synthetic:
        test_image, base, target = test_offer(test_image)
    fw = {"available": True, "format": "esp-merged-0x0", "size": len(test_image),
          "url": "/api/download/official/xiaozhi-ai-chatbot", "sha256": hashlib.sha256(test_image).hexdigest()}
    manifest = {"ok": True, "play": {"projectId": 72, "slug": "xiaozhi-ai-chatbot",
                                     "status": "published", "firmware": fw}}
    with tempfile.TemporaryDirectory() as folder:
        tmp = Path(folder)
        for hdr in ("esp_err.h", "esp_http_client.h", "esp_flash.h", "esp_app_format.h", "esp_app_desc.h",
                    "esp_image_format.h", "esp_partition.h", "esp_rom_crc.h", "esp_timer.h", "ui_min.h",
                    "mbedtls/md5.h", "mbedtls/sha256.h"):
            path = tmp/hdr
            path.parent.mkdir(exist_ok=True)
            path.write_text('#include "ota_host.h"\n')
        image, meta, exe = tmp/"offer.bin", tmp/"offer.json", tmp/"install"
        image.write_bytes(test_image)
        meta.write_text(json.dumps(manifest))
        sdk = Path(os.environ["IDF_PATH"])/"components/json/cJSON"
        shared, resident = ROOT/"shared/update", ROOT/"installer/main"
        subprocess.run(["cc", "-std=gnu11", "-Wall", "-Werror", "-Wno-deprecated-declarations",
                        "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-include", str(HERE/"ota_host.h"),
                        *["-I"+str(p) for p in (tmp, HERE, shared, resident, sdk)],
                        str(HERE/"self_update_replay.c"), str(shared/"ota_request.c"), str(shared/"ota_format.c"),
                        str(resident/"ota_manifest.c"), str(resident/"ota_download.c"), str(sdk/"cJSON.c"),
                        *([] if sys.platform == "darwin" else ["-lcrypto"]), "-o", str(exe)], check=True)
        subprocess.run([str(exe), str(args.factory), str(image), str(meta), base, target],
                       check=True, timeout=90)
        print(f"{base} -> {target}. " + ("Synthetic test image discarded." if synthetic
              else "Verified with the supplied older factory and unchanged newer firmware."))


if __name__ == "__main__":
    main()

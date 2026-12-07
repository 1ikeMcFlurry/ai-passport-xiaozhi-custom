"""Rasterize only the labels needed by the resident installer's 240px LCD."""
from pathlib import Path
import sys

from PIL import Image, ImageDraw, ImageFont


LABELS = {
    "ota_title": ("小智在线更新", 22),
    "ota_project": ("玩法社区 · 小智 AI 对话机器人", 14),
    "ota_wifi": ("正在连接 Wi-Fi", 17),
    "ota_write": ("正在下载并安装新版", 17),
    "ota_unchanged": ("更新未完成，可稍后重试", 16),
    "ota_retry": ("网络中断，恢复后自动继续", 16),
    "ota_rescue": ("按住上键开机可用手机恢复", 15),
    "title": ("手机安装玩法", 22),
    "wechat": ("微信扫码打开小程序", 17),
    "app": ("App 安装软件 → 扫一扫安装", 15),
    "device": ("按 App 提示扫这张卡的设备码", 14),
    "network": ("未联网时选 2.4 GHz Wi-Fi", 15),
    "choose": ("已联网，可以选择玩法", 17),
    "install": ("点「安装到设备」，等待重启", 15),
    "power": ("请保持开机、联网", 15),
    "waiting": ("打开蓝牙，连接这张卡", 16),
    "wifi": ("正在连接 Wi-Fi", 16),
    "connecting": ("连上后即可选择玩法", 15),
    "download": ("正在安装", 16),
    "verify": ("正在校验玩法", 16),
    "done": ("安装完成", 16),
    "restart": ("卡片即将重启", 15),
    "error": ("操作失败，请在手机上重试", 16),
    "retry": ("网络不可用时可重新选 Wi-Fi", 14),
    "factory_title": ("产测自检模式", 20),
    "factory_release": ("请松开确定键进入自检", 15),
}


def main(font_file, destination):
    output = []
    for name, (text, size) in LABELS.items():
        font = ImageFont.truetype(str(font_file), size)
        bounds = font.getbbox(text, anchor="lt")
        if bounds[2] > 208 or bounds[3] > 24:
            raise ValueError(f"Installer label exceeds its LCD row: {text} {bounds}")
        width = (bounds[2] + 3) // 4 * 4
        row = Image.new("L", (width, 24))
        ImageDraw.Draw(row).text((0, (24 - bounds[3]) // 2), text, font=font, fill=255, anchor="lt")
        coverage = [(value * 3 + 127) // 255 for value in row.tobytes()]
        data = bytearray()
        for x in range(0, len(coverage), 4):
            a, b, c, d = coverage[x:x + 4]
            data.append((a << 6) | (b << 4) | (c << 2) | d)
        output.append(f"static const uint8_t bits_{name}[] = {{")
        for start in range(0, len(data), 16):
            output.append("    " + ", ".join(f"0x{byte:02x}" for byte in data[start:start + 16]) + ",")
        output.append(f"}};\nstatic const guide_row_t row_{name} = {{bits_{name}, {width}}};")
    Path(destination).write_text("\n".join(output) + "\n")


if __name__ == "__main__":
    main(*sys.argv[1:])

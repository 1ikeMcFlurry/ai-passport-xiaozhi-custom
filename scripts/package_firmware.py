#!/usr/bin/env python3
"""Package XiaoZhi for mobile download, legacy USB, and first installation."""
import argparse
import hashlib
import json
from pathlib import Path
import sys
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / 'tools'))
from scripts import release
from tools import pack_miniapp, verify_release


def digest(data):
    return hashlib.sha256(data).hexdigest()


def write_zip(path, payload):
    payload = dict(payload)
    payload['SHA256SUMS'] = ''.join(
        f'{digest(data)}  {name}\n' for name, data in sorted(payload.items())
        if name != 'SHA256SUMS').encode()
    with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
        for name, data in sorted(payload.items()):
            if Path(name).name != name:
                raise ValueError('Package members must be flat files')
            archive.writestr(name, data)
    with zipfile.ZipFile(path) as archive:
        assert archive.testzip() is None
        assert all(archive.read(name) == data for name, data in payload.items())


MOBILE_INSTALL_GUIDE = '''用手机装玩法
1. 关机后按住卡片上键开机，看到安装界面再松手。
2. 手机打开蓝牙，进入 AI Passport 微信小程序，从「设备」页连接卡片。本包配套的安装器可在安装界面显示小程序码。
3. 卡片已联网就直接选玩法。首次使用或原网络不可用时，在手机上为卡片选择 2.4 GHz Wi-Fi 并输入密码，等卡显示已联网。
4. 在玩法社区选好玩法，点「安装到设备」。待卡片自动重启即可使用新玩法。
'''


def mobile_factory_packages(mini, recovery_path, out, stem, version, community_image, notices):
    recovery = Path(recovery_path).read_bytes()
    pack_miniapp.verify_esp(recovery)
    recovery_version = version.replace("-xiaozhi.", "-installer.")
    if (recovery[32:36] != bytes.fromhex("3254cdab") or
        recovery[48:80].rstrip(b'\0') != recovery_version.encode() or
        recovery[80:112].rstrip(b'\0') != b'AI-Passport-Recovery'):
        raise ValueError('Installer is not the matching mobile Recovery application')
    marker = b'XIAOZHI-SELF-UPDATE/1\0'
    if recovery[288:288 + len(marker)] != marker:
        raise ValueError('Resident does not advertise native XiaoZhi update support')
    # The app refreshes the card's installer from the website by this digest.
    if hashlib.sha256(recovery).digest() not in (mini / 'trae_card.bin').read_bytes():
        raise ValueError('XiaoZhi app was built for a different resident installer')
    flash = json.loads((mini / 'flasher_args.json').read_text())
    table = (mini / flash['partition-table']['file']).read_bytes()
    parts = pack_miniapp.partitions(table)
    _, _, offset, capacity = parts['recovery']
    if len(recovery) > capacity:
        raise ValueError('Installer exceeds its resident partition')
    segments = {int(addr, 0): (Path(file).name, (mini / file).read_bytes())
                for addr, file in flash['flash_files'].items()}
    segments[offset] = ('mobile-recovery.bin', recovery)
    full = bytearray(b'\xff') * (offset + capacity)
    files = {}
    addresses = []
    end = 0
    for addr, (name, data) in sorted(segments.items()):
        if name in files or addr < end or addr + len(data) > len(full):
            raise ValueError('Duplicate USB filename or overlapping segment')
        files[name] = data
        full[addr:addr + len(data)] = data
        addresses.append(dict(file=name, offset=hex(addr), bytes=len(data), sha256=digest(data)))
        end = addr + len(data)
    if full[:len(community_image)] != community_image or any(
            b != 0xff for b in memoryview(full)[len(community_image):offset]):
        raise ValueError('USB and mobile payloads or erased installation state disagree')
    common = dict(notices)
    common['INSTALLER-SOURCE.txt'] = (
        'BLE/Wi-Fi installer: https://github.com/SHLcy/ai-passport-miniapp-installer/tree/'
        '127c56bc97b7ea85bf4bfd2b52ce4e2d80a30566\nXiaoZhi self-update and Chinese LCD: installer/main/, shared/update/\n').encode()
    segment_zip = out / (stem + '-mobile-factory-partitions.zip')
    flash_args = '--flash_mode keep --flash_freq keep --flash_size keep\n' + ''.join(
        f"{s['offset']} {s['file']}\n" for s in addresses)
    rows = 'file,offset_hex,size_bytes,sha256\n' + ''.join(
        f"{s['file']},{s['offset']},{s['bytes']},{s['sha256']}\n" for s in addresses)
    write_zip(segment_zip, {**common, **files, 'flash_args': flash_args.encode(),
              'enable-self-update.py': (ROOT/'tools/enable_self_update.py').read_bytes(),
              'check-installer.py': (ROOT/'tools/check_installer.py').read_bytes(),
              'FLASH-ADDRESSES.csv': rows.encode(), 'firmware-manifest.json': release._json_bytes(
                  dict(version=version, target='esp32c3', layout='mobile-factory', segments=addresses)),
              'INSTALL.txt': ('小智在线更新启用与生产分区烧录\n\n'
                  '已有小智卡，通过 USB 连接，在装有 esptool 的 Python 环境中进入解压目录。'
                  '把 PORT 换成设备串口，执行\npython3 enable-self-update.py --port PORT\n'
                  '工具会核对当前版本、引导与分区。使用兼容手机布局时，它只写小智、出厂素材和常驻安装器，'
                  '保留网络、绑定和自定义主题。完成后可在卡上选择「菜单 → 检查更新」。\n\n'
                  '已有小智的卡可先在本目录执行 python3 check-installer.py --port PORT。'
                  '这项检查只读引导、分区表和安装器，会短暂重启设备。'
                  '分区与引导匹配且仅安装器缺失或损坏时，'
                  '工具会列出补写单段的命令，可保留配网和人物配置。\n'
                  '\n空白 8 MB 板卡生产首刷，按 FLASH-ADDRESSES.csv 写入全部七段，或在本目录执行\n'
                  'python -m esptool --chip esp32c3 --port PORT write_flash @flash_args\n'
                  '已有传统六段布局的卡切换布局会覆盖配置。产线写入过独立身份时，请先保存身份。\n'
                  '此分区表只能搭配本包内的文件。\n' + MOBILE_INSTALL_GUIDE).encode()})
    full_name = stem + '-usb-first-install.bin'
    full_zip = out / (stem + '-usb-first-install.zip')
    write_zip(full_zip, {**common, full_name: bytes(full),
              'firmware-manifest.json': release._json_bytes(dict(version=version, target='esp32c3',
                  layout='mobile-factory', offset='0x0', file=full_name, sha256=digest(full))),
              'INSTALL.txt': ('小智含安装器 · USB 首刷整包\n解压后通过 USB 连接 8 MB AI Passport。'
                  '在刷机工具选择本包的 BIN，写入起始地址 0x0。整包会清除旧玩法、身份分区和本地配置。'
                  '产线写入过独立身份的卡请先按既有流程保存身份。\n' + MOBILE_INSTALL_GUIDE).encode()})
    return [full_zip, segment_zip]


def build(usb, mini, out, minimum, report=None, mobile_recovery=None):
    usb, mini, out = map(Path, (usb, mini, out))
    descriptions = [json.loads((d / 'project_description.json').read_text()) for d in (usb, mini)]
    version = descriptions[0]['project_version']
    if descriptions[1]['project_version'] != version or any(d['target'] != 'esp32c3' for d in descriptions):
        raise ValueError('USB and mini-program builds must have the same version and chip')
    for directory in (usb, mini):
        app = (directory / 'trae_card.bin').read_bytes()
        pack_miniapp.verify_esp(app)
        pack_miniapp.verify_esp((directory / 'bootloader/bootloader.bin').read_bytes())
        if (version + '\0').encode() not in app[:256]:
            raise ValueError('Build description does not match actual firmware version')
    image = bytes(pack_miniapp.build(mini))
    out.mkdir(parents=True, exist_ok=True)
    stem = 'AI-PASSPORT-Xiaozhi-' + version
    segment_zip = out / (stem + '-partitions.zip')
    app_path = out / (stem + '-app-0x10000.bin')
    metadata = dict(version=version, target='esp32c3', flash_size='8MB',
                    periph=release.read_periph_tag(), branch=release.git('branch', '--show-current'),
                    channel='release', git=release.git('rev-parse', 'HEAD') +
                    ('+dirty' if release.git('status', '--porcelain') else ''), status='verified-build')
    segments = release.write_release_artifacts(usb, segment_zip, app_path, 'trae_card.bin', metadata,
                                               min_app_free_bytes=minimum)
    with zipfile.ZipFile(segment_zip) as archive:
        payload = {name: archive.read(name) for name in archive.namelist()}
    rows = '\n'.join(f'{s.file:22}  0x{s.offset:06X}  {s.size} bytes' for s in segments)
    payload['FLASH-ADDRESSES.csv'] = ('file,offset_hex,size_bytes,sha256\n' + ''.join(
        f'{s.file},0x{s.offset:06X},{s.size},{s.sha256}\n' for s in segments)).encode()
    payload['INSTALL.txt'] = f'''AI PASSPORT 小智版 {version} — 生产 / USB 分区烧录包

适用：ESP32-C3，8 MB Flash。六段 BIN 均为本版原始构建文件，未二次修改。
解压后文件均在同一目录。ESP Flash Download Tool 选择 ESP32-C3、DIO、80 MHz、8 MB，
按下表勾选六个文件和地址；也可在本目录运行 esptool（将 PORT 换成实际串口）：

python -m esptool --chip esp32c3 --port PORT --baud 460800 write_flash @flash_args

{rows}

空白新板可直接烧录这六段。完成后重启，出现 FoloToy 开机画面并进入小智首次配置。
已使用相同传统 USB 分区的板卡，可保留原 NVS、设备身份及用户数据；不要整片擦除。
其他玩法或小程序安装器的分区布局不同，不能按保留配置升级处理；先依产线流程核对并初始化旧布局。
本包不含每卡独立的身份、密钥、Wi-Fi、绑定信息或用户主题；设备身份仍按产线流程单独写入。
不要只烧录 trae_card.bin 而遗漏配套字库和形象资源，也不要将 miniapp.bin 混入此地址表。

SHA256SUMS、firmware-manifest.json 和 FLASH-ADDRESSES.csv 用于归档与校验。
应用分区实际余量 {segments[2].region_end - segments[2].region_start - segments[2].size} 字节，
本次显式声明的 Flash 增长预留为 {minimum} 字节；这是存储预算，不是运行内存或 OTA 备用区。
'''.encode()
    if report:
        payload['TEST-REPORT.txt'] = Path(report).read_bytes()
    write_zip(segment_zip, payload)
    verify_release.verify_archive(segment_zip, usb, app_path)

    image_name = stem + '-miniapp.bin'
    (out / image_name).write_bytes(image)
    merged_zip = out / (stem + '-merged.zip')
    notes = {name: value for name, value in payload.items()
             if name in set(release.FONT_METADATA_FILES) | set(release.LIBRARY_LICENSE_FILES) |
             set(release.THEME_NOTICES) | {'BOOT-SOURCE.txt', 'WELCOME-SOURCE.txt', 'FAREWELL-SOURCE.txt', 'TEST-REPORT.txt'}}
    notes['INSTALLER-LICENSE.txt'] = (ROOT / 'bootloader_components/recovery_boot_hook/LICENSE').read_bytes()
    factory_files = mobile_factory_packages(mini, mobile_recovery, out, stem, version, image, notes) if mobile_recovery else []
    notes[image_name] = image
    notes['INSTALL.txt'] = f'''AI PASSPORT 小智版 {version} — 小程序合并固件包

{image_name}：{len(image)} 字节（{len(image) / 1000000:.2f} MB）。
适用于已安装协议 4 常驻 Recovery 的 AI Passport，由微信小程序玩法安装器下载。
这是完整玩法镜像，含分区表、应用、字库与形象资源；不含常驻 Recovery 安装器本体。
它不是传统 USB 版的整片镜像，不要写到地址 0 或当作应用 BIN 写入 0x10000。
USB 首次启用手机装玩法请用同版 -usb-first-install.zip 或七段 -mobile-factory-partitions.zip。
传统 -partitions.zip 用于沿用原 USB 布局的设备，不含常驻安装器。
小程序换装会重置玩法的本地配置。小智能沿用安装器中可用的网络，如提示激活码请按卡上指引绑定。
两个包的玩法版本相同，但资源排列不同，不能互相混用文件。
本地打包或 GitHub 发布不代表社区玩法 72 已更新。

{MOBILE_INSTALL_GUIDE}'''.encode()
    notes['firmware-manifest.json'] = release._json_bytes(dict(
        version=version, package_type='miniapp-recovery-merged', target='esp32c3',
        bytes=len(image), sha256=digest(image), file=image_name, requires='Protocol 4 resident Recovery',
        source=metadata['git']))
    write_zip(merged_zip, notes)
    summary = [dict(file=p.name, bytes=p.stat().st_size, sha256=digest(p.read_bytes()))
               for p in (merged_zip, segment_zip, out / image_name, *factory_files)]
    (out / 'SHA256SUMS.txt').write_text(''.join(f"{s['sha256']}  {s['file']}\n" for s in summary))
    (out / 'packages.json').write_bytes(release._json_bytes(dict(version=version, files=summary)))
    print(json.dumps(summary, ensure_ascii=False, indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--usb-build', type=Path, default=ROOT / 'build')
    parser.add_argument('--miniapp-build', type=Path, default=ROOT / 'build-miniapp')
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--min-usb-free-bytes', type=lambda s: int(s, 0), default=release.APP_MIN_FREE_BYTES)
    parser.add_argument('--test-report', type=Path)
    parser.add_argument('--mobile-recovery', type=Path, help='Matching localized AI-Passport-Recovery.bin for first-install kits')
    args = parser.parse_args()
    build(args.usb_build, args.miniapp_build, args.output, args.min_usb_free_bytes, args.test_report, args.mobile_recovery)

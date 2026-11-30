"""Run the resident installer's actual LCD renderer with a synchronous mock panel."""
from pathlib import Path
import hashlib
import os
import runpy
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class MobileDisplay(unittest.TestCase):
    def test_official_scan_code_is_reproducible(self):
        assets = ROOT / 'assets/installer'
        self.assertEqual(hashlib.sha256((assets / 'mini-program-code.webp').read_bytes()).hexdigest(),
                         'dd0a178ce856c86c20286f86a4a158c7e200b20f25b87c6346cf3d117abafb94')
        generator = runpy.run_path(str(ROOT / 'installer/main/make_scan_code.py'))
        self.assertEqual((assets / 'wechat_code.inc').read_text(), generator['header']())

    def test_instructions_stay_on_screen_while_installing(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)
            for header in ('ui_min.h', 'bsp_display.h', 'esp_lcd_panel_io.h', 'esp_lcd_panel_ops.h',
                           'freertos/FreeRTOS.h', 'freertos/semphr.h', 'freertos/task.h'):
                target = path / header
                target.parent.mkdir(exist_ok=True)
                target.touch()
            src = ROOT / 'installer/main'
            subprocess.run([sys.executable, str(src / 'make_guide.py'),
                            str(ROOT / 'assets/fonts/LXGWWenKai-Medium.ttf'), str(path / 'mobile_guide.h')], check=True)
            exe = path / 'display'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Werror', '-I', str(path), '-I', str(src),
                            str(Path(__file__).with_name('mobile_display_test.c')), '-o', str(exe)], check=True)
            subprocess.run([str(exe), *([os.environ['INSTALLER_PREVIEW_RGB565']]
                           if os.environ.get('INSTALLER_PREVIEW_RGB565') else [])], check=True)

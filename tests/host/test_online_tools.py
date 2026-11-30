import os
from pathlib import Path
import json
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]

class OnlineToolsTest(unittest.TestCase):
    def test_weather_body_under_fragmentation(self):
        sdk = os.environ.get("IDF_PATH") or json.loads(
            (ROOT / "build-miniapp/project_description.json").read_text())["idf_path"]
        cjson = Path(sdk) / "components/json/cJSON"
        module = ROOT / "components/platform/xiaozhi"
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "weather"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-deprecated-declarations",
                            "-fsanitize=address,undefined", "-I"+str(module), "-I"+str(cjson),
                            str(Path(__file__).with_name("weather_memory_test.c")),
                            str(cjson/"cJSON.c"), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)

    def test_voice_weather_and_radio(self):
        sdk = os.environ.get("IDF_PATH") or json.loads(
            (ROOT / "build-miniapp/project_description.json").read_text())["idf_path"]
        cjson = Path(sdk) / "components/json/cJSON"
        module = ROOT / "components/platform/xiaozhi"
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "online"
            stations = Path(tmp) / "stations.c"
            stations.write_text('#include <stdlib.h>\nvoid *station_malloc(size_t);\n'
                                'void station_free(void *);\n#define malloc station_malloc\n'
                                '#define free station_free\n#include "xz_stations.c"\n')
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-deprecated-declarations",
                            "-DTEST_STATION_ALLOC",
                            "-fno-omit-frame-pointer", "-fsanitize=address,undefined",
                            *["-I"+str(p) for p in [module, module/"include", cjson, ROOT/"components/core/ports/include"]],
                            str(Path(__file__).with_name("test_online_tools.c")),
                            str(stations), str(module/"xz_weather.c"), str(module/"xz_stock.c"), str(module/"xz_mcp.c"),
                            str(cjson/"cJSON.c"), "-o", str(exe)], check=True)
            live = os.environ.get("PASSPORT_ONLINE_FIXTURES")
            subprocess.run([str(exe)]+([live] if live else []), check=True, timeout=10)


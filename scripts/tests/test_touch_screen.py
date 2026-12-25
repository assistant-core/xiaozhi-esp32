"""Draw the Touch's QR and player screens on the host and, on a Mac, read the codes back.

Needs the downloaded components (managed_components), so it runs after a build.
"""

import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent / "touch_screen"
TOUCH = ROOT / "main/boards/ostb-xiaozhi-3st"
SHARED = ROOT / "main/boards/assistantcore-common"
LVGL = ROOT / "managed_components/lvgl__lvgl"
QRCODE = ROOT / "managed_components/espressif2022__esp_emote_gfx/src/lib/qrcode"
ICONS = ROOT / "managed_components/78__xiaozhi-fonts/src/font_material_symbols_20_4.c"
SANITIZE = ["-g", "-fsanitize=address,undefined"]
FLAGS = [
    "-w", "-DLV_CONF_SKIP", "-DLV_LVGL_H_INCLUDE_SIMPLE", "-DLV_USE_STDLIB_MALLOC=1",
    "-DLV_USE_STDLIB_STRING=1", "-DLV_USE_STDLIB_SPRINTF=1", "-DLV_FONT_MONTSERRAT_16=1",
    "-DLV_FONT_MONTSERRAT_24=1", "-DLV_FONT_MONTSERRAT_48=1", "-DLV_FONT_FMT_TXT_LARGE=1",
    *(f"-I{path}" for path in (HERE, TOUCH, SHARED, LVGL, QRCODE)),
]


@unittest.skipUnless(
    shutil.which("c++") and LVGL.exists() and QRCODE.exists() and ICONS.exists(),
    "requires a host compiler and managed_components from a build",
)
class TouchScreenTest(unittest.TestCase):
    def test_qr_codes(self):
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory)
            ours = [HERE / "main.cc", *TOUCH.glob("*clock*.cc"), TOUCH / "qr_screen.cc",
                    TOUCH / "player_screen.cc",
                    SHARED / "lunar_calendar.cc"]
            jobs = [(path, ["cc", "-O1"]) for path in LVGL.glob("src/**/*.c")]
            jobs += [(path, ["cc", *SANITIZE]) for path in
                     (SHARED / "weather_icons.c", ICONS, QRCODE / "qrcodegen.c")]
            jobs += [(path, ["c++", "-std=c++23", *SANITIZE]) for path in ours]

            def build(job):
                index, (path, compiler) = job
                target = out / f"{index}.o"
                done = subprocess.run([*compiler, *FLAGS, "-c", str(path), "-o", str(target)],
                                      capture_output=True, text=True)
                self.assertEqual(done.returncode, 0, done.stderr)
                return str(target)

            with ThreadPoolExecutor(os.cpu_count()) as pool:
                objects = list(pool.map(build, enumerate(jobs)))
            binary = str(out / "screen")
            subprocess.run(["c++", *SANITIZE, *objects, "-o", binary], check=True)
            run = subprocess.run([binary, str(SHARED / "theme/font_bevietnam_vn_20_4.bin"), directory],
                                 capture_output=True, text=True, timeout=120,
                                 env={**os.environ, "TZ": "UTC"})
            pictures = os.environ.get("TOUCH_SCREEN_PICTURES")
            if pictures:
                for path in out.glob("*.ppm"):
                    shutil.copy(path, pictures)
            self.assertEqual(run.returncode, 0, run.stderr)

            if sys.platform != "darwin" or not shutil.which("swift"):
                return
            join = "WIFI:T:WPA;S:AssistantCore-F98C;P:gqgqgqgqgq;;"
            page = "http://4.3.2.1/?lang=vi-VN"
            link = "https://maps.google.com/?q=10.7769,106.7009"
            expected = {"join": join, "page": page, "page_light": page, "link": link,
                        "link_night": link, "longest": run.stdout.strip()}
            read = subprocess.run(
                ["swift", str(HERE / "read_qr.swift"), *(str(out / f"{name}.ppm") for name in expected)],
                capture_output=True, text=True, check=True)
            self.assertEqual(dict(zip(expected, read.stdout.splitlines())), expected)


if __name__ == "__main__":
    unittest.main()

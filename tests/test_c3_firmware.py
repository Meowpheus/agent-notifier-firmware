"""ESP32-C3 SuperMini firmware build defaults and tooling checks.

These static tests pin the C3 build defaults (target, pin, slot count, colour
order) and the command-line switches of the build/flash scripts.  They need no
board, toolchain or serial port.
"""

from __future__ import annotations

import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class C3BuildDefaultsTest(unittest.TestCase):
    def test_c3_defaults_pin_target_pin_slot_and_colour_order(self) -> None:
        defaults = (ROOT / "firmware" / "sdkconfig.defaults.c3").read_text(
            encoding="utf-8"
        )
        for expected in (
            'CONFIG_IDF_TARGET="esp32c3"',
            "CONFIG_IDF_TARGET_ESP32C3=y",
            "CONFIG_NOTIFIER_RGB_GPIO=8",
            "CONFIG_NOTIFIER_SLOT_COUNT=1",
            "CONFIG_NOTIFIER_COLOR_ORDER_GRB=y",
            "CONFIG_ESPTOOLPY_FLASHSIZE_4MB=y",
            "CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y",
        ):
            self.assertIn(expected, defaults)

    def test_kconfig_geometry_follows_the_target(self) -> None:
        kconfig = (ROOT / "firmware" / "main" / "Kconfig.projbuild").read_text(
            encoding="utf-8"
        )
        self.assertIn("default 8 if IDF_TARGET_ESP32C3", kconfig)
        self.assertIn("default 1 if IDF_TARGET_ESP32C3", kconfig)
        self.assertIn("default NOTIFIER_COLOR_ORDER_GRB if IDF_TARGET_ESP32C3", kconfig)
        config = (ROOT / "firmware" / "main" / "notifier_config.h").read_text(
            encoding="utf-8"
        )
        for expected in (
            '#define NOTIFIER_FAMILY "single"',
            '#define NOTIFIER_BOARD_NAME "esp32c3-supermini"',
            '#define NOTIFIER_FW_VERSION "agent-notifier/4.2.0-c3"',
            '#define NOTIFIER_LAYOUT "1x1"',
            "#define NOTIFIER_MAX_SLOTS 1",
        ):
            self.assertIn(expected, config)

    def test_build_flash_and_probe_expose_the_c3_variant(self) -> None:
        build = (ROOT / "tools" / "build_firmware.ps1").read_text(encoding="utf-8")
        flash = (ROOT / "tools" / "flash_firmware.ps1").read_text(encoding="utf-8")
        self.assertIn("ValidateSet('matrix', 'c3')", build)
        self.assertIn("SDKCONFIG_DEFAULTS=sdkconfig.defaults.c3", build)
        self.assertIn("build-c3", build)
        self.assertIn("ValidateSet('matrix', 'c3')", flash)
        self.assertIn("'esp32c3'", flash)
        self.assertIn("'COM10'", flash)
        self.assertTrue(
            (
                ROOT
                / "docs"
                / "esp32-c3_supermini_2812_on_board"
                / "原理图_WS2812未标注_连接在GPIO8.png"
            ).exists()
        )


if __name__ == "__main__":
    unittest.main()

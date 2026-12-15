# Agent notifier: ESP32-C3 SuperMini with one onboard WS2812B on GPIO8.
#
# Imported explicitly by tools/build_firmware.ps1 -Board c3 together with
# -D IDF_TARGET=esp32c3, -D SDKCONFIG=sdkconfig.c3 and -B build-c3.  The S3
# matrix keeps using sdkconfig.defaults and build/.
CONFIG_IDF_TARGET="esp32c3"
CONFIG_IDF_TARGET_ESP32C3=y
CONFIG_ESPTOOLPY_FLASHSIZE_4MB=y
CONFIG_ESPTOOLPY_FLASHMODE_DIO=y
CONFIG_ESPTOOLPY_FLASHFREQ_80M=y
CONFIG_PARTITION_TABLE_SINGLE_APP_LARGE=y
# The SuperMini's USB-C data lines go straight to the C3 USB Serial/JTAG
# controller (GPIO18/19), so logs and flashing use that port without a bridge.
CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y
# Info level: the console is the only place where "is it advertising / did a
# central connect" is visible, and there is no other telemetry on the board.
CONFIG_LOG_DEFAULT_LEVEL_INFO=y
CONFIG_LOG_MAXIMUM_LEVEL_INFO=y
CONFIG_COMPILER_OPTIMIZATION_SIZE=y

# BLE only (NimBLE peripheral). No WiFi, no classic Bluetooth, no bonds.
CONFIG_BT_ENABLED=y
CONFIG_BT_NIMBLE_ENABLED=y
CONFIG_BT_NIMBLE_ROLE_PERIPHERAL=y
CONFIG_BT_NIMBLE_ROLE_BROADCASTER=y
CONFIG_BT_NIMBLE_ROLE_CENTRAL=n
CONFIG_BT_NIMBLE_ROLE_OBSERVER=n
CONFIG_BT_NIMBLE_MAX_CONNECTIONS=1
CONFIG_BT_NIMBLE_ATT_PREFERRED_MTU=247
# The S3 default 4096-byte host task stack is tight on the RISC-V C3; leave
# headroom for GATT registration and the first connection.
CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE=6144
# Keep warning/error logs visible while bringing up the new target.
CONFIG_BT_NIMBLE_LOG_LEVEL_WARNING=y

# One onboard WS2812B on GPIO8; one 1x1 slot; standard WS2812B G,R,B order.
CONFIG_NOTIFIER_RGB_GPIO=8
CONFIG_NOTIFIER_SLOT_COUNT=1
CONFIG_NOTIFIER_MAX_BRIGHTNESS=40
CONFIG_NOTIFIER_COLOR_ORDER_GRB=y
CONFIG_NOTIFIER_BOOT_DEMO=y

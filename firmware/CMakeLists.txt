# Agent-status notifier firmware (ESP32-S3-Matrix and ESP32-C3 SuperMini)
cmake_minimum_required(VERSION 3.16)

# Keep the app descriptor version aligned with the firmware's hello identity
# instead of inheriting the repository's matrix git-describe string on C3.
if(IDF_TARGET STREQUAL "esp32c3")
    set(PROJECT_VER "c3-v4.2.0")
else()
    set(PROJECT_VER "matrix-v4.1.0")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(agent_notifier)

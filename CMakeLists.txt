cmake_minimum_required(VERSION 3.16)

# Private defaults (Wi-Fi credentials) live in sdkconfig.defaults.local, which git
# ignores. They are applied whenever sdkconfig is generated, e.g. after set-target.
set(SDKCONFIG_DEFAULTS "sdkconfig.defaults")
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults.local")
    list(APPEND SDKCONFIG_DEFAULTS "sdkconfig.defaults.local")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(momentum_bu03_esp32_poc)

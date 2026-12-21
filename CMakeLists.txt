cmake_minimum_required(VERSION 3.20)
project(sosip CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# Prebuilt third_party libraries, built by build.ps1 (re, then baresip).
# Imported here; baresip and re are not added as subdirectories.
set(SOSIP_THIRD_PARTY "${CMAKE_CURRENT_SOURCE_DIR}/third_party" CACHE PATH
    "Directory holding prebuilt third_party dependencies")

add_library(baresip STATIC IMPORTED)
set_target_properties(baresip PROPERTIES
    IMPORTED_LOCATION "${SOSIP_THIRD_PARTY}/baresip/build/libbaresip.lib"
    INTERFACE_INCLUDE_DIRECTORIES "${SOSIP_THIRD_PARTY}/baresip/include")

add_library(re STATIC IMPORTED)
set_target_properties(re PROPERTIES
    IMPORTED_LOCATION "${SOSIP_THIRD_PARTY}/re/build/re-static.lib"
    INTERFACE_INCLUDE_DIRECTORIES "${SOSIP_THIRD_PARTY}/re/include")

add_library(ssl STATIC IMPORTED)
set_target_properties(ssl PROPERTIES
    IMPORTED_LOCATION "${SOSIP_THIRD_PARTY}/openssl-windows-x64/lib/libssl.lib")

add_library(crypto STATIC IMPORTED)
set_target_properties(crypto PROPERTIES
    IMPORTED_LOCATION "${SOSIP_THIRD_PARTY}/openssl-windows-x64/lib/libcrypto.lib")

if(WIN32)
    add_library(imgui STATIC
        "${SOSIP_THIRD_PARTY}/imgui/imgui.cpp"
        "${SOSIP_THIRD_PARTY}/imgui/imgui_draw.cpp"
        "${SOSIP_THIRD_PARTY}/imgui/imgui_widgets.cpp"
        "${SOSIP_THIRD_PARTY}/imgui/imgui_tables.cpp"
        "${SOSIP_THIRD_PARTY}/imgui/backends/imgui_impl_win32.cpp"
        "${SOSIP_THIRD_PARTY}/imgui/backends/imgui_impl_dx11.cpp")
    target_include_directories(imgui PUBLIC
        "${SOSIP_THIRD_PARTY}/imgui"
        "${SOSIP_THIRD_PARTY}/imgui/backends")
    # No /WX on imgui: upstream sources do not promise it.
endif()

add_library(sosip_core
    src/config/account.cpp
    src/config/base64.cpp
    src/config/dpapi.cpp
    src/config/store.cpp
    src/core/call_state.cpp
    src/support/errors.cpp)
target_include_directories(sosip_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
if(WIN32)
    target_link_libraries(sosip_core PUBLIC crypt32)
endif()

if(WIN32)
    set(SOSIP_ICON_RC "${CMAKE_CURRENT_SOURCE_DIR}/src/icon.rc")
endif()
add_executable(sosip src/main.cpp src/headless.cpp src/register.cpp src/call.cpp src/account_cli.cpp src/audio/devices.cpp
    src/sip/engine.cpp
    src/ui/main_window.cpp
    ${SOSIP_ICON_RC})
target_include_directories(sosip PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(sosip PRIVATE sosip_core baresip re ssl crypto)
if(WIN32)
    target_link_libraries(sosip PRIVATE imgui d3d11 dxgi d3dcompiler)
endif()

add_executable(sosip_tests tests/unit/config_tests.cpp)
target_link_libraries(sosip_tests PRIVATE sosip_core)

if(WIN32)
    # Windows libraries baresip/re/OpenSSL link against (as in baresip's
    # own CMakeLists.txt and the baresip.exe link line).
    target_link_libraries(sosip PRIVATE
        winmm gdi32 crypt32 strmiids ole32 oleaut32 propsys
        ws2_32 wsock32 iphlpapi qwave dbghelp advapi32)
endif()

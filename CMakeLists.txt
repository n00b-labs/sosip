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
    # RmlUi 6.3 as a subdirectory, static, FreeType font engine, Win32_DX11
    # backend option (samples are off, so the backend sources are compiled
    # directly into rmlui_backend below). FreeType is prebuilt by build.ps1
    # and located via FREETYPE_DIR / FreeType_ROOT.
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    set(RMLUI_SAMPLES OFF CACHE BOOL "" FORCE)
    set(RMLUI_FONT_ENGINE freetype CACHE STRING "" FORCE)
    set(RMLUI_BACKEND Win32_DX11 CACHE STRING "" FORCE)
    add_subdirectory("${SOSIP_THIRD_PARTY}/rmlui" "${CMAKE_CURRENT_BINARY_DIR}/rmlui")

    add_library(rmlui_backend STATIC
        "${SOSIP_THIRD_PARTY}/rmlui/Backends/RmlUi_Platform_Win32.cpp"
        "${SOSIP_THIRD_PARTY}/rmlui/Backends/RmlUi_Renderer_DX11.cpp")
    target_include_directories(rmlui_backend PUBLIC
        "${SOSIP_THIRD_PARTY}/rmlui/Backends")
    target_link_libraries(rmlui_backend PUBLIC RmlUi::RmlUi d3d11 dxgi d3dcompiler)
endif()

add_library(sosip_core
    src/config/account.cpp
    src/config/base64.cpp
    src/config/contact.cpp
    src/config/contact_store.cpp
    src/config/dpapi.cpp
    src/config/history_store.cpp
    src/config/settings_store.cpp
    src/config/store.cpp
    src/core/call_state.cpp
    src/core/history.cpp
    src/core/recording.cpp
    src/mcp/protocol.cpp
    src/support/errors.cpp
    src/support/json.cpp
    src/support/rotating_log.cpp
    src/support/text.cpp)
target_include_directories(sosip_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
if(WIN32)
    target_link_libraries(sosip_core PUBLIC crypt32)
endif()

if(WIN32)
    set(SOSIP_ICON_RC "${CMAKE_CURRENT_SOURCE_DIR}/src/icon.rc")
endif()
add_executable(sosip src/main.cpp src/headless.cpp src/register.cpp src/call.cpp src/account_cli.cpp src/audio/devices.cpp src/audio/volume.cpp
    src/sip/engine.cpp
    src/sip/call_recorder.cpp
    src/sip/runtime.cpp
    src/ui/window.cpp
    src/ui/bridge.cpp
    src/ui/control.cpp
    src/ui/http_util.cpp
    src/ui/mcp_server.cpp
    src/ui/tray.cpp
    ${SOSIP_ICON_RC})
target_include_directories(sosip PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(sosip PRIVATE sosip_core baresip re ssl crypto)
# UI assets are loaded at runtime from <exe_dir>/assets/ui. A target of its
# own, run on every build: a POST_BUILD step would skip asset-only changes,
# because it runs only when sosip.exe is relinked.
add_custom_target(sosip_assets ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/ui"
        "${CMAKE_CURRENT_BINARY_DIR}/assets/ui"
    COMMENT "Copying UI assets")
add_dependencies(sosip sosip_assets)
if(WIN32)
    target_link_libraries(sosip PRIVATE RmlUi::RmlUi rmlui_backend d3d11 dxgi d3dcompiler)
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

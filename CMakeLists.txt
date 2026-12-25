cmake_minimum_required(VERSION 3.20)
# The version of everything here. sosip-mcp has its own copy, checked below.
project(sosip VERSION 0.4.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

include(cmake/trim_paths.cmake)

# pyproject.toml cannot read the version from here: refuse to build when the
# two differ.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS mcp/pyproject.toml)
file(STRINGS mcp/pyproject.toml SOSIP_MCP_VERSION REGEX "^version = ")
if(NOT SOSIP_MCP_VERSION STREQUAL "version = \"${PROJECT_VERSION}\"")
    message(FATAL_ERROR "mcp/pyproject.toml has '${SOSIP_MCP_VERSION}', "
        "CMakeLists.txt has ${PROJECT_VERSION}: write the same version in both.")
endif()

# Prebuilt third_party libraries, built by build.ps1 (re, then baresip).
# Imported here; baresip and re are not added as subdirectories.
set(SOSIP_THIRD_PARTY "${CMAKE_CURRENT_SOURCE_DIR}/third_party" CACHE PATH
    "Directory holding prebuilt third_party dependencies")
set(SOSIP_RE_LIBRARY "${SOSIP_THIRD_PARTY}/re/build/re-static.lib" CACHE FILEPATH "re, built")
set(SOSIP_BARESIP_LIBRARY "${SOSIP_THIRD_PARTY}/baresip/build/libbaresip.lib" CACHE FILEPATH "baresip, built")

add_library(baresip STATIC IMPORTED)
set_target_properties(baresip PROPERTIES
    IMPORTED_LOCATION "${SOSIP_BARESIP_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${SOSIP_THIRD_PARTY}/baresip/include")

add_library(re STATIC IMPORTED)
set_target_properties(re PROPERTIES
    IMPORTED_LOCATION "${SOSIP_RE_LIBRARY}"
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
    src/core/call_tones.cpp
    src/core/history.cpp
    src/core/hold_music.cpp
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

# support/version.h, checked on every build (cmake/version.cmake).
find_package(Git QUIET)
set(SOSIP_VERSION_H "${CMAKE_CURRENT_BINARY_DIR}/generated/support/version.h")
add_custom_target(sosip_version
    COMMAND ${CMAKE_COMMAND}
        "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}" "-DOUTPUT=${SOSIP_VERSION_H}"
        "-DPROJECT_VERSION=${PROJECT_VERSION}" "-DGIT=${GIT_EXECUTABLE}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/version.cmake"
    BYPRODUCTS "${SOSIP_VERSION_H}"
    COMMENT "Checking the version and the commit")

if(WIN32)
    set(SOSIP_RC "${CMAKE_CURRENT_SOURCE_DIR}/src/sosip.rc")
    set_source_files_properties("${SOSIP_RC}" PROPERTIES OBJECT_DEPENDS "${SOSIP_VERSION_H}")
endif()
add_executable(sosip src/main.cpp src/headless.cpp src/register.cpp src/call.cpp src/account_cli.cpp src/audio/devices.cpp src/audio/music_file.cpp src/audio/volume.cpp
    src/sip/engine.cpp
    src/sip/call_recorder.cpp
    src/sip/runtime.cpp
    src/sip/tone_player.cpp
    src/ui/window.cpp
    src/ui/bridge.cpp
    src/ui/control.cpp
    src/ui/http_util.cpp
    src/ui/mcp_server.cpp
    src/ui/shell.cpp
    src/ui/tray.cpp
    ${SOSIP_RC})
add_dependencies(sosip sosip_version)
target_include_directories(sosip PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_BINARY_DIR}/generated")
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

if(MSVC)
    # The N editions of Windows have no Media Foundation: only hold music
    # needs it (src/audio/music_file.cpp).
    target_link_options(sosip PRIVATE /DELAYLOAD:mfplat.dll /DELAYLOAD:mfreadwrite.dll)
endif()

add_executable(sosip_tests tests/unit/config_tests.cpp)
target_link_libraries(sosip_tests PRIVATE sosip_core)

if(WIN32)
    # Windows libraries baresip/re/OpenSSL link against (as in baresip's
    # own CMakeLists.txt and the baresip.exe link line).
    target_link_libraries(sosip PRIVATE
        winmm gdi32 crypt32 strmiids ole32 oleaut32 propsys shell32
        mfplat mfreadwrite mfuuid delayimp
        ws2_32 wsock32 iphlpapi qwave dbghelp advapi32)
endif()

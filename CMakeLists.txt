cmake_minimum_required(VERSION 3.25)

project(AstraDesk VERSION 0.5.2 LANGUAGES CXX RC)

if(NOT MSVC)
    message(FATAL_ERROR "AstraDesk is built with MSVC (Visual Studio 2022 Build Tools, C++20) only.")
endif()

# Ninja matches /showIncludes byte for byte. CMake can decode UTF-8 diagnostics
# through the host ANSI code page, silently dropping all header dependencies.
if(CMAKE_GENERATOR MATCHES "Ninja" AND CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    set(probe_dir "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/AstraIncludes")
    file(MAKE_DIRECTORY "${probe_dir}")
    file(WRITE "${probe_dir}/marker.h" "\n")
    file(WRITE "${probe_dir}/probe.cpp" "#include \"marker.h\"\n")
    execute_process(COMMAND "${CMAKE_CXX_COMPILER}" /nologo /showIncludes /c probe.cpp
        WORKING_DIRECTORY "${probe_dir}" OUTPUT_VARIABLE includes ENCODING NONE
        COMMAND_ERROR_IS_FATAL ANY)
    if(includes MATCHES "(^|\n)([^:\n]+:[^:\n]+:[ \t]+)[A-Za-z]:[^\n]*marker\\.h")
        set(CMAKE_CL_SHOWINCLUDES_PREFIX "${CMAKE_MATCH_2}")
        set(CMAKE_CXX_CL_SHOWINCLUDES_PREFIX "${CMAKE_MATCH_2}")
    endif()
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(ASTRADESK_ASAN "Build with AddressSanitizer (/fsanitize=address)" OFF)
option(ASTRADESK_WERROR "Treat warnings as errors" OFF)

# ------------------------------------------------------------------ sources

set(ASTRADESK_CORE_SOURCES
    src/core/common.cpp
    src/core/log.cpp
    src/core/json.cpp
    src/core/pipe.cpp
    src/core/i18n.cpp
    src/core/settings.cpp
    src/core/console.cpp
    src/core/wts.cpp
    src/core/preconditions.cpp
    src/core/setup.cpp
    src/core/background.cpp
    src/update/update.cpp
    src/core/process.cpp
)

set(ASTRADESK_RDP_SOURCES
    src/rdp/pointer_guard.cpp
    src/rdp/viewer.cpp
)

set(ASTRADESK_SEAT_SOURCES
    src/seat/input.cpp
    src/seat/sequence.cpp
    src/seat/capture.cpp
    src/seat/pixels.cpp
    src/seat/readback.cpp
    src/seat/display.cpp
    src/seat/desktop.cpp
    src/seat/elements.cpp
    src/seat/element_actions.cpp
    src/seat/launcher.cpp
    src/seat/jobs.cpp
    src/seat/seathost.cpp
)

set(ASTRADESK_DAEMON_SOURCES
    src/daemon/lease.cpp
    src/daemon/daemon.cpp
    src/daemon/shell_icons.cpp
    src/daemon/ui.cpp
    src/daemon/workspace.cpp
    src/daemon/flyout.cpp
)

set(ASTRADESK_FRONT_SOURCES
    src/cli/cli.cpp
    src/mcp/mcp.cpp
    src/mcp/bridge.cpp
    src/mcp/catalog.cpp
    src/mcp/clients.cpp
    src/mcp/guidance.cpp
    src/selftest/selftest.cpp
    src/selftest/viewer_replay.cpp
    src/selftest/bench.cpp
    src/main.cpp
)

set(ASTRADESK_SOURCES
    ${ASTRADESK_CORE_SOURCES}
    ${ASTRADESK_RDP_SOURCES}
    ${ASTRADESK_SEAT_SOURCES}
    ${ASTRADESK_DAEMON_SOURCES}
    ${ASTRADESK_FRONT_SOURCES}
    resources/AstraDesk.rc
)

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "src/update/release.pub")
file(READ "src/update/release.pub" release_key)
string(STRIP "${release_key}" release_key)
configure_file(src/update/key.h.in generated/update_key.h @ONLY)

set_source_files_properties(resources/AstraDesk.rc PROPERTIES OBJECT_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/AstraDesk.ico;${CMAKE_CURRENT_SOURCE_DIR}/resources/AstraDeskWhite.ico")
add_executable(AstraDesk WIN32 ${ASTRADESK_SOURCES})

# Only built after tools/package.ps1 has produced the per-user MSI.
configure_file(packaging/setup.rc.in generated/setup.rc @ONLY)
set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/generated/setup.rc"
    PROPERTIES OBJECT_DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/AstraDesk.msi")
add_executable(AstraDeskSetup WIN32 EXCLUDE_FROM_ALL packaging/setup.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/generated/setup.rc")
set_target_properties(AstraDeskSetup PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")
target_include_directories(AstraDeskSetup PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/resources" src)
target_compile_definitions(AstraDeskSetup PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_compile_options(AstraDeskSetup PRIVATE /W4 /WX /utf-8 /permissive- /GS /guard:cf)
target_link_options(AstraDeskSetup PRIVATE /guard:cf /MANIFEST:NO)
target_link_libraries(AstraDeskSetup PRIVATE msi shell32 ole32)

# Release checks use the same signature verification and HTTPS client as the GUI.
add_executable(CheckRelease EXCLUDE_FROM_ALL tools/check-release.cpp src/update/update.cpp
    src/core/common.cpp src/core/json.cpp)
target_include_directories(CheckRelease PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated" src)
target_compile_definitions(CheckRelease PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_compile_options(CheckRelease PRIVATE /W4 /WX /utf-8 /permissive-)
target_link_libraries(CheckRelease PRIVATE bcrypt winhttp shell32 shlwapi ole32 advapi32 msi)
set_target_properties(CheckRelease PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set_target_properties(AstraDesk PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    OUTPUT_NAME "AstraDesk"
    PDB_NAME "AstraDesk"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/bin"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/bin"
)

target_include_directories(AstraDesk PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/generated"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/resources"
)

target_compile_definitions(AstraDesk PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    STRICT
    _WIN32_WINNT=0x0A00
    WINVER=0x0A00
    ASTRADESK_VERSION="${PROJECT_VERSION}"
)

if(ASTRADESK_ASAN)
    # MSVC's default Debug runtime checks conflict with AddressSanitizer.
    string(REGEX REPLACE "[/-]RTC[1su]+" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
    # Include source locations for sanitizer reports, also under Release /WX.
    target_compile_options(AstraDesk PRIVATE /fsanitize=address $<$<CONFIG:Release>:/Z7>)
    target_compile_definitions(AstraDesk PRIVATE ASTRADESK_ASAN=1)
    get_filename_component(msvc_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
    set(asan_dll "clang_rt.asan_dynamic-x86_64.dll")
    add_custom_command(TARGET AstraDesk POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${msvc_bin}/${asan_dll}" "$<TARGET_FILE_DIR:AstraDesk>"
        VERBATIM)
endif()

target_compile_options(AstraDesk PRIVATE
    /W4
    /permissive-
    /utf-8
    /Zc:__cplusplus
    /Zc:preprocessor
    /EHsc
    /MP
    /GS
    /guard:cf
    /Qspectre
    $<$<CONFIG:Release>:/O2>
    $<$<CONFIG:Release>:/Oi>
    $<$<AND:$<CONFIG:Release>,$<NOT:$<BOOL:${ASTRADESK_ASAN}>>>:/GL>
)
if(ASTRADESK_WERROR)
    target_compile_options(AstraDesk PRIVATE /WX)
endif()

target_link_options(AstraDesk PRIVATE
    /guard:cf
    $<$<AND:$<CONFIG:Release>,$<NOT:$<BOOL:${ASTRADESK_ASAN}>>>:/LTCG>
    /MANIFEST:NO
)
if(ASTRADESK_ASAN)
    target_link_options(AstraDesk PRIVATE /INCREMENTAL:NO $<$<CONFIG:Release>:/DEBUG:FULL>
        $<$<CONFIG:Release>:/OPT:REF> $<$<CONFIG:Release>:/OPT:ICF>)
endif()

target_link_libraries(AstraDesk PRIVATE
    msi
    winhttp
    d2d1
    dwrite
    dxgi
    d3d11
    dwmapi
    windowscodecs
    uiautomationcore
    taskschd
    wtsapi32
    ole32
    oleaut32
    uuid
    uxtheme
    propsys
    shlwapi
    bcrypt
    comctl32
    secur32
    advapi32
    shell32
    user32
    gdi32
    version
    ws2_32
)

# --------------------------------------------------------------- test suite

enable_testing()
add_test(NAME selftest COMMAND AstraDesk --channel qa_selftest --state-dir "${CMAKE_BINARY_DIR}/test-state" selftest --json)
set_tests_properties(selftest PROPERTIES TIMEOUT 90)

# Only register isolated tests that cannot start a real child session, prompt
# for credentials, or use a developer's existing AI client profiles.
find_program(PWSH_EXECUTABLE NAMES pwsh)
if(PWSH_EXECUTABLE)
    execute_process(COMMAND "${PWSH_EXECUTABLE}" -NoProfile -NonInteractive -Command
        "if ($PSVersionTable.PSVersion -lt [version]'7.2') {exit 1}"
        RESULT_VARIABLE PWSH_VERSION_CHECK TIMEOUT 10)
    if(PWSH_VERSION_CHECK STREQUAL "0")
        foreach(script IN ITEMS smoke mcp-smoke mcp-stateless cold-start single-instance bridge-smoke clients-smoke lease-expiry)
            add_test(NAME ${script} COMMAND "${PWSH_EXECUTABLE}" -NoProfile -NonInteractive
                -File "${CMAKE_CURRENT_SOURCE_DIR}/tools/${script}.ps1" -Exe "$<TARGET_FILE:AstraDesk>")
            set_tests_properties(${script} PROPERTIES TIMEOUT 90)
        endforeach()
    endif()
endif()

message(STATUS "AstraDesk ${PROJECT_VERSION} | compiler: ${CMAKE_CXX_COMPILER} | ASan: ${ASTRADESK_ASAN} | Werror: ${ASTRADESK_WERROR}")

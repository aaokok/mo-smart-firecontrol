cmake_minimum_required(VERSION 3.24)
project(SmartFireControl LANGUAGES CXX)

if(NOT MSVC)
    message(FATAL_ERROR "SmartFireControl must be built with MSVC targeting 32-bit x86 (gamemd.exe).")
endif()

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "SmartFireControl MUST be compiled as 32-bit x86 (Win32). Run via scripts/build_x86.bat (vcvarsall.bat x86).")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Strip CMake's default /EHsc so /EHs-c- does not trigger D9025 override warnings
string(REGEX REPLACE "/EH[a-z]+" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")

# Force static CRT (/MT) for both Release and Debug-like builds to match gamemd.exe / Ares.dll / yrpp-spawner
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")

set(SFC_DLL_SOURCES
    third_party/YRpp/StaticInits.cpp
    src/dllmain.cpp
    src/bridge/config.cpp
    src/bridge/logger.cpp
    src/bridge/ares_interop.cpp
    src/bridge/mp_b3_transport.cpp
    src/control/fire_control_state.cpp
    src/control/order_dispatcher.cpp
    src/solver/damage_matrix_cache.cpp
    src/solver/unit_profile_cache.cpp
    src/solver/spatial_grid.cpp
    src/solver/cease_fire_guard.cpp
    src/solver/battlefield_snapshot.cpp
    src/solver/shooter_builder.cpp
    src/solver/target_scoring.cpp
    src/solver/special_channels.cpp
    src/solver/fire_control_solver.cpp
    src/hooks/probe_hooks.cpp
)

# Both editions share a compatibility fingerprint. Reconfigure on source
# changes, including headers. This detects accidental mixups, not tampering.
file(GLOB_RECURSE SFC_HEADERS CONFIGURE_DEPENDS RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}"
    "src/*.h" "third_party/YRpp/*.h" "third_party/YRpp/*.inl")
set(SFC_COMPAT_INPUTS CMakeLists.txt ${SFC_DLL_SOURCES} ${SFC_HEADERS})
set(SFC_COMPAT_HASH "${CMAKE_CXX_COMPILER_VERSION}")
foreach(input IN LISTS SFC_COMPAT_INPUTS)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${input}")
    file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/${input}" digest)
    string(APPEND SFC_COMPAT_HASH "${input}=${digest}\n")
endforeach()
string(SHA256 SFC_COMPAT_HASH "${SFC_COMPAT_HASH}")
string(SUBSTRING "${SFC_COMPAT_HASH}" 0 8 SFC_COMPAT_ID)
set_source_files_properties(src/bridge/mp_b3_transport.cpp PROPERTIES
    COMPILE_DEFINITIONS "SFC_COMPAT_ID=0x${SFC_COMPAT_ID}u")

# Strictly match YR 1.001 / Ares 3.0 / yrpp-spawner ABI baseline:
# - /Zp8: 8-byte struct packing (critical for YRpp layout static_asserts)
# - /EHs-c- /GR- /GS-: disable C++ exceptions, RTTI, security cookie
# - /arch:SSE2 /Gw /Gy /GF: fast small code
# - Explicitly NO /GL (LTCG) so .syhks00 section & linker anchors stay predictable
function(configure_sfc_dll_target target_name output_name auto_edition)
    add_library(${target_name} SHARED ${SFC_DLL_SOURCES})

    target_include_directories(${target_name} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/YRpp
    )

    target_compile_definitions(${target_name} PRIVATE
        SYR_VER=2
        HAS_EXCEPTIONS=0
        NOMINMAX
        _CRT_SECURE_NO_WARNINGS
        _WIN32_WINNT=0x0601
        SFC_AUTO_EDITION=${auto_edition}
    )

    target_compile_options(${target_name} PRIVATE
        /utf-8
        /W4
        /permissive-
        /Zc:strictStrings-
        /Zp8
        /EHs-c-
        /GR-
        /GS-
        /guard:cf-
        /arch:SSE2
        /Gw
        /Gy
        /GF
        /O2
        /Oy-
        /Zi
        /wd4100
        /wd4201
        /wd4324
        /wd4458
        /wd4530
        /wd4731
        /wd4740
        /wd4819
        /wd4996
    )

    target_link_options(${target_name} PRIVATE
        /MACHINE:X86
        /SUBSYSTEM:WINDOWS
        /OPT:REF
        /OPT:ICF
        /INCREMENTAL:NO
        /MANIFEST:NO
        /DEBUG
    )

    target_link_libraries(${target_name} PRIVATE
        user32
        kernel32
        gdi32
    )

    set_target_properties(${target_name} PROPERTIES
        OUTPUT_NAME "${output_name}"
        PREFIX ""
        SUFFIX ".dll"
    )
endfunction()

# Edition 1: Debug / Telemetry Edition (MP starts Off, top-left HUD, F7/Shift+F7/F8/F9/Shift+F12)
configure_sfc_dll_target(SmartFireControl "SmartFireControl" 0)

# Edition 2: Auto Clean Edition (Starts AllUnits automatically, zero top-left HUD/popups, subtle bottom-left badge)
configure_sfc_dll_target(SmartFireControl_Auto "SmartFireControl_Auto" 1)

# ============================================================================
# Standalone Offline Fire-Control Simulator (Zero YRpp / Game Binary / Hooks)
# Compiles the exact production src/solver/ core with SFC_OFFLINE_SIM=1.
# ============================================================================
option(SFC_BUILD_SIM "Build standalone offline fire-control simulator (sfc_sim.exe)" ON)

if(SFC_BUILD_SIM)
    add_executable(sfc_sim
        src/control/fire_control_state.cpp
        src/solver/damage_matrix_cache.cpp
        src/solver/spatial_grid.cpp
        src/solver/target_scoring.cpp
        src/solver/special_channels.cpp
        sim/offline_ares_stub.cpp
        sim/rules_loader.cpp
        sim/sim_unit_tests.cpp
        sim/sim_arena.cpp
        sim/sim_real_arena.cpp
        sim/snapshot_replay.cpp
        sim/main.cpp
    )

    target_include_directories(sfc_sim PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/sim
    )

    target_compile_definitions(sfc_sim PRIVATE
        SFC_OFFLINE_SIM=1
        HAS_EXCEPTIONS=0
        NOMINMAX
        _CRT_SECURE_NO_WARNINGS
    )

    target_compile_options(sfc_sim PRIVATE
        /utf-8
        /W4
        /permissive-
        /Zp8
        /EHs-c-
        /GR-
        /arch:SSE2
        /O2
        /wd4100
        /wd4201
        /wd4324
        /wd4458
        /wd4530
        /wd4819
        /wd4996
    )

    target_link_options(sfc_sim PRIVATE
        /MACHINE:X86
        /SUBSYSTEM:CONSOLE
        /INCREMENTAL:NO
    )
endif()

# ============================================================================
# Optional Headless Original-Engine Benchmark Harness (Sandbox-Only DLLs)
# Disabled by default so scripts/build_x86.bat stays unchanged.
# Enable via: cmake -DSFC_BUILD_BENCH=ON ...
# ============================================================================
option(SFC_BUILD_BENCH "Build sandbox headless benchmark harness DLLs (SfcBenchHarness + dsound stub)" OFF)
option(SFC_BENCH_DAMAGE "Include optional MO 3.3.6 projectile and damage probes in the sandbox harness" OFF)

if(SFC_BUILD_BENCH)
    add_library(SfcBenchHarness SHARED
        third_party/YRpp/StaticInits.cpp
        src/bench/bench_harness.cpp
    )
    if(SFC_BENCH_DAMAGE)
        target_sources(SfcBenchHarness PRIVATE src/bench/bench_damage.cpp)
        target_compile_definitions(SfcBenchHarness PRIVATE SFC_BENCH_DAMAGE=1)
    endif()

    target_include_directories(SfcBenchHarness PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/YRpp
    )

    target_compile_definitions(SfcBenchHarness PRIVATE
        SYR_VER=2
        HAS_EXCEPTIONS=0
        NOMINMAX
        _CRT_SECURE_NO_WARNINGS
        _WIN32_WINNT=0x0601
    )

    target_compile_options(SfcBenchHarness PRIVATE
        /utf-8
        /W4
        /permissive-
        /Zc:strictStrings-
        /Zp8
        /EHs-c-
        /GR-
        /GS-
        /guard:cf-
        /arch:SSE2
        /Gw
        /Gy
        /GF
        /O2
        /Oy-
        /Zi
        /wd4100
        /wd4201
        /wd4324
        /wd4458
        /wd4530
        /wd4731
        /wd4740
        /wd4819
        /wd4996
    )

    target_link_options(SfcBenchHarness PRIVATE
        /MACHINE:X86
        /SUBSYSTEM:WINDOWS
        /OPT:REF
        /OPT:ICF
        /INCREMENTAL:NO
        /MANIFEST:NO
        /DEBUG
    )

    target_link_libraries(SfcBenchHarness PRIVATE
        user32
        kernel32
    )

    set_target_properties(SfcBenchHarness PROPERTIES
        OUTPUT_NAME "SfcBenchHarness"
        PREFIX ""
        SUFFIX ".dll"
    )

    add_library(dsound_stub SHARED
        src/bench/dsound_stub.cpp
        src/bench/dsound_stub.def
    )
    target_compile_options(dsound_stub PRIVATE
        /utf-8
        /W4
        /O2
    )
    target_link_options(dsound_stub PRIVATE
        /MACHINE:X86
        /SUBSYSTEM:WINDOWS
        /OPT:REF
        /OPT:ICF
        /INCREMENTAL:NO
        /NOENTRY
        /MANIFEST:NO
    )
    set_target_properties(dsound_stub PROPERTIES
        OUTPUT_NAME "dsound"
        PREFIX ""
        SUFFIX ".dll"
    )
endif()

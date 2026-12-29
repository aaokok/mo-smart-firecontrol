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
        sim/arena/arena_combat.cpp
        sim/arena/arena_movement.cpp
        sim/arena/arena_runner.cpp
        sim/tests/synthetic_unit_tests.cpp
        sim/tests/real_rules_unit_tests.cpp
        sim/tests/wave_mechanics_tests.cpp
        sim/sim_arena.cpp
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
option(SFC_BENCH_HIT_AUDIT "Cross-check predicted damage at the existing sandbox probes" OFF)

if(SFC_BUILD_BENCH)
    add_library(SfcBenchHarness SHARED
        third_party/YRpp/StaticInits.cpp
        src/bench/bench_harness.cpp
    )
    if(SFC_BENCH_DAMAGE)
        target_sources(SfcBenchHarness PRIVATE src/bench/bench_damage.cpp)
        target_compile_definitions(SfcBenchHarness PRIVATE SFC_BENCH_DAMAGE=1)
        if(SFC_BENCH_HIT_AUDIT)
            target_sources(SfcBenchHarness PRIVATE src/bridge/ares_interop.cpp src/bridge/logger.cpp)
            target_compile_definitions(SfcBenchHarness PRIVATE SFC_BENCH_HIT_AUDIT=1)
        endif()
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

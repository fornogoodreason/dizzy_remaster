cmake_minimum_required(VERSION 3.19)
project(FantasticDizzyRecomp VERSION 0.0.1 LANGUAGES C CXX)

# ---------------------------------------------------------------------------
# Fantastic Dizzy (Codemasters, 1993) — native static recompilation built on
# the shared segagenesisrecomp engine (pinned submodule in external/).
# Game-owned configuration and adapter live in game/. The ROM is user-supplied
# at rom/dizzy.bin and is never committed.
# ---------------------------------------------------------------------------

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

set(GENESIS_RECOMP_ROOT "" CACHE PATH "Optional engine checkout override")
if(GENESIS_RECOMP_ROOT)
    set(RECOMP_ROOT "${GENESIS_RECOMP_ROOT}")
else()
    set(RECOMP_ROOT "${CMAKE_SOURCE_DIR}/external/segagenesisrecomp")
endif()
set(RUNNER_ROOT "${RECOMP_ROOT}/runner")
set(DIZZY_ROM "${CMAKE_SOURCE_DIR}/rom/dizzy.bin" CACHE FILEPATH "Fantastic Dizzy ROM (US/EU, CRC32 46447E7A)")

find_package(SDL2 REQUIRED)

option(GEN_ENABLE_TRACE "TCP debug server + observability rings (dev builds)" ON)
option(DIZZY_REVERSE_DEBUG "Tier-1 reverse-debug WRAM store ring (dev builds)" ON)
if(GEN_ENABLE_TRACE)
    add_compile_definitions(GEN_ENABLE_TRACE=1)
endif()

include("${RECOMP_ROOT}/cmake/GenesisRecompGenerated.cmake")

genesisrecomp_runner_sources(RUNNER_SOURCES
    TRACE ${GEN_ENABLE_TRACE}
    REVERSE_DEBUG ${DIZZY_REVERSE_DEBUG})

genesisrecomp_add_generated_sources(
    GENERATED_SOURCES dizzy "${CMAKE_SOURCE_DIR}/game" dizzy.bin
    ROM_PATH "${DIZZY_ROM}"
    REVERSE_DEBUG "${DIZZY_REVERSE_DEBUG}")

add_executable(DizzyRecomp
    ${RUNNER_SOURCES}
    ${GENERATED_SOURCES}
    game/dizzy_spec.c game/dizzy_enh.c game/dizzy_rando.c game/dizzy_rando_gen.c game/dizzy_coop.c game/dizzy_menu.c)
add_dependencies(DizzyRecomp ${GENERATED_SOURCES_TARGET})

target_include_directories(DizzyRecomp PRIVATE
    "${RUNNER_ROOT}" "${RUNNER_ROOT}/include" "${RUNNER_ROOT}/video"
    "${RUNNER_ROOT}/external/ymfm/src"
    "${RUNNER_ROOT}/external/superzazu"
    "${RUNNER_ROOT}/external/clowncommon"
    "${RECOMP_ROOT}/recompiler/src"
    "${CMAKE_SOURCE_DIR}/game")

target_compile_definitions(DizzyRecomp PRIVATE
    INCLUDE_GENERATED_CODE=1 ENABLE_RECOMPILED_CODE=1 OWN_BACKEND=1
    DEFAULT_DEBUG_PORT=4392
    $<$<BOOL:${DIZZY_REVERSE_DEBUG}>:SONIC_REVERSE_DEBUG=1>)

option(DIZZY_STATIC_SDL2 "Link SDL2 statically (release packages)" OFF)
if(DIZZY_STATIC_SDL2)
    target_link_libraries(DizzyRecomp PRIVATE SDL2::SDL2main SDL2::SDL2-static m z)
    # release packages: no dependency on the build machine's C++ runtime version
    target_link_options(DizzyRecomp PRIVATE -static-libstdc++ -static-libgcc)
else()
    target_link_libraries(DizzyRecomp PRIVATE SDL2::SDL2main SDL2::SDL2 m z)
endif()
genesisrecomp_runner_target(DizzyRecomp)

# ---------------------------------------------------------------------------
# Dev-only co-simulation target (COSIM.md, pairing #1): recompiled code vs the
# Tier-3 interpreter on the shared cycle clock. Never shipped.
# ---------------------------------------------------------------------------
option(GENESIS_BUILD_COSIM "Build the DizzyRecomp_cosim lockstep target" OFF)
if(GENESIS_BUILD_COSIM)
    add_executable(DizzyRecomp_cosim
        ${RUNNER_SOURCES}
        ${GENERATED_SOURCES}
        ${GENERATED_SOURCES_CYCLES}
        "${RUNNER_ROOT}/cosim.c"
        "${RUNNER_ROOT}/cosim_visible.c"
        "${RUNNER_ROOT}/cosim_cycles.c"
        "${RUNNER_ROOT}/game_cycles.c"
        game/dizzy_spec.c game/dizzy_enh.c game/dizzy_rando.c game/dizzy_rando_gen.c game/dizzy_coop.c game/dizzy_menu.c)
    add_dependencies(DizzyRecomp_cosim ${GENERATED_SOURCES_TARGET})
    get_target_property(_dz_inc DizzyRecomp INCLUDE_DIRECTORIES)
    target_include_directories(DizzyRecomp_cosim PRIVATE ${_dz_inc})
    target_compile_definitions(DizzyRecomp_cosim PRIVATE
        INCLUDE_GENERATED_CODE=1 ENABLE_RECOMPILED_CODE=1 OWN_BACKEND=1
        DEFAULT_DEBUG_PORT=4393 GENESIS_COSIM=1
        $<$<BOOL:${DIZZY_REVERSE_DEBUG}>:SONIC_REVERSE_DEBUG=1>)
    target_link_libraries(DizzyRecomp_cosim PRIVATE SDL2::SDL2main SDL2::SDL2 m z)
    genesisrecomp_runner_target(DizzyRecomp_cosim)
endif()

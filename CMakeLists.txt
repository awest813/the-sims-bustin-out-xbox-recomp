cmake_minimum_required(VERSION 3.20)

# ============================================================================
# The Sims: Bustin' Out (USA) - Native Static Recompilation (Windows/Linux/macOS)
# ============================================================================

project(sims_bustin_out_recomp C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Default single-config Unix generators (Makefiles/Ninja) to Release so the
# 25,891 lifted functions are always compiled with optimizations enabled.
if(NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type (Release, RelWithDebInfo, Debug)" FORCE)
endif()

if(WIN32)
    add_compile_definitions(
        WIN32_LEAN_AND_MEAN
        NOMINMAX
    )
elseif(UNIX AND NOT APPLE)
    add_compile_definitions(_FILE_OFFSET_BITS=64)
endif()

# ── xboxrecomp toolkit ──────────────────────────────────────────

# Vendored xboxrecomp toolkit (includes Sims Bustin' Out NV2A/APU/VSH/SDL2 updates)
set(XBOXRECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/xboxrecomp" CACHE PATH
    "Path to the xboxrecomp toolkit root directory")

add_subdirectory(${XBOXRECOMP_DIR} ${CMAKE_BINARY_DIR}/xboxrecomp)

# ── Recompiled game executable ──────────────────────────────────

file(GLOB RECOMP_GEN_SOURCES CONFIGURE_DEPENDS "src/recomp/gen/*.c")
if(NOT RECOMP_GEN_SOURCES)
    message(FATAL_ERROR
        "No generated recompiled C sources found in src/recomp/gen/.\n"
        "Run setup.bat (Windows) or ./setup.sh (Linux/macOS) first.\n"
        "See README.md for one-click setup instructions.")
endif()

# Core cross-platform game sources
set(GAME_SOURCES
    src/main.c
    src/recomp_manual.c
    src/xiso_extract.c
    src/launcher_config.c
)

# Windows-only D3D11 hardware GPU backend, Win32 Launcher GUI, and Plumbob icon resource
if(WIN32)
    list(APPEND GAME_SOURCES
        src/nv2a_d3d11_backend.c
        src/nv2a_vsh_hlsl.c
        src/launcher_ui.c
        src/sims_bustin_out.rc
    )
endif()

add_executable(${PROJECT_NAME}
    ${GAME_SOURCES}
    ${RECOMP_GEN_SOURCES}
)

target_link_libraries(${PROJECT_NAME} PRIVATE xboxrecomp)

target_include_directories(${PROJECT_NAME} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/src/recomp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/recomp/gen
    ${XBOXRECOMP_DIR}/include
    ${XBOXRECOMP_DIR}/src/kernel
)

if(WIN32)
    target_link_libraries(${PROJECT_NAME} PRIVATE
        d3d11
        dxgi
        dxguid
        d3dcompiler
        $<IF:$<BOOL:${MINGW}>,xinput1_4,xinput>
        winmm
        comctl32
        comdlg32
        shell32
        ole32
        dbghelp
    )
else()
    find_package(Threads REQUIRED)
    target_link_libraries(${PROJECT_NAME} PRIVATE
        Threads::Threads
        m
        ${CMAKE_DL_LIBS}
    )
endif()

if(MSVC)
    target_link_options(${PROJECT_NAME} PRIVATE
        /LARGEADDRESSAWARE
        /DEBUG
    )
    target_compile_options(${PROJECT_NAME} PRIVATE /bigobj /Zi)
else()
    # Quiet generated-code noise while keeping fast optimized builds on GCC/Clang
    set_source_files_properties(${RECOMP_GEN_SOURCES} PROPERTIES
        COMPILE_OPTIONS "-Wno-unused-label;-Wno-unused-variable;-Wno-unused-but-set-variable;-Wno-parentheses"
    )
    if(UNIX AND NOT APPLE)
        target_link_options(${PROJECT_NAME} PRIVATE -rdynamic)
    endif()
endif()

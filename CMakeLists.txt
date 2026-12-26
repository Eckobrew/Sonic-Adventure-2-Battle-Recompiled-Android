cmake_minimum_required(VERSION 3.25)
project(sa2brecomp LANGUAGES C CXX VERSION 1.1.0)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(SA2B_HOST_RECOMPILER_ONLY "Build only sa2_recompiler and sa2recompile for host" OFF)

# The recompiler: main.dol + REL modules -> C++ (docs/PLAN.md). Linked into the developer CLI and
# into the launcher, which runs it at first-run setup (docs/SETUP.md).
add_library(sa2_recompiler STATIC
    src/recompiler/image.cpp
    src/recompiler/analyze.cpp
    src/recompiler/emit.cpp
    src/recompiler/build.cpp)
target_include_directories(sa2_recompiler PUBLIC src)

add_executable(sa2recompile tools/recomp/sa2recompile.cpp)
target_link_libraries(sa2recompile PRIVATE sa2_recompiler)

if (SA2B_HOST_RECOMPILER_ONLY)
    return()
endif ()

# Online co-op's link to the partner through the relay (docs/COOP.md): the game and the launcher.
add_library(sa2_coopnet STATIC src/net/coopnet.cpp)
target_include_directories(sa2_coopnet PUBLIC src)
if (WIN32)
    target_link_libraries(sa2_coopnet PUBLIC ws2_32)
endif ()

# ---- Aurora: GX renderer (WebGPU/Dawn), window, controllers (extern/aurora, MIT) ---------------
# The disc is read by our own DVD layer and saves will go through our CARD layer, so Aurora's DVD
# (nod) and CARD components are off.
# Local changes to Aurora are kept as patches (patches/aurora) so the submodule stays pristine.
# The series is applied idempotently (skipping any patch already applied).
file(GLOB AURORA_PATCHES ${CMAKE_SOURCE_DIR}/patches/aurora/*.patch)
list(SORT AURORA_PATCHES)
set(_aurora ${CMAKE_SOURCE_DIR}/extern/aurora)
execute_process(COMMAND git diff --quiet HEAD WORKING_DIRECTORY ${_aurora} RESULT_VARIABLE _aurora_dirty)
if (_aurora_dirty EQUAL 0)
    foreach (_patch ${AURORA_PATCHES})
        execute_process(COMMAND git apply ${_patch} WORKING_DIRECTORY ${_aurora} RESULT_VARIABLE _result)
        if (NOT _result EQUAL 0)
            message(FATAL_ERROR "Failed to apply Aurora patch ${_patch}")
        endif ()
        message(STATUS "Applied Aurora patch ${_patch}")
    endforeach ()
else ()
    message(STATUS "Aurora already patched (local changes present); leaving as is")
endif ()
set(AURORA_ENABLE_DVD OFF CACHE BOOL "" FORCE)
set(AURORA_ENABLE_CARD OFF CACHE BOOL "" FORCE)
if (ANDROID)
    set(AURORA_ENABLE_THP OFF CACHE BOOL "" FORCE)
    set(AURORA_DAWN_PROVIDER package CACHE STRING "" FORCE)
    set(AURORA_DAWN_LINKAGE static CACHE STRING "" FORCE)
    set(AURORA_SDL3_PROVIDER vendor CACHE STRING "" FORCE)
    set(AURORA_SDL3_LINKAGE static CACHE STRING "" FORCE)
    # NDK 27 libc++ gates std::jthread / std::stop_token (used by Aurora) behind -fexperimental-library.
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fexperimental-library>)
endif ()
add_subdirectory(extern/aurora EXCLUDE_FROM_ALL)

# ---- Launcher: disc, settings, co-op, mods; drawn with the game's menu art from the disc ----
# The programs' icon, on Windows: Sonic's lives icon from the disc when tools/launcher/mkicon.py
# --disc has made it (build/icon, never committed), else our own (res/sa2b.ico).
set(SA2_ICON_RC "")
if (WIN32)
    if (EXISTS ${CMAKE_SOURCE_DIR}/build/icon/sa2b.rc)
        set(SA2_ICON_RC ${CMAKE_SOURCE_DIR}/build/icon/sa2b.rc)
    else ()
        set(SA2_ICON_RC ${CMAKE_SOURCE_DIR}/res/sa2b.rc)
    endif ()
    # First-run setup builds the game module from the player's disc (src/launcher/setup.cpp): the files
    # it compiles the module with are embedded in the launcher.
    set(_embed_out ${CMAKE_BINARY_DIR}/generated/setup_files.inc)
    add_custom_command(OUTPUT ${_embed_out}
        COMMAND ${CMAKE_COMMAND} -DOUT=${_embed_out} -DROOT=${CMAKE_SOURCE_DIR} -P ${CMAKE_SOURCE_DIR}/tools/launcher/embed.cmake
        DEPENDS tools/launcher/embed.cmake src/runtime/ctx.h src/runtime/modules.h src/runtime/abi.h src/game/glue.cpp
                config/GSNE8P/names.txt config/GSNE8P/patchpoints.txt
        COMMENT "Embedding the game module's sources in the launcher")
    add_executable(sa2b_launcher WIN32 src/launcher/main.cpp src/launcher/disc.cpp src/launcher/setup.cpp src/launcher/update.cpp ${_embed_out} ${SA2_ICON_RC})
    set_target_properties(sa2b_launcher PROPERTIES OUTPUT_NAME "SA2BLauncher")
    target_include_directories(sa2b_launcher PRIVATE src ${CMAKE_BINARY_DIR}/generated)
    target_compile_definitions(sa2b_launcher PRIVATE SA2B_VERSION="${PROJECT_VERSION}")
    target_link_libraries(sa2b_launcher PRIVATE ${AURORA_SDL3_TARGET} sa2_recompiler sa2_coopnet winhttp)
    add_custom_command(TARGET sa2b_launcher POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_RUNTIME_DLLS:sa2b_launcher> $<TARGET_FILE_DIR:sa2b_launcher>
        COMMAND_EXPAND_LISTS)
endif ()

# ---- The program (sa2b / libmain.so): the runtime. The game's code is not in it: it loads
# sa2b_game.dll / libsa2b_game.so, built from the player's own disc (no translated code ships) ----
if (ANDROID)
    include(FetchContent)
    set(SOUNDSTRETCH OFF CACHE BOOL "" FORCE)
    set(SOUNDTOUCH_DLL OFF CACHE BOOL "" FORCE)
    set(INTEGER_SAMPLES OFF CACHE BOOL "" FORCE)
    set(OPENMP OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(sa2b_soundtouch
        GIT_REPOSITORY https://codeberg.org/soundtouch/soundtouch.git
        GIT_TAG e83424d5928ab8513d2d082779c275765dee31b9)
    FetchContent_MakeAvailable(sa2b_soundtouch)

    file(GLOB RUNTIME_SOURCES CONFIGURE_DEPENDS src/runtime/*.cpp)
    list(REMOVE_ITEM RUNTIME_SOURCES "${CMAKE_SOURCE_DIR}/src/runtime/mods.cpp")
    list(APPEND RUNTIME_SOURCES "${CMAKE_SOURCE_DIR}/src/launcher/disc.cpp")
    add_library(main SHARED ${RUNTIME_SOURCES})
    target_include_directories(main PRIVATE src ${CMAKE_SOURCE_DIR}/extern/aurora/lib)
    target_compile_definitions(main PRIVATE SA2B_VERSION="${PROJECT_VERSION}")
    target_link_libraries(main PRIVATE aurora::core aurora::gx aurora::vi aurora::pad aurora::mtx sa2_coopnet ${AURORA_SDL3_TARGET} SoundTouch android log dl)
    target_link_options(main PRIVATE
        -fexperimental-library
        -Wl,-z,max-page-size=16384
        -Wl,--undefined=Java_dev_encounter_aurora_AuroraSurface_nativeSetSurfaceReady
        -Wl,--undefined=Java_com_sa2b_recomp_TouchOverlayView_nativeSetTouchState
        -Wl,--undefined=Java_com_sa2b_recomp_TouchOverlayView_nativeToggleMenu
        -Wl,--undefined=Java_com_sa2b_recomp_Sa2bActivity_nativeSetDiscProgress
        -Wl,--undefined=Java_com_sa2b_recomp_Sa2bActivity_nativeBackPressed)
else ()
    file(GLOB RUNTIME_SOURCES CONFIGURE_DEPENDS src/runtime/*.cpp src/modhost/*.cpp)
    list(REMOVE_ITEM RUNTIME_SOURCES
        "${CMAKE_SOURCE_DIR}/src/runtime/mods_stub.cpp"
        "${CMAKE_SOURCE_DIR}/src/runtime/android_bridge.cpp"
        "${CMAKE_SOURCE_DIR}/src/runtime/android_ui.cpp")
    add_executable(sa2b ${RUNTIME_SOURCES} ${SA2_ICON_RC})
    target_include_directories(sa2b PRIVATE src ${CMAKE_SOURCE_DIR}/extern/aurora/lib)
    if (WIN32)
        target_compile_options(sa2b PRIVATE /EHsc)
    endif ()
    # The game module imports the runtime's functions (RT_API, src/runtime/ctx.h): sa2b.lib.
    set_target_properties(sa2b PROPERTIES ENABLE_EXPORTS ON)
    target_link_libraries(sa2b PRIVATE aurora::core aurora::gx aurora::vi aurora::pad aurora::mtx sa2_coopnet)
    if (WIN32)
        add_custom_command(TARGET sa2b POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_RUNTIME_DLLS:sa2b> $<TARGET_FILE_DIR:sa2b>
            COMMAND_EXPAND_LISTS)
        # Dawn's D3D12 backend loads the shader compiler DLLs at run time.
        file(GLOB _dawn_dx_dlls "${CMAKE_BINARY_DIR}/_deps/dawn_prebuilt-src/bin/dx*.dll")
        if (_dawn_dx_dlls)
            add_custom_command(TARGET sa2b POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_dawn_dx_dlls} $<TARGET_FILE_DIR:sa2b>)
        endif ()
    endif ()
endif ()

# ---- Developer build of the game module (sa2b_game.dll) from the recompiler's output -----------
# Generate with: sa2recompile --dol orig/main.dol --rels orig/rel --names config/GSNE8P/names.txt
#                --out build/gen      (nothing generated is ever committed)
# Built the way the launcher builds it (src/launcher/setup.cpp): freestanding, no C library.
# On Android, scripts/build-android-module.py builds libsa2b_game.so with bounded memory.
set(SA2_GEN_DIR "${CMAKE_SOURCE_DIR}/build/gen" CACHE PATH "Recompiler output for the developer build")
file(GLOB SA2_GEN_SOURCES CONFIGURE_DEPENDS ${SA2_GEN_DIR}/*.cpp)
if (WIN32 AND SA2_GEN_SOURCES)
    add_library(sa2b_game SHARED ${SA2_GEN_SOURCES} src/game/glue.cpp)
    target_include_directories(sa2b_game PRIVATE src ${SA2_GEN_DIR})
    target_compile_definitions(sa2b_game PRIVATE SA2B_GAME_DLL)
    # Generated code: one big function per guest function with gotos; no debug info (it is huge).
    target_compile_options(sa2b_game PRIVATE /O2 /clang:-g0 /clang:-ffreestanding /GS- /Zl /GR- /EHs-c-
        -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable)
    target_link_options(sa2b_game PRIVATE /NOENTRY /NODEFAULTLIB)
    target_link_libraries(sa2b_game PRIVATE sa2b)
    set_target_properties(sa2b_game PROPERTIES MSVC_RUNTIME_LIBRARY "")
elseif (WIN32)
    message(STATUS "No recompiler output in ${SA2_GEN_DIR}; skipping the developer build of sa2b_game.dll")
endif ()

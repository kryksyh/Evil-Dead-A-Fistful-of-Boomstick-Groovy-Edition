cmake_minimum_required(VERSION 3.20)

project(evil_dead_recomp C CXX)

# Build the Windows runtime into the executable so the player kit has no
# dependency on a separately installed Visual C++ redistributable.
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

option(BOOMSTICK_HOST_ONLY "Compile the host and runtime without a disc or translated guest" OFF)
if(NOT BOOMSTICK_HOST_ONLY AND NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/recomp/gen/recomp_funcs.h")
    message(FATAL_ERROR "Missing translated game files. See the platform setup instructions in BUILDING.md or set BOOMSTICK_HOST_ONLY=ON.")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Common definitions
if(WIN32)
    add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX)
elseif(UNIX)
    # The NV2A executor uses Metal on macOS or its software renderer.
    # SDL presents the guest framebuffer on either path.
    set(XBOXRECOMP_BUILD_D3D8 OFF)
    find_package(SDL2 REQUIRED)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(AV REQUIRED IMPORTED_TARGET libavformat libavcodec libavutil)
else()
    message(FATAL_ERROR "Unsupported Boomstick host")
endif()

# ── xboxrecomp toolkit ──────────────────────────────────────────
#
# This tree includes title-specific runtime fixes. Override only for runtime development.
set(XBOXRECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/xboxrecomp" CACHE PATH
    "Path to the customized xboxrecomp runtime")
add_subdirectory("${XBOXRECOMP_DIR}" "${CMAKE_BINARY_DIR}/xboxrecomp")

if(WIN32)
    target_sources(xbox_video PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/frame_interpolation.cpp")
    target_include_directories(xbox_video PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_definitions(xbox_video PRIVATE RECOMP_FRAME_INTERPOLATION)
    target_compile_features(xbox_video PRIVATE cxx_std_17)
endif()

# Compile the retail vertex programs to straight-line host arithmetic. Other
# programs and builds without the local XBE continue to use the interpreter.
if(BOOMSTICK_HOST_ONLY)
    find_package(Python3 QUIET COMPONENTS Interpreter)
else()
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
endif()
set(TITLE_XBE "${CMAKE_CURRENT_SOURCE_DIR}/game/Default.xbe")
# The Russian localization uses the U.S. declarations and addresses.
# Unedited chunk 11 distinguishes all three builds, even without a local disc.
if(UNIX AND NOT BOOMSTICK_HOST_ONLY)
    set(META_DIR "${CMAKE_CURRENT_SOURCE_DIR}/recomp")
    set(TITLE_MARKER "${CMAKE_CURRENT_SOURCE_DIR}/src/recomp/gen/recomp_0011.c")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${TITLE_MARKER}" "${TITLE_XBE}" "${META_DIR}/germany.json"
        "${META_DIR}/russian.json" "${META_DIR}/translated.json" "${META_DIR}/xbe.sha256")
    file(READ "${META_DIR}/translated.json" US_RELEASE)
    file(READ "${META_DIR}/germany.json" GERMAN_RELEASE)
    file(READ "${META_DIR}/russian.json" RUSSIAN_RELEASE)
    string(JSON US_MARKER GET "${US_RELEASE}" recomp_0011.c result)
    string(JSON GERMAN_MARKER GET "${GERMAN_RELEASE}" translated recomp_0011.c result)
    string(JSON RUSSIAN_MARKER GET "${RUSSIAN_RELEASE}" translated recomp_0011.c result)
    file(SHA256 "${TITLE_MARKER}" TITLE_MARKER_HASH)
    if(TITLE_MARKER_HASH STREQUAL GERMAN_MARKER)
        set(TITLE_GERMANY ON)
        string(JSON EXPECTED_XBE GET "${GERMAN_RELEASE}" xbe)
    elseif(TITLE_MARKER_HASH STREQUAL RUSSIAN_MARKER)
        string(JSON EXPECTED_XBE GET "${RUSSIAN_RELEASE}" disc Default.xbe)
    elseif(TITLE_MARKER_HASH STREQUAL US_MARKER)
        file(STRINGS "${META_DIR}/xbe.sha256" EXPECTED_XBE LIMIT_COUNT 1)
    else()
        message(FATAL_ERROR "Unrecognized generated sources. Run tools/release/setup_game.py to regenerate them.")
    endif()
    if(EXISTS "${TITLE_XBE}")
        file(SHA256 "${TITLE_XBE}" INSTALLED_XBE)
        if(NOT INSTALLED_XBE STREQUAL EXPECTED_XBE)
            message(FATAL_ERROR "Game disc and generated code differ. Run tools/release/setup_game.py in a clean checkout.")
        endif()
    endif()
endif()

if(NOT BOOMSTICK_HOST_ONLY AND Python3_Interpreter_FOUND AND EXISTS "${TITLE_XBE}")
    set(VERTEX_HEADER "${CMAKE_CURRENT_BINARY_DIR}/title_vertex_programs.h")
    set(VERTEX_COMPILER "${CMAKE_CURRENT_SOURCE_DIR}/src/compile_vertex_programs.py")
    add_custom_command(OUTPUT "${VERTEX_HEADER}"
        COMMAND "${Python3_EXECUTABLE}" "${VERTEX_COMPILER}" "${TITLE_XBE}" "${VERTEX_HEADER}"
        DEPENDS "${VERTEX_COMPILER}" "${TITLE_XBE}" VERBATIM)
    set(VERTEX_INTERPRETER "${XBOXRECOMP_DIR}/src/kernel/nv2a_vsh_interp.c")
    set_property(SOURCE "${VERTEX_INTERPRETER}" TARGET_DIRECTORY xbox_kernel
        APPEND PROPERTY OBJECT_DEPENDS "${VERTEX_HEADER}")
    set_property(SOURCE "${VERTEX_INTERPRETER}" TARGET_DIRECTORY xbox_kernel
        APPEND PROPERTY COMPILE_DEFINITIONS "RECOMP_AOT_VSH_HEADER=\"${VERTEX_HEADER}\"")
    add_custom_target(title_vertex_programs DEPENDS "${VERTEX_HEADER}")
    add_dependencies(xbox_kernel title_vertex_programs)
endif()

# ── Recompiled game executable ──────────────────────────────────

# Collect generated recompiled code.
# The recomp pipeline outputs files into src/recomp/gen/.
# With --split 1000, you get gen_0000.c, gen_0001.c, etc.
# CONFIGURE_DEPENDS so re-running the recompiler picks up added/removed files
# without a manual re-configure. A plain GLOB is evaluated once at configure
# time, so a newly generated file (an extra chunk, recomp_stubs_unresolved.c)
# is silently left out of the build and shows up as unresolved externals.
file(GLOB RECOMP_GEN_SOURCES CONFIGURE_DEPENDS "src/recomp/gen/*.c")

# Bind the gameplay clock after the revision-specific translation is verified.
# Keep src/recomp/gen pristine for guest.py --check and --record.
if(NOT BOOMSTICK_HOST_ONLY)
    set(TIMING_COMPILER "${CMAKE_CURRENT_SOURCE_DIR}/tools/release/level_timing.py")
    set(GUEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src/recomp/gen")
    foreach(index RANGE 0 4)
        set(original "${GUEST_DIR}/recomp_000${index}.c")
        set(timed "${CMAKE_CURRENT_BINARY_DIR}/timed/recomp_000${index}.c")
        add_custom_command(OUTPUT "${timed}"
            COMMAND "${Python3_EXECUTABLE}" "${TIMING_COMPILER}" "${original}" "${timed}"
                "$<$<BOOL:${TITLE_GERMANY}>:--german>"
            DEPENDS "${original}" "${TIMING_COMPILER}" tools/release/germany.py recomp/germany.json
            COMMAND_EXPAND_LISTS VERBATIM)
        set_source_files_properties("${timed}" PROPERTIES INCLUDE_DIRECTORIES "${GUEST_DIR}")
        list(REMOVE_ITEM RECOMP_GEN_SOURCES "${original}")
        list(APPEND RECOMP_GEN_SOURCES "${timed}")
    endforeach()
endif()

set(GAME_SOURCES
    src/main.c
    src/recomp_manual.c
    src/ash_cape.cpp
    src/ash_forelock.cpp
    src/ash_sword.cpp
    src/ash_voice.cpp
    src/costume_preview.cpp
    src/game_map.cpp
    src/map_plan.cpp
    src/town_backdrop.cpp
    src/ashley_voice.cpp
    src/ash_mouth.cpp
    src/dialogue_audio.cpp
    src/game_audio_options.cpp
    src/game_focus.cpp
    src/player_controls.c
    src/achievements.cpp
    src/story_progress.cpp
    src/survival.cpp
    src/survival_music.cpp
    src/survival_pages.cpp
    src/survival_arena.cpp
)

if(WIN32)
    list(APPEND GAME_SOURCES
        src/host/windows/entry.c
        src/host/windows/profile.cpp
        src/host/windows/audio.cpp
        src/notebook_ink.cpp
        src/museum_gallery.cpp
        src/museum_entrance.cpp
        src/crystal_lake.cpp
        src/debug_menu.cpp
        src/debug_menu_art.cpp
        src/intro_movie.c
        src/movie_frames.cpp
        src/level_renderer.cpp
        src/stage_lighting.cpp
        src/stage_shadows.cpp
        src/wardrobe_vortex.cpp
        src/survival_walls.cpp
        src/ui_textures.cpp
        src/controller_input.cpp
        src/controller_rumble.cpp
    )
else()
    list(APPEND GAME_SOURCES
        src/host/sdl/entry.cpp
        src/host/sdl/profile.cpp
        src/host/sdl/frontend.cpp
        src/host/sdl/scene.cpp
        src/host/sdl/movies.cpp
        src/host/sdl/optional.c
    )
endif()

if(BOOMSTICK_HOST_ONLY)
    add_library(${PROJECT_NAME} OBJECT ${GAME_SOURCES})
else()
    add_executable(${PROJECT_NAME} WIN32 ${GAME_SOURCES} ${RECOMP_GEN_SOURCES}
        src/dialogue_subtitles.c src/scene_visibility.c src/jason_encounter.c)
    if(APPLE)
        # Keep the original disc and generated data outside the app bundle.
        set_target_properties(${PROJECT_NAME} PROPERTIES
            MACOSX_BUNDLE TRUE
            MACOSX_BUNDLE_BUNDLE_NAME "Boomstick"
            MACOSX_BUNDLE_GUI_IDENTIFIER "org.xboxrecomp.boomstick"
            OUTPUT_NAME "Boomstick")
    endif()
endif()
target_compile_features(${PROJECT_NAME} PRIVATE cxx_std_17)
if(APPLE)
    enable_language(OBJCXX)
    target_sources(${PROJECT_NAME} PRIVATE src/host/macos/metal.mm src/host/macos/display.mm src/host/macos/dialog.mm)
    set_target_properties(${PROJECT_NAME} PROPERTIES OBJCXX_STANDARD 17 OBJCXX_STANDARD_REQUIRED YES)
    set_source_files_properties(src/host/macos/metal.mm src/host/macos/display.mm src/host/macos/dialog.mm
        PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(${PROJECT_NAME} PRIVATE "-framework Metal" "-framework Foundation" "-framework AppKit")
endif()
if(TITLE_GERMANY)
    target_compile_definitions(${PROJECT_NAME} PRIVATE BOOMSTICK_GERMANY)
endif()
if(NOT WIN32)
    target_link_libraries(${PROJECT_NAME} PRIVATE SDL2::SDL2 PkgConfig::AV)
    # The generated code aliases guest RAM through several scalar types.
    target_compile_options(${PROJECT_NAME} PRIVATE -fno-strict-aliasing -fwrapv)
endif()

if((WIN32 OR APPLE) AND NOT BOOMSTICK_HOST_ONLY)
# Bake world-space fixture positions from the installed campaign and arcade maps.
set(STAGE_MAPS "")
foreach(index RANGE 1 6)
    list(APPEND STAGE_MAPS "${CMAKE_CURRENT_SOURCE_DIR}/game/Maps/BINXMF/EDMap${index}.XMF"
                           "${CMAKE_CURRENT_SOURCE_DIR}/game/Maps/ARCBIN/ArcMap${index}.XMF")
endforeach()
foreach(index RANGE 1 3)
    list(APPEND STAGE_MAPS "${CMAKE_CURRENT_SOURCE_DIR}/game/Maps/BINXMF/Boss${index}.xmf")
endforeach()
set(STAGE_MAPS_PRESENT TRUE)
foreach(map IN LISTS STAGE_MAPS)
    if(NOT EXISTS "${map}")
        set(STAGE_MAPS_PRESENT FALSE)
    endif()
endforeach()
if(Python3_Interpreter_FOUND AND STAGE_MAPS_PRESENT)
    set(STAGE_LIGHT_CATALOG "${CMAKE_CURRENT_SOURCE_DIR}/media/lighting/stage-lights.bin")
    set(STAGE_LIGHT_COMPILER "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_stage_lights.py")
    add_custom_command(OUTPUT "${STAGE_LIGHT_CATALOG}"
        COMMAND "${Python3_EXECUTABLE}" "${STAGE_LIGHT_COMPILER}"
        DEPENDS "${STAGE_LIGHT_COMPILER}" ${STAGE_MAPS} VERBATIM)
    add_custom_target(stage_light_catalog DEPENDS "${STAGE_LIGHT_CATALOG}")
    add_dependencies(${PROJECT_NAME} stage_light_catalog)
endif()

# Build the selectable outfits from the supported disc model and the
# authored costume atlas. Other disc revisions retain their original model.
set(ASH_MODEL "${CMAKE_CURRENT_SOURCE_DIR}/game/ANM/ASH.XBD")
if(Python3_Interpreter_FOUND AND EXISTS "${ASH_MODEL}")
    file(SHA256 "${ASH_MODEL}" ASH_DIGEST)
    if(ASH_DIGEST STREQUAL "f5585675f1f0ffc03ec3758cc27bf6e2b2366709243c275ee677980750089fba")
        set(WARDROBE_MODEL "${CMAKE_CURRENT_SOURCE_DIR}/game/ANM/AKT.XBD")
        set(WARDROBE_COMPILER "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_ash_costume.py")
        set(WARDROBE_ATLAS "${CMAKE_CURRENT_SOURCE_DIR}/media/costumes/medieval-ash.dds")
        set(WARDROBE_PROPS "${CMAKE_CURRENT_SOURCE_DIR}/game/gfx/Guns.xmf")
        set(COMIC_MATERIALS "")
        foreach(part IN ITEMS jacket king president silver doom)
            list(APPEND COMIC_MATERIALS "${CMAKE_CURRENT_SOURCE_DIR}/media/costumes/comic-${part}.dds")
        endforeach()
        foreach(part IN ITEMS mantle saw gun)
            list(APPEND COMIC_MATERIALS "${CMAKE_CURRENT_SOURCE_DIR}/media/costumes/royal-${part}.dds")
        endforeach()
        set(DEADITE_MATERIALS "")
        foreach(part IN ITEMS boots arms face shirt)
            list(APPEND DEADITE_MATERIALS "${CMAKE_CURRENT_SOURCE_DIR}/media/costumes/deadite-${part}.dds")
        endforeach()
        set(ASHLEY_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_ashley.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/ashley_head.py" "${CMAKE_CURRENT_SOURCE_DIR}/game/ANM/Male/Male.XBD")
        foreach(part IN ITEMS outfit body face)
            list(APPEND ASHLEY_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/media/costumes/ashley-${part}.dds")
        endforeach()
        add_custom_command(OUTPUT "${WARDROBE_MODEL}"
            COMMAND "${Python3_EXECUTABLE}" "${WARDROBE_COMPILER}" "${ASH_MODEL}" "${WARDROBE_ATLAS}" "${WARDROBE_MODEL}"
            COMMAND "${CMAKE_COMMAND}" -E touch_nocreate "${WARDROBE_MODEL}"
            DEPENDS "${ASH_MODEL}" "${WARDROBE_ATLAS}" "${WARDROBE_COMPILER}" ${DEADITE_MATERIALS} ${ASHLEY_SOURCES}
                ${COMIC_MATERIALS} "${CMAKE_CURRENT_SOURCE_DIR}/tools/comic_costumes.py"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/doom_costume.py" "${CMAKE_CURRENT_SOURCE_DIR}/tools/regal_costume.py" "${WARDROBE_PROPS}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_ash_model.py"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_costume_preview.py" "${CMAKE_CURRENT_SOURCE_DIR}/tools/crystal_lake_mask.py" "${CMAKE_CURRENT_SOURCE_DIR}/media/costumes/crystal-mask.dds"
                "${CMAKE_CURRENT_SOURCE_DIR}/media/costumes/jason-mask-shell.obj" "${CMAKE_CURRENT_SOURCE_DIR}/tools/elm_street.py"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/smart_uniform.py" "${CMAKE_CURRENT_SOURCE_DIR}/media/costumes/smart-uniform.dds"
                "${CMAKE_CURRENT_SOURCE_DIR}/media/costumes/smart-head.dds" VERBATIM)
        set(PREVIEW_MODEL "${CMAKE_CURRENT_SOURCE_DIR}/media/costumes/ash-preview.bin")
        set(PREVIEW_COMPILER "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_costume_preview.py")
        add_custom_command(OUTPUT "${PREVIEW_MODEL}"
            COMMAND "${Python3_EXECUTABLE}" "${PREVIEW_COMPILER}" "${WARDROBE_MODEL}" "${WARDROBE_PROPS}" "${PREVIEW_MODEL}"
            DEPENDS "${WARDROBE_MODEL}" "${WARDROBE_PROPS}" "${PREVIEW_COMPILER}" VERBATIM)
        # The shipped artwork also works on builds with a standard-library-only Python.
        # Asset authoring environments regenerate both consumers from the same paintings.
        set(WARDROBE_ART_OUTPUTS)
        execute_process(COMMAND "${Python3_EXECUTABLE}" -c "import numpy, PIL.Image"
            RESULT_VARIABLE WARDROBE_ART_IMPORTS OUTPUT_QUIET ERROR_QUIET)
        if(WARDROBE_ART_IMPORTS EQUAL 0)
            set(DETAIL_COMPILER "${CMAKE_CURRENT_SOURCE_DIR}/tools/bake_wardrobe_detail.py")
            set(DETAIL_BANK "${CMAKE_CURRENT_SOURCE_DIR}/media/costumes/wardrobe-detail.bin")
            set(WARDROBE_PAINTINGS)
            foreach(part IN ITEMS ash outerwear medieval ashley-clothes ashley-face ashley-trousers hockey-mask smart-hair doom)
                list(APPEND WARDROBE_PAINTINGS "${CMAKE_CURRENT_SOURCE_DIR}/tools/wardrobe_art/${part}.webp")
            endforeach()
            add_custom_command(OUTPUT "${DETAIL_BANK}"
                COMMAND "${Python3_EXECUTABLE}" "${DETAIL_COMPILER}"
                DEPENDS "${WARDROBE_MODEL}" "${WARDROBE_PROPS}" "${DETAIL_COMPILER}" ${WARDROBE_PAINTINGS}
                    "${PREVIEW_COMPILER}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/paint_comic_costumes.py"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/paint_crystal_mask.py"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/paint_smart_uniform.py" VERBATIM)
            list(APPEND WARDROBE_ART_OUTPUTS "${DETAIL_BANK}")

            set(MUSEUM_LEVEL "${CMAKE_CURRENT_SOURCE_DIR}/game/Maps/BINXMF/EDMap3.XMF")
            if(WIN32 AND EXISTS "${MUSEUM_LEVEL}")
                set(GALLERY_COMPILER "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_museum_gallery.py")
                set(GALLERY_BANK "${CMAKE_CURRENT_SOURCE_DIR}/media/museum/gallery.bin")
                file(GLOB GALLERY_PRINTS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/game/gfx/dvd/GAL?_??.xmf")
                add_custom_command(OUTPUT "${GALLERY_BANK}"
                    COMMAND "${Python3_EXECUTABLE}" "${GALLERY_COMPILER}"
                    DEPENDS "${PREVIEW_MODEL}" "${DETAIL_BANK}" "${MUSEUM_LEVEL}" "${WARDROBE_PROPS}"
                        "${GALLERY_COMPILER}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/museum_exhibits.py"
                        "${CMAKE_CURRENT_SOURCE_DIR}/tools/museum_deadites.py"
                        "${CMAKE_CURRENT_SOURCE_DIR}/tools/museum_npcs.py"
                        "${CMAKE_CURRENT_SOURCE_DIR}/tools/jason_animations.py"
                        "${CMAKE_CURRENT_SOURCE_DIR}/game/ANM/Costumes.cos"
                        "${CMAKE_CURRENT_SOURCE_DIR}/game/ANM/Textures/CrowdTex.xmf"
                        "${CMAKE_CURRENT_SOURCE_DIR}/game/ANM/Male/Male.XBD"
                        "${CMAKE_CURRENT_SOURCE_DIR}/game/ANM/Dog/Dog.XBD"
                        "${CMAKE_CURRENT_SOURCE_DIR}/game/ANM/BigType/BigType.XBD"
                        "${CMAKE_CURRENT_SOURCE_DIR}/game/ANM/BOSS1.XBD"
                        "${CMAKE_CURRENT_SOURCE_DIR}/game/ANM/BOSS2.XBD"
                        "${CMAKE_CURRENT_SOURCE_DIR}/game/ANM/Boss3.XBD" ${GALLERY_PRINTS} VERBATIM)
                list(APPEND WARDROBE_ART_OUTPUTS "${GALLERY_BANK}")
            endif()
        endif()
        add_custom_target(ash_wardrobe DEPENDS "${WARDROBE_MODEL}" "${PREVIEW_MODEL}" ${WARDROBE_ART_OUTPUTS})
        add_dependencies(${PROJECT_NAME} ash_wardrobe)
    endif()
endif()

endif() # Common disc data and wardrobe

if(WIN32 AND NOT BOOMSTICK_HOST_ONLY)
# The optional arcade fight keeps its animations and UV layout in either art mode.
set(BOSS_TEXTURE "${CMAKE_CURRENT_SOURCE_DIR}/game/ANM/Textures/JasonTex.XMF")
set(CROWD_TEXTURE "${CMAKE_CURRENT_SOURCE_DIR}/game/ANM/Textures/CrowdTex.xmf")
if(Python3_Interpreter_FOUND AND EXISTS "${BOSS_TEXTURE}" AND EXISTS "${CROWD_TEXTURE}")
    set(LAKE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/game/Maps/ARCBIN")
    execute_process(COMMAND "${Python3_EXECUTABLE}" -c "import numpy, PIL.Image"
        RESULT_VARIABLE LAKE_ART_IMPORTS OUTPUT_QUIET ERROR_QUIET)
    if(LAKE_ART_IMPORTS EQUAL 0 AND EXISTS "${LAKE_DIRECTORY}/ArcMap1.BIN")
        set(LAKE_COMPILER "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_crystal_lake.py")
        add_custom_command(OUTPUT "${LAKE_DIRECTORY}/CrystalLake.BIN" "${LAKE_DIRECTORY}/CrystalLake.scene"
            COMMAND "${Python3_EXECUTABLE}" "${LAKE_COMPILER}"
            COMMAND "${CMAKE_COMMAND}" -E touch_nocreate "${LAKE_DIRECTORY}/CrystalLake.BIN" "${LAKE_DIRECTORY}/CrystalLake.scene"
            DEPENDS "${LAKE_COMPILER}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/crystal_lake_art.py"
                    "${CMAKE_CURRENT_SOURCE_DIR}/game/Maps/BINXMF/EDMap1.XMF"
                    "${CMAKE_CURRENT_SOURCE_DIR}/game/Maps/BINXMF/EDMap4.XMF"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/crystal_lake_stage.py" "${LAKE_DIRECTORY}/ArcMap1.BIN" VERBATIM)
        add_custom_target(crystal_lake_data DEPENDS "${LAKE_DIRECTORY}/CrystalLake.BIN" "${LAKE_DIRECTORY}/CrystalLake.scene")
        add_dependencies(${PROJECT_NAME} crystal_lake_data)
    endif()
    set(BOSS_DISC_HEADER "${CMAKE_CURRENT_BINARY_DIR}/boss_disc_art.h")
    set(BOSS_DISC_COMPILER "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_jason_disc_art.py")
    set(BOSS_DISC_ART "${CMAKE_CURRENT_SOURCE_DIR}/media/crystal-lake/jason-disc.bc1")
    add_custom_command(OUTPUT "${BOSS_DISC_HEADER}"
        COMMAND "${Python3_EXECUTABLE}" "${BOSS_DISC_COMPILER}" "${BOSS_DISC_ART}" "${BOSS_TEXTURE}" "${BOSS_DISC_HEADER}"
        DEPENDS "${BOSS_DISC_COMPILER}" "${BOSS_DISC_ART}" "${BOSS_TEXTURE}" VERBATIM)
    target_sources(${PROJECT_NAME} PRIVATE "${BOSS_DISC_HEADER}")
    set_property(SOURCE src/level_renderer.cpp APPEND PROPERTY INCLUDE_DIRECTORIES "${CMAKE_CURRENT_BINARY_DIR}")
    set_property(SOURCE src/level_renderer.cpp APPEND PROPERTY COMPILE_DEFINITIONS HAVE_BOSS_DISC_ART)
endif()

# Repack the original video and rebuild the PCM header. Stream-copying the
# XMV audio carries a 72-byte block alignment into ASF, where stereo 16-bit
# PCM requires 4. The Windows ASF reader rejects that track.
find_program(FFMPEG_EXECUTABLE NAMES ffmpeg)
if(FFMPEG_EXECUTABLE)
    set(INTRO_MOVIES "")
    foreach(mode IN ITEMS 30FPS4x3 30FPS16x9 25FPS4x3 25FPS16x9)
        foreach(film IN ITEMS THQ VIS attract intro mid outro making)
            set(original "${CMAKE_CURRENT_SOURCE_DIR}/game/XMV/${mode}/${film}.xmv")
            set(directory "${CMAKE_CURRENT_SOURCE_DIR}/media/${mode}")
            set(movie "${directory}/${film}.wmv")
            if(EXISTS "${original}")
                add_custom_command(OUTPUT "${movie}"
                    COMMAND ${CMAKE_COMMAND} -E make_directory "${directory}"
                    COMMAND "${FFMPEG_EXECUTABLE}" -nostdin -loglevel error -y -i "${original}"
                        -map 0:v:0 -map 0:a:0 -c:v copy -c:a pcm_s16le -f asf "${movie}.tmp"
                    COMMAND ${CMAKE_COMMAND} -E rename "${movie}.tmp" "${movie}"
                    DEPENDS "${original}" VERBATIM)
                list(APPEND INTRO_MOVIES "${movie}")
            endif()
        endforeach()
    endforeach()
    add_custom_target(story_intro_media DEPENDS ${INTRO_MOVIES})
    add_dependencies(${PROJECT_NAME} story_intro_media)
endif()

endif() # Windows renderer and media assets

# Offline trigger evaluator, rcheevos 1433173220a7eaede6a9ed7a18e94117be1821e0.
set(RC_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/third_party/rcheevos)
file(GLOB RC_RULE_SOURCES CONFIGURE_DEPENDS "${RC_ROOT}/src/rcheevos/*.c")
add_library(achievement_runtime STATIC ${RC_RULE_SOURCES} ${RC_ROOT}/src/rc_util.c
    ${RC_ROOT}/src/rc_compat.c ${RC_ROOT}/src/rhash/md5.c)
target_include_directories(achievement_runtime PUBLIC ${RC_ROOT}/include)
target_link_libraries(${PROJECT_NAME} PRIVATE xboxrecomp achievement_runtime)

if(WIN32)
    # The .NET launcher uses the same controller reader as the standalone game.
    # Keep it beside the offline installer so it works before a disc is imported.
    add_library(boomstick_pad SHARED src/controller_input.cpp)
    target_compile_definitions(boomstick_pad PRIVATE ED_LAUNCHER_PAD)
    target_compile_features(boomstick_pad PRIVATE cxx_std_17)
    target_link_libraries(boomstick_pad PRIVATE user32 hid $<IF:$<BOOL:${MINGW}>,xinput1_4,xinput>)
    add_dependencies(${PROJECT_NAME} boomstick_pad)
endif()

# Include paths for generated recomp headers
target_include_directories(${PROJECT_NAME} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/src/recomp
    ${XBOXRECOMP_DIR}/include
)

# Recording every indirect call is useful when regenerating guest code, but
# players do not need target collection or feedback dumps in the game folder.
option(EVIL_DEAD_ICALL_FEEDBACK "Collect indirect call targets for the recompiler" OFF)
if(EVIL_DEAD_ICALL_FEEDBACK)
    target_compile_definitions(${PROJECT_NAME} PRIVATE RECOMP_ICALL_FEEDBACK)
    target_compile_definitions(xbox_kernel PRIVATE RECOMP_ICALL_FEEDBACK)
else()
    # Some local runtime builds enable this directly on the kernel target.
    get_target_property(kernel_defines xbox_kernel COMPILE_DEFINITIONS)
    if(kernel_defines)
        list(REMOVE_ITEM kernel_defines RECOMP_ICALL_FEEDBACK)
        set_property(TARGET xbox_kernel PROPERTY COMPILE_DEFINITIONS "${kernel_defines}")
    endif()
endif()

option(EVIL_DEAD_PLAYTEST "Use the separate Windows playtest profile" OFF)
if(WIN32 AND EVIL_DEAD_PLAYTEST)
    set_property(SOURCE src/host/windows/entry.c APPEND PROPERTY COMPILE_DEFINITIONS EVIL_DEAD_PLAYTEST)
endif()

if(WIN32)
    # Windows SDK libraries needed at link time
    target_link_libraries(${PROJECT_NAME} PRIVATE
        d3d11
        windowscodecs
        dxgi
        dxguid
        hid
        $<IF:$<BOOL:${MINGW}>,xinput1_4,xinput>   # see src/input/CMakeLists.txt
        winmm
        # Lets the fault handler resolve the host RIP back to the generated
        # function's symbol, i.e. to the guest function that faulted.
        dbghelp
        strmiids
        quartz
        d3dcompiler
    )
endif()

# MSVC-specific: large address aware, increase section limit for big generated files
if(MSVC)
    set_source_files_properties(src/debug_menu.cpp PROPERTIES COMPILE_OPTIONS "/utf-8")
    target_link_options(${PROJECT_NAME} PRIVATE
        /LARGEADDRESSAWARE
    )
    # Recompiled guest functions run directly as native code. Keep them
    # optimized in Release builds even when CMAKE_C_FLAGS_RELEASE was changed
    # for runtime debugging; an unoptimized 40+ MB generated program is far
    # below real-time frame rates.
    target_compile_options(${PROJECT_NAME} PRIVATE
        /bigobj
        $<$<CONFIG:Release>:/O2>
        $<$<CONFIG:Release>:/Ob2>
    )
    # MSVC's optimizer spends several minutes and gigabytes on this generated
    # unit alone. Keep the renderer and other guest units optimized.
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        set_property(SOURCE src/recomp/gen/recomp_0010.c APPEND PROPERTY
            COMPILE_OPTIONS "$<$<CONFIG:Release>:/Od>" "$<$<CONFIG:Release>:/Ob0>")
    endif()
endif()

# ── Game-specific additions ─────────────────────────────────────
#
# Add any game-specific libraries, loaders, or custom renderers below.
# Examples:
#
# # Custom texture loader for your game's format
# target_sources(${PROJECT_NAME} PRIVATE src/texture_loader.c)
#
# # If your game uses RenderWare, you may need a RW bridge layer
# target_sources(${PROJECT_NAME} PRIVATE src/rw_bridge.c)
#
# # Additional compile definitions for debugging
# target_compile_definitions(${PROJECT_NAME} PRIVATE
#     ENABLE_ICALL_TRACE=1
#     VERBOSE_KERNEL_LOG=1
# )

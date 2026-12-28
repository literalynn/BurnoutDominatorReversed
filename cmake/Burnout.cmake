# Integrate locally regenerated guest C++; never ship a dummy playable target.
option(BDR_BUILD_GAME "Link the generated Burnout guest functions" OFF)
set(BDR_UNITY_BATCH_SIZE 64 CACHE STRING "Generated functions per unity translation unit")
set(BDR_COMPILER_WORKERS 8 CACHE STRING "MSVC parallel compiler workers")
if(BDR_BUILD_GAME)
    if(NOT TARGET ps2EntryRunner)
        message(FATAL_ERROR "BDR_BUILD_GAME requires PS2X_BUILD_RUNTIME=ON")
    endif()
    set(BDR_GENERATED_DIR "${PROJECT_SOURCE_DIR}/generated" CACHE PATH "Local translated game source")
    if(NOT EXISTS "${BDR_GENERATED_DIR}/register_functions.cpp" OR
       NOT EXISTS "${BDR_GENERATED_DIR}/ps2_recompiled_functions.h")
        message(FATAL_ERROR "Generate guest sources first: python tools/project.py generate --tool <ps2_recomp> --function-map <csv>")
    endif()
    file(GLOB BDR_GENERATED_CPP CONFIGURE_DEPENDS "${BDR_GENERATED_DIR}/*.cpp")
    # Replace upstream's default runner with a runner that mounts the original ISO.
    get_target_property(BDR_RUNNER_SOURCES ps2EntryRunner SOURCES)
    list(FILTER BDR_RUNNER_SOURCES EXCLUDE REGEX "(^|/)src/main\\.cpp$")
    list(FILTER BDR_RUNNER_SOURCES EXCLUDE REGEX "(^|/)src/runner/register_functions\\.cpp$")
    set_property(TARGET ps2EntryRunner PROPERTY SOURCES "${BDR_RUNNER_SOURCES}")
    set(BDR_PROJECT_SOURCES
        "${PROJECT_SOURCE_DIR}/src/burnout_button_prompts.cpp"
        "${PROJECT_SOURCE_DIR}/src/burnout_effects.cpp"
        "${PROJECT_SOURCE_DIR}/src/burnout_frame_rate.cpp"
        "${PROJECT_SOURCE_DIR}/src/burnout_hud.cpp"
        "${PROJECT_SOURCE_DIR}/src/burnout_main.cpp"
        "${PROJECT_SOURCE_DIR}/src/burnout_menu_art.cpp"
        "${PROJECT_SOURCE_DIR}/src/burnout_overrides.cpp"
        "${PROJECT_SOURCE_DIR}/src/burnout_pedals.cpp"
        "${PROJECT_SOURCE_DIR}/src/burnout_profile.cpp"
        "${PROJECT_SOURCE_DIR}/src/burnout_scene.cpp"
        "${PROJECT_SOURCE_DIR}/src/burnout_steps.cpp"
        "${PROJECT_SOURCE_DIR}/src/burnout_texts.cpp")
    # Keep hand-written sources out of the generated unity batches so editing
    # them recompiles one file instead of a batch of guest functions.
    set_source_files_properties(${BDR_PROJECT_SOURCES} TARGET_DIRECTORY ps2EntryRunner
        PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON)
    target_sources(ps2EntryRunner PRIVATE ${BDR_GENERATED_CPP} ${BDR_PROJECT_SOURCES})
    target_include_directories(ps2EntryRunner PRIVATE "${BDR_GENERATED_DIR}")
    if(PS2X_ENABLE_RUNNER_PCH)
        target_precompile_headers(ps2EntryRunner PRIVATE
            "${BDR_GENERATED_DIR}/ps2_recompiled_functions.h"
            "${BDR_GENERATED_DIR}/ps2_recompiled_stubs.h")
    endif()
    set_target_properties(ps2EntryRunner PROPERTIES OUTPUT_NAME burnout_dominator)
    if(WIN32)
        # The icon of the executable and, through the "GLFW_ICON" resource that GLFW looks for, of its window.
        file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/burnout_icon.rc"
             CONTENT "GLFW_ICON ICON \"${PROJECT_SOURCE_DIR}/src/burnout.ico\"\n")
        target_sources(ps2EntryRunner PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/burnout_icon.rc")
    endif()
    # Unity builds amortize heavy R5900 headers across generated functions.
    set_target_properties(ps2EntryRunner PROPERTIES UNITY_BUILD_BATCH_SIZE "${BDR_UNITY_BATCH_SIZE}")
    if(MSVC)
        target_compile_options(ps2EntryRunner PRIVATE /bigobj /utf-8 "/MP${BDR_COMPILER_WORKERS}")
        # MSVC otherwise compiles the largest generated functions without optimizations (warning
        # C4883, off by default): no inlining, every temporary in its own stack slot, frames of
        # hundreds of KB on a 1 MB thread stack.
        if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
            target_compile_options(ps2EntryRunner PRIVATE /d2OptimizeHugeFunctions)
            # Three of them set up static objects, once, when the game starts (.ctors calls each with
            # 1 and 0xFFFF). Optimizing the first took 3 minutes and 9 GB of memory, against
            # 6 seconds and 1 GB without.
            foreach(BDR_STATIC_INIT FUN_00140d18_0x140d18 FUN_00241d80_0x241d80 FUN_0031c3c0_0x31c3c0)
                set_source_files_properties("${BDR_GENERATED_DIR}/${BDR_STATIC_INIT}.cpp" TARGET_DIRECTORY ps2EntryRunner
                    PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON COMPILE_OPTIONS /d2OptimizeHugeFunctions-)
            endforeach()
        endif()
        # A PDB lets BDR_PROFILE name the guest functions and runtime code it samples.
        target_link_options(ps2EntryRunner PRIVATE $<$<CONFIG:Release>:/DEBUG>)
        # Full debug info for the runtime only, so samples in static and inlined
        # runtime code resolve to their own function and line.
        if(TARGET ps2_runtime)
            target_compile_options(ps2_runtime PRIVATE $<$<CONFIG:Release>:/Z7>)
        endif()
    endif()
    # The function table's initializer, one statement per guest function, runs once at
    # start-up: MSVC and GCC take longer optimizing it than the rest of the build. GCC
    # ignores a precompiled header built at other optimization options, so it is skipped.
    if(CMAKE_CXX_COMPILER_ID MATCHES "^(MSVC|GNU)$")
        set_source_files_properties("${BDR_GENERATED_DIR}/register_functions.cpp" TARGET_DIRECTORY ps2EntryRunner
            PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON SKIP_PRECOMPILE_HEADERS ON
            COMPILE_OPTIONS $<IF:$<CXX_COMPILER_ID:MSVC>,/Od,-O0>)
    endif()
endif()

# Checks the Burnout bindings, ROM0 profile and frame rate wrappers without generated guest code.
if(TARGET ps2_runtime AND TARGET ps2_test_function_table)
    add_executable(burnout_overrides_tests
        "${PROJECT_SOURCE_DIR}/tests/native/burnout_overrides_tests.cpp"
        "${PROJECT_SOURCE_DIR}/src/burnout_button_prompts.cpp"
        "${PROJECT_SOURCE_DIR}/src/burnout_effects.cpp"
        "${PROJECT_SOURCE_DIR}/src/burnout_frame_rate.cpp"
        "${PROJECT_SOURCE_DIR}/src/burnout_hud.cpp"
        "${PROJECT_SOURCE_DIR}/src/burnout_menu_art.cpp"
        "${PROJECT_SOURCE_DIR}/src/burnout_overrides.cpp"
        "${PROJECT_SOURCE_DIR}/src/burnout_pedals.cpp"
        "${PROJECT_SOURCE_DIR}/src/burnout_scene.cpp"
        "${PROJECT_SOURCE_DIR}/src/burnout_steps.cpp"
        "${PROJECT_SOURCE_DIR}/src/burnout_texts.cpp"
        $<TARGET_OBJECTS:ps2_test_function_table>)
    target_include_directories(burnout_overrides_tests PRIVATE "${PROJECT_SOURCE_DIR}/ps2xRuntime/include")
    target_link_libraries(burnout_overrides_tests PRIVATE ps2_runtime)
    if(MSVC)
        target_compile_options(burnout_overrides_tests PRIVATE /utf-8)
    endif()
    if(COMMAND ps2x_stage_ffmpeg_runtime_dlls)
        ps2x_stage_ffmpeg_runtime_dlls(burnout_overrides_tests)
    endif()
    # Same optimization settings as ps2x_tests: with LTO on, ps2_runtime holds
    # IPO objects (LLVM bitcode with Clang) that a non-IPO link cannot read.
    # ReleaseMode.cmake sets IPO_SUPPORTED in the including scope.
    include("${PROJECT_SOURCE_DIR}/ps2xRuntime/cmake/ReleaseMode.cmake")
    if(CMAKE_BUILD_TYPE STREQUAL "Release" OR CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo")
        EnableFastReleaseMode(burnout_overrides_tests)
    endif()

    # Native VU1 programs against the microcode, on recorded program starts (BDR_VU_NATIVE_CAPTURES).
    add_executable(vu1_native_tests
        "${PROJECT_SOURCE_DIR}/tests/native/vu1_native_tests.cpp"
        $<TARGET_OBJECTS:ps2_test_function_table>)
    target_include_directories(vu1_native_tests PRIVATE "${PROJECT_SOURCE_DIR}/ps2xRuntime/include")
    target_link_libraries(vu1_native_tests PRIVATE ps2_runtime)
    if(COMMAND ps2x_stage_ffmpeg_runtime_dlls)
        ps2x_stage_ffmpeg_runtime_dlls(vu1_native_tests)
    endif()
    if(CMAKE_BUILD_TYPE STREQUAL "Release" OR CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo")
        EnableFastReleaseMode(vu1_native_tests)
    endif()
endif()

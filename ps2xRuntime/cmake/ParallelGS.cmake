# paraLLEl-GS (Arntzen Software, LGPLv3): a GS emulated with Vulkan compute.
# Pinned one commit after the one upstream PS2Recomp pull request #285 used: cc6184a fixes the
# sampler feedback shader that crashed AMD's Windows shader compiler.
# FETCHCONTENT_SOURCE_DIR_PARALLEL_GS can point at a local checkout.
include(FetchContent)
set(PARALLEL_GS_STANDALONE ON CACHE BOOL "Build parallel-gs as a library" FORCE)
set(GRANITE_TOOLS OFF CACHE BOOL "" FORCE)
set(GRANITE_INSTALL_TARGETS OFF CACHE BOOL "" FORCE)

# parallel-gs defaults to the static CRT; the runtime links the DLL one.
if(MSVC AND NOT CMAKE_MSVC_RUNTIME_LIBRARY)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
endif()

# Granite's other submodules (SDL, glslang, SPIRV-Tools...) are not part of what the library compiles.
ps2x_declare_git(parallel_gs https://github.com/Arntzen-Software/parallel-gs.git cc6184af7e0c03da603045ca371ffa5dae9b0655
    EXCLUDE_FROM_ALL SUBMODULES Granite Granite/third_party/volk Granite/third_party/khronos/vulkan-headers)
FetchContent_MakeAvailable(parallel_gs)

# The gs/ sources come from ps2xRuntime/src/lib/gs/parallel-gs instead: that pinned commit with
# Burnout's changes (marked "[Burnout]"; see the README there). Granite and the shaders stay fetched.
set(PS2X_PARALLEL_GS_DIR "${CMAKE_CURRENT_LIST_DIR}/../src/lib/gs/parallel-gs")
set_property(TARGET parallel-gs PROPERTY SOURCES
    "${PS2X_PARALLEL_GS_DIR}/gs_interface.cpp" "${PS2X_PARALLEL_GS_DIR}/gs_util.cpp"
    "${PS2X_PARALLEL_GS_DIR}/page_tracker.cpp" "${PS2X_PARALLEL_GS_DIR}/gs_renderer.cpp"
    "${PS2X_PARALLEL_GS_DIR}/texture_replacement.cpp" "${PS2X_PARALLEL_GS_DIR}/texture_contents.cpp")
set_property(TARGET parallel-gs PROPERTY CXX_STANDARD 20) # runtime/texture_pack.h; upstream asks for 14
target_include_directories(parallel-gs BEFORE PUBLIC "${PS2X_PARALLEL_GS_DIR}")
target_include_directories(parallel-gs PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../src/lib/gs/shaders" "${CMAKE_CURRENT_LIST_DIR}/../include")
if(MSVC)
    # Debug info in the PDB, so profiles name paraLLEl-GS code too.
    target_compile_options(parallel-gs PRIVATE $<$<CONFIG:Release>:/Z7>)
endif()

# The hardware renderer (src/lib/gs/hardware/README.md), for GPUs paraLLEl-GS is too much for. It
# shares Granite's Vulkan headers and volk, whose one function table is why one backend runs at a time.
find_package(Threads REQUIRED)
set(PS2X_HARDWARE_GS_DIR "${CMAKE_CURRENT_LIST_DIR}/../src/lib/gs/hardware")
add_library(gs-hardware STATIC
    "${PS2X_HARDWARE_GS_DIR}/gs.cpp" "${PS2X_HARDWARE_GS_DIR}/gs_memory.cpp"
    "${PS2X_HARDWARE_GS_DIR}/gpu.cpp" "${PS2X_HARDWARE_GS_DIR}/gpu_bridge.cpp"
    "${PS2X_HARDWARE_GS_DIR}/gs_renderer.cpp" "${PS2X_HARDWARE_GS_DIR}/threaded_renderer.cpp"
    "${PS2X_HARDWARE_GS_DIR}/vk_device.cpp")
target_include_directories(gs-hardware PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../include")
target_link_libraries(gs-hardware PRIVATE granite-volk granite-volk-headers Threads::Threads)
target_compile_features(gs-hardware PUBLIC cxx_std_20)
if(MSVC)
    target_compile_definitions(gs-hardware PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
    target_compile_options(gs-hardware PRIVATE /utf-8 $<$<CONFIG:Release>:/Z7>)
endif()

target_sources(ps2_runtime PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../src/lib/gs/gs_parallel_backend.cpp"
                                   "${CMAKE_CURRENT_LIST_DIR}/../src/lib/gs/gs_hardware_backend.cpp"
                                   "${CMAKE_CURRENT_LIST_DIR}/../src/lib/gs/gs_async_backend.cpp")
target_link_libraries(ps2_runtime PRIVATE parallel-gs gs-hardware)
target_compile_definitions(ps2_runtime PUBLIC PS2X_GS_PARALLEL=1)
install(FILES "${parallel_gs_SOURCE_DIR}/COPYING.LGPLv3" DESTINATION share/licenses/parallel-gs)
install(FILES "${PS2X_HARDWARE_GS_DIR}/LICENSE" DESTINATION share/licenses/ps2-port-engine)

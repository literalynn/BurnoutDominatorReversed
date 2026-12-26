# The game compiled by clang-cl, which tools/install.py downloads (tools/portable_toolchain.py): AVX2 in
# every library, as the runtime already has (ReleaseMode.cmake), link-time optimization, and a profile
# that tells the compiler which code runs most (data/README.md says how it is recorded).
# ps2xIOP and ps2xRuntime include it. The translator does not: its flags must stay the same with and
# without the game, or building the game would change the translator and start the translation again.
if(NOT BDR_BUILD_GAME OR NOT MSVC OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    return()
endif()

set(BDR_CLANG_PROFILE "${CMAKE_CURRENT_LIST_DIR}/../data/clang.profdata" CACHE STRING
    "Profile of the game for clang-cl; RECORD: build the game that records one; empty: none")
set(BDR_CLANG_OPTIONS /arch:AVX2)
if(BDR_CLANG_PROFILE STREQUAL "RECORD")
    list(APPEND BDR_CLANG_OPTIONS -fprofile-generate)
    get_filename_component(BDR_CLANG_BIN "${CMAKE_CXX_COMPILER}" DIRECTORY)
    file(GLOB BDR_CLANG_RUNTIME "${BDR_CLANG_BIN}/../lib/clang/*/lib/windows")
    add_link_options("/LIBPATH:${BDR_CLANG_RUNTIME}")
else()
    list(APPEND BDR_CLANG_OPTIONS -flto=thin)
    # An older Clang cannot read a newer one's profile.
    if(EXISTS "${BDR_CLANG_PROFILE}" AND NOT CMAKE_CXX_COMPILER_VERSION VERSION_LESS 22)
        # Code that changed since the recording is compiled without it, which is no reason for a warning.
        list(APPEND BDR_CLANG_OPTIONS "-fprofile-use=${BDR_CLANG_PROFILE}"
             -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date)
        # Another profile compiles everything again: the linker refuses a mix of two, and the build tool
        # sees only the command, where the path stays the same.
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${BDR_CLANG_PROFILE}")
        file(SHA256 "${BDR_CLANG_PROFILE}" BDR_CLANG_PROFILE_ID)
        list(APPEND BDR_CLANG_OPTIONS "-DBDR_CLANG_PROFILE_ID=${BDR_CLANG_PROFILE_ID}")
    endif()
endif()
# A static function is recorded under its file's name; the folder in front differs on every PC.
list(APPEND BDR_CLANG_OPTIONS "SHELL:-mllvm -static-func-strip-dirname-prefix=99")
foreach(BDR_OPTION IN LISTS BDR_CLANG_OPTIONS)
    add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:${BDR_OPTION}>")
endforeach()

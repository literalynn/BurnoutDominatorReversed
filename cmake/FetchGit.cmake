# ps2x_declare_git(<name> <repository> <tag or commit> [EXCLUDE_FROM_ALL] [SUBMODULES <path>...]):
# FetchContent_Declare for that one commit without its history. GIT_SHALLOW still fetches the tip of every
# branch and tag, and refuses a commit; paraLLEl-GS with its history and submodules alone was 1.4 GB, and
# all of it most of the time a build took to prepare. A submodule of a submodule is named by its whole path,
# after the submodule it is in.
if(NOT CMAKE_SCRIPT_MODE_FILE)
    include(FetchContent)
    function(ps2x_declare_git NAME REPOSITORY REF)
        cmake_parse_arguments(ARG "EXCLUDE_FROM_ALL" "" "SUBMODULES" ${ARGN})
        set(OPTIONS)
        if(ARG_EXCLUDE_FROM_ALL)
            set(OPTIONS EXCLUDE_FROM_ALL)
        endif()
        list(JOIN ARG_SUBMODULES "|" SUBMODULES)
        FetchContent_Declare(${NAME}
            DOWNLOAD_COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=<SOURCE_DIR>" "-DREPOSITORY=${REPOSITORY}"
                             "-DREF=${REF}" "-DSUBMODULES=${SUBMODULES}" -P "${CMAKE_CURRENT_FUNCTION_LIST_FILE}"
            ${OPTIONS})
    endfunction()
    return()
endif()

cmake_minimum_required(VERSION 3.21)
find_package(Git REQUIRED QUIET)
function(run_git)
    # A server that drops the connection gets two more tries.
    foreach(TRY RANGE 2)
        execute_process(COMMAND "${GIT_EXECUTABLE}" -c advice.detachedHead=false -c init.defaultBranch=main ${ARGN}
                        RESULT_VARIABLE RESULT)
        if(RESULT EQUAL 0)
            return()
        endif()
    endforeach()
    list(JOIN ARGN " " COMMAND)
    message(FATAL_ERROR "git ${COMMAND} failed (${RESULT})")
endfunction()

message(STATUS "${REPOSITORY} ${REF}")
file(REMOVE_RECURSE "${SOURCE_DIR}")
run_git(init --quiet "${SOURCE_DIR}")
run_git(-C "${SOURCE_DIR}" fetch --quiet --depth 1 "${REPOSITORY}" "${REF}")
run_git(-C "${SOURCE_DIR}" checkout --quiet FETCH_HEAD)
string(REPLACE "|" ";" SUBMODULES "${SUBMODULES}")
foreach(SUBMODULE ${SUBMODULES})
    set(PARENT "${SOURCE_DIR}")
    foreach(OUTER ${SUBMODULES})
        string(FIND "${SUBMODULE}" "${OUTER}/" POSITION)
        if(POSITION EQUAL 0)
            set(PARENT "${SOURCE_DIR}/${OUTER}")
        endif()
    endforeach()
    file(RELATIVE_PATH WITHIN "${PARENT}" "${SOURCE_DIR}/${SUBMODULE}")
    run_git(-C "${PARENT}" submodule --quiet update --init --depth 1 "${WITHIN}")
endforeach()

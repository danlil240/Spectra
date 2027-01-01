# Applies a patch to a fetched source: cmake -DPATCH=<file> -P PatchSource.cmake,
# run as the PATCH_COMMAND of FetchContent in the folder of the source.  A source
# that has the patch already is left alone: the step runs again when its command
# changes.
find_program(GIT_EXECUTABLE git REQUIRED)

# The repository is that of the source, also when a git hook started the build.
set(_git ${CMAKE_COMMAND} -E env --unset=GIT_DIR --unset=GIT_WORK_TREE
    ${GIT_EXECUTABLE} apply --ignore-whitespace)

execute_process(COMMAND ${_git} --check --reverse ${PATCH}
    RESULT_VARIABLE _missing OUTPUT_QUIET ERROR_QUIET)
if(NOT _missing)
    return()
endif()
execute_process(COMMAND ${_git} ${PATCH} RESULT_VARIABLE _failed)
if(_failed)
    message(FATAL_ERROR "Could not apply ${PATCH}")
endif()

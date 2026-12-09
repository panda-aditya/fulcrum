# Writes OUT with the git description of SRC. Run at build time (not
# configure time) so the benchmark always reports the commit it was built
# from; the file is only rewritten when the description changes.
execute_process(
    COMMAND git describe --always --dirty --abbrev=12
    WORKING_DIRECTORY "${SRC}"
    OUTPUT_VARIABLE GIT_DESC
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET)
if(NOT GIT_DESC)
    set(GIT_DESC "unknown")
endif()
file(WRITE "${OUT}.tmp" "#pragma once\n#define FULCRUM_GIT_DESC \"${GIT_DESC}\"\n")
execute_process(COMMAND ${CMAKE_COMMAND} -E copy_if_different "${OUT}.tmp" "${OUT}")
file(REMOVE "${OUT}.tmp")

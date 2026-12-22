# Writes version.h from src/version.h.in. Runs on every build (the target
# sosip_version), so the commit is right after a new commit too; the header is
# rewritten, and what includes it rebuilt, only when its text changes.
#   cmake -DSOURCE_DIR= -DOUTPUT= -DPROJECT_VERSION= [-DGIT=] -P version.cmake
set(SOSIP_COMMIT "unknown")
if(GIT)
    # An empty prefix: SOURCE_DIR is the top of its own repository, not an
    # unpacked source archive inside another one.
    execute_process(COMMAND "${GIT}" rev-parse --show-prefix WORKING_DIRECTORY "${SOURCE_DIR}"
        OUTPUT_VARIABLE prefix OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE prefix_result ERROR_QUIET)
    execute_process(COMMAND "${GIT}" rev-parse --short=7 HEAD WORKING_DIRECTORY "${SOURCE_DIR}"
        OUTPUT_VARIABLE hash OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE hash_result ERROR_QUIET)
    if(prefix_result EQUAL 0 AND "${prefix}" STREQUAL "" AND hash_result EQUAL 0)
        set(SOSIP_COMMIT "${hash}")
        execute_process(COMMAND "${GIT}" --no-optional-locks status --porcelain WORKING_DIRECTORY "${SOURCE_DIR}"
            OUTPUT_VARIABLE changes ERROR_QUIET)
        if(NOT "${changes}" STREQUAL "")
            string(APPEND SOSIP_COMMIT "-dirty")
        endif()
    endif()
endif()
string(REPLACE "." "," SOSIP_VERSION_NUMBERS "${PROJECT_VERSION}")
configure_file("${SOURCE_DIR}/src/version.h.in" "${OUTPUT}" @ONLY)

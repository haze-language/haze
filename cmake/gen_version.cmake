if(NOT DEFINED OUTPUT OR NOT DEFINED SOURCE_DIR OR NOT DEFINED HAZE_VERSION)
    message(FATAL_ERROR "OUTPUT, SOURCE_DIR, and HAZE_VERSION are required")
endif()

set(veins_hash "")

find_program(VN_EXECUTABLE NAMES vn)
if(VN_EXECUTABLE)
    execute_process(
        COMMAND "${VN_EXECUTABLE}" hash -short
        WORKING_DIRECTORY "${SOURCE_DIR}"
        OUTPUT_VARIABLE veins_hash
        ERROR_QUIET
        RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        set(veins_hash "")
    endif()
endif()

string(STRIP "${veins_hash}" veins_hash)

set(content "#ifndef HAZE_VERSION_H
#define HAZE_VERSION_H

#define HAZE_VERSION \"${HAZE_VERSION}\"
#define HAZE_VEINS_HASH \"${veins_hash}\"

#endif
")

if(EXISTS "${OUTPUT}")
    file(READ "${OUTPUT}" previous)
else()
    set(previous "")
endif()

if(NOT previous STREQUAL content)
    file(WRITE "${OUTPUT}" "${content}")
endif()

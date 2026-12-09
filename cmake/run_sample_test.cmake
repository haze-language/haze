if(NOT DEFINED HZ OR NOT DEFINED SOURCE OR NOT DEFINED OUTPUT OR NOT DEFINED EXPECT_FAIL)
    message(FATAL_ERROR "HZ, SOURCE, OUTPUT, and EXPECT_FAIL are required")
endif()

get_filename_component(output_dir "${OUTPUT}" DIRECTORY)
file(MAKE_DIRECTORY "${output_dir}")

set(command "${HZ}")
if(EXPECT_FAIL)
    list(APPEND command "-o:${OUTPUT}")
else()
    list(APPEND command run "-o:${OUTPUT}")
endif()
if(RELEASE)
    list(APPEND command -release)
endif()
if(STRICT)
    list(APPEND command -strict)
endif()

if(EXPECT_FAIL)
    execute_process(
        COMMAND ${command} "${SOURCE}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE output
        ERROR_VARIABLE error)
    if(result EQUAL 0)
        file(REMOVE "${OUTPUT}")
        message(FATAL_ERROR "expected ${SOURCE} to fail, but it compiled successfully")
    endif()
    if(EXISTS "${OUTPUT}")
        message(FATAL_ERROR "expected ${SOURCE} to fail without producing an executable")
    endif()
else()
    execute_process(
        COMMAND ${command} "${SOURCE}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE output
        ERROR_VARIABLE error)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "${SOURCE} failed with exit code ${result}\n${error}")
    endif()
endif()

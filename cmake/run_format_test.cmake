if(NOT DEFINED HZ OR NOT DEFINED SOURCE OR NOT DEFINED EXPECTED OR NOT DEFINED OUTPUT)
    message(FATAL_ERROR "HZ, SOURCE, EXPECTED, and OUTPUT are required")
endif()

execute_process(
    COMMAND "${HZ}" fmt "${SOURCE}"
    OUTPUT_FILE "${OUTPUT}"
    RESULT_VARIABLE result
    ERROR_VARIABLE error)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "haze fmt failed: ${error}")
endif()

file(READ "${OUTPUT}" formatted)
file(READ "${EXPECTED}" expected)

if(NOT formatted STREQUAL expected)
    message(FATAL_ERROR "formatted output does not match expected output")
endif()

set(stdin_output "${OUTPUT}.stdin")
execute_process(
    COMMAND "${HZ}" fmt -stdin
    INPUT_FILE "${SOURCE}"
    OUTPUT_FILE "${stdin_output}"
    RESULT_VARIABLE stdin_result
    ERROR_VARIABLE stdin_error)
if(NOT stdin_result EQUAL 0)
    message(FATAL_ERROR "haze fmt -stdin failed: ${stdin_error}")
endif()

file(READ "${stdin_output}" stdin_formatted)
if(NOT stdin_formatted STREQUAL expected)
    message(FATAL_ERROR "haze fmt -stdin output does not match expected output")
endif()

execute_process(
    COMMAND "${HZ}" fmt -fcheck -stdin
    INPUT_FILE "${SOURCE}"
    RESULT_VARIABLE stdin_check_unformatted)
if(stdin_check_unformatted EQUAL 0)
    message(FATAL_ERROR "haze fmt -fcheck -stdin accepted unformatted input")
endif()

execute_process(
    COMMAND "${HZ}" fmt -fcheck -stdin
    INPUT_FILE "${EXPECTED}"
    RESULT_VARIABLE stdin_check_formatted)
if(NOT stdin_check_formatted EQUAL 0)
    message(FATAL_ERROR "haze fmt -fcheck -stdin rejected formatted input")
endif()

execute_process(
    COMMAND "${HZ}" fmt -w -stdin
    INPUT_FILE "${SOURCE}"
    RESULT_VARIABLE stdin_write_result)
if(stdin_write_result EQUAL 0)
    message(FATAL_ERROR "haze fmt -w -stdin should fail")
endif()

execute_process(
    COMMAND "${HZ}" fmt -fcheck "${SOURCE}"
    RESULT_VARIABLE check_unformatted)
if(check_unformatted EQUAL 0)
    message(FATAL_ERROR "haze fmt -fcheck accepted an unformatted file")
endif()

execute_process(
    COMMAND "${HZ}" fmt -fcheck "${EXPECTED}"
    RESULT_VARIABLE check_formatted)
if(NOT check_formatted EQUAL 0)
    message(FATAL_ERROR "haze fmt -fcheck rejected an already formatted file")
endif()

set(copy_path "${OUTPUT}.write.hz")
configure_file("${SOURCE}" "${copy_path}" COPYONLY)
execute_process(
    COMMAND "${HZ}" fmt -w "${copy_path}"
    RESULT_VARIABLE write_result
    ERROR_VARIABLE write_error)
if(NOT write_result EQUAL 0)
    message(FATAL_ERROR "haze fmt -w failed: ${write_error}")
endif()

file(READ "${copy_path}" rewritten)
if(NOT rewritten STREQUAL expected)
    message(FATAL_ERROR "haze fmt -w did not write the expected output")
endif()

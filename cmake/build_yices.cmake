if(NOT SOURCE_DIR OR NOT MAKE OR NOT JOBS)
    message(FATAL_ERROR "build_yices.cmake requires SOURCE_DIR, MAKE and JOBS")
endif()

file(GLOB _yices_configs "${SOURCE_DIR}/configs/make.include.*")
set(_yices_newest "")
set(_yices_newest_time 0)
foreach(_config IN LISTS _yices_configs)
    if(_config MATCHES "\\.in$")
        continue()
    endif()
    file(TIMESTAMP "${_config}" _config_time "%s")
    if(_config_time GREATER _yices_newest_time)
        set(_yices_newest_time "${_config_time}")
        set(_yices_newest "${_config}")
    endif()
endforeach()

if(NOT _yices_newest)
    message(FATAL_ERROR
        "no configs/make.include.* found in ${SOURCE_DIR}; the configure step "
        "did not complete")
endif()

get_filename_component(_yices_name "${_yices_newest}" NAME)
string(REPLACE "make.include." "" _yices_arch "${_yices_name}")

set(_yices_posixos "")
foreach(_os darwin linux mingw cygwin freebsd netbsd sunos unix)
    if(_yices_arch MATCHES "${_os}")
        set(_yices_posixos "${_os}")
        break()
    endif()
endforeach()

set(_yices_make_args "ARCH=${_yices_arch}")
if(_yices_posixos)
    list(APPEND _yices_make_args "POSIXOS=${_yices_posixos}")
endif()

execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env "GPERF=true"
        "${MAKE}" "-j${JOBS}" ${_yices_make_args} lib
    WORKING_DIRECTORY "${SOURCE_DIR}"
    RESULT_VARIABLE _yices_result)
if(NOT _yices_result EQUAL 0)
    message(FATAL_ERROR "Yices build failed (${_yices_result})")
endif()

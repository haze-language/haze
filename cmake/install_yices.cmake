if(NOT SOURCE_DIR OR NOT INSTALL_DIR)
    message(FATAL_ERROR "install_yices.cmake requires SOURCE_DIR and INSTALL_DIR")
endif()

file(GLOB _yices_archives "${SOURCE_DIR}/build/*/lib/libyices.a")
list(LENGTH _yices_archives _yices_count)
if(NOT _yices_count EQUAL 1)
    message(FATAL_ERROR
        "expected exactly one Yices static library, found ${_yices_count} in ${SOURCE_DIR}/build")
endif()

file(MAKE_DIRECTORY "${INSTALL_DIR}/lib" "${INSTALL_DIR}/include")
file(COPY "${_yices_archives}" DESTINATION "${INSTALL_DIR}/lib")
file(COPY "${SOURCE_DIR}/src/include/" DESTINATION "${INSTALL_DIR}/include")

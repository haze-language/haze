if(NOT DEFINED SAMPLES_DIR)
    message(FATAL_ERROR "SAMPLES_DIR is required")
endif()

file(GLOB_RECURSE sample_sources LIST_DIRECTORIES false "${SAMPLES_DIR}/*.hz")

foreach(source IN LISTS sample_sources)
    get_filename_component(directory "${source}" DIRECTORY)
    get_filename_component(stem "${source}" NAME_WE)

    foreach(extension "" ".exe" ".o" ".s" ".ssa")
        set(candidate "${directory}/${stem}${extension}")
        if(EXISTS "${candidate}" AND NOT IS_DIRECTORY "${candidate}")
            file(REMOVE "${candidate}")
            message(STATUS "Removed ${candidate}")
        endif()
    endforeach()
endforeach()

set(BENCHMARKS_DIR "${SAMPLES_DIR}/../benchmarks")

file(GLOB_RECURSE benchmark_binaries LIST_DIRECTORIES false
    "${BENCHMARKS_DIR}/*")

foreach(candidate IN LISTS benchmark_binaries)
    get_filename_component(extension "${candidate}" EXT)

    if(extension STREQUAL "" OR extension STREQUAL ".exe")
        file(REMOVE "${candidate}")
        message(STATUS "Removed ${candidate}")
    endif()
endforeach()
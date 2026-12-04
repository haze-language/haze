if(NOT DEFINED BENCHMARKS_DIR)
    message(FATAL_ERROR "BENCHMARKS_DIR is required")
endif()

file(GLOB haze_sources "${BENCHMARKS_DIR}/*.hz")
set(failures 0)
set(comparisons 0)

foreach(haze_source IN LISTS haze_sources)
    get_filename_component(name "${haze_source}" NAME_WE)

    set(go_source "${BENCHMARKS_DIR}/${name}_go.go")
    set(result_file "${BENCHMARKS_DIR}/${name}.json")

    if(NOT EXISTS "${go_source}" OR NOT EXISTS "${result_file}")
        message(STATUS "Skipping ${name}: missing Go source or results")
        continue()
    endif()

    file(READ "${result_file}" json)

    string(JSON result_count ERROR_VARIABLE json_error
        LENGTH "${json}" results)

    if(json_error)
        message(WARNING "Invalid Hyperfine JSON: ${result_file}")
        continue()
    endif()

    set(haze_mean "")
    set(go_mean "")

    math(EXPR last_result "${result_count} - 1")

    foreach(index RANGE 0 ${last_result})
        string(JSON command GET "${json}" results ${index} command)
        string(JSON mean GET "${json}" results ${index} mean)

        if(command MATCHES "/${name}_go( |$)")
            set(go_mean "${mean}")
        elseif(command MATCHES "/${name}( |$)")
            set(haze_mean "${mean}")
        endif()
    endforeach()

    if(haze_mean STREQUAL "" OR go_mean STREQUAL "")
        message(WARNING "Missing Haze or Go result for ${name}")
        continue()
    endif()

    math(EXPR comparisons "${comparisons} + 1")

    # CMake's math(EXPR) is integer-only, so scale the JSON means (seconds)
    # to microseconds before comparing them.
    function(bench_to_micro out value)
        string(REGEX MATCH "^([0-9]+)\\.?([0-9]*)" match "${value}")
        set(whole "${CMAKE_MATCH_1}")
        if(whole STREQUAL "")
            set(whole "0")
        endif()
        set(frac "${CMAKE_MATCH_2}")
        string(APPEND frac "000000")
        string(SUBSTRING "${frac}" 0 6 frac)
        math(EXPR scaled "${whole} * 1000000 + ${frac}")
        set(${out} "${scaled}" PARENT_SCOPE)
    endfunction()

    bench_to_micro(haze_us "${haze_mean}")
    bench_to_micro(go_us "${go_mean}")

    if(haze_us LESS go_us)
        math(EXPR pct "${haze_us} * 100 / ${go_us}")
        message(STATUS
            "[PASS] ${name}: Haze takes ${pct}% of Go's execution time")
    else()
        math(EXPR failures "${failures} + 1")
        message(STATUS
            "[FAIL] ${name}: Haze ${haze_mean}s, Go ${go_mean}s")
    endif()
endforeach()

message(STATUS "")
message(STATUS "Benchmark summary: ${comparisons} comparisons, ${failures} failures")

if(comparisons EQUAL 0)
    message(FATAL_ERROR "No valid benchmark comparisons found")
endif()

if(failures GREATER 0)
    message(FATAL_ERROR "Haze was slower than Go in ${failures} benchmark(s)")
endif()

message(STATUS "Haze is faster than Go in every benchmark!")

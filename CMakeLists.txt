cmake_minimum_required(VERSION 3.20)
project(haze VERSION 0.0.4 LANGUAGES C CXX)

option(HAZE_STATIC "Link the haze executable statically" ON)

# Performance-sensitive runtime and code generator: default to an optimized
# build when we did not ask for a specific configuration.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# UQBE is pinned to a commit and archive checksum so builds do not depend on a
# sibling checkout or on the system curl/tar tools.
set(UQBE_REV "0ab6b8feca8b84bb081eeafdfe51c270f73032d0" CACHE STRING "UQBE revision")
set(UQBE_SHA256 "b02a2ac75cbc106447f81e781d6765de4d7d2da1d66507c81437acfbd917fcf2"
    CACHE STRING "UQBE archive SHA-256")
set(UQBE_DIR "" CACHE PATH "Existing UQBE source directory")

if(NOT UQBE_DIR AND DEFINED ENV{UQBE_DIR})
    set(UQBE_DIR "$ENV{UQBE_DIR}")
endif()

if(UQBE_DIR)
    if(NOT EXISTS "${UQBE_DIR}/libqbe.h")
        message(FATAL_ERROR "UQBE_DIR does not contain libqbe.h: ${UQBE_DIR}")
    endif()
else()
    set(UQBE_PARENT "${CMAKE_BINARY_DIR}/_deps")
    set(UQBE_ARCHIVE "${UQBE_PARENT}/uqbe-${UQBE_REV}.tar.gz")
    set(UQBE_DIR "${UQBE_PARENT}/uqbe-${UQBE_REV}")
    if(NOT EXISTS "${UQBE_DIR}/libqbe.h")
        set(_uqbe_hash "")
        if(EXISTS "${UQBE_ARCHIVE}")
            file(SHA256 "${UQBE_ARCHIVE}" _uqbe_hash)
        endif()
        if(NOT _uqbe_hash STREQUAL "${UQBE_SHA256}")
            file(MAKE_DIRECTORY "${UQBE_PARENT}")
            file(DOWNLOAD
                "https://github.com/navid-m/uqbe/archive/${UQBE_REV}.tar.gz"
                "${UQBE_ARCHIVE}"
                EXPECTED_HASH "SHA256=${UQBE_SHA256}"
                TLS_VERIFY ON
                TIMEOUT 120
                STATUS _uqbe_status)
            list(GET _uqbe_status 0 _uqbe_code)
            if(NOT _uqbe_code EQUAL 0)
                list(GET _uqbe_status 1 _uqbe_error)
                file(REMOVE "${UQBE_ARCHIVE}")
                message(FATAL_ERROR "failed to download UQBE: ${_uqbe_error}")
            endif()
        endif()
        file(ARCHIVE_EXTRACT INPUT "${UQBE_ARCHIVE}" DESTINATION "${UQBE_PARENT}")
        if(NOT EXISTS "${UQBE_DIR}/libqbe.h")
            message(FATAL_ERROR "UQBE archive did not contain libqbe.h")
        endif()
    endif()
endif()

# Yices 2 is the SMT backend used by the contract verifier. The official
# source release includes configure and the generated parser tables, so gperf
# and autoconf are not required on the build host. Yices itself needs GMP,
# which is either found on the system or built from source below, so the
# source path also works for cross builds (MinGW targets, aarch64 Linux).
set(YICES_VERSION "2.8.0" CACHE STRING "Yices release")
set(YICES_URL
    "https://github.com/SRI-CSL/yices2/releases/download/yices-${YICES_VERSION}/yices-${YICES_VERSION}-src.tar.gz"
    CACHE STRING "Yices source archive URL")
set(YICES_SHA256
    "6cd12c21e684744c890ea071b070ad40f4ae9286621cbffc9633b6c75281033e"
    CACHE STRING "Yices source archive SHA-256")
set(YICES_ROOT "" CACHE PATH "Existing Yices installation prefix")

set(GMP_VERSION "6.3.0" CACHE STRING "GMP release")
set(GMP_URL
    "https://ftp.gnu.org/gnu/gmp/gmp-${GMP_VERSION}.tar.xz"
    "https://gmplib.org/download/gmp/gmp-${GMP_VERSION}.tar.xz"
    CACHE STRING "GMP source archive URL")
set(GMP_SHA256
    "a3c2b80201b89e68616f4ad30bc66aee4927c3ce50e33929ca819d5c43538898"
    CACHE STRING "GMP source archive SHA-256")
set(GMP_ROOT "" CACHE PATH "Existing GMP installation prefix")

function(haze_gmp_static_library library out)
    set(result "")
    if(library)
        if(library MATCHES "\\.a$")
            set(result "${library}")
        else()
            string(REGEX REPLACE "\\.(so|dylib)(\\..*)?$" ".a" candidate "${library}")
            if(EXISTS "${candidate}")
                set(result "${candidate}")
            endif()
        endif()
    endif()
    set(${out} "${result}" PARENT_SCOPE)
endfunction()

# Yices and GMP are autotools projects: their configure scripts need the
# target triple to cross-compile. Prefer an explicit target, then fall back to
# the compiler name (x86_64-w64-mingw32-clang, aarch64-linux-gnu-gcc, ...).
set(HAZE_TARGET_TRIPLE "")
if(CMAKE_CROSSCOMPILING)
    if(CMAKE_C_COMPILER_TARGET)
        set(HAZE_TARGET_TRIPLE "${CMAKE_C_COMPILER_TARGET}")
    elseif(CMAKE_C_COMPILER)
        get_filename_component(_haze_cc "${CMAKE_C_COMPILER}" NAME)
        string(REGEX REPLACE "-[0-9.]+$" "" _haze_cc "${_haze_cc}")
        string(REGEX REPLACE "-(clang|gcc)(\\+\\+)?$" "" _haze_cc "${_haze_cc}")
        if(_haze_cc MATCHES "^(i[3-6]86|x86_64|aarch64|arm|arm64|riscv64|powerpc64le|s390x)(-|$)")
            set(HAZE_TARGET_TRIPLE "${_haze_cc}")
        endif()
    endif()
endif()

if(YICES_ROOT)
    find_library(YICES_LIBRARY NAMES yices
        PATHS "${YICES_ROOT}/lib" "${YICES_ROOT}/lib64" NO_DEFAULT_PATH)
    find_path(YICES_INCLUDE_DIR yices.h
        PATHS "${YICES_ROOT}/include" NO_DEFAULT_PATH)
    if(NOT YICES_LIBRARY OR NOT YICES_INCLUDE_DIR)
        message(FATAL_ERROR
            "YICES_ROOT does not contain libyices and yices.h: ${YICES_ROOT}")
    endif()
    add_library(yices STATIC IMPORTED GLOBAL)
    set_target_properties(yices PROPERTIES
        IMPORTED_LOCATION "${YICES_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${YICES_INCLUDE_DIR}")
    if(WIN32 AND YICES_LIBRARY MATCHES "\\.a$"
            AND NOT YICES_LIBRARY MATCHES "\\.dll\\.a$")
        set_property(TARGET yices APPEND PROPERTY
            INTERFACE_COMPILE_DEFINITIONS NOYICES_DLL)
    endif()
    if(GMP_ROOT)
        find_library(GMP_LIBRARY NAMES gmp
            PATHS "${GMP_ROOT}/lib" "${GMP_ROOT}/lib64" NO_DEFAULT_PATH)
    else()
        find_library(GMP_LIBRARY NAMES gmp
            PATHS "${YICES_ROOT}/lib" "${YICES_ROOT}/lib64" NO_DEFAULT_PATH)
        if(NOT GMP_LIBRARY)
            find_library(GMP_LIBRARY NAMES gmp)
        endif()
    endif()
elseif(MSVC OR CMAKE_C_SIMULATE_ID STREQUAL "MSVC")
    message(FATAL_ERROR
        "Yices is built from source with its POSIX configure script, which "
        "cannot drive MSVC. Set YICES_ROOT to a Yices prefix built for this "
        "toolchain and reconfigure.")
else()
    find_program(HAZE_SH NAMES sh)
    if(NOT HAZE_SH)
        message(FATAL_ERROR
            "Building Yices from source requires a POSIX shell (sh). Install "
            "one (MSYS2, Cygwin, Git Bash) or set YICES_ROOT to an existing "
            "Yices prefix.")
    endif()
    find_program(HAZE_GNU_MAKE NAMES gmake make REQUIRED)

    include(ExternalProject)
    include(ProcessorCount)
    ProcessorCount(HAZE_YICES_JOBS)
    if(HAZE_YICES_JOBS EQUAL 0)
        set(HAZE_YICES_JOBS 1)
    endif()

    unset(_haze_gmp_include CACHE)
    unset(_haze_gmp_library CACHE)
    if(GMP_ROOT)
        find_path(_haze_gmp_include NAMES gmp.h
            PATHS "${GMP_ROOT}/include" NO_DEFAULT_PATH)
        find_library(_haze_gmp_library NAMES gmp
            PATHS "${GMP_ROOT}/lib" "${GMP_ROOT}/lib64" NO_DEFAULT_PATH)
        if(NOT _haze_gmp_include OR NOT _haze_gmp_library)
            message(FATAL_ERROR
                "GMP_ROOT does not contain gmp.h and libgmp: ${GMP_ROOT}")
        endif()
    elseif(NOT CMAKE_CROSSCOMPILING)
        find_path(_haze_gmp_include NAMES gmp.h)
        find_library(_haze_gmp_library NAMES gmp)
    endif()

    if(_haze_gmp_library)
        set(GMP_INCLUDE_DIR "${_haze_gmp_include}")
        set(GMP_LIBRARY "${_haze_gmp_library}")
        get_filename_component(GMP_LIBRARY_DIR "${GMP_LIBRARY}" DIRECTORY)
        haze_gmp_static_library("${GMP_LIBRARY}" GMP_STATIC_LIBRARY)
    else()
        find_program(HAZE_M4 NAMES m4)
        if(NOT HAZE_M4)
            message(FATAL_ERROR
                "Building the GMP dependency requires m4. Install m4 (or a "
                "GMP development package, or set GMP_ROOT) and reconfigure.")
        endif()

        set(GMP_PREFIX "${CMAKE_BINARY_DIR}/_deps/gmp-install")
        file(MAKE_DIRECTORY "${GMP_PREFIX}/lib" "${GMP_PREFIX}/include")

        set(GMP_CONFIGURE_ENV "${CMAKE_COMMAND}" -E env)
        if(CMAKE_C_COMPILER)
            list(APPEND GMP_CONFIGURE_ENV "CC=${CMAKE_C_COMPILER}")
        endif()
        if(CMAKE_AR)
            list(APPEND GMP_CONFIGURE_ENV "AR=${CMAKE_AR}")
        endif()
        if(CMAKE_RANLIB)
            list(APPEND GMP_CONFIGURE_ENV "RANLIB=${CMAKE_RANLIB}")
        endif()
        if(CMAKE_STRIP)
            list(APPEND GMP_CONFIGURE_ENV "STRIP=${CMAKE_STRIP}")
        endif()
        if(CMAKE_LINKER)
            list(APPEND GMP_CONFIGURE_ENV "LD=${CMAKE_LINKER}")
        endif()

        set(GMP_CONFIGURE_ARGS
            "--prefix=${GMP_PREFIX}"
            "--enable-static"
            "--disable-shared"
            "--with-pic")
        if(HAZE_TARGET_TRIPLE)
            # Generic C keeps the dependency build independent of the host's
            # assembler when cross-compiling.
            list(APPEND GMP_CONFIGURE_ARGS
                "--host=${HAZE_TARGET_TRIPLE}"
                "--disable-assembly")
        endif()

        ExternalProject_Add(haze-gmp
            URL ${GMP_URL}
            URL_HASH "SHA256=${GMP_SHA256}"
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE
            DOWNLOAD_DIR "${CMAKE_BINARY_DIR}/_deps"
            DOWNLOAD_NAME "gmp-${GMP_VERSION}.tar.xz"
            SOURCE_DIR "${CMAKE_BINARY_DIR}/_deps/gmp-src"
            BUILD_BYPRODUCTS "${GMP_PREFIX}/lib/libgmp.a"
            CONFIGURE_COMMAND ${GMP_CONFIGURE_ENV}
                "${HAZE_SH}" ./configure ${GMP_CONFIGURE_ARGS}
            BUILD_COMMAND "${HAZE_GNU_MAKE}" -j${HAZE_YICES_JOBS}
            INSTALL_COMMAND "${HAZE_GNU_MAKE}" install
            BUILD_IN_SOURCE TRUE
            UPDATE_COMMAND ""
            LOG_DOWNLOAD ON
            LOG_CONFIGURE ON
            LOG_BUILD ON
            LOG_INSTALL ON)

        set(GMP_INCLUDE_DIR "${GMP_PREFIX}/include")
        set(GMP_LIBRARY_DIR "${GMP_PREFIX}/lib")
        set(GMP_LIBRARY "${GMP_PREFIX}/lib/libgmp.a")
        set(GMP_STATIC_LIBRARY "${GMP_LIBRARY}")
        set(HAZE_GMP_DEPENDS haze-gmp)
    endif()

    set(YICES_PREFIX "${CMAKE_BINARY_DIR}/_deps/yices-install")
    set(YICES_SOURCE_DIR "${CMAKE_BINARY_DIR}/_deps/yices-src")
    file(MAKE_DIRECTORY "${YICES_PREFIX}/lib" "${YICES_PREFIX}/include")

    set(YICES_CONFIGURE_ENV
        "${CMAKE_COMMAND}" -E env
        "GPERF=true"
        "CPPFLAGS=-I${GMP_INCLUDE_DIR}"
        "LDFLAGS=-L${GMP_LIBRARY_DIR}")
    if(HAZE_TARGET_TRIPLE)
        if(CMAKE_C_COMPILER)
            list(APPEND YICES_CONFIGURE_ENV "CC=${CMAKE_C_COMPILER}")
        endif()
        if(CMAKE_AR)
            list(APPEND YICES_CONFIGURE_ENV "AR=${CMAKE_AR}")
        endif()
        if(CMAKE_RANLIB)
            list(APPEND YICES_CONFIGURE_ENV "RANLIB=${CMAKE_RANLIB}")
        endif()
        if(CMAKE_STRIP)
            list(APPEND YICES_CONFIGURE_ENV "STRIP=${CMAKE_STRIP}")
        endif()
        if(CMAKE_LINKER)
            list(APPEND YICES_CONFIGURE_ENV "LD=${CMAKE_LINKER}")
        endif()
    endif()

    set(YICES_CONFIGURE_ARGS
        "--prefix=${YICES_PREFIX}"
        "--with-static-gmp-include-dir=${GMP_INCLUDE_DIR}")
    if(GMP_STATIC_LIBRARY)
        list(APPEND YICES_CONFIGURE_ARGS
            "--with-static-gmp=${GMP_STATIC_LIBRARY}"
            "--with-pic-gmp=${GMP_STATIC_LIBRARY}"
            "--with-pic-gmp-include-dir=${GMP_INCLUDE_DIR}")
    endif()
    if(HAZE_TARGET_TRIPLE)
        list(APPEND YICES_CONFIGURE_ARGS "--host=${HAZE_TARGET_TRIPLE}")
    endif()

    ExternalProject_Add(haze-yices
        URL "${YICES_URL}"
        URL_HASH "SHA256=${YICES_SHA256}"
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        DOWNLOAD_DIR "${CMAKE_BINARY_DIR}/_deps"
        DOWNLOAD_NAME "yices-${YICES_VERSION}-src.tar.gz"
        SOURCE_DIR "${YICES_SOURCE_DIR}"
        BUILD_BYPRODUCTS "${YICES_PREFIX}/lib/libyices.a"
        PATCH_COMMAND "${CMAKE_COMMAND}" -E touch
            "${YICES_SOURCE_DIR}/src/frontend/yices/yices_hash_keywords.h"
            "${YICES_SOURCE_DIR}/src/frontend/smt1/smt_hash_keywords.h"
            "${YICES_SOURCE_DIR}/src/frontend/smt2/smt2_hash_tokens.h"
            "${YICES_SOURCE_DIR}/src/frontend/smt2/smt2_hash_keywords.h"
            "${YICES_SOURCE_DIR}/src/frontend/smt2/smt2_hash_symbols.h"
        CONFIGURE_COMMAND ${YICES_CONFIGURE_ENV}
            "${HAZE_SH}" ./configure ${YICES_CONFIGURE_ARGS}
        BUILD_COMMAND "${CMAKE_COMMAND}"
            "-DSOURCE_DIR=${YICES_SOURCE_DIR}"
            "-DMAKE=${HAZE_GNU_MAKE}"
            "-DJOBS=${HAZE_YICES_JOBS}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_yices.cmake"
        INSTALL_COMMAND "${CMAKE_COMMAND}"
            "-DSOURCE_DIR=${YICES_SOURCE_DIR}"
            "-DINSTALL_DIR=${YICES_PREFIX}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/install_yices.cmake"
        DEPENDS ${HAZE_GMP_DEPENDS}
        BUILD_IN_SOURCE TRUE
        UPDATE_COMMAND ""
        LOG_DOWNLOAD ON
        LOG_CONFIGURE ON
        LOG_BUILD ON
        LOG_INSTALL ON)

    add_library(yices STATIC IMPORTED GLOBAL)
    set_target_properties(yices PROPERTIES
        IMPORTED_LOCATION "${YICES_PREFIX}/lib/libyices.a"
        INTERFACE_INCLUDE_DIRECTORIES "${YICES_PREFIX}/include")
    if(WIN32)
        set_property(TARGET yices APPEND PROPERTY
            INTERFACE_COMPILE_DEFINITIONS NOYICES_DLL)
    endif()
    set(HAZE_YICES_DEPENDS haze-yices)
endif()

set(UQBE_SOURCE_NAMES
    libqbe.c abi.c alias.c cfg.c copy.c emit.c fold.c gcm.c getopt.c gvn.c
    ifopt.c live.c load.c mem.c parse.c rega.c simpl.c spill.c ssa.c util.c
    amd64/targ.c amd64/sysv.c amd64/isel.c amd64/emit.c amd64/winabi.c
    arm64/targ.c arm64/abi.c arm64/isel.c arm64/emit.c
    rv64/targ.c rv64/abi.c rv64/isel.c rv64/emit.c)

set(UQBE_SOURCES)
foreach(source IN LISTS UQBE_SOURCE_NAMES)
    list(APPEND UQBE_SOURCES "${UQBE_DIR}/${source}")
endforeach()

add_library(hazert STATIC runtime/hazert.cpp runtime/hazert_prof.cpp)
target_include_directories(hazert PUBLIC runtime)
if(MSVC)
    target_compile_options(hazert PRIVATE /EHs-c- /GR-)
else()
    target_compile_options(hazert PRIVATE -fno-exceptions -fno-rtti)
endif()

set(EMBEDDED_RUNTIME "${CMAKE_CURRENT_BINARY_DIR}/embedded_runtime.cpp")
add_custom_command(
    OUTPUT "${EMBEDDED_RUNTIME}"
    COMMAND "${CMAKE_COMMAND}"
        "-DINPUT=$<TARGET_FILE:hazert>"
        "-DOUTPUT=${EMBEDDED_RUNTIME}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_runtime.cmake"
    DEPENDS hazert "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_runtime.cmake"
    COMMENT "Embedding libhazert.a into haze"
    VERBATIM)

set(EMBEDDED_HLR "${CMAKE_CURRENT_BINARY_DIR}/embedded_hlr.cpp")
set(HLR_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/docs/ref/HAZE_LANGUAGE_REFERENCE.adoc")
add_custom_command(
    OUTPUT "${EMBEDDED_HLR}"
    COMMAND "${CMAKE_COMMAND}"
        "-DINPUT=${HLR_SOURCE}"
        "-DOUTPUT=${EMBEDDED_HLR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_text.cmake"
    DEPENDS "${HLR_SOURCE}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_text.cmake"
    COMMENT "Embedding HAZE_LANGUAGE_REFERENCE.adoc into haze"
    VERBATIM)

set(HAZE_VERSION_HEADER "${CMAKE_CURRENT_BINARY_DIR}/haze_version.h")

add_custom_target(haze-version
    COMMAND "${CMAKE_COMMAND}"
        "-DOUTPUT=${HAZE_VERSION_HEADER}"
        "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DHAZE_VERSION=${PROJECT_VERSION}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/gen_version.cmake"
    BYPRODUCTS "${HAZE_VERSION_HEADER}"
    COMMENT "Generating version header"
    VERBATIM)

add_library(qbe STATIC ${UQBE_SOURCES})
target_include_directories(qbe PUBLIC
    "${UQBE_DIR}"
    "${UQBE_DIR}/amd64"
    "${UQBE_DIR}/arm64"
    "${UQBE_DIR}/rv64")

add_executable(haze
    src/ast.cpp
    src/cfg.cpp
    src/codegen.cpp
    src/diagnostic.cpp
    src/docgen.cpp
    src/driver.cpp
    src/eval.cpp
    src/formatter.cpp
    src/install.cpp
    src/lexer.cpp
    src/lsp.cpp
    src/module.cpp
    src/parser.cpp
    src/project.cpp
    src/sema.cpp
    src/smt.cpp
    src/types.cpp
    src/verify.cpp
    ${EMBEDDED_RUNTIME}
    ${EMBEDDED_HLR})
add_dependencies(haze haze-version)
if(HAZE_YICES_DEPENDS)
    add_dependencies(haze ${HAZE_YICES_DEPENDS})
endif()
target_compile_definitions(haze PRIVATE "HAZE_UQBE_REV=\"${UQBE_REV}\"")
add_custom_target(haze-hazelib ALL
    COMMAND "${CMAKE_COMMAND}" -E remove_directory
        "${CMAKE_CURRENT_BINARY_DIR}/hazelib"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/hazelib"
        "${CMAKE_CURRENT_BINARY_DIR}/hazelib"
    COMMENT "Copying hazelib next to haze")
add_dependencies(haze haze-hazelib)
target_include_directories(haze PRIVATE
    src
    "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(haze PRIVATE hazert qbe yices)
set(HAZE_GMP_LIBRARY "${GMP_LIBRARY}")
if(HAZE_STATIC AND HAZE_GMP_LIBRARY MATCHES "\\.dll\\.a$")
    string(REGEX REPLACE "\\.dll\\.a$" ".a" HAZE_GMP_STATIC "${HAZE_GMP_LIBRARY}")
    if(EXISTS "${HAZE_GMP_STATIC}")
        set(HAZE_GMP_LIBRARY "${HAZE_GMP_STATIC}")
    endif()
endif()
if(HAZE_STATIC AND HAZE_GMP_LIBRARY MATCHES "\\.(so|dylib)")
    string(REGEX REPLACE "\\.(so|dylib).*$" ".a" HAZE_GMP_STATIC "${HAZE_GMP_LIBRARY}")
    if(EXISTS "${HAZE_GMP_STATIC}")
        set(HAZE_GMP_LIBRARY "${HAZE_GMP_STATIC}")
    else()
        message(FATAL_ERROR
            "HAZE_STATIC requires a static GMP library, but only found "
            "${HAZE_GMP_LIBRARY}")
    endif()
endif()
if(HAZE_GMP_LIBRARY)
    target_link_libraries(haze PRIVATE "${HAZE_GMP_LIBRARY}")
endif()
if(UNIX)
    target_link_libraries(haze PRIVATE m)
endif()
if(WIN32)
    target_link_libraries(haze PRIVATE advapi32 user32)
endif()
if(HAZE_STATIC)
    if(MSVC)
        set_property(TARGET haze PROPERTY MSVC_RUNTIME_LIBRARY
            "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    elseif(APPLE)
        message(WARNING "HAZE_STATIC is not supported on macOS; linking dynamically")
    else()
        target_link_options(haze PRIVATE -static)
    endif()
endif()

find_package(Threads REQUIRED)
target_link_libraries(haze PRIVATE Threads::Threads)
add_executable(hazert_test tests/runtime_test.cpp)
target_link_libraries(hazert_test PRIVATE hazert Threads::Threads)

add_custom_target(clean-samples
    COMMAND "${CMAKE_COMMAND}"
        "-DSAMPLES_DIR=${CMAKE_CURRENT_SOURCE_DIR}/samples"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/clean_samples.cmake"
    COMMENT "Removing generated sample binaries"
    VERBATIM)

add_custom_target(check-benchmarks
    COMMAND "${CMAKE_COMMAND}"
        "-DBENCHMARKS_DIR=${CMAKE_CURRENT_SOURCE_DIR}/benchmarks"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/benchmarks.cmake"
    COMMENT "Checking Haze vs Go benchmark results"
    VERBATIM)

# Benchmarks use the installed `haze` by default, matching what users run.
# The in-tree compiler is only a fallback when no system installation exists.
find_program(HAZE_BENCHMARK_EXECUTABLE NAMES haze)
if(NOT HAZE_BENCHMARK_EXECUTABLE)
    set(HAZE_BENCHMARK_EXECUTABLE "$<TARGET_FILE:haze>")
endif()

set(HAZE_BENCHMARK_REPORT_SCRIPT
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/benchmarks_report.cmake")

add_custom_target(benchmarks-report
    COMMAND "${CMAKE_COMMAND}"
        "-DHAZE_BIN=${HAZE_BENCHMARK_EXECUTABLE}"
        "-DBENCHMARKS_DIR=${CMAKE_CURRENT_SOURCE_DIR}/benchmarks"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/report"
        "-DBUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}/benchmarks"
        -P "${HAZE_BENCHMARK_REPORT_SCRIPT}"
    COMMENT "Running benchmarks and writing benchmarks/report/BENCHES.md"
    VERBATIM)

enable_testing()

function(add_haze_sample_test source)
    file(RELATIVE_PATH relative "${CMAKE_CURRENT_SOURCE_DIR}/samples" "${source}")
    string(REPLACE "/" "_" test_name "${relative}")

    if(relative MATCHES "_error\\.hz$")
        set(expect_fail TRUE)
    else()
        set(expect_fail FALSE)
    endif()

    foreach(mode debug release)
        set(release FALSE)
        if(mode STREQUAL "release")
            set(release TRUE)
        endif()
        set(output "${CMAKE_CURRENT_BINARY_DIR}/sample-tests/${test_name}_${mode}")
        if(WIN32)
            string(APPEND output ".exe")
        endif()
        add_test(
            NAME "${test_name}_${mode}"
            COMMAND "${CMAKE_COMMAND}"
                "-DHZ=$<TARGET_FILE:haze>"
                "-DSOURCE=${source}"
                "-DOUTPUT=${output}"
                "-DEXPECT_FAIL=${expect_fail}"
                "-DRELEASE=${release}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_sample_test.cmake")
    endforeach()
endfunction()

file(GLOB baseline_samples CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline/*.hz")
file(GLOB baseline_21_samples CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_2.1/*.hz")
file(GLOB baseline_22_samples CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_2.2/*.hz")
file(GLOB baseline_23_samples CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_2.3/*.hz")
file(GLOB baseline_24_samples CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_2.4/*.hz")
file(GLOB baseline_25_samples CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_2.5/*.hz")
file(GLOB baseline_26_samples CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_2.6/*.hz")
file(GLOB baseline_27_samples CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_2.7/*.hz")
file(GLOB baseline_28_samples CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_2.8/*.hz")
file(GLOB baseline_29_samples CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_2.9/*.hz")
file(GLOB baseline_3_language_samples CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_3/runes*.hz"
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_3/cfg*.hz"
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_3/extern*.hz")
file(GLOB baseline_31_samples CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_3.1/*.hz")
file(GLOB baseline_32_samples CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_3.2/*.hz")
file(GLOB baseline_33_samples CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_3.3/*.hz")
file(GLOB baseline_34_samples CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_3.4/*.hz")
file(GLOB baseline_35_samples CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_3.5/*.hz")
file(GLOB baseline_36_samples CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_3.6/*.hz")
file(GLOB baseline_37_samples CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_3.7/*.hz")
file(GLOB baseline_38_samples CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_3.8/*.hz")
file(GLOB baseline_39_samples CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_3.9/*.hz")
file(GLOB baseline_5_samples CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_5/*.hz")
file(GLOB baseline_51_samples CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_5.1/*.hz")
file(GLOB baseline_52_samples CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_5.2/*.hz")
file(GLOB baseline_53_samples CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_5.3/*.hz")
file(GLOB baseline_54_samples CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_5.4/*.hz")
list(SORT baseline_samples)
list(SORT baseline_21_samples)
list(SORT baseline_22_samples)
list(SORT baseline_23_samples)
list(SORT baseline_24_samples)
list(SORT baseline_25_samples)
list(SORT baseline_26_samples)
list(SORT baseline_27_samples)
list(SORT baseline_28_samples)
list(SORT baseline_29_samples)
list(SORT baseline_3_language_samples)
list(SORT baseline_31_samples)
list(SORT baseline_32_samples)
list(SORT baseline_33_samples)
list(SORT baseline_34_samples)
list(SORT baseline_35_samples)
list(SORT baseline_36_samples)
list(SORT baseline_37_samples)
list(SORT baseline_38_samples)
list(SORT baseline_39_samples)
list(SORT baseline_5_samples)
list(SORT baseline_51_samples)
list(SORT baseline_52_samples)
list(SORT baseline_53_samples)
list(SORT baseline_54_samples)

# api.hz starts a blocking HTTP server, so it is compiled but not run
# automatically.
list(REMOVE_ITEM baseline_53_samples
    "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_5.3/api.hz")

foreach(source IN LISTS baseline_samples baseline_21_samples baseline_22_samples
        baseline_23_samples baseline_24_samples baseline_25_samples baseline_26_samples
        baseline_27_samples baseline_28_samples baseline_29_samples
        baseline_3_language_samples baseline_31_samples baseline_32_samples
        baseline_33_samples baseline_34_samples baseline_35_samples baseline_36_samples
        baseline_37_samples baseline_38_samples baseline_39_samples baseline_5_samples
        baseline_51_samples baseline_52_samples baseline_53_samples baseline_54_samples)
    add_haze_sample_test("${source}")
endforeach()
add_haze_sample_test("${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_2/main.hz")

# The 5.4 samples are prover regression tests: every file must pass
# `check`, and `_error` files must be rejected.
foreach(source IN LISTS baseline_54_samples)
    file(RELATIVE_PATH relative "${CMAKE_CURRENT_SOURCE_DIR}/samples" "${source}")
    string(REPLACE "/" "_" prover_test "${relative}")
    add_test(
        NAME "${prover_test}_prover"
        COMMAND $<TARGET_FILE:haze> check "${source}")
    if(relative MATCHES "_error\\.hz$")
        set_tests_properties("${prover_test}_prover" PROPERTIES WILL_FAIL TRUE)
    endif()
endforeach()

add_test(
    NAME baseline_5.4_dead_branch_elimination.hz_il
    COMMAND $<TARGET_FILE:haze> uqbe
        "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_5.4/dead_branch_elimination.hz"
        "-o:-")
set_tests_properties(baseline_5.4_dead_branch_elimination.hz_il PROPERTIES
    FAIL_REGULAR_EXPRESSION "dead_branch_marker")

add_test(
    NAME contract_strict_unproven
    COMMAND "${CMAKE_COMMAND}"
        "-DHZ=$<TARGET_FILE:haze>"
        "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/contract_strict_unproven.hz"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/sample-tests/contract_strict_unproven"
        "-DEXPECT_FAIL=TRUE"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_sample_test.cmake")

add_test(
    NAME smt_contracts
    COMMAND $<TARGET_FILE:haze> check
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/smt_contracts.hz")

add_test(
    NAME smt_refuted
    COMMAND "${CMAKE_COMMAND}"
        "-DHZ=$<TARGET_FILE:haze>"
        "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/smt_refuted.hz"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/sample-tests/smt_refuted"
        "-DEXPECT_FAIL=TRUE"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_sample_test.cmake")

add_test(
    NAME baseline_5.3_api.hz_compile
    COMMAND $<TARGET_FILE:haze>
        "-o:${CMAKE_CURRENT_BINARY_DIR}/sample-tests/baseline_5.3_api.hz_compile"
        "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_5.3/api.hz")

add_test(
    NAME defer_semantics
    COMMAND $<TARGET_FILE:haze> test
        "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_3.5/defer_semantics.hz")

add_test(
    NAME string_append_semantics
    COMMAND $<TARGET_FILE:haze> test
        "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_3.9/string_append.hz")

add_test(
    NAME traits_semantics
    COMMAND $<TARGET_FILE:haze> test
        "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_3.6/traits_semantics.hz")

add_test(
    NAME traits_advanced_semantics
    COMMAND $<TARGET_FILE:haze> test
        "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_3.6/traits_advanced_semantics.hz")

add_test(
    NAME reserve_resize_semantics
    COMMAND $<TARGET_FILE:haze> test
        "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_3.8/reserve_resize.hz")

add_test(
    NAME reserve_resize_edges
    COMMAND $<TARGET_FILE:haze> test
        "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_3.8/reserve_resize_edges.hz")

add_test(
    NAME reserve_resize_aliases
    COMMAND $<TARGET_FILE:haze> test
        "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_3.8/reserve_resize_aliases.hz")

foreach(source IN LISTS baseline_5_samples baseline_51_samples baseline_52_samples)
    if(source MATCHES "_error\\.hz$")
        continue()
    endif()
    file(RELATIVE_PATH relative "${CMAKE_CURRENT_SOURCE_DIR}/samples" "${source}")
    string(REPLACE "/" "_" test_name "${relative}")
    add_test(
        NAME "${test_name}_semantics"
        COMMAND $<TARGET_FILE:haze> test "${source}")
endforeach()

add_test(
    NAME baseline_52_regressions
    COMMAND $<TARGET_FILE:haze> test
        "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_5.2")

add_test(
    NAME baseline_52_managed_payload_gc
    COMMAND ${CMAKE_COMMAND} -E env
        "HAZE_GC_STRESS=1" "HAZE_GC_VERIFY=1" "HAZE_GC_POISON=1" "HAZE_GC_WORKERS=4"
        $<TARGET_FILE:haze> test
        "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_5.2/managed_payload_gc.hz")
set_tests_properties(baseline_52_managed_payload_gc PROPERTIES TIMEOUT 120)

add_test(
    NAME baseline_52_list_concat_gc
    COMMAND ${CMAKE_COMMAND} -E env
        "HAZE_GC_STRESS=1" "HAZE_GC_VERIFY=1" "HAZE_GC_POISON=1" "HAZE_GC_WORKERS=4"
        $<TARGET_FILE:haze> test
        "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_5.2/list_concat_gc.hz")
set_tests_properties(baseline_52_list_concat_gc PROPERTIES TIMEOUT 120)

add_test(
    NAME baseline_5_gc_roots_stress
    COMMAND ${CMAKE_COMMAND} -E env
        "HAZE_GC_STRESS=1" "HAZE_GC_VERIFY=1" "HAZE_GC_POISON=1" "HAZE_GC_WORKERS=4"
        $<TARGET_FILE:haze> test
        "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_5/gc_roots.hz")
set_tests_properties(baseline_5_gc_roots_stress PROPERTIES TIMEOUT 120)

add_test(
    NAME baseline_5_gc_lists_stress
    COMMAND ${CMAKE_COMMAND} -E env
        "HAZE_GC_STRESS=1" "HAZE_GC_VERIFY=1" "HAZE_GC_POISON=1" "HAZE_GC_WORKERS=4"
        $<TARGET_FILE:haze> test
        "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_5/gc_lists.hz")
set_tests_properties(baseline_5_gc_lists_stress PROPERTIES TIMEOUT 120)

add_test(
    NAME baseline_5_gc_large_workers
    COMMAND ${CMAKE_COMMAND} -E env
        "HAZE_GC_WORKERS=8" "HAZE_GC_VERIFY=1" "HAZE_GC_POISON=1"
        $<TARGET_FILE:haze> test
        "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_5/gc_large.hz")
set_tests_properties(baseline_5_gc_large_workers PROPERTIES TIMEOUT 120)

add_test(
    NAME baseline_51_maps_stress
    COMMAND ${CMAKE_COMMAND} -E env
        "HAZE_GC_STRESS=1" "HAZE_GC_VERIFY=1" "HAZE_GC_POISON=1" "HAZE_GC_WORKERS=4"
        $<TARGET_FILE:haze> test
        "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_5.1/maps_managed.hz")
set_tests_properties(baseline_51_maps_stress PROPERTIES TIMEOUT 120)

add_test(
    NAME baseline_51_maps_workers
    COMMAND ${CMAKE_COMMAND} -E env
        "HAZE_GC_WORKERS=8" "HAZE_GC_VERIFY=1" "HAZE_GC_POISON=1"
        $<TARGET_FILE:haze> test
        "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_5.1/maps_managed.hz")
set_tests_properties(baseline_51_maps_workers PROPERTIES TIMEOUT 120)

add_test(
    NAME baseline_51_maps_edges_stress
    COMMAND ${CMAKE_COMMAND} -E env
        "HAZE_GC_STRESS=1" "HAZE_GC_VERIFY=1" "HAZE_GC_POISON=1" "HAZE_GC_WORKERS=4"
        $<TARGET_FILE:haze> test
        "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_5.1/maps_edges.hz")
set_tests_properties(baseline_51_maps_edges_stress PROPERTIES TIMEOUT 120)

add_test(
    NAME baseline_51_maps_list_stress
    COMMAND ${CMAKE_COMMAND} -E env
        "HAZE_GC_STRESS=1" "HAZE_GC_VERIFY=1" "HAZE_GC_POISON=1" "HAZE_GC_WORKERS=4"
        $<TARGET_FILE:haze> test
        "${CMAKE_CURRENT_SOURCE_DIR}/samples/baseline_5.1/maps_list_values.hz")
set_tests_properties(baseline_51_maps_list_stress PROPERTIES TIMEOUT 120)

add_test(NAME runtime COMMAND hazert_test)
set_tests_properties(runtime PROPERTIES
    ENVIRONMENT "HAZE_GC_WORKERS=4;HAZE_GC_VERIFY=1")

add_test(
    NAME format
    COMMAND "${CMAKE_COMMAND}"
        "-DHZ=$<TARGET_FILE:haze>"
        "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/unformatted.hz"
        "-DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/expected.hz"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/format-test.hz"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_format_test.cmake")

add_test(
    NAME format_braceless
    COMMAND "${CMAKE_COMMAND}"
        "-DHZ=$<TARGET_FILE:haze>"
        "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/braceless.hz"
        "-DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/braceless_expected.hz"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/format-braceless-test.hz"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_format_test.cmake")

add_test(
    NAME format_flatten_return
    COMMAND "${CMAKE_COMMAND}"
        "-DHZ=$<TARGET_FILE:haze>"
        "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/flatten_return.hz"
        "-DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/flatten_return_expected.hz"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/format-flatten-return-test.hz"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_format_test.cmake")

add_test(
    NAME format_long_lines
    COMMAND "${CMAKE_COMMAND}"
        "-DHZ=$<TARGET_FILE:haze>"
        "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/long_lines.hz"
        "-DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/long_lines_expected.hz"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/format-long-lines-test.hz"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_format_test.cmake")

add_test(
    NAME format_long_signatures
    COMMAND "${CMAKE_COMMAND}"
        "-DHZ=$<TARGET_FILE:haze>"
        "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/long_signatures.hz"
        "-DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/long_signatures_expected.hz"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/format-long-signatures-test.hz"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_format_test.cmake")

add_test(
    NAME check_multiline_parameters
    COMMAND $<TARGET_FILE:haze> check
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/format/multiline_parameters.hz")

add_test(
    NAME reject_missing_parameter_comma
    COMMAND $<TARGET_FILE:haze> check
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/format/missing_parameter_comma.hz")
set_tests_properties(reject_missing_parameter_comma PROPERTIES WILL_FAIL TRUE)

add_test(
    NAME format_spacing
    COMMAND "${CMAKE_COMMAND}"
        "-DHZ=$<TARGET_FILE:haze>"
        "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/spacing.hz"
        "-DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/spacing_expected.hz"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/format-spacing-test.hz"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_format_test.cmake")

add_test(
    NAME format_contract_colon
    COMMAND "${CMAKE_COMMAND}"
        "-DHZ=$<TARGET_FILE:haze>"
        "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/contract_colon.hz"
        "-DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/contract_colon_expected.hz"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/format-contract-colon-test.hz"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_format_test.cmake")

add_test(
    NAME format_bare_for
    COMMAND "${CMAKE_COMMAND}"
        "-DHZ=$<TARGET_FILE:haze>"
        "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/bare_for.hz"
        "-DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/bare_for_expected.hz"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/format-bare-for-test.hz"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_format_test.cmake")

add_test(
    NAME format_alignment
    COMMAND "${CMAKE_COMMAND}"
        "-DHZ=$<TARGET_FILE:haze>"
        "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/alignment.hz"
        "-DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/alignment_expected.hz"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/format-alignment-test.hz"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_format_test.cmake")

add_test(
    NAME format_bulk_declarations
    COMMAND "${CMAKE_COMMAND}"
        "-DHZ=$<TARGET_FILE:haze>"
        "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/bulk_declarations.hz"
        "-DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/bulk_declarations_expected.hz"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/format-bulk-declarations-test.hz"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_format_test.cmake")

add_test(
    NAME format_declaration_colon
    COMMAND "${CMAKE_COMMAND}"
        "-DHZ=$<TARGET_FILE:haze>"
        "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/declaration_colon.hz"
        "-DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/declaration_colon_expected.hz"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/format-declaration-colon-test.hz"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_format_test.cmake")

add_test(
    NAME format_inline_blocks
    COMMAND "${CMAKE_COMMAND}"
        "-DHZ=$<TARGET_FILE:haze>"
        "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/inline_blocks.hz"
        "-DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/inline_blocks_expected.hz"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/format-inline-blocks-test.hz"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_format_test.cmake")

add_test(
    NAME format_collapse_empty_match
    COMMAND "${CMAKE_COMMAND}"
        "-DHZ=$<TARGET_FILE:haze>"
        "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/collapse_empty_match.hz"
        "-DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/collapse_empty_match_expected.hz"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/format-collapse-empty-match-test.hz"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_format_test.cmake")

add_test(
    NAME format_pub_fields
    COMMAND "${CMAKE_COMMAND}"
        "-DHZ=$<TARGET_FILE:haze>"
        "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/pub_fields.hz"
        "-DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/pub_fields_expected.hz"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/format-pub-fields-test.hz"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_format_test.cmake")

add_test(
    NAME format_variant_strip
    COMMAND "${CMAKE_COMMAND}"
        "-DHZ=$<TARGET_FILE:haze>"
        "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/variant_strip.hz"
        "-DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/tests/format/variant_strip_expected.hz"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/format-variant-strip-test.hz"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_format_test.cmake")

add_test(
    NAME stdlib_tests
    COMMAND $<TARGET_FILE:haze> test "${CMAKE_CURRENT_SOURCE_DIR}/hazelib")

add_test(
    NAME stdlib_sort_strict
    COMMAND $<TARGET_FILE:haze> test "${CMAKE_CURRENT_SOURCE_DIR}/hazelib/std/sort")

add_test(
    NAME stdlib_leb128_strict
    COMMAND $<TARGET_FILE:haze> test
        "${CMAKE_CURRENT_SOURCE_DIR}/hazelib/std/encoding/leb128.hz")

add_test(
    NAME big_strict
    COMMAND $<TARGET_FILE:haze> test
        "${CMAKE_CURRENT_SOURCE_DIR}/hazelib/std/math/big.hz")

add_test(
    NAME thread_stress
    COMMAND ${CMAKE_COMMAND} -E env
        "HAZE_GC_STRESS=1" "HAZE_GC_VERIFY=1" "HAZE_GC_POISON=1" "HAZE_GC_WORKERS=4"
        $<TARGET_FILE:haze> test
        "${CMAKE_CURRENT_SOURCE_DIR}/hazelib/std/thread/core.hz")
set_tests_properties(thread_stress PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)

add_test(
    NAME inline_recursion
    COMMAND $<TARGET_FILE:haze> test "${CMAKE_CURRENT_SOURCE_DIR}/tests/inline_recursion.hz")

add_test(
    NAME bulk_declarations
    COMMAND $<TARGET_FILE:haze> test "${CMAKE_CURRENT_SOURCE_DIR}/tests/bulk_declarations.hz")

add_test(
    NAME if_let_shadow
    COMMAND $<TARGET_FILE:haze> test "${CMAKE_CURRENT_SOURCE_DIR}/tests/if_let_shadow.hz")

add_test(
    NAME lsp
    COMMAND "${CMAKE_COMMAND}"
        "-DHZ=$<TARGET_FILE:haze>"
        "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/lsp"
        "-DREQUEST_FILE=${CMAKE_CURRENT_BINARY_DIR}/lsp-test.input"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/lsp-test.output"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_lsp_test.cmake")

add_custom_target(check-samples
    COMMAND "${CMAKE_CTEST_COMMAND}" --output-on-failure
    DEPENDS haze
    COMMENT "Compiling and running Haze sample tests"
    VERBATIM)

include(GNUInstallDirs)
install(TARGETS haze RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(CODE "execute_process(COMMAND \"${CMAKE_COMMAND}\" -E remove_directory \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_BINDIR}/hazelib\")")
install(DIRECTORY hazelib DESTINATION "${CMAKE_INSTALL_BINDIR}")

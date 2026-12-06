cmake_minimum_required(VERSION 3.16)

project(A3DSR
    VERSION 0.7.0
    DESCRIPTION "A3DSR - a portable C99 software 3D audio mixer with a WAV loader"
    LANGUAGES C
)

# A3DSR builds on its own (libraries, examples, tests) or as a subdirectory of an application,
# e.g. a git submodule: add_subdirectory(a3dsr), then link a3dsr::a3dsr (and a3dsr::wav for the loader).

option(A3DSR_BUILD_TESTS "Build the test programs and register them with CTest" ${PROJECT_IS_TOP_LEVEL})
option(A3DSR_BUILD_EXAMPLES "Build the examples: a flyby rendered to a WAV file and a benchmark" ${PROJECT_IS_TOP_LEVEL})

# The benchmark and the threads test mix on several threads (the engine itself has none).
if(NOT WIN32 AND (A3DSR_BUILD_TESTS OR A3DSR_BUILD_EXAMPLES))
    find_package(Threads REQUIRED)
endif()
function(a3dsr_threads target)
    if(NOT WIN32)
        target_link_libraries(${target} PRIVATE Threads::Threads)
    endif()
endfunction()

function(a3dsr_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra)
    endif()
endfunction()

# The mixer: no allocation, no I/O, no locks, only libc. No contracted multiply-adds, so the output is the same
# bytes wherever the same compiler builds it (MSVC's default /fp:precise does not contract).
add_library(a3dsr STATIC a3dsr.c a3dsr.h a3dsr_snapshot.h)
add_library(a3dsr::a3dsr ALIAS a3dsr)
target_include_directories(a3dsr PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(a3dsr PUBLIC c_std_99)
if(NOT MSVC)
    target_compile_options(a3dsr PRIVATE -ffp-contract=off)
    target_link_libraries(a3dsr PUBLIC m)
endif()
a3dsr_warnings(a3dsr)

# The WAV loader: allocates through A3DSR_REALLOC / A3DSR_FREE.
add_library(a3dsr_wav STATIC a3dsr_wav.c a3dsr_wav.h)
add_library(a3dsr::wav ALIAS a3dsr_wav)
target_link_libraries(a3dsr_wav PUBLIC a3dsr)
a3dsr_warnings(a3dsr_wav)

if(A3DSR_BUILD_EXAMPLES)
    add_executable(a3dsr_flyby examples/flyby.c)
    target_link_libraries(a3dsr_flyby PRIVATE a3dsr_wav)
    a3dsr_warnings(a3dsr_flyby)
    add_executable(a3dsr_bench examples/bench.c)
    target_link_libraries(a3dsr_bench PRIVATE a3dsr)
    a3dsr_warnings(a3dsr_bench)
    a3dsr_threads(a3dsr_bench)
endif()

if(A3DSR_BUILD_TESTS)
    enable_testing()
    set(A3DSR_TEST_OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/test_output)
    file(MAKE_DIRECTORY ${A3DSR_TEST_OUTPUT})
    foreach(name distance pan mix head resample filter stereo reverb limit threads snapshot wav)
        add_executable(a3dsr_test_${name} tests/test_${name}.c)
        target_link_libraries(a3dsr_test_${name} PRIVATE a3dsr_wav)
        a3dsr_warnings(a3dsr_test_${name})
        add_test(NAME a3dsr_${name} COMMAND a3dsr_test_${name} ${A3DSR_TEST_OUTPUT})
    endforeach()
    a3dsr_threads(a3dsr_test_threads)
endif()

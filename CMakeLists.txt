cmake_minimum_required(VERSION 3.16)

project(A3DSR
    VERSION 0.8.0
    DESCRIPTION "A3DSR - a portable C99 software 3D audio mixer with a WAV loader"
    LANGUAGES C
)

# A3DSR builds on its own (libraries, examples, tests) or as a subdirectory of an application,
# e.g. a git submodule: add_subdirectory(a3dsr), then link a3dsr::a3dsr (and a3dsr::wav for the loader).

if(CMAKE_VERSION VERSION_LESS 3.21) # PROJECT_IS_TOP_LEVEL came with 3.21
    string(COMPARE EQUAL "${CMAKE_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}" PROJECT_IS_TOP_LEVEL)
endif()
option(A3DSR_BUILD_TESTS "Build the test programs and register them with CTest" ${PROJECT_IS_TOP_LEVEL})
option(A3DSR_BUILD_EXAMPLES "Build the examples: a flyby rendered to a WAV file and a benchmark" ${PROJECT_IS_TOP_LEVEL})
option(A3DSR_SANITIZE "Build everything with AddressSanitizer and UndefinedBehaviorSanitizer (GCC, Clang)" OFF)
option(A3DSR_FUZZ "Build a3dsr_fuzz_wav, a libFuzzer target for the WAV loader (Clang)" OFF)

if(A3DSR_SANITIZE)
    add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()
if(A3DSR_FUZZ) # the libraries too, so libFuzzer sees which paths of the loader each input takes
    add_compile_options(-fsanitize=fuzzer-no-link,address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

# The benchmark and the threads test mix on several threads (the engine itself has none).
if(NOT WIN32 AND (A3DSR_BUILD_TESTS OR A3DSR_BUILD_EXAMPLES))
    find_package(Threads REQUIRED)
endif()
function(a3dsr_threads target)
    if(NOT WIN32)
        target_link_libraries(${target} PRIVATE Threads::Threads)
    endif()
endfunction()

# Warnings, and no contracted multiply-adds (an FMA rounds a * b + c once where the source rounds it twice): the
# mixer, and the tests and the benchmark whose scenes must be the same bytes on every platform. MSVC's default
# /fp:precise does not contract.
function(a3dsr_options target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -ffp-contract=off)
    endif()
endfunction()

# The mixer: no allocation, no I/O, no locks, only libc, and its own cos, asin, acos and pow, so the output is the same
# bytes on every platform with IEEE float and double (see a3dsr.c).
add_library(a3dsr STATIC a3dsr.c a3dsr.h a3dsr_snapshot.h)
add_library(a3dsr::a3dsr ALIAS a3dsr)
target_include_directories(a3dsr PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(a3dsr PUBLIC c_std_99)
if(NOT MSVC)
    target_link_libraries(a3dsr PUBLIC m)
endif()
a3dsr_options(a3dsr)

# The WAV loader: allocates through A3DSR_REALLOC / A3DSR_FREE.
add_library(a3dsr_wav STATIC a3dsr_wav.c a3dsr_wav.h)
add_library(a3dsr::wav ALIAS a3dsr_wav)
target_link_libraries(a3dsr_wav PUBLIC a3dsr)
a3dsr_options(a3dsr_wav)

if(A3DSR_BUILD_EXAMPLES)
    add_executable(a3dsr_flyby examples/flyby.c)
    target_link_libraries(a3dsr_flyby PRIVATE a3dsr_wav)
    a3dsr_options(a3dsr_flyby)
    add_executable(a3dsr_bench examples/bench.c)
    target_link_libraries(a3dsr_bench PRIVATE a3dsr)
    a3dsr_options(a3dsr_bench)
    a3dsr_threads(a3dsr_bench)
endif()

if(A3DSR_BUILD_TESTS)
    enable_testing()
    set(A3DSR_TEST_OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/test_output)
    file(MAKE_DIRECTORY ${A3DSR_TEST_OUTPUT})
    foreach(name distance pan mix head resample filter stereo reverb limit threads snapshot wav reference)
        add_executable(a3dsr_test_${name} tests/test_${name}.c)
        target_link_libraries(a3dsr_test_${name} PRIVATE a3dsr_wav)
        a3dsr_options(a3dsr_test_${name})
        add_test(NAME a3dsr_${name} COMMAND a3dsr_test_${name} ${A3DSR_TEST_OUTPUT})
    endforeach()
    # the WAV loader fed mutated files (a fixed sequence, so every run is the same)
    add_executable(a3dsr_test_fuzz_wav tests/fuzz_wav.c)
    target_link_libraries(a3dsr_test_fuzz_wav PRIVATE a3dsr_wav)
    a3dsr_options(a3dsr_test_fuzz_wav)
    add_test(NAME a3dsr_fuzz_wav COMMAND a3dsr_test_fuzz_wav)
    a3dsr_threads(a3dsr_test_threads)
endif()

if(A3DSR_FUZZ)
    add_executable(a3dsr_fuzz_wav tests/fuzz_wav.c)
    target_link_libraries(a3dsr_fuzz_wav PRIVATE a3dsr_wav)
    target_compile_definitions(a3dsr_fuzz_wav PRIVATE A3DSR_LIBFUZZER)
    target_compile_options(a3dsr_fuzz_wav PRIVATE -fsanitize=fuzzer,address,undefined)
    target_link_options(a3dsr_fuzz_wav PRIVATE -fsanitize=fuzzer,address,undefined)
endif()

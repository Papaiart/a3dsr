cmake_minimum_required(VERSION 3.16)

# A3DSR Windows demo: a separate project that uses the engine from the outside, the way an application would.
#
#   cmake -S win32_demo -B win32_demo/build
#   cmake --build win32_demo/build --config Release
#   win32_demo/build/Release/a3dsr_win32_demo.exe
#
# A3DSR_ROOT points at the engine; by default the folder above this one.

project(A3DSR_Win32Demo LANGUAGES C)

if(NOT WIN32)
    message(FATAL_ERROR "The A3DSR Windows demo needs Windows (Win32 + GDI + WASAPI or waveOut).")
endif()

set(A3DSR_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." CACHE PATH "Folder of the A3DSR engine (the one with a3dsr.h)")
add_subdirectory(${A3DSR_ROOT} a3dsr) # as a subproject A3DSR builds only its libraries

add_executable(a3dsr_win32_demo WIN32 main.c)
target_link_libraries(a3dsr_win32_demo PRIVATE a3dsr::wav user32 gdi32 winmm ole32)
if(MSVC)
    target_compile_options(a3dsr_win32_demo PRIVATE /W4)
    target_compile_definitions(a3dsr_win32_demo PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(a3dsr_win32_demo PRIVATE -Wall -Wextra)
endif()

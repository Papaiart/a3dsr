cmake_minimum_required(VERSION 3.16)

# A3DSR Windows demos: a separate project that uses the engine from the outside, the way an application would.
#
#   cmake -S win32_demo -B win32_demo/build
#   cmake --build win32_demo/build --config Release
#   win32_demo/build/Release/a3dsr_win32_demo.exe     the sound you move around your head, on a map
#   win32_demo/build/Release/a3dsr_showcase.exe       a 3D scene: every sound in it mixed by A3DSR
#
# A3DSR_ROOT points at the engine; by default the folder above this one.
#
# The showcase is drawn by R3DSR with UI3DSR's panels and simulated by P3DSR, which CMake downloads from GitHub the
# first time it configures (the commits below, checked against their hashes), so the first configure needs the
# internet. To build it from copies you already have instead:
#   -DFETCHCONTENT_SOURCE_DIR_R3DSR=path/to/r3dsr -DFETCHCONTENT_SOURCE_DIR_P3DSR=path/to/p3dsr
#   -DFETCHCONTENT_SOURCE_DIR_UI3DSR=path/to/ui3dsr
# To leave it out (and download nothing): -DA3DSR_BUILD_SHOWCASE=OFF

project(A3DSR_Win32Demo LANGUAGES C)

if(NOT WIN32)
    message(FATAL_ERROR "The A3DSR Windows demos need Windows (Win32 + GDI + WASAPI or waveOut).")
endif()

option(A3DSR_BUILD_SHOWCASE "Build a3dsr_showcase, the 3D scene drawn by R3DSR and simulated by P3DSR" ON)
set(A3DSR_R3DSR_COMMIT fb383421f34276f82047bfb6e944031de4cd2595)
set(A3DSR_R3DSR_SHA256 cf366954aaa71d718d852d77e52fd202c91d236613c65426529443649a3ee5ab)
set(A3DSR_UI3DSR_COMMIT 19954afe3ae6a0a810b3e96b0ea3366ffef9c4c2)
set(A3DSR_UI3DSR_SHA256 98acb8d50013bd1d59a67f16291a9393f0219392a0698a4b75276941161f37e6)
set(A3DSR_P3DSR_COMMIT 8704b4b245a1bb0d799fdcab41afaf675c8eeea6)
set(A3DSR_P3DSR_SHA256 3d3be4bbdd68075b78683b3f6dd7c69aa5424e07887e0adb1bc47193cf256853)

set(A3DSR_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." CACHE PATH "Folder of the A3DSR engine (the one with a3dsr.h)")
add_subdirectory(${A3DSR_ROOT} a3dsr) # as a subproject A3DSR builds only its libraries

function(a3dsr_demo_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
        target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra)
    endif()
endfunction()

add_executable(a3dsr_win32_demo WIN32 main.c)
target_link_libraries(a3dsr_win32_demo PRIVATE a3dsr::wav user32 gdi32 winmm ole32)
a3dsr_demo_warnings(a3dsr_win32_demo)

if(A3DSR_BUILD_SHOWCASE)
    include(FetchContent)
    if(POLICY CMP0135)
        cmake_policy(SET CMP0135 NEW) # extracted files get the time they were extracted
    endif()
    FetchContent_Declare(r3dsr
        URL https://github.com/Papaiart/r3dsr/archive/${A3DSR_R3DSR_COMMIT}.zip
        URL_HASH SHA256=${A3DSR_R3DSR_SHA256}
    )
    FetchContent_Declare(p3dsr
        URL https://github.com/Papaiart/p3dsr/archive/${A3DSR_P3DSR_COMMIT}.zip
        URL_HASH SHA256=${A3DSR_P3DSR_SHA256}
    )
    FetchContent_Declare(ui3dsr
        URL https://github.com/Papaiart/ui3dsr/archive/${A3DSR_UI3DSR_COMMIT}.zip
        URL_HASH SHA256=${A3DSR_UI3DSR_SHA256}
    )
    FetchContent_MakeAvailable(r3dsr p3dsr ui3dsr) # as subprojects all build only their libraries; UI3DSR after
                                                   # R3DSR, for its R3DSR backend

    add_executable(a3dsr_showcase WIN32 showcase.c)
    target_link_libraries(a3dsr_showcase PRIVATE a3dsr::wav r3dsr::r3dsr ui3dsr::r3dsr p3dsr::p3dsr
        user32 gdi32 winmm ole32 dwmapi)
    target_include_directories(a3dsr_showcase PRIVATE ${A3DSR_ROOT} ${r3dsr_SOURCE_DIR}/support) # snapshot, BMP
    a3dsr_demo_warnings(a3dsr_showcase)
endif()

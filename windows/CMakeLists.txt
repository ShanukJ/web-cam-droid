# WebCamDroid for Windows. Needs Visual Studio 2022 (or its Build Tools) with the
# C++ workload and the Windows 11 SDK. See README.md in this folder.
#
#   cmake -S . -B build -A x64 && cmake --build build --config Release
#
# The 32-bit camera DLL (for 32-bit DirectShow apps on Windows 10):
#   cmake -S . -B build32 -A Win32 -DWCD_CAMERA_ONLY=ON && cmake --build build32 --config Release
cmake_minimum_required(VERSION 3.21)

# One version for every platform: versionName in the Android app, which release tags must match.
file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/../android/app/build.gradle WCD_GRADLE_VERSION REGEX "versionName")
string(REGEX MATCH "[0-9]+\.[0-9]+\.[0-9]+" WCD_VERSION "${WCD_GRADLE_VERSION}")
if(NOT WCD_VERSION)
    message(FATAL_ERROR "versionName not found in android/app/build.gradle")
endif()
project(WebCamDroid VERSION ${WCD_VERSION} LANGUAGES C CXX RC)

option(WCD_CAMERA_ONLY "Build only the virtual camera DLL" OFF)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Static C runtime: the camera DLL is loaded into Frame Server and other apps' processes,
# which must not depend on the Visual C++ redistributable being installed.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_compile_definitions(UNICODE _UNICODE NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00)
add_compile_options(/utf-8 $<$<COMPILE_LANGUAGE:CXX>:/permissive->)
set(WCD_WARNINGS $<$<COMPILE_LANGUAGE:CXX>:/W4 /WX>)

# ---- virtual camera DLL (Media Foundation source + DirectShow filter)
add_library(camera SHARED
    camera/dll.cpp
    camera/mfsource.cpp
    camera/dshow.cpp
    camera/camera.def)
set_target_properties(camera PROPERTIES OUTPUT_NAME WebCamDroidCamera)
target_compile_options(camera PRIVATE ${WCD_WARNINGS})
target_link_libraries(camera PRIVATE mfplat mfuuid strmiids ole32 oleaut32 advapi32)

if(WCD_CAMERA_ONLY)
    return()
endif()

# ---- app icon, drawn at build time by the same code the app uses
add_executable(mkicon app/mkicon.cpp)
set(WCD_ICON ${CMAKE_CURRENT_BINARY_DIR}/app.ico)
add_custom_command(OUTPUT ${WCD_ICON} COMMAND mkicon ${WCD_ICON} DEPENDS mkicon VERBATIM)
add_custom_target(app_icon DEPENDS ${WCD_ICON})

# ---- desktop app
add_executable(WebCamDroid WIN32
    app/main.cpp
    app/client.cpp
    app/vcam.cpp
    app/app.rc
    app/app.manifest
    ../linux/jpeg.c)   # the same decoder as the Linux client
add_dependencies(WebCamDroid app_icon)
set_source_files_properties(app/app.rc PROPERTIES OBJECT_DEPENDS ${WCD_ICON})
target_include_directories(WebCamDroid PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_compile_definitions(WebCamDroid PRIVATE WIN32_LEAN_AND_MEAN
    WCD_VERSION_STR="${PROJECT_VERSION}"
    WCD_VERSION_WSTR=L"${PROJECT_VERSION}"
    WCD_VERSION_BIN=${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${PROJECT_VERSION_PATCH},0)
target_compile_options(WebCamDroid PRIVATE ${WCD_WARNINGS})
target_link_libraries(WebCamDroid PRIVATE ws2_32 comctl32 gdiplus mfplat mfuuid shell32 ole32 advapi32)

# ---- development tool: opens the camera like a video app and reports what arrives
add_executable(camtest tools/camtest.cpp)

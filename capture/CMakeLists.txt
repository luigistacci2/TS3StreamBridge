cmake_minimum_required(VERSION 3.20)
project(ts3streambridge_capture LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(OPUS_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/opus"
    CACHE PATH "Path to xiph/opus source tree")
set(VPX_INSTALL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/vpx/x64-windows-static"
    CACHE PATH "Path to static libvpx (vcpkg x64-windows-static) install prefix")

if(NOT EXISTS "${OPUS_SRC_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "libopus not found at ${OPUS_SRC_DIR}. Run scripts/fetch-deps.ps1")
endif()
if(NOT EXISTS "${VPX_INSTALL_DIR}/include/vpx/vpx_encoder.h" OR NOT EXISTS "${VPX_INSTALL_DIR}/lib/vpx.lib")
    message(FATAL_ERROR "libvpx static library not found at ${VPX_INSTALL_DIR}. Run scripts/fetch-deps.ps1")
endif()

# Static CRT (/MT) for both libopus and ts3streambridge-capture.exe.
# Trim local repository paths from __FILE__ macros (including libopus assertions) in Release builds.
if(MSVC)
    get_filename_component(_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
    file(TO_NATIVE_PATH "${_REPO_ROOT}" _REPO_ROOT_NATIVE)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    add_compile_options("/d1trimfile:${_REPO_ROOT_NATIVE}\\")
endif()

set(OPUS_BUILD_SHARED_LIBRARY OFF CACHE BOOL "" FORCE)
set(OPUS_STATIC_RUNTIME ON CACHE BOOL "" FORCE)
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
add_subdirectory("${OPUS_SRC_DIR}" "${CMAKE_BINARY_DIR}/opus" EXCLUDE_FROM_ALL)

add_executable(ts3streambridge-capture
    src/framing.h
    src/sources.h
    src/sources.cpp
    src/h264_encoder.h
    src/h264_encoder.cpp
    src/vpx_encoder.h
    src/vpx_encoder.cpp
    src/wgc_capture.h
    src/wgc_capture.cpp
    src/audio_capture.h
    src/audio_capture.cpp
    src/main.cpp
)

target_include_directories(ts3streambridge-capture PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${OPUS_SRC_DIR}/include"
    "${VPX_INSTALL_DIR}/include"
)

target_compile_definitions(ts3streambridge-capture PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
    _CRT_SECURE_NO_WARNINGS
)

if(MSVC)
    target_compile_options(ts3streambridge-capture PRIVATE /W4 /WX- /utf-8 /EHsc /bigobj)
    target_link_options(ts3streambridge-capture PRIVATE
        "$<$<CONFIG:Debug>:/DEBUG>"
        "$<$<NOT:$<CONFIG:Debug>>:/DEBUG:NONE>"
        /OPT:REF /OPT:ICF
    )
endif()

set(VPX_RELEASE_LIB "${VPX_INSTALL_DIR}/lib/vpx.lib")
set(VPX_DEBUG_LIB "${VPX_INSTALL_DIR}/debug/lib/vpx.lib")
if(EXISTS "${VPX_DEBUG_LIB}")
    set(VPX_LINK_LIB "$<$<CONFIG:Debug>:${VPX_DEBUG_LIB}>$<$<NOT:$<CONFIG:Debug>>:${VPX_RELEASE_LIB}>")
else()
    set(VPX_LINK_LIB "${VPX_RELEASE_LIB}")
endif()

target_link_libraries(ts3streambridge-capture PRIVATE
    opus
    "${VPX_LINK_LIB}"
    d3d11
    dxgi
    mfplat
    mfuuid
    mfreadwrite
    evr
    ole32
    dwmapi
    user32
    gdi32
    avrt
    mmdevapi
    windowsapp
)

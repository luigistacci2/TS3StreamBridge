cmake_minimum_required(VERSION 3.20)
project(ts3streambridge_viewer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(WEBVIEW2_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/webview2/build/native"
    CACHE PATH "Path to Microsoft.Web.WebView2 build/native directory")

if(NOT EXISTS "${WEBVIEW2_SDK_DIR}/include/WebView2.h")
    message(FATAL_ERROR "WebView2.h not found at ${WEBVIEW2_SDK_DIR}/include/WebView2.h. Run scripts/fetch-deps.ps1")
endif()

add_executable(ts3streambridge-viewer WIN32
    src/main.cpp
)

target_include_directories(ts3streambridge-viewer PRIVATE
    "${WEBVIEW2_SDK_DIR}/include"
)

target_compile_definitions(ts3streambridge-viewer PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
)

if(MSVC)
    get_filename_component(_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
    file(TO_NATIVE_PATH "${_REPO_ROOT}" _REPO_ROOT_NATIVE)
    set_property(TARGET ts3streambridge-viewer PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(ts3streambridge-viewer PRIVATE
        /W4 /WX- /utf-8 /EHsc
        "$<$<CONFIG:Debug>:/Zi>"
        "/d1trimfile:${_REPO_ROOT_NATIVE}\\"
    )
    target_link_options(ts3streambridge-viewer PRIVATE
        "$<$<CONFIG:Debug>:/DEBUG>"
        "$<$<NOT:$<CONFIG:Debug>>:/DEBUG:NONE>"
        /OPT:REF /OPT:ICF
    )
endif()

target_link_libraries(ts3streambridge-viewer PRIVATE
    "${WEBVIEW2_SDK_DIR}/x64/WebView2LoaderStatic.lib"
    ole32
    user32
    gdi32
    shell32
    shlwapi
    dwmapi
    version
    advapi32
)

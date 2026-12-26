cmake_minimum_required(VERSION 3.20)
project(ts3streambridge_plugin LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/ts3client-pluginsdk/include/ts3_functions.h")
    set(_DEFAULT_TS3_SDK "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/ts3client-pluginsdk/include")
else()
    set(_DEFAULT_TS3_SDK "${CMAKE_CURRENT_SOURCE_DIR}/../refs/ts3client-pluginsdk/include")
endif()

set(TS3_SDK_INCLUDE_DIR "${_DEFAULT_TS3_SDK}"
    CACHE PATH "Path to TeamSpeak 3 Plugin SDK include directory")

if(NOT EXISTS "${TS3_SDK_INCLUDE_DIR}/ts3_functions.h")
    message(FATAL_ERROR "TS3 Plugin SDK headers not found at ${TS3_SDK_INCLUDE_DIR}. Run scripts/fetch-deps.ps1")
endif()

add_library(ts3streambridge_win64 SHARED
    src/json_util.h
    src/path_util.h
    src/peer_protocol.h
    src/pipe_server.h
    src/pipe_server.cpp
    src/backend_process.h
    src/backend_process.cpp
    src/plugin_main.cpp
)

target_include_directories(ts3streambridge_win64 PRIVATE
    "${TS3_SDK_INCLUDE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_compile_definitions(ts3streambridge_win64 PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
    _CRT_SECURE_NO_WARNINGS
)

if(MSVC)
    # Static CRT (/MT) avoids VCRUNTIME mismatches inside ts3client_win64.exe.
    # Release builds strip local source paths (/d1trimfile) and omit PDB debug directories (/DEBUG:NONE).
    get_filename_component(_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
    file(TO_NATIVE_PATH "${_REPO_ROOT}" _REPO_ROOT_NATIVE)
    set_property(TARGET ts3streambridge_win64 PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(ts3streambridge_win64 PRIVATE
        /W4 /WX- /utf-8 /EHsc
        "$<$<CONFIG:Debug>:/Zi>"
        "/d1trimfile:${_REPO_ROOT_NATIVE}\\"
    )
    target_link_options(ts3streambridge_win64 PRIVATE
        "$<$<CONFIG:Debug>:/DEBUG>"
        "$<$<NOT:$<CONFIG:Debug>>:/DEBUG:NONE>"
        /OPT:REF /OPT:ICF
    )
endif()

target_link_libraries(ts3streambridge_win64 PRIVATE
    advapi32
    bcrypt
    user32
)

set_target_properties(ts3streambridge_win64 PROPERTIES
    PREFIX ""
    OUTPUT_NAME "ts3streambridge_win64"
)

# TS3 3.6 strips the "_win64" suffix when resolving plugin menu icons -> plugins/ts3streambridge/stream_live.png
add_custom_command(TARGET ts3streambridge_win64 POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:ts3streambridge_win64>/ts3streambridge"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/stream_live.png"
        "$<TARGET_FILE_DIR:ts3streambridge_win64>/ts3streambridge/stream_live.png"
)

add_executable(ts3streambridge_plugin_test
    tests/plugin_test.cpp
    src/json_util.h
    src/path_util.h
    src/peer_protocol.h
    src/pipe_server.h
    src/pipe_server.cpp
    src/backend_process.h
    src/backend_process.cpp
)

target_include_directories(ts3streambridge_plugin_test PRIVATE
    "${TS3_SDK_INCLUDE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_compile_definitions(ts3streambridge_plugin_test PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
    _CRT_SECURE_NO_WARNINGS
)

if(MSVC)
    set_property(TARGET ts3streambridge_plugin_test PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(ts3streambridge_plugin_test PRIVATE /W4 /WX- /utf-8 /EHsc)
endif()

target_link_libraries(ts3streambridge_plugin_test PRIVATE
    advapi32
    bcrypt
    user32
)

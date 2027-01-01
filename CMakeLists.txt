cmake_minimum_required(VERSION 4.0)

find_package(Git REQUIRED)

set(_version "0.0.0")
execute_process(
    COMMAND
        ${GIT_EXECUTABLE} tag --list --merged HEAD --sort=-version:refname
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    OUTPUT_VARIABLE _git_tags
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
)
string(
    REPLACE "\n"
    ";"
    _git_tags
    "${_git_tags}"
)
foreach(_git_tag IN LISTS _git_tags)
    if(_git_tag MATCHES "^v?[0-9]+\.[0-9]+\.[0-9]+")
        string(
            REGEX MATCH "^v?[0-9]+\.[0-9]+\.[0-9]+"
            _version_prefix
            "${_git_tag}"
        )
        string(
            REGEX REPLACE "^v"
            ""
            _version
            "${_version_prefix}"
        )
        break()
    endif()
endforeach()

project(
    reallm
    VERSION ${_version}
    LANGUAGES
        C
        CXX
)

set(PROJECT_VERSION_BUILD 0)
if(DEFINED ENV{GITHUB_RUN_NUMBER} AND NOT "$ENV{GITHUB_RUN_NUMBER}" STREQUAL "")
    set(PROJECT_VERSION_BUILD "$ENV{GITHUB_RUN_NUMBER}")
endif()

set(PROJECT_VERSION_COMMIT "unknown")
if(DEFINED ENV{GITHUB_SHA} AND NOT "$ENV{GITHUB_SHA}" STREQUAL "")
    set(PROJECT_VERSION_COMMIT "$ENV{GITHUB_SHA}")
else()
    execute_process(
        COMMAND
            ${GIT_EXECUTABLE} rev-parse HEAD
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        OUTPUT_VARIABLE _git_head_commit
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(NOT "${_git_head_commit}" STREQUAL "")
        set(PROJECT_VERSION_COMMIT "${_git_head_commit}")
    endif()
endif()

set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(EXISTS "${CMAKE_SOURCE_DIR}/.git" AND IS_DIRECTORY "${CMAKE_SOURCE_DIR}/.githooks")
    execute_process(
        COMMAND
            ${GIT_EXECUTABLE} config core.hooksPath .githooks
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        OUTPUT_QUIET
        ERROR_QUIET
    )
endif()

# The new policy fetches WDL and reaper-sdk only once per build directory. The old
# one updates them to the latest upstream commit at every configure.
cmake_policy(SET CMP0168 OLD)
include(FetchContent)

# Link the runtime statically, so REAPER loads the plug-in on PCs without the
# Visual C++ runtime. Applies only to targets created after this line.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_library(${PROJECT_NAME}_lib STATIC)
add_library(${PROJECT_NAME} SHARED)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(cmake/reaper-plugin.cmake)
include(cmake/tests.cmake)
include(cmake/clang-tidy.cmake)

file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/*.cpp")
list(FILTER SOURCES EXCLUDE REGEX "_test\\.cpp$")
list(FILTER SOURCES EXCLUDE REGEX "main\\.cpp$")
target_sources(${PROJECT_NAME}_lib PRIVATE ${SOURCES})
target_sources(${PROJECT_NAME} PRIVATE "${CMAKE_SOURCE_DIR}/src/main.cpp")

target_link_libraries(${PROJECT_NAME}_lib PUBLIC reaper-sdk)
target_link_libraries(${PROJECT_NAME} PRIVATE ${PROJECT_NAME}_lib)

option(WARNINGS_AS_ERRORS "Treat compiler warnings as errors, as CI does" OFF)
if(MSVC)
    # The disabled warnings only report implicit numeric conversions.
    target_compile_options(
        ${PROJECT_NAME}_lib
        PUBLIC
            /W3
            $<$<BOOL:${WARNINGS_AS_ERRORS}>:/WX>
            /wd4244
            /wd4267
            /wd4305
    )
else()
    target_compile_options(
        ${PROJECT_NAME}_lib
        PUBLIC
            -Wall
            -Wextra
            $<$<BOOL:${WARNINGS_AS_ERRORS}>:-Werror>
            -Wno-conversion
            -Wno-sign-conversion
    )
endif()

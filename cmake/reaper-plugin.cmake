include_guard(GLOBAL)
include(FetchContent)

FetchContent_Declare(WDL GIT_REPOSITORY https://github.com/justinfrankel/WDL GIT_TAG "origin/main" SYSTEM)

FetchContent_Declare(reaper_sdk GIT_REPOSITORY https://github.com/justinfrankel/reaper-sdk GIT_TAG "origin/main" SYSTEM)

FetchContent_MakeAvailable(
    WDL
    reaper_sdk
)

FetchContent_GetProperties(WDL SOURCE_DIR _wdl_source_dir)
FetchContent_GetProperties(reaper_sdk SOURCE_DIR _reaper_sdk_source_dir)

if(NOT _wdl_source_dir OR NOT EXISTS "${_wdl_source_dir}/WDL")
    message(FATAL_ERROR "WDL source directory was not fetched correctly.")
endif()
if(NOT _reaper_sdk_source_dir OR NOT EXISTS "${_reaper_sdk_source_dir}/sdk")
    message(FATAL_ERROR "reaper-sdk source directory was not fetched correctly.")
endif()

# Both follow a branch, so the log has to tell what a build contains.
foreach(_dependency_dir IN ITEMS "${_wdl_source_dir}" "${_reaper_sdk_source_dir}")
    execute_process(
        COMMAND
            ${GIT_EXECUTABLE} log -1 --format=%H
        WORKING_DIRECTORY "${_dependency_dir}"
        OUTPUT_VARIABLE _dependency_commit
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )
    message(STATUS "${_dependency_dir} commit: ${_dependency_commit}")
endforeach()

# FindWDL.cmake resolves from this variable.
set(WDL_ROOT_DIR "${_wdl_source_dir}")
find_package(WDL REQUIRED)

# Ensure the REAPER SDK sees the WDL tree in the expected location.
execute_process(
    COMMAND
        ${CMAKE_COMMAND} -E create_symlink "${_wdl_source_dir}/WDL" "${_reaper_sdk_source_dir}/WDL"
)

if(NOT TARGET reaper-sdk)
    add_library(reaper-sdk IMPORTED INTERFACE)
    target_include_directories(reaper-sdk SYSTEM INTERFACE "${_reaper_sdk_source_dir}/sdk")
endif()
target_link_libraries(reaper-sdk INTERFACE WDL::WDL)

# main.cpp imports the REAPER API functions that the sources use.
file(
    GLOB_RECURSE _reaper_api_users
    CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/src/*.cpp"
    "${CMAKE_SOURCE_DIR}/src/*.h"
)
list(FILTER _reaper_api_users EXCLUDE REGEX "_test\\.cpp$")
set(_reaper_sdk_header "${_reaper_sdk_source_dir}/sdk/reaper_plugin_functions.h")
set(_reaper_api_wants "${CMAKE_BINARY_DIR}/generated/reaper_api_wants.h")
add_custom_command(
    OUTPUT
        "${_reaper_api_wants}"
    COMMAND
        ${CMAKE_COMMAND} "-DSDK_HEADER=${_reaper_sdk_header}" "-DSOURCES=${_reaper_api_users}"
        "-DOUTPUT=${_reaper_api_wants}" -P "${CMAKE_SOURCE_DIR}/cmake/reaper-api-wants.cmake"
    DEPENDS
        ${_reaper_api_users}
        "${_reaper_sdk_header}"
        "${CMAKE_SOURCE_DIR}/cmake/reaper-api-wants.cmake"
    COMMENT "Finding the REAPER API functions in use..."
    VERBATIM
)
# In the library, so that the header exists before the plug-in compiles main.cpp.
target_sources(${PROJECT_NAME}_lib PRIVATE "${_reaper_api_wants}")
target_include_directories(${PROJECT_NAME}_lib PUBLIC "${CMAKE_BINARY_DIR}/generated")

if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    if(WIN32)
        set(USER_CONFIG_DIR "$ENV{APPDATA}")
    elseif(APPLE)
        set(USER_CONFIG_DIR "~/Library/Application Support")
    else()
        set(USER_CONFIG_DIR "~/.config")
    endif()

    set(CMAKE_INSTALL_PREFIX
        "${USER_CONFIG_DIR}/REAPER"
        CACHE PATH
        "REAPER resource path where to install the plug-in"
        FORCE
    )
endif()

if(NOT TARGET ${PROJECT_NAME})
    message(FATAL_ERROR "Include cmake/reaper-plugin.cmake after add_library(${PROJECT_NAME} ...).")
endif()

if(CMAKE_OSX_ARCHITECTURES)
    list(JOIN CMAKE_OSX_ARCHITECTURES "-" ARCH_NAME)
elseif(MSVC_CXX_ARCHITECTURE_ID)
    set(ARCH_NAME ${MSVC_CXX_ARCHITECTURE_ID})
else()
    set(ARCH_NAME ${CMAKE_SYSTEM_PROCESSOR})
endif()

string(TOLOWER "${ARCH_NAME}" ARCH_NAME)
# An empty prefix disables the default "lib" prefix.
set_target_properties(
    ${PROJECT_NAME}
    PROPERTIES
        PREFIX
            ""
        OUTPUT_NAME
            "reaper_${PROJECT_NAME}-${ARCH_NAME}"
)
set_target_properties(
    ${PROJECT_NAME}_lib
    PROPERTIES
        POSITION_INDEPENDENT_CODE
            ON
)
set_target_properties(
    ${PROJECT_NAME}_lib
    ${PROJECT_NAME}
    PROPERTIES
        CXX_VISIBILITY_PRESET
            hidden
)

set(REAPER_USER_PLUGINS "UserPlugins")
# RUNTIME is the Windows .dll, LIBRARY the Linux .so or macOS .dylib.
install(
    TARGETS
        ${PROJECT_NAME}
    RUNTIME
        DESTINATION "${REAPER_USER_PLUGINS}"
    LIBRARY
        DESTINATION "${REAPER_USER_PLUGINS}"
)

if(WIN32)
    install(FILES $<TARGET_PDB_FILE:${PROJECT_NAME}> DESTINATION "${REAPER_USER_PLUGINS}" OPTIONAL)
endif()

target_compile_definitions(
    ${PROJECT_NAME}_lib
    PRIVATE
        REALLM_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
        REALLM_VERSION_MINOR=${PROJECT_VERSION_MINOR}
        REALLM_VERSION_PATCH=${PROJECT_VERSION_PATCH}
        REALLM_VERSION_BUILD=${PROJECT_VERSION_BUILD}
        REALLM_VERSION_COMMIT=\"${PROJECT_VERSION_COMMIT}\"
)

if(WIN32)
    target_compile_definitions(
        ${PROJECT_NAME}_lib
        PUBLIC
            NOMINMAX
            UNICODE
    )
endif()

if(NOT MSVC)
    target_compile_options(
        ${PROJECT_NAME}_lib
        PUBLIC
            -fsigned-char
            -fstack-protector-strong
            -fdiagnostics-color
    )
endif()

# Compilers from Ubuntu's amd64v3 packages, as on GitHub's runners, target CPUs
# with AVX2 by default. REAPER also runs on older CPUs.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND ARCH_NAME STREQUAL "x86_64")
    target_compile_options(${PROJECT_NAME}_lib PUBLIC -march=x86-64)
endif()

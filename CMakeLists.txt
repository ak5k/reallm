cmake_minimum_required(VERSION 4.2)

include(common/cmake/prepare.cmake)

project(
    reallm
    VERSION ${_version}
    LANGUAGES
        C
        CXX
)

set(TESTS_WITHOUT_MAIN ON)
set(REAPER_TESTS ON)
include(common/cmake/reaper-plugin.cmake)

target_compile_definitions(
    ${PROJECT_NAME}_lib
    PRIVATE
        REALLM_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
        REALLM_VERSION_MINOR=${PROJECT_VERSION_MINOR}
        REALLM_VERSION_PATCH=${PROJECT_VERSION_PATCH}
        REALLM_VERSION_BUILD=${PROJECT_VERSION_BUILD}
        REALLM_VERSION_COMMIT=\"${PROJECT_VERSION_COMMIT}\"
)

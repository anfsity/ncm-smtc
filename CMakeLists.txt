cmake_minimum_required(VERSION 3.31)

project(
    ncm_smtc
    VERSION 0.1.0
    LANGUAGES CXX
)

option(NCM_SMTC_BUILD_TESTS "Build unit tests" ON)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(FetchContent)

FetchContent_Declare(
    glaze
    GIT_REPOSITORY https://github.com/stephenberry/glaze.git
    GIT_TAG v9.1.0
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(glaze)

add_library(ncm_smtc_core STATIC)
target_compile_features(ncm_smtc_core PUBLIC cxx_std_26)
target_sources(
    ncm_smtc_core
    PUBLIC
        FILE_SET CXX_MODULES
        FILES
            src/core/types.cppm
            src/core/log.cppm
            src/core/cli.cppm
            src/core/state.cppm
            src/cdp/protocol.cppm
)
target_link_libraries(ncm_smtc_core PUBLIC glaze::glaze)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(
        ncm_smtc_core
        PUBLIC
            -Wall
            -Wextra
            -Wpedantic
            -Wno-gnu-zero-variadic-macro-arguments
    )
endif()
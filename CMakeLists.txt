cmake_minimum_required(VERSION 3.31)

project(
    ncm_smtc
    VERSION 0.1.0
    LANGUAGES CXX RC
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

add_library(ncm_smtc_runtime STATIC)
target_compile_features(ncm_smtc_runtime PUBLIC cxx_std_26)
target_sources(
    ncm_smtc_runtime
    PUBLIC
        FILE_SET CXX_MODULES
        FILES
            src/cdp/winhttp.cppm
            src/smtc/winrt_smtc.cppm
            src/app/bridge.cppm
)
target_link_libraries(
    ncm_smtc_runtime
    PUBLIC
        ncm_smtc_core
        winhttp
        windowsapp
        ole32
)

set(NCM_SMTC_RC_DESCRIPTION "ncm-smtc (NetEase Cloud Music SMTC Bridge CLI)")
set(NCM_SMTC_RC_INTERNAL_NAME "ncm-smtc")
set(NCM_SMTC_RC_ORIGINAL_FILENAME "ncm-smtc.exe")
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/src/version.rc.in"
    "${CMAKE_CURRENT_BINARY_DIR}/ncm-smtc.rc"
    @ONLY
)

set(NCM_SMTC_RC_DESCRIPTION "ncm-smtc (NetEase Cloud Music SMTC Bridge)")
set(NCM_SMTC_RC_INTERNAL_NAME "ncm-smtcw")
set(NCM_SMTC_RC_ORIGINAL_FILENAME "ncm-smtcw.exe")
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/src/version.rc.in"
    "${CMAKE_CURRENT_BINARY_DIR}/ncm-smtcw.rc"
    @ONLY
)

add_executable(ncm-smtc src/main.cpp "${CMAKE_CURRENT_BINARY_DIR}/ncm-smtc.rc")
target_compile_definitions(ncm-smtc PRIVATE NCM_SMTC_VERSION="${PROJECT_VERSION}")
target_link_libraries(ncm-smtc PRIVATE ncm_smtc_runtime)

add_executable(ncm-smtcw WIN32 src/main_win.cpp "${CMAKE_CURRENT_BINARY_DIR}/ncm-smtcw.rc")
target_link_libraries(ncm-smtcw PRIVATE ncm_smtc_runtime user32 shell32)

if(NCM_SMTC_BUILD_TESTS)
    enable_testing()
    set(BOOST_UT_DISABLE_MODULE ON CACHE BOOL "" FORCE)
    FetchContent_Declare(
        ut
        GIT_REPOSITORY https://github.com/boost-ext/ut.git
        GIT_TAG v2.3.1
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(ut)

    add_executable(
        ncm_smtc_tests
        tests/test_main.cpp
        tests/test_cli.cpp
        tests/test_cdp_protocol.cpp
        tests/test_state.cpp
    )
    target_link_libraries(
        ncm_smtc_tests
        PRIVATE
            ncm_smtc_core
            Boost::ut
    )
    add_test(NAME ncm_smtc_tests COMMAND ncm_smtc_tests)
endif()

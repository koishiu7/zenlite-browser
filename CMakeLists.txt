cmake_minimum_required(VERSION 3.20)
project(zenlite LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Shared platform-neutral core library
add_library(zenlite_core STATIC
    core/storage.cpp
    core/memory_policy.cpp
)
target_include_directories(zenlite_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/core)

enable_testing()

if(WIN32)
    target_compile_definitions(zenlite_core PUBLIC NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(zenlite_core PRIVATE /W3 /utf-8)
    target_link_libraries(zenlite_core PUBLIC shell32 ole32)

    # Core unit tests (runs cleanly on Windows CI without GUI)
    add_executable(zenlite_tests tests/test_core.cpp)
    target_link_libraries(zenlite_tests PRIVATE zenlite_core)
    target_compile_options(zenlite_tests PRIVATE /W3 /utf-8)
    add_test(NAME zenlite_core_tests COMMAND zenlite_tests)

    # Locate WebView2 SDK (NuGet package passed via -DWEBVIEW2_DIR=... or auto-detected under packages/)
    set(WEBVIEW2_DIR "" CACHE PATH "Path to extracted Microsoft.Web.WebView2 NuGet package")
    if(NOT WEBVIEW2_DIR)
        file(GLOB _wv2_candidates "${CMAKE_CURRENT_SOURCE_DIR}/packages/Microsoft.Web.WebView2*")
        if(_wv2_candidates)
            list(GET _wv2_candidates 0 WEBVIEW2_DIR)
        endif()
    endif()

    if(WEBVIEW2_DIR AND EXISTS "${WEBVIEW2_DIR}/build/native/include/WebView2.h")
        add_executable(ZenLite WIN32
            windows/main.cpp
            windows/memory_sampler_win.cpp
            windows/adblock_win.cpp
            windows/engine_manager.cpp
            windows/tab_host.cpp
            windows/d2d_renderer.cpp
            windows/shell_window.cpp
            windows/zenlite.rc
            windows/app.manifest
        )
        target_include_directories(ZenLite PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/windows
            "${WEBVIEW2_DIR}/build/native/include"
        )
        target_compile_definitions(ZenLite PRIVATE NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
        target_compile_options(ZenLite PRIVATE /W3 /utf-8 /O2)
        target_link_libraries(ZenLite PRIVATE
            zenlite_core
            "${WEBVIEW2_DIR}/build/native/x64/WebView2LoaderStatic.lib"
            d2d1
            dwrite
            dwmapi
            psapi
            comctl32
            comdlg32
            shlwapi
            shell32
            ole32
            oleaut32
            version
            advapi32
            user32
            gdi32
        )
        message(STATUS "ZenLite-Win configured with WebView2 SDK: ${WEBVIEW2_DIR}")
    else()
        message(WARNING "WEBVIEW2_DIR not found; building zenlite_core and zenlite_tests only. Pass -DWEBVIEW2_DIR=<path> to build ZenLite.exe.")
    endif()
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(GTK4 REQUIRED IMPORTED_TARGET gtk4)
    pkg_check_modules(WEBKIT6 REQUIRED IMPORTED_TARGET webkitgtk-6.0)
    pkg_check_modules(CRYPTO REQUIRED IMPORTED_TARGET libcrypto)

    target_compile_options(zenlite_core PRIVATE -O2 -Wall -Wextra)

    add_executable(zenlite
        src/main.cpp
        src/memory_monitor.cpp
        src/password_vault.cpp
        src/browser_window.cpp
    )
    target_include_directories(zenlite PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(zenlite PRIVATE
        zenlite_core
        PkgConfig::GTK4
        PkgConfig::WEBKIT6
        PkgConfig::CRYPTO
    )
    target_compile_options(zenlite PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)

    add_executable(zenlite_tests
        tests/test_core.cpp
        src/password_vault.cpp
    )
    target_include_directories(zenlite_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(zenlite_tests PRIVATE zenlite_core PkgConfig::CRYPTO)
    target_compile_options(zenlite_tests PRIVATE -O2 -Wall -Wextra)
    add_test(NAME zenlite_core_tests COMMAND zenlite_tests)
endif()

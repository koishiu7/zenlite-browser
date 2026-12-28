cmake_minimum_required(VERSION 3.16)
project(zenlite LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(PkgConfig REQUIRED)
pkg_check_modules(GTK4 REQUIRED IMPORTED_TARGET gtk4)
pkg_check_modules(WEBKIT6 REQUIRED IMPORTED_TARGET webkitgtk-6.0)
pkg_check_modules(CRYPTO REQUIRED IMPORTED_TARGET libcrypto)

add_executable(zenlite
    src/main.cpp
    src/memory_monitor.cpp
    src/storage.cpp
    src/password_vault.cpp
    src/browser_window.cpp
)

target_link_libraries(zenlite PRIVATE
    PkgConfig::GTK4
    PkgConfig::WEBKIT6
    PkgConfig::CRYPTO
)

target_compile_options(zenlite PRIVATE
    -O2
    -Wall
    -Wextra
    -Wno-unused-parameter
)

enable_testing()
add_executable(zenlite_tests
    tests/test_core.cpp
    src/storage.cpp
    src/password_vault.cpp
)
target_link_libraries(zenlite_tests PRIVATE PkgConfig::CRYPTO)
target_compile_options(zenlite_tests PRIVATE -O2 -Wall -Wextra)
add_test(NAME zenlite_core_tests COMMAND zenlite_tests)

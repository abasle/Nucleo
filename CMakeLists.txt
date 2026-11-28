cmake_minimum_required(VERSION 3.21)
project(Nucleo VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

find_package(Qt6 6.11 REQUIRED COMPONENTS Core Network Sql HttpServer Widgets Test)

# Paths baked into the build for development; overridden by nucleo.conf when installed.
set(NUCLEO_API_VERSION 1)

include(cmake/MariaDbDriver.cmake)

add_subdirectory(src/core)
add_subdirectory(src/tools)
add_subdirectory(src/run)
add_subdirectory(src/engine)
add_subdirectory(src/gui)
add_subdirectory(src/launch)
add_subdirectory(src/service)
add_subdirectory(examples/demo)

enable_testing()
add_subdirectory(tests)

install(EXPORT NucleoTargets NAMESPACE Nucleo:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/Nucleo)
configure_package_config_file(cmake/NucleoConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/NucleoConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/Nucleo)
write_basic_package_version_file(${CMAKE_CURRENT_BINARY_DIR}/NucleoConfigVersion.cmake
    VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/NucleoConfig.cmake ${CMAKE_CURRENT_BINARY_DIR}/NucleoConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/Nucleo)

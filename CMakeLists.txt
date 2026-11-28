cmake_minimum_required(VERSION 3.21)
project(Nucleo VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

# Installed programs find Nucleo's libraries in <prefix>/lib (an install on shared storage, read by
# the SLURM nodes too). NUCLEO_BUNDLE_QT=ON (production): Qt's runtime libraries and the SQLite driver
# are copied into the root-owned prefix and nothing is loaded from the Qt installation, which is
# writable by others on nusbf. OFF (development): the Qt installation's own path is used.
option(NUCLEO_BUNDLE_QT "Install Qt's runtime libraries with Nucleo and load nothing from the Qt installation" OFF)
set(CMAKE_INSTALL_RPATH "${CMAKE_INSTALL_FULL_LIBDIR}")
if(NUCLEO_BUNDLE_QT)
    set(CMAKE_INSTALL_RPATH_USE_LINK_PATH FALSE)
else()
    set(CMAKE_INSTALL_RPATH_USE_LINK_PATH TRUE)
endif()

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

if(NUCLEO_BUNDLE_QT)
    get_target_property(_qt_core_lib Qt6::Core IMPORTED_LOCATION_RELEASE)
    if(NOT _qt_core_lib)
        get_target_property(_qt_core_lib Qt6::Core IMPORTED_LOCATION_RELWITHDEBINFO)
    endif()
    get_filename_component(_qt_lib_dir "${_qt_core_lib}" DIRECTORY)
    install(CODE "
        file(GET_RUNTIME_DEPENDENCIES
            EXECUTABLES \"\$<TARGET_FILE:nucleo>\" \"\$<TARGET_FILE:nucleo-run>\" \"\$<TARGET_FILE:nucleo-launch>\"
            LIBRARIES \"\$<TARGET_FILE:nucleo-gui>\"
            DIRECTORIES \"${_qt_lib_dir}\"
            RESOLVED_DEPENDENCIES_VAR _deps
            POST_INCLUDE_REGEXES \".*/libQt6.*\" \".*/libicu.*\"
            POST_EXCLUDE_REGEXES \".*\")
        foreach(_d \${_deps})
            file(INSTALL \${_d} DESTINATION \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_LIBDIR}\" FOLLOW_SYMLINK_CHAIN)
        endforeach()")
    install(FILES $<TARGET_FILE:Qt6::QSQLiteDriverPlugin> DESTINATION ${CMAKE_INSTALL_LIBDIR}/nucleo/plugins/sqldrivers)
endif()

install(EXPORT NucleoTargets NAMESPACE Nucleo:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/Nucleo)
configure_package_config_file(cmake/NucleoConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/NucleoConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/Nucleo)
write_basic_package_version_file(${CMAKE_CURRENT_BINARY_DIR}/NucleoConfigVersion.cmake
    VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/NucleoConfig.cmake ${CMAKE_CURRENT_BINARY_DIR}/NucleoConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/Nucleo)

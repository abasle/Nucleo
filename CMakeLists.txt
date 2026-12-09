cmake_minimum_required(VERSION 3.21)
project(Nucleo VERSION 0.28.0 LANGUAGES CXX)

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

# The instrument libraries (nucleo-agent, nucleo-app) and the instrument template need only Qt >= 6.8
# and C++17, and build on Linux and on Windows/MSVC (the instrument PCs use Qt 6.8.3). The service, the
# job libraries and their tests need Linux and Qt 6.11 (Qt HTTP Server, the MariaDB driver).
if(WIN32)
    set(_nucleo_service_default OFF)
else()
    set(_nucleo_service_default ON)
endif()
option(NUCLEO_BUILD_SERVICE "Build the Nucleo service and the job libraries (Linux, Qt 6.11)" ${_nucleo_service_default})
option(NUCLEO_BUILD_TEMPLATE "Build the instrument template (templates/instrument)" ON)

if(NUCLEO_BUILD_SERVICE)
    set(NUCLEO_QT_MIN 6.11)
    find_package(Qt6 6.11 REQUIRED COMPONENTS Core Gui Network Sql HttpServer WebSockets Widgets Test)
else()
    set(NUCLEO_QT_MIN 6.8)
    find_package(Qt6 6.8 REQUIRED COMPONENTS Core Network Widgets Test)
endif()

# Paths baked into the build for development; overridden by nucleo.conf when installed.
set(NUCLEO_API_VERSION 1)

enable_testing()
add_subdirectory(src/agent)
add_subdirectory(src/app)
add_subdirectory(tests/instrument-libs)

if(NUCLEO_BUILD_SERVICE)
    include(cmake/MariaDbDriver.cmake)
    include(cmake/ImageFormats.cmake)
    add_subdirectory(src/core)
    add_subdirectory(src/uic)
    add_subdirectory(src/tools)
    add_subdirectory(src/run)
    add_subdirectory(src/engine)
    add_subdirectory(src/gui)
    add_subdirectory(src/launch)
    add_subdirectory(src/ai)
    add_subdirectory(src/service)
    add_subdirectory(examples/demo)
    add_subdirectory(tests)
endif()

if(NUCLEO_BUILD_TEMPLATE)
    add_subdirectory(templates/instrument)
endif()

if(NUCLEO_BUILD_SERVICE AND NUCLEO_BUNDLE_QT)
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
endif()
if(NUCLEO_BUILD_SERVICE)
    # The service loads plugins only from its own folder (also "nucleo --local" on a workstation).
    install(FILES $<TARGET_FILE:Qt6::QSQLiteDriverPlugin> DESTINATION ${CMAKE_INSTALL_LIBDIR}/nucleo/plugins/sqldrivers)
    # Documentation for the app sessions, who build against the installed Nucleo (design §16 Q5).
    install(FILES docs/tools-guide.md docs/gui-guide.md docs/api.md docs/job-folder.md docs/design.md docs/ai-link.md docs/app-tables.md docs/training-store.md docs/adopt.md docs/ui-screens.md tests/screens/expressions.json
                  CHANGELOG.md DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/nucleo)
    # A complete app built against the installed Nucleo (tools program, registration, window): the example to copy.
    install(DIRECTORY examples/app/ DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/nucleo/examples/app)
endif()

install(EXPORT NucleoTargets NAMESPACE Nucleo:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/Nucleo)
configure_package_config_file(cmake/NucleoConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/NucleoConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/Nucleo)
write_basic_package_version_file(${CMAKE_CURRENT_BINARY_DIR}/NucleoConfigVersion.cmake
    VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/NucleoConfig.cmake ${CMAKE_CURRENT_BINARY_DIR}/NucleoConfigVersion.cmake
    cmake/NucleoScreens.cmake DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/Nucleo)

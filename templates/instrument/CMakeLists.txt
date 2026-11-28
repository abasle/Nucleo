# Template instrument program on Nucleo (docs/instrument-apps.md §10): a simulated chiller.
# Copy this folder to start a new instrument; rename "chiller" everywhere.
#   chiller_devices  the device drivers (blocking calls; here a simulator)
#   chiller_core     state, commands, polling: everything the program does, no window, no network
#   chillerd         the server: runs at sign-in, owns the devices, serves the local link and talks to Nucleo
#   chillerctl       command-line client of the server
#   chiller          the window: a client only; starts chillerd when it is not running
# One top-level CMake project, one build, one Qt Creator project (open this CMakeLists.txt).
cmake_minimum_required(VERSION 3.21)
project(Chiller VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

if(NOT TARGET Nucleo::Agent)
    # Built on its own: Nucleo's instrument libraries are installed on this machine (Qt >= 6.8).
    find_package(Qt6 6.8 REQUIRED COMPONENTS Core Network Widgets Test)
    find_package(Nucleo 0.1 REQUIRED)
    enable_testing()
endif()

# The programs sit together, in the build as when installed: the window and chillerctl start chillerd
# from their own folder.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR}/bin)

add_subdirectory(src/devices)
add_subdirectory(src/core)
add_subdirectory(src/server)
add_subdirectory(src/ctl)
add_subdirectory(src/gui)
add_subdirectory(tests)

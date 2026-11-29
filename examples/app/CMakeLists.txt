# "sample": a complete app on Nucleo, built against the INSTALLED Nucleo (not inside Nucleo's build).
# Copy this folder to start an app. It shows the layout every app follows (docs: tools-guide.md, gui-guide.md):
#   sample-tools   the tools program (tasks and quick requests; no window)
#   sample         the window (a client of Nucleo; also --selftest, used by Nucleo's SDK check)
#   apps/sample.json  the registration, generated with this build's paths (for `nucleo --local --apps <build>/apps`)
#
#   cmake -S . -B build -G Ninja -DCMAKE_PREFIX_PATH="<Qt 6.11>;<Nucleo prefix>" && cmake --build build
cmake_minimum_required(VERSION 3.21)
project(NucleoSample VERSION 1.0.0 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Nucleo 0.2 REQUIRED COMPONENTS Tools Gui)

add_executable(sample-tools src/sample-tools.cpp)
target_link_libraries(sample-tools PRIVATE Nucleo::Tools)

add_executable(sample src/sample-window.cpp)
target_link_libraries(sample PRIVATE Nucleo::Gui)

# Registration for development: tools program and tasks from this build and source tree.
# An installed app writes the same file with its installed paths, and the admin copies it to /etc/nucleo/apps.
set(SAMPLE_SHARE ${CMAKE_CURRENT_SOURCE_DIR})
configure_file(sample.json.in ${CMAKE_BINARY_DIR}/apps/sample.json.tmp @ONLY)
file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/apps/sample.json INPUT ${CMAKE_BINARY_DIR}/apps/sample.json.tmp)

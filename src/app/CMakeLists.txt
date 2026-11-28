# nucleo-app: the skeleton every instrument program is built on (docs/instrument-apps.md): local link,
# command registry, typed state, JSON log, runtime configuration, worker threads for blocking drivers.
# Qt >= 6.8 Core + Network, C++17; builds on Linux and Windows/MSVC. Static (no export macros needed).
set(NUCLEO_APP_HEADERS include/nucleo/app/LocalLink.h include/nucleo/app/CommandRegistry.h
    include/nucleo/app/StateStore.h include/nucleo/app/JsonLog.h include/nucleo/app/AppConfig.h
    include/nucleo/app/Worker.h include/nucleo/app/Devices.h)
add_library(nucleo-app STATIC LocalLink.cpp CommandRegistry.cpp StateStore.cpp JsonLog.cpp AppConfig.cpp Worker.cpp Devices.cpp
    ${NUCLEO_APP_HEADERS})
add_library(Nucleo::App ALIAS nucleo-app)
target_include_directories(nucleo-app PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_link_libraries(nucleo-app PUBLIC Qt6::Core Qt6::Network)
set_target_properties(nucleo-app PROPERTIES EXPORT_NAME App POSITION_INDEPENDENT_CODE ON)
install(TARGETS nucleo-app EXPORT NucleoTargets)
install(DIRECTORY include/nucleo DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

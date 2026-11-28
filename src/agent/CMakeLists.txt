# nucleo-agent: the instrument side of the Nucleo instrument channel (docs/instrument-agent.md,
# docs/instrument-apps.md). Qt >= 6.8 Core + Network, C++17; builds on Linux and Windows/MSVC.
# Static, so that it needs no export macros on Windows.
set(NUCLEO_AGENT_HEADERS include/nucleo/agent/Sign.h include/nucleo/agent/AgentConfig.h
    include/nucleo/agent/Outbox.h include/nucleo/agent/Agent.h)
add_library(nucleo-agent STATIC Sign.cpp AgentConfig.cpp Outbox.cpp Agent.cpp ${NUCLEO_AGENT_HEADERS})
add_library(Nucleo::Agent ALIAS nucleo-agent)
target_include_directories(nucleo-agent PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_link_libraries(nucleo-agent PUBLIC Qt6::Core Qt6::Network)
set_target_properties(nucleo-agent PROPERTIES EXPORT_NAME Agent POSITION_INDEPENDENT_CODE ON)
install(TARGETS nucleo-agent EXPORT NucleoTargets)
install(DIRECTORY include/nucleo DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

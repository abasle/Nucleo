add_library(nucleo-tools SHARED TaskLog.cpp TaskContext.cpp ToolsProgram.cpp)
add_library(Nucleo::Tools ALIAS nucleo-tools)
target_include_directories(nucleo-tools PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_link_libraries(nucleo-tools PUBLIC nucleo-core)
set_target_properties(nucleo-tools PROPERTIES VERSION ${PROJECT_VERSION} SOVERSION ${PROJECT_VERSION_MAJOR} EXPORT_NAME Tools)
install(TARGETS nucleo-tools EXPORT NucleoTargets)
install(DIRECTORY include/nucleo DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

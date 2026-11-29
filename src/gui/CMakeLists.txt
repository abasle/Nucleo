set(NUCLEO_GUI_CLASSES NucleoClient Theme ParameterForm JobCard JobView ProjectList JobBoard NewJobDialog Connection JobWatcher ProjectWatcher)
set(NUCLEO_GUI_SOURCES)
foreach(c ${NUCLEO_GUI_CLASSES})
    # Headers listed so that AUTOMOC sees them (they are not beside the sources).
    list(APPEND NUCLEO_GUI_SOURCES ${c}.cpp include/nucleo/gui/${c}.h)
endforeach()
add_library(nucleo-gui SHARED ${NUCLEO_GUI_SOURCES})
add_library(Nucleo::Gui ALIAS nucleo-gui)
target_include_directories(nucleo-gui PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_link_libraries(nucleo-gui PUBLIC nucleo-core Qt6::Widgets Qt6::Network)
# The nucleo program installed with this library: what Connection starts for "--local".
target_compile_definitions(nucleo-gui PRIVATE NUCLEO_INSTALLED_NUCLEO="${CMAKE_INSTALL_FULL_BINDIR}/nucleo")
set_target_properties(nucleo-gui PROPERTIES VERSION ${PROJECT_VERSION} SOVERSION ${PROJECT_VERSION_MAJOR} EXPORT_NAME Gui)
install(TARGETS nucleo-gui EXPORT NucleoTargets)
install(DIRECTORY include/nucleo DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

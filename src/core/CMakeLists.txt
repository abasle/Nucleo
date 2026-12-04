configure_file(Version.h.in ${CMAKE_CURRENT_BINARY_DIR}/include/nucleo/core/Version.h)
add_library(nucleo-core SHARED
    JobState.cpp Job.cpp Project.cpp Commands.cpp JsonFile.cpp Time.cpp Paths.cpp TaskSpec.cpp Registration.cpp Skill.cpp AppTable.cpp TrainingCases.cpp ScreenExpr.cpp UiConvert.cpp ScreenCheck.cpp)
add_library(Nucleo::Core ALIAS nucleo-core)
target_include_directories(nucleo-core PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_link_libraries(nucleo-core PUBLIC Qt6::Core)
set_target_properties(nucleo-core PROPERTIES VERSION ${PROJECT_VERSION} SOVERSION ${PROJECT_VERSION_MAJOR} EXPORT_NAME Core)
install(TARGETS nucleo-core EXPORT NucleoTargets)
install(DIRECTORY include/nucleo DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/include/nucleo/core/Version.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/nucleo/core)

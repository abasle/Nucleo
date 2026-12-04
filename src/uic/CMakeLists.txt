# nucleo-uic: a program's Qt Creator .ui files -> MFF screens, with the build check of their bindings
# (docs/ui-screens.md §2, §4.8). Qt Core only. Used by nucleo_add_screens() (cmake/NucleoScreens.cmake).
add_executable(nucleo-uic main.cpp)
add_executable(Nucleo::uic ALIAS nucleo-uic)
target_link_libraries(nucleo-uic PRIVATE nucleo-core)
set_target_properties(nucleo-uic PROPERTIES EXPORT_NAME uic)
install(TARGETS nucleo-uic EXPORT NucleoTargets)

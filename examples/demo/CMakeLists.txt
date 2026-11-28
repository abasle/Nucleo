# Test app for Nucleo itself: one task (count) and one quick request (hello). Not installed.
add_executable(demo-tools demo-tools.cpp)
target_link_libraries(demo-tools PRIVATE nucleo-tools)
set(DEMO_TOOLS_PROGRAM $<TARGET_FILE:demo-tools>)
file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/apps/demo.json CONTENT "{
  \"schema\": 1,
  \"app\": \"demo\",
  \"name\": \"Nucleo demo\",
  \"version\": \"${PROJECT_VERSION}\",
  \"nucleo_min_version\": \"${PROJECT_VERSION}\",
  \"tools_program\": \"$<TARGET_FILE:demo-tools>\",
  \"tasks_dir\": \"${CMAKE_CURRENT_SOURCE_DIR}/tasks\",
  \"project_model\": \"many_jobs\",
  \"main_task\": null,
  \"theme\": {\"primary\": \"#4a5568\"},
  \"quick_requests\": [\"hello\"],
  \"environment\": {\"modules\": [], \"vars\": {\"OMP_NUM_THREADS\": \"\${cpus}\"}}
}
")

# Demo window on nucleo-gui. --screenshot <png> grabs the window (used to check the GUI offscreen).
add_executable(demo-window demo-window.cpp)
target_link_libraries(demo-window PRIVATE nucleo-gui)

# Optional install of the demo app, for the production acceptance test (docs/install.md §7):
# <prefix>/bin/demo-tools, <prefix>/share/nucleo/demo/demo.json (copy it to /etc/nucleo/apps to enable).
option(NUCLEO_INSTALL_DEMO "Install demo-tools and its registration (acceptance test)" OFF)
if(NUCLEO_INSTALL_DEMO)
    install(TARGETS demo-tools)
    install(DIRECTORY tasks/ DESTINATION ${CMAKE_INSTALL_DATADIR}/nucleo/demo/tasks)
    file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/install-demo.json CONTENT "{
  \"schema\": 1, \"app\": \"demo\", \"name\": \"Nucleo demo\", \"version\": \"${PROJECT_VERSION}\",
  \"nucleo_min_version\": \"${PROJECT_VERSION}\",
  \"tools_program\": \"${CMAKE_INSTALL_FULL_BINDIR}/demo-tools\",
  \"tasks_dir\": \"${CMAKE_INSTALL_FULL_DATADIR}/nucleo/demo/tasks\",
  \"project_model\": \"many_jobs\", \"main_task\": null, \"theme\": {\"primary\": \"#4a5568\"},
  \"quick_requests\": [\"hello\"], \"environment\": {\"modules\": [], \"vars\": {\"OMP_NUM_THREADS\": \"\${cpus}\"}}
}
")
    install(FILES ${CMAKE_BINARY_DIR}/install-demo.json DESTINATION ${CMAKE_INSTALL_DATADIR}/nucleo/demo RENAME demo.json)
endif()

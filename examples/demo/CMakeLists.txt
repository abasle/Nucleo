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

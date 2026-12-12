# AI examples relay test (tests/ai_examples_test.py): a tools program and its registration, in their own apps folder.
add_executable(examples-tools examples-tools.cpp)
target_link_libraries(examples-tools PRIVATE nucleo-tools)
file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/examples-pics)
file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/apps-examples/examplestest.json CONTENT "{
  \"schema\": 1,
  \"app\": \"examplestest\",
  \"name\": \"AI examples test\",
  \"version\": \"${PROJECT_VERSION}\",
  \"nucleo_min_version\": \"${PROJECT_VERSION}\",
  \"tools_program\": \"$<TARGET_FILE:examples-tools>\",
  \"tasks_dir\": \"${CMAKE_CURRENT_SOURCE_DIR}/tasks\",
  \"project_model\": \"many_jobs\",
  \"quick_requests\": [\"send\"],
  \"file_roots\": {\"pics\": \"${CMAKE_BINARY_DIR}/examples-pics\"},
  \"ai_source\": \"crystaleye\"
}
")

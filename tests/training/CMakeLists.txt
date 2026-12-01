# AI training-data store test (tests/training_test.py): a tools program and its registration, in their own apps folder.
add_executable(training-tools training-tools.cpp)
target_link_libraries(training-tools PRIVATE nucleo-tools)
file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/training-pics)
file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/apps-training/traintest.json CONTENT "{
  \"schema\": 1,
  \"app\": \"traintest\",
  \"name\": \"Training store test\",
  \"version\": \"${PROJECT_VERSION}\",
  \"nucleo_min_version\": \"${PROJECT_VERSION}\",
  \"tools_program\": \"$<TARGET_FILE:training-tools>\",
  \"tasks_dir\": \"${CMAKE_CURRENT_SOURCE_DIR}/tasks\",
  \"project_model\": \"many_jobs\",
  \"quick_requests\": [\"mark\"],
  \"file_roots\": {\"pics\": \"${CMAKE_BINARY_DIR}/training-pics\"},
  \"training_cases\": [\"crystal_drop\", \"cryoem_atlas\", \"cryoem_square\"]
}
")

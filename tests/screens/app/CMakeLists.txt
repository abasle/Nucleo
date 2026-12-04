# Screens test (tests/screens_test.py): a tools program, its registration and its screens built with nucleo_add_screens.
add_executable(screen-tools screen-tools.cpp)
target_link_libraries(screen-tools PRIVATE nucleo-tools)
file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/screens-pics ${CMAKE_BINARY_DIR}/screens-private)
set(_reg "${CMAKE_BINARY_DIR}/apps-screens/screentest.json")
file(GENERATE OUTPUT ${_reg} CONTENT "{
  \"schema\": 1,
  \"app\": \"screentest\",
  \"name\": \"Screens test\",
  \"version\": \"${PROJECT_VERSION}\",
  \"nucleo_min_version\": \"${PROJECT_VERSION}\",
  \"tools_program\": \"$<TARGET_FILE:screen-tools>\",
  \"tasks_dir\": \"${CMAKE_CURRENT_SOURCE_DIR}/tasks\",
  \"project_model\": \"many_jobs\",
  \"quick_requests\": [\"ping\", \"items\", \"refuse\", \"secret\", \"whoami\"],
  \"file_roots\": {\"pics\": \"${CMAKE_BINARY_DIR}/screens-pics\", \"private\": \"${CMAKE_BINARY_DIR}/screens-private\"},
  \"screens_dir\": \"${CMAKE_CURRENT_BINARY_DIR}/screentest-screens\"
}
")
include(${PROJECT_SOURCE_DIR}/cmake/NucleoScreens.cmake)
nucleo_add_screens(screentest-screens APP screentest VERSION ${PROJECT_VERSION} REGISTRATION ${_reg}
    BINDINGS ${CMAKE_CURRENT_SOURCE_DIR}/bind TASKS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/tasks
    UI ${CMAKE_CURRENT_SOURCE_DIR}/main.ui ${CMAKE_CURRENT_SOURCE_DIR}/side.ui ${CMAKE_CURRENT_SOURCE_DIR}/extra.ui
    NO_INSTALL)

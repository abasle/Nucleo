# nucleo-ai: the tools program of the built-in "ai" app (docs/ai-link.md §4). QImage resizes images (no window).
add_executable(nucleo-ai nucleo-ai.cpp)
target_link_libraries(nucleo-ai PRIVATE nucleo-tools Qt6::Gui)
install(TARGETS nucleo-ai)

# The skills shipped with Nucleo (examples the facility can copy into its own skills folder).
install(DIRECTORY ${PROJECT_SOURCE_DIR}/skills/ DESTINATION ${CMAKE_INSTALL_DATADIR}/nucleo/ai-skills)

# The "ai" app's registration. Development: build/apps/ai.json, skills from the source tree.
file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/apps/ai.json CONTENT "{
  \"schema\": 1,
  \"app\": \"ai\",
  \"name\": \"AI\",
  \"version\": \"${PROJECT_VERSION}\",
  \"nucleo_min_version\": \"${PROJECT_VERSION}\",
  \"tools_program\": \"$<TARGET_FILE:nucleo-ai>\",
  \"skills_dirs\": [\"${PROJECT_SOURCE_DIR}/skills\"],
  \"project_model\": \"many_jobs\",
  \"main_task\": null,
  \"theme\": {\"primary\": \"#6b46c1\"},
  \"quick_requests\": [],
  \"environment\": {\"modules\": [], \"vars\": {}}
}
")
# Installed: <prefix>/share/nucleo/apps-available/ai.json (copy it to /etc/nucleo/apps and set its skills_dirs).
file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/install-ai.json CONTENT "{
  \"schema\": 1, \"app\": \"ai\", \"name\": \"AI\", \"version\": \"${PROJECT_VERSION}\",
  \"nucleo_min_version\": \"${PROJECT_VERSION}\",
  \"tools_program\": \"${CMAKE_INSTALL_FULL_BINDIR}/nucleo-ai\",
  \"skills_dirs\": [\"/etc/nucleo/ai-skills\"],
  \"project_model\": \"many_jobs\", \"main_task\": null, \"theme\": {\"primary\": \"#6b46c1\"},
  \"quick_requests\": [], \"environment\": {\"modules\": [], \"vars\": {}}
}
")
install(FILES ${CMAKE_BINARY_DIR}/install-ai.json DESTINATION ${CMAKE_INSTALL_DATADIR}/nucleo/apps-available RENAME ai.json)

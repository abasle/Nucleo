add_executable(tst_core tst_core.cpp)
target_link_libraries(tst_core PRIVATE nucleo-core Qt6::Test)
add_test(NAME core COMMAND tst_core)

add_executable(tst_engine tst_engine.cpp)
target_link_libraries(tst_engine PRIVATE nucleo-engine Qt6::Test)
add_dependencies(tst_engine nucleo-run nucleo-launch demo-tools nucleo-ai nucleo-sqldriver-mariadb)
target_compile_definitions(tst_engine PRIVATE
    NUCLEO_RUN="$<TARGET_FILE:nucleo-run>"
    NUCLEO_LAUNCH="$<TARGET_FILE:nucleo-launch>"
    DEMO_TOOLS="$<TARGET_FILE:demo-tools>"
    PLUGIN_DIR="${NUCLEO_PLUGIN_DIR}"
    DEMO_APPS_DIR="${CMAKE_BINARY_DIR}/apps"
    TEST_STORAGE_PARENT="${CMAKE_BINARY_DIR}")
add_test(NAME engine COMMAND tst_engine)

add_executable(tst_gui tst_gui.cpp)
target_link_libraries(tst_gui PRIVATE nucleo-gui Qt6::Test)
add_test(NAME gui COMMAND tst_gui)
set_tests_properties(gui PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_subdirectory(tables)
add_executable(tst_tables tst_tables.cpp)
target_link_libraries(tst_tables PRIVATE nucleo-engine Qt6::Test)
add_dependencies(tst_tables nucleo-run nucleo-launch tables-tools nucleo-sqldriver-mariadb)
target_compile_definitions(tst_tables PRIVATE
    NUCLEO_RUN="$<TARGET_FILE:nucleo-run>"
    NUCLEO_LAUNCH="$<TARGET_FILE:nucleo-launch>"
    PLUGIN_DIR="${NUCLEO_PLUGIN_DIR}"
    TABLES_APPS_DIR="${CMAKE_BINARY_DIR}/apps-tables"
    TEST_STORAGE_PARENT="${CMAKE_BINARY_DIR}")
add_test(NAME tables COMMAND tst_tables)

# Service clients (MFF's backend) against a service of this build (docs/api.md §2-3).
add_test(NAME clients COMMAND python3 ${CMAKE_SOURCE_DIR}/tests/clients_test.py ${CMAKE_BINARY_DIR})

# Projects placed outside the root: move (also to another file system, /tmp), copy, archive, delete, re-point.
add_test(NAME projects COMMAND python3 ${CMAKE_SOURCE_DIR}/tests/projects_test.py ${CMAKE_BINARY_DIR} /tmp)

# AI training-data store (docs/training-store.md): API, agents, quick requests and jobs, against a service of this build.
add_subdirectory(training)
add_subdirectory(screens/app)
add_test(NAME training COMMAND python3 ${CMAKE_SOURCE_DIR}/tests/training_test.py ${CMAKE_BINARY_DIR})

# AI examples relayed to mff-ai's intake (docs/ai-examples.md): agents, the API, quick requests and jobs, a stand-in intake.
add_subdirectory(examples)
add_test(NAME ai_examples COMMAND python3 ${CMAKE_SOURCE_DIR}/tests/ai_examples_test.py ${CMAKE_BINARY_DIR})

# Adopting another program's project and job folders (docs/adopt.md): nucleo --local ... adopt.
add_test(NAME adopt COMMAND python3 ${CMAKE_SOURCE_DIR}/tests/adopt_test.py ${CMAKE_BINARY_DIR})

# Qt .ui screens (docs/ui-screens.md): nucleo-uic, the build check, the expression cases, and the serving on a local Nucleo.
add_test(NAME screens COMMAND python3 ${CMAKE_SOURCE_DIR}/tests/screens_test.py ${CMAKE_BINARY_DIR})

# Live video and AI live sessions (docs/instruments.md §9-11): the agent's WebSocket, frames, the ladder, AI turns
# against a fake of mff-ai's live routes, the HTTP fallback and the simulator's AI loop, on a service of this build.
add_test(NAME video COMMAND python3 ${CMAKE_SOURCE_DIR}/tests/video_test.py ${CMAKE_BINARY_DIR})

# Watches (docs/watches.md): an app's quick request polled, each new item posted once to a fake of mff-crystaleye's route.
add_test(NAME watch COMMAND python3 ${CMAKE_SOURCE_DIR}/tests/watch_test.py ${CMAKE_BINARY_DIR})

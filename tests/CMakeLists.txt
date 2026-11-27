add_executable(tst_core tst_core.cpp)
target_link_libraries(tst_core PRIVATE nucleo-core Qt6::Test)
add_test(NAME core COMMAND tst_core)

add_executable(tst_engine tst_engine.cpp)
target_link_libraries(tst_engine PRIVATE nucleo-engine Qt6::Test)
add_dependencies(tst_engine nucleo-run demo-tools)
target_compile_definitions(tst_engine PRIVATE
    NUCLEO_RUN="$<TARGET_FILE:nucleo-run>"
    DEMO_APPS_DIR="${CMAKE_BINARY_DIR}/apps"
    TEST_STORAGE_PARENT="${CMAKE_BINARY_DIR}")
add_test(NAME engine COMMAND tst_engine)

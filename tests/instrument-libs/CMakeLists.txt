# Tests of nucleo-agent and nucleo-app that need no Nucleo service (Linux and Windows).
add_executable(tst_agent tst_agent.cpp)
target_link_libraries(tst_agent PRIVATE nucleo-agent Qt6::Test)
add_test(NAME agent COMMAND tst_agent)

add_executable(tst_app tst_app.cpp)
target_link_libraries(tst_app PRIVATE nucleo-app Qt6::Test)
add_test(NAME app COMMAND tst_app)

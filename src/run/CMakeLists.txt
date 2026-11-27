add_executable(nucleo-run nucleo-run.cpp)
target_link_libraries(nucleo-run PRIVATE nucleo-core)
install(TARGETS nucleo-run)

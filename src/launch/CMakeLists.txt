# nucleo-launch: run by the service through sudo as the asking user (design §16 Q1).
# Installed to <prefix>/libexec/nucleo/nucleo-launch (root-owned, not writable by others).
add_executable(nucleo-launch nucleo-launch.cpp)
target_link_libraries(nucleo-launch PRIVATE nucleo-engine)
target_compile_definitions(nucleo-launch PRIVATE NUCLEO_LAUNCH_DEFAULT_CONFIG="/etc/nucleo/nucleo.conf")
install(TARGETS nucleo-launch DESTINATION ${CMAKE_INSTALL_LIBEXECDIR}/nucleo)

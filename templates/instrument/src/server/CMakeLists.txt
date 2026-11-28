add_executable(chillerd main.cpp ChillerServer.h ChillerServer.cpp)
target_compile_definitions(chillerd PRIVATE PROJECT_VERSION_STRING="${PROJECT_VERSION}")
target_link_libraries(chillerd PRIVATE chiller_core Nucleo::Agent Nucleo::App)

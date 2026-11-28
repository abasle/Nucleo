add_executable(chiller WIN32 main.cpp ChillerWindow.h ChillerWindow.cpp)
target_link_libraries(chiller PRIVATE Nucleo::App Qt6::Widgets)

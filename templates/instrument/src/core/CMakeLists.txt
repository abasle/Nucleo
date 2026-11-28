add_library(chiller_core STATIC ChillerCore.h ChillerCore.cpp)
target_include_directories(chiller_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(chiller_core PUBLIC chiller_devices Nucleo::App)

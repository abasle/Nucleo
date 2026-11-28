add_library(chiller_devices STATIC ChillerDevice.h ChillerDevice.cpp SimulatedChiller.h SimulatedChiller.cpp)
target_include_directories(chiller_devices PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(chiller_devices PUBLIC Qt6::Core)

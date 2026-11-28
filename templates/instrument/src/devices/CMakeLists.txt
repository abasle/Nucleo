add_library(chiller_devices STATIC ChillerBackend.h ChillerBackend.cpp SimulatedChiller.h SimulatedChiller.cpp)
target_include_directories(chiller_devices PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(chiller_devices PUBLIC Nucleo::App Qt6::Core)
# The allow-list is reviewed with the code and built in (":/chiller/allowlist.json"): it cannot be changed on the PC.
qt_add_resources(chiller_devices chiller_allowlist PREFIX /chiller FILES allowlist.json)

# The service's engine, as a static library shared by the nucleo program and the tests.
add_library(nucleo-engine STATIC
    Config.cpp ServiceLog.cpp RecordDb.cpp Recorder.cpp ProjectLock.cpp Launcher.cpp
    Engine.cpp EngineRun.cpp Check.cpp Adopt.cpp Api.cpp Instruments.cpp InstrumentLog.cpp InstrumentDb.cpp SimulatedTem.cpp AiHub.cpp TableIo.cpp TrainingStore.cpp ApiTraining.cpp AiExamples.cpp ApiExamples.cpp TrainingBank.cpp AppEvents.cpp ImagePreview.cpp
    Video.cpp AiLive.cpp AgentSocket.cpp Watches.cpp)
target_include_directories(nucleo-engine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(nucleo-engine PUBLIC nucleo-core Qt6::Gui Qt6::Sql Qt6::Network Qt6::HttpServer Qt6::WebSockets)

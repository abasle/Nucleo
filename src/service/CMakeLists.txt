add_executable(nucleo main.cpp)
target_link_libraries(nucleo PRIVATE nucleo-engine)
add_dependencies(nucleo nucleo-sqldriver-mariadb nucleo-imageformat-tiff nucleo-launch nucleo-run nucleo-ai)
# The service loads plugins only from Nucleo's own plugin folder: the SQLite driver goes there too.
add_custom_command(TARGET nucleo POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
    $<TARGET_FILE:Qt6::QSQLiteDriverPlugin> ${NUCLEO_PLUGIN_DIR}/sqldrivers/$<TARGET_FILE_NAME:Qt6::QSQLiteDriverPlugin>)
install(TARGETS nucleo)

# Development configuration: build/nucleo-dev.conf (storage, logs and apps inside the build folder).
set(NUCLEO_DEV_STORAGE ${CMAKE_BINARY_DIR}/dev-storage)
file(MAKE_DIRECTORY ${NUCLEO_DEV_STORAGE})
file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/nucleo-dev.conf CONTENT "[storage]
root=${NUCLEO_DEV_STORAGE}
[http]
listen=0.0.0.0
port=8741
allowed_networks=127.0.0.1/32, 192.168.1.0/24
[mariadb]
host=localhost
port=3306
user=namlb
password_file=
socket=/run/mysqld/mysqld.sock
database_prefix=nucleodev_
[apps]
registration_dirs=${CMAKE_BINARY_DIR}/apps
[local]
max_cpus=4
max_jobs=4
max_gpus=0
[slurm]
poll_interval_s=5
lost_after_s=600
[instruments]
dir=${CMAKE_BINARY_DIR}/dev-instruments
[access]
admins=namlb
users_group=DomainUsers
[ai]
endpoint=http://127.0.0.1:8799/api/ai/internal
token_file=${CMAKE_BINARY_DIR}/dev-ai.token
allowed_hosts=127.0.0.1
max_jobs=2
wait_s=60
[paths]
nucleo_run=$<TARGET_FILE:nucleo-run>
plugins=${NUCLEO_PLUGIN_DIR}
nucleo_launch=$<TARGET_FILE:nucleo-launch>
")

# Development AI link (docs/ai-link.md): a fake mff-ai endpoint (tests/ai_fake_endpoint.py) on port 8799,
# with a token generated once per build folder (never committed).
if(NOT EXISTS ${CMAKE_BINARY_DIR}/dev-ai.token)
    execute_process(COMMAND openssl rand -hex 24 OUTPUT_FILE ${CMAKE_BINARY_DIR}/dev-ai.token COMMAND_ERROR_IS_FATAL ANY)
    file(CHMOD ${CMAKE_BINARY_DIR}/dev-ai.token PERMISSIONS OWNER_READ OWNER_WRITE)
endif()

# Development instruments (docs/instruments.md §1): one registration file and one key per instrument in
# build/dev-instruments; their data goes to <dev storage>/.nucleo/instruments. "temcontrol" and
# "scouteum" are real agent slots, "chiller" the template instrument's, that stay offline until an agent connects (also used by the tests);
# "temcontrol-sim" is the built-in simulator. Keys are generated once per build folder (never committed).
set(NUCLEO_DEV_INSTRUMENTS ${CMAKE_BINARY_DIR}/dev-instruments)
file(MAKE_DIRECTORY ${NUCLEO_DEV_INSTRUMENTS})
foreach(inst temcontrol scouteum chiller)
    if(NOT EXISTS ${NUCLEO_DEV_INSTRUMENTS}/${inst}.key)
        execute_process(COMMAND openssl rand -base64 32 OUTPUT_FILE ${NUCLEO_DEV_INSTRUMENTS}/${inst}.key COMMAND_ERROR_IS_FATAL ANY)
        file(CHMOD ${NUCLEO_DEV_INSTRUMENTS}/${inst}.key PERMISSIONS OWNER_READ OWNER_WRITE)
    endif()
endforeach()
file(WRITE ${NUCLEO_DEV_INSTRUMENTS}/temcontrol.json "{\"title\": \"TemControl\", \"agent_networks\": [\"192.168.1.0/24\", \"127.0.0.1/32\"],
 \"controllers\": [\"namlb\"], \"default_timeout_s\": 60, \"ack_timeout_s\": 10}
")
file(WRITE ${NUCLEO_DEV_INSTRUMENTS}/scouteum.json "{\"title\": \"Scouteum\", \"agent_networks\": [\"127.0.0.1/32\"],
 \"controllers\": [\"namlb\"], \"default_timeout_s\": 60, \"ack_timeout_s\": 10}
")
file(WRITE ${NUCLEO_DEV_INSTRUMENTS}/chiller.json "{\"title\": \"Chiller (template instrument)\", \"agent_networks\": [\"127.0.0.1/32\"],
 \"controllers\": [\"namlb\"], \"default_timeout_s\": 30, \"ack_timeout_s\": 10}
")
file(WRITE ${NUCLEO_DEV_INSTRUMENTS}/temcontrol-sim.json "{\"title\": \"TemControl (simulated)\", \"simulator\": \"tem\",
 \"controllers\": [\"namlb\"], \"default_timeout_s\": 60, \"ack_timeout_s\": 10}
")

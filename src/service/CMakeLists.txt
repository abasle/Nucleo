add_executable(nucleo main.cpp)
target_link_libraries(nucleo PRIVATE nucleo-engine)
add_dependencies(nucleo nucleo-sqldriver-mariadb nucleo-launch nucleo-run)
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
[logs]
dir=${CMAKE_BINARY_DIR}/dev-logs
[instruments]
config=${CMAKE_BINARY_DIR}/instruments-dev.json
[access]
admins=namlb
users_group=DomainUsers
[paths]
nucleo_run=$<TARGET_FILE:nucleo-run>
plugins=${NUCLEO_PLUGIN_DIR}
nucleo_launch=$<TARGET_FILE:nucleo-launch>
")

# Development instruments (docs/instruments.md): the simulator, and a real "temcontrol" slot that stays
# offline until TemControl connects. Its key is generated once per build folder (never committed).
set(NUCLEO_DEV_INSTRUMENTS ${CMAKE_BINARY_DIR}/dev-instruments)
file(MAKE_DIRECTORY ${NUCLEO_DEV_INSTRUMENTS})
if(NOT EXISTS ${NUCLEO_DEV_INSTRUMENTS}/temcontrol.key)
    execute_process(COMMAND openssl rand -base64 32 OUTPUT_FILE ${NUCLEO_DEV_INSTRUMENTS}/temcontrol.key COMMAND_ERROR_IS_FATAL ANY)
    file(CHMOD ${NUCLEO_DEV_INSTRUMENTS}/temcontrol.key PERMISSIONS OWNER_READ OWNER_WRITE)
endif()
file(WRITE ${CMAKE_BINARY_DIR}/instruments-dev.json "{
  \"data_dir\": \"${NUCLEO_DEV_INSTRUMENTS}\",
  \"instruments\": [
    {\"name\": \"temcontrol\", \"title\": \"TemControl\", \"simulated\": false,
     \"agent_networks\": [\"192.168.1.0/24\", \"127.0.0.1/32\"], \"key_file\": \"${NUCLEO_DEV_INSTRUMENTS}/temcontrol.key\",
     \"controllers\": [\"namlb\"], \"default_timeout_s\": 60, \"ack_timeout_s\": 10},
    {\"name\": \"temcontrol-sim\", \"title\": \"TemControl (simulated)\", \"simulated\": true,
     \"controllers\": [\"namlb\"], \"default_timeout_s\": 60, \"ack_timeout_s\": 10}
  ]
}
")

add_executable(nucleo main.cpp)
target_link_libraries(nucleo PRIVATE nucleo-engine)
add_dependencies(nucleo nucleo-sqldriver-mariadb nucleo-launch nucleo-run)
install(TARGETS nucleo)

# Development configuration: build/nucleo-dev.conf (storage, logs and apps inside the build folder).
set(NUCLEO_DEV_STORAGE ${CMAKE_BINARY_DIR}/dev-storage)
file(MAKE_DIRECTORY ${NUCLEO_DEV_STORAGE})
file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/nucleo-dev.conf CONTENT "[storage]
root=${NUCLEO_DEV_STORAGE}
[http]
listen=127.0.0.1
port=8741
allowed_networks=127.0.0.1/32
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
[access]
admins=namlb
users_group=DomainUsers
[paths]
nucleo_run=$<TARGET_FILE:nucleo-run>
plugins=${NUCLEO_PLUGIN_DIR}
nucleo_launch=$<TARGET_FILE:nucleo-launch>
")

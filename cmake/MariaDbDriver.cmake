# Qt's MySQL SQL driver, built from Qt's own source against libmariadb (the Qt 6.11.1 binary
# driver needs libmysqlclient.so.21, which Debian 13 does not have). Built into
# ${CMAKE_BINARY_DIR}/plugins/sqldrivers and installed to <prefix>/lib/nucleo/plugins/sqldrivers:
# loaded by Nucleo only; the shared Qt installation is never touched.
include(ExternalProject)
get_filename_component(_qt_prefix "${Qt6_DIR}/../../.." ABSOLUTE)          # .../6.11.1/gcc_64
get_filename_component(_qt_src "${_qt_prefix}/../Src/qtbase/src/plugins/sqldrivers" ABSOLUTE)
find_path(MARIADB_INCLUDE_DIR mysql.h PATH_SUFFIXES mariadb REQUIRED)
find_library(MARIADB_LIBRARY NAMES mariadb REQUIRED)
if(NOT EXISTS "${_qt_src}/CMakeLists.txt")
    message(FATAL_ERROR "Qt SQL driver sources not found at ${_qt_src} (install Qt's Sources with the maintenance tool)")
endif()
set(NUCLEO_PLUGIN_DIR ${CMAKE_BINARY_DIR}/plugins)
ExternalProject_Add(nucleo-sqldriver-mariadb
    SOURCE_DIR ${_qt_src}
    BINARY_DIR ${CMAKE_BINARY_DIR}/sqldriver-build
    CMAKE_COMMAND ${_qt_prefix}/bin/qt-cmake
    # No RPATH: the plugin is loaded into a Nucleo program that has already loaded Qt.
    CMAKE_ARGS -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_SKIP_RPATH=ON
        -DFEATURE_sql_mysql=ON -DFEATURE_sql_psql=OFF -DFEATURE_sql_odbc=OFF -DFEATURE_sql_oci=OFF
        -DFEATURE_sql_ibase=OFF -DFEATURE_sql_mimer=OFF -DFEATURE_sql_db2=OFF -DFEATURE_sql_sqlite=OFF
        -DMySQL_INCLUDE_DIR=${MARIADB_INCLUDE_DIR} -DMySQL_LIBRARY=${MARIADB_LIBRARY}
    INSTALL_COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_BINARY_DIR}/sqldriver-build/plugins/sqldrivers/libqsqlmysql.so ${NUCLEO_PLUGIN_DIR}/sqldrivers/libqsqlmysql.so
    BUILD_BYPRODUCTS ${NUCLEO_PLUGIN_DIR}/sqldrivers/libqsqlmysql.so)
install(FILES ${NUCLEO_PLUGIN_DIR}/sqldrivers/libqsqlmysql.so DESTINATION ${CMAKE_INSTALL_LIBDIR}/nucleo/plugins/sqldrivers)

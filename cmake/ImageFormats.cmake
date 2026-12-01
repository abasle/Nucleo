# Image plugins for the AI training-data store (docs/training-store.md §4.2), in Nucleo's own plugin folder: the
# service loads plugins only from there. JPEG and WebP are Qt's own; Qt's TIFF plugin needs libtiff.so.5, which
# Debian 13 does not have, so it is built from Qt's sources with Qt's bundled libtiff (no system library needed).
get_filename_component(_qt_prefix "${Qt6_DIR}/../../.." ABSOLUTE)          # .../6.11.1/gcc_64
get_filename_component(_qt_imgsrc "${_qt_prefix}/../Src/qtimageformats" ABSOLUTE)
if(NOT EXISTS "${_qt_imgsrc}/CMakeLists.txt")
    message(FATAL_ERROR "Qt image format sources not found at ${_qt_imgsrc} (install Qt's Sources with the maintenance tool)")
endif()
file(MAKE_DIRECTORY ${NUCLEO_PLUGIN_DIR}/imageformats)
foreach(_p qjpeg qwebp)
    file(COPY ${_qt_prefix}/plugins/imageformats/lib${_p}.so DESTINATION ${NUCLEO_PLUGIN_DIR}/imageformats)
    install(FILES ${NUCLEO_PLUGIN_DIR}/imageformats/lib${_p}.so DESTINATION ${CMAKE_INSTALL_LIBDIR}/nucleo/plugins/imageformats)
endforeach()
ExternalProject_Add(nucleo-imageformat-tiff
    SOURCE_DIR ${_qt_imgsrc}
    BINARY_DIR ${CMAKE_BINARY_DIR}/imageformats-build
    CMAKE_COMMAND ${_qt_prefix}/bin/qt-cmake
    CMAKE_ARGS -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_SKIP_RPATH=ON
        -DFEATURE_system_tiff=OFF -DFEATURE_tiff=ON -DFEATURE_jasper=OFF -DFEATURE_mng=OFF -DQT_BUILD_TESTS=OFF -DQT_BUILD_EXAMPLES=OFF
    BUILD_COMMAND ${CMAKE_COMMAND} --build <BINARY_DIR> --target QTiffPlugin
    INSTALL_COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_BINARY_DIR}/imageformats-build/plugins/imageformats/libqtiff.so ${NUCLEO_PLUGIN_DIR}/imageformats/libqtiff.so
    BUILD_BYPRODUCTS ${NUCLEO_PLUGIN_DIR}/imageformats/libqtiff.so)
install(FILES ${NUCLEO_PLUGIN_DIR}/imageformats/libqtiff.so DESTINATION ${CMAKE_INSTALL_LIBDIR}/nucleo/plugins/imageformats)

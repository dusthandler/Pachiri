cmake_minimum_required(VERSION 3.16)
project(Pachiri VERSION 1.2.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(DEPS REQUIRED IMPORTED_TARGET
  sdl3 freetype2 libpng libturbojpeg libwebp libwebpdemux libtiff-4 libheif libexif)
# libmpv and FFmpeg: headers only. They are loaded when the first video (or video thumbnail) needs them,
# so opening photos never loads the video libraries.
pkg_check_modules(VIDEO REQUIRED mpv libavformat libavcodec libswscale libavutil)
# LibRaw: headers only too. It is loaded with the first RAW photo
pkg_check_modules(RAW REQUIRED libraw_r>=0.21)
# lcms2: the same, with the first photo whose colors are not sRGB
pkg_check_modules(COLOR REQUIRED lcms2)
# The same: fontconfig, with the first character that Inter does not have, and D-Bus, to print
pkg_check_modules(SYSTEM REQUIRED fontconfig dbus-1)
# giflib does not ship a pkg-config file on most distributions
find_path(GIF_INCLUDE_DIR gif_lib.h REQUIRED)
find_library(GIF_LIBRARY gif REQUIRED)

set(SOURCES
  src/app.cpp src/render.cpp src/image_decode.cpp src/color.cpp src/raw_decode.cpp src/platform.cpp src/details.cpp
  src/thumbs.cpp src/video.cpp src/edit.cpp src/dynload.cpp src/system_fonts.cpp src/print.cpp)

add_executable(pachiri ${SOURCES})
target_include_directories(pachiri PRIVATE src third_party/stb ${GIF_INCLUDE_DIR} ${VIDEO_INCLUDE_DIRS} ${RAW_INCLUDE_DIRS} ${COLOR_INCLUDE_DIRS} ${SYSTEM_INCLUDE_DIRS})
target_link_libraries(pachiri PRIVATE PkgConfig::DEPS ${GIF_LIBRARY} Threads::Threads ${CMAKE_DL_LIBS})
target_compile_options(pachiri PRIVATE -Wall -Wno-unused-function -Wno-missing-field-initializers)

# Run from the build folder: fonts and the window icon next to the executable
add_custom_command(TARGET pachiri POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/fonts $<TARGET_FILE_DIR:pachiri>/fonts
  COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_CURRENT_SOURCE_DIR}/../res/icons/hicolor/64x64/apps/pachiri.png $<TARGET_FILE_DIR:pachiri>/pachiri.png)

# Renderer test (draws every icon and text style to a PNG)
add_executable(test_render EXCLUDE_FROM_ALL tools/test_render.cpp src/render.cpp src/system_fonts.cpp)
target_include_directories(test_render PRIVATE src ${SYSTEM_INCLUDE_DIRS})
target_link_libraries(test_render PRIVATE PkgConfig::DEPS ${CMAKE_DL_LIBS})

include(GNUInstallDirs)
install(TARGETS pachiri RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY fonts/ DESTINATION ${CMAKE_INSTALL_DATADIR}/pachiri/fonts)
install(DIRECTORY ../res/icons/hicolor DESTINATION ${CMAKE_INSTALL_DATADIR}/icons)
install(FILES packaging/pachiri.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES packaging/io.github.dusthandler.Pachiri.metainfo.xml DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo)

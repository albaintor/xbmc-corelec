# SPDX-License-Identifier: GPL-2.0-or-later
cmake_minimum_required(VERSION 3.16)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(am9_video_processing LANGUAGES CXX)
  include(GNUInstallDirs)
  find_package(fmt CONFIG REQUIRED)
  find_path(VP_GLES_INCLUDE GLES3/gl3.h)
  find_path(VP_EGL_INCLUDE EGL/egl.h)
  find_library(VP_GLES_LIBRARY NAMES GLESv2 libGLESv2.so.2)
  find_library(VP_EGL_LIBRARY NAMES EGL libEGL.so.1)
  if(NOT VP_GLES_INCLUDE OR NOT VP_EGL_INCLUDE OR NOT VP_GLES_LIBRARY OR NOT VP_EGL_LIBRARY)
    message(FATAL_ERROR "AM9 module requires GLES 3 and EGL development files")
  endif()
  set(VP_GL_LIBS ${VP_GLES_LIBRARY} ${VP_EGL_LIBRARY})
  set(VP_DESTINATION ${CMAKE_INSTALL_LIBDIR}/kodi/video-processing)
else()
  set(VP_GL_LIBS ${APP_NAME_LC}::OpenGLES ${APP_NAME_LC}::EGL)
  set(VP_DESTINATION ${libdir}/${APP_NAME_LC}/video-processing)
endif()

find_package(Threads REQUIRED)
get_filename_component(VP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
add_library(video-processing-am9 SHARED AM9Module.cpp)
set_target_properties(video-processing-am9 PROPERTIES
  CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON)
target_include_directories(video-processing-am9 PRIVATE
  "${VP_ROOT}/xbmc/cores/VideoPlayer/VideoProcessing"
  "${VP_ROOT}/xbmc/cores/VideoPlayer/DVDCodecs/Video"
  ${VP_GLES_INCLUDE} ${VP_EGL_INCLUDE})
target_link_libraries(video-processing-am9 PRIVATE
  ${VP_GL_LIBS} Threads::Threads ${CMAKE_DL_LIBS})
if(TARGET fmt::fmt-header-only)
  target_link_libraries(video-processing-am9 PRIVATE fmt::fmt-header-only)
else()
  target_compile_definitions(video-processing-am9 PRIVATE FMT_HEADER_ONLY)
  target_link_libraries(video-processing-am9 PRIVATE ${APP_NAME_LC}::Fmt)
endif()
install(TARGETS video-processing-am9 LIBRARY DESTINATION "${VP_DESTINATION}" COMPONENT kodi-bin)

# Independent replacement module; no proprietary SDK libraries or model files.
set(VP_ZIP_DIR "${CMAKE_CURRENT_BINARY_DIR}/video.processing.am9")
add_custom_target(video-processing-am9-zip
  COMMAND ${CMAKE_COMMAND} -E make_directory "${VP_ZIP_DIR}"
  COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:video-processing-am9>" "${VP_ZIP_DIR}/libvideo-processing-am9.so"
  COMMAND ${CMAKE_COMMAND} -E copy "${VP_ROOT}/LICENSES/GPL-2.0-or-later" "${VP_ZIP_DIR}/LICENSE"
  COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_CURRENT_SOURCE_DIR}/INSTALL.md" "${VP_ZIP_DIR}/INSTALL.md"
  COMMAND ${CMAKE_COMMAND} -E tar cf "${CMAKE_CURRENT_BINARY_DIR}/video.processing.am9-abi1.zip" --format=zip video.processing.am9
  WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
  DEPENDS video-processing-am9
  VERBATIM)

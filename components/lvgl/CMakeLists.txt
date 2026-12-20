cmake_minimum_required(VERSION 3.12.4)

if(NOT ESP_PLATFORM)
  if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_LIST_DIR)
    project(
      lvgl
      LANGUAGES C CXX
      HOMEPAGE_URL https://github.com/lvgl/lvgl)
  else()
    enable_language(C CXX)
  endif()
  if(NOT (CMAKE_C_COMPILER_ID STREQUAL "MSVC"))
    enable_language(ASM)
  endif()
endif()

set(LVGL_ROOT_DIR ${CMAKE_CURRENT_LIST_DIR})

if(MSVC)
  add_compile_options(/utf-8)
endif()

if(ESP_PLATFORM)
  include(${CMAKE_CURRENT_LIST_DIR}/env_support/cmake/esp.cmake)
elseif(MICROPY_DIR)
  include(${CMAKE_CURRENT_LIST_DIR}/env_support/cmake/micropython.cmake)
else()
  include(${CMAKE_CURRENT_LIST_DIR}/env_support/cmake/main.cmake)
endif()

if(MSVC)
  target_compile_options(lvgl PUBLIC /Zc:preprocessor)

  if(BUILD_SHARED_LIBS)
    target_compile_definitions(
      lvgl
      INTERFACE "LV_ATTRIBUTE_EXTERN_DATA=__declspec(dllimport)"
      PRIVATE "LV_ATTRIBUTE_EXTERN_DATA=__declspec(dllexport)")
  endif()
endif()

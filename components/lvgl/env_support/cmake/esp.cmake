include("${CMAKE_CURRENT_LIST_DIR}/version.cmake")

file(GLOB_RECURSE SOURCES ${LVGL_ROOT_DIR}/src/*.c ${LVGL_ROOT_DIR}/src/*.cpp)

idf_build_get_property(LV_MICROPYTHON LV_MICROPYTHON)
idf_build_get_property(target IDF_TARGET)

if(LV_MICROPYTHON)
  idf_component_register(
    SRCS
    ${SOURCES}
    INCLUDE_DIRS
    ${LVGL_ROOT_DIR}/include
    REQUIRES
    main)
else()

  set(IDF_COMPONENTS esp_timer log)

  # The PPA driver exists on every target since ESP-IDF 5.3 (empty without a PPA)
  if(EXISTS "${IDF_PATH}/components/esp_driver_ppa")
    list(APPEND IDF_COMPONENTS esp_driver_ppa esp_mm)
  endif()

  if(CONFIG_LV_USE_LIBPNG)
    list(APPEND IDF_COMPONENTS espressif__libpng)
  endif()

  if(CONFIG_LV_USE_LIBJPEG_TURBO)
    list(APPEND IDF_COMPONENTS espressif__libjpeg-turbo)
  endif()

  # libjpeg-turbo is built by an ExternalProject whose install step only runs
  # under ninja. PlatformIO compiles LVGL through SCons, so we generate a dummy
  # source in a separate STATIC library: PlatformIO's generated-source handling
  # then runs ninja for jpegturbo_proj before LVGL is compiled. The target name
  # sorts before "__idf_lvgl" so PlatformIO builds it first.
  if(CONFIG_LV_USE_LIBJPEG_TURBO AND TARGET jpegturbo_proj)
    set(LVGL_JPEG_TURBO_DUMMY_C ${CMAKE_CURRENT_BINARY_DIR}/lv_libjpeg_turbo_dummy.c)
    add_custom_command(
      OUTPUT ${LVGL_JPEG_TURBO_DUMMY_C}
      COMMAND ${CMAKE_COMMAND} -E copy
        ${CMAKE_CURRENT_LIST_DIR}/lv_libjpeg_turbo_dummy.c
        ${LVGL_JPEG_TURBO_DUMMY_C}
      DEPENDS jpegturbo_proj ${CMAKE_CURRENT_LIST_DIR}/lv_libjpeg_turbo_dummy.c
      COMMENT "Ordering libjpeg-turbo before LVGL sources"
      VERBATIM
    )
    add_library(__idf_libjpeg_turbo_order STATIC ${LVGL_JPEG_TURBO_DUMMY_C})
  endif()

  idf_component_register(SRCS ${SOURCES}
      INCLUDE_DIRS ${LVGL_ROOT_DIR} ${LVGL_ROOT_DIR}/src ${LVGL_ROOT_DIR}/../
      PRIV_REQUIRES ${IDF_COMPONENTS})
endif()

if(CONFIG_LV_USE_LIBJPEG_TURBO AND TARGET jpegturbo)
  get_target_property(LVGL_JPEGTURBO_LIB jpegturbo IMPORTED_LOCATION)
  if(LVGL_JPEGTURBO_LIB)
    get_filename_component(LVGL_JPEGTURBO_LIB_DIR "${LVGL_JPEGTURBO_LIB}" DIRECTORY)
    target_link_libraries(${COMPONENT_LIB} PUBLIC
      "-L${LVGL_JPEGTURBO_LIB_DIR}" "-ljpeg")
  endif()
endif()

target_compile_definitions(${COMPONENT_LIB} PUBLIC "-DLV_CONF_INCLUDE_SIMPLE")

# On the first pass, CONFIG_XXX values are not yet exported so this condition is never taken
if(CONFIG_LV_USE_FS_FATFS)
  idf_build_get_property(build_components BUILD_COMPONENTS)
  if(NOT fatfs IN_LIST build_components)
    message(FATAL_ERROR "lvgl: LV_USE_FS_FATFS needs the fatfs component: add fatfs to REQUIRES in main/CMakeLists.txt")
  endif()
  idf_component_get_property(fatfs_lib fatfs COMPONENT_LIB)
  target_link_libraries(${COMPONENT_LIB} PRIVATE ${fatfs_lib})
endif()

if(CONFIG_LV_ATTRIBUTE_FAST_MEM_USE_IRAM)
  target_compile_definitions(${COMPONENT_LIB}
                             PUBLIC "-DLV_ATTRIBUTE_FAST_MEM=IRAM_ATTR")
endif()

if(CONFIG_FREERTOS_SMP)
    target_include_directories(${COMPONENT_LIB} PRIVATE "${IDF_PATH}/components/freertos/FreeRTOS-Kernel-SMP/include/freertos/")
else()
    target_include_directories(${COMPONENT_LIB} PRIVATE "${IDF_PATH}/components/freertos/FreeRTOS-Kernel/include/freertos/")
endif()

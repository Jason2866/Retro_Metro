file(GLOB_RECURSE app_sources
  "${CMAKE_CURRENT_LIST_DIR}/*.c"
  "${CMAKE_CURRENT_LIST_DIR}/*.cpp"
  "${CMAKE_SOURCE_DIR}/src/*.c"
  "${CMAKE_SOURCE_DIR}/src/*.cpp"
  "${CMAKE_SOURCE_DIR}/src/*.S"
)

idf_component_register(
  SRCS ${app_sources}
  INCLUDE_DIRS "."
  REQUIRES lvgl
)

# The firmware is built with -msave-restore to save space. In the GBA core those
# calls took a tenth of the time, so it saves its registers inline. So do the SNES
# and Genesis cores, which gain 2-6 % (JIT_EVALUATION.md), the Spectrum's, the
# Atari ST's and the Amiga's.
file(GLOB_RECURSE inline_save_sources
  "${CMAKE_SOURCE_DIR}/src/machines/gba/core/src/*.c"
  "${CMAKE_SOURCE_DIR}/src/machines/md/*.c"
  "${CMAKE_SOURCE_DIR}/src/machines/snes/*.c"
  "${CMAKE_SOURCE_DIR}/src/machines/zx/*.cpp"
  "${CMAKE_SOURCE_DIR}/src/machines/st/*.c"
  "${CMAKE_SOURCE_DIR}/src/machines/amiga/*.c"
)
set_source_files_properties(${inline_save_sources} PROPERTIES COMPILE_OPTIONS "-mno-save-restore")

# It uses the power manager of the Bluetooth stack, which has no public header.
if(NOT CMAKE_BUILD_EARLY_EXPANSION AND CONFIG_BT_ENABLED)
  idf_component_get_property(bt_lib bt COMPONENT_LIB)
  set_source_files_properties("${CMAKE_SOURCE_DIR}/src/input/bt_gamepad.c" PROPERTIES
    INCLUDE_DIRECTORIES "$<TARGET_PROPERTY:${bt_lib},INCLUDE_DIRECTORIES>")
endif()

# Stops the link if the code in internal RAM reaches the bootloader's code.
target_linker_script(${COMPONENT_LIB} INTERFACE "${CMAKE_CURRENT_LIST_DIR}/iram_limit.ld")

# The USB port at full speed, for slower devices behind a hub: full_speed_only()
# in src/boards/metro_p4/gamepad_metro_p4.cpp.
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=hcd_port_command")

get_filename_component(REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)

idf_component_register(
  SRCS
    "main.cpp"
    "${REPO_ROOT}/src/boards/metro_p4/gamepad_metro_p4.cpp"
    "${REPO_ROOT}/src/input/usb_gamepad_decode.cpp"
    "${REPO_ROOT}/src/input/bt_gamepad.c"
  INCLUDE_DIRS
    "${REPO_ROOT}/src"
)

# The USB port at full speed, for slower devices behind a hub: full_speed_only()
# in src/boards/metro_p4/gamepad_metro_p4.cpp.
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=hcd_port_command")

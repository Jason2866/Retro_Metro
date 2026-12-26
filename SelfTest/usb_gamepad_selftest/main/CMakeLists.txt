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

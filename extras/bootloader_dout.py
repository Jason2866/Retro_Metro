import os

Import("env")

# With 120 MHz flash the app raises the flash chip's dummy cycles
# (CONFIG_BOOTLOADER_FLASH_DC_AWARE), and only a power cycle undoes that. The
# ROM reads the bootloader in the mode its header names: in DIO it then reads
# garbage, and every restart, crash or watchdog reset hung. DOUT doesn't use
# those cycles. ESP-IDF's own build forces it (esptool_py/project_include.cmake),
# PlatformIO's doesn't. Only esptool's mode: the bootloader still switches the
# flash to QIO. At a lower flash speed the board's mode stays.
board_mode = env.subst("$BOARD_FLASH_MODE")


# Called when esptool's command line is made: only then is the environment's
# sdkconfig sure to be there and up to date.
def flash_mode(target, source, env, for_signature):
    path = os.path.join(env.subst("$PROJECT_DIR"), "sdkconfig." + env.subst("$PIOENV"))
    with open(path) as f:
        at_120m = "CONFIG_ESPTOOLPY_FLASHFREQ_120M=y" in f.read().splitlines()
    return "dout" if at_120m else board_mode


env.Replace(BOARD_FLASH_MODE=flash_mode)

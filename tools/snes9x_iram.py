# PlatformIO extra script: the snes9x core's hot files run from IRAM.
#
# The ESP32-S3's instruction cache is 16KB for both cores, far less than
# the emulator's inner loops (65816 and SPC700 interpreters, PPU and
# renderer, mixer). These files are compiled into one .text section each
# (no -ffunction-sections) and that section, with its literals, is renamed
# to .iram1.*, which the ESP-IDF linker script places in IRAM. Their cold
# code (ROM loading, init) is tagged S9X_COLD_INIT in the source and stays
# in flash. Same file list as pico-snesplus's SNES9X_SRAM_HOT_FILES.
import os

Import("env")

HOT = {
    "cpuops.c", "cpuexec.c", "getset.c", "spc700.c", "apu.c", "soundux.c",
    "gfx.c", "tile.c", "ppu.c", "clip.c", "dma.c", "memmap.c",
}

OBJCOPY = os.path.join(os.path.dirname(env.subst("$CC")), "xtensa-esp32s3-elf-objcopy")


def hot_object(env, node):
    if os.path.basename(node.get_path()) not in HOT:
        return node
    name = os.path.splitext(os.path.basename(node.get_path()))[0]
    # The rename is part of the compile command itself: a separate post
    # action on the node was not run on a clean build.
    rename = ('"%s" --rename-section .text=.iram1.s9x_%s'
              ' --rename-section .literal=.iram1.s9x_%s.literal $TARGET' % (OBJCOPY, name, name))
    return env.Object(node,
                      CCFLAGS=env["CCFLAGS"] + ["-fno-function-sections"],
                      CCCOM=env["CCCOM"] + " && " + rename)


env.AddBuildMiddleware(hot_object, "*/snes9x/*.c")

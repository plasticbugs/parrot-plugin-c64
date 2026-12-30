# C64: A Commodore 64 for the ColecoVision, for cartridge games.
#
#   cmake -B build -G Ninja -DPICO_SDK_PATH=$HOME/pico-sdk
#   ninja -C build                     -> build/C64.CVP
#
# and copy the .CVP into the card's /PLUGINS folder (docs/getting-started.md).
# Made by tools/new-plugin.py.
cmake_minimum_required(VERSION 3.13)
include(cmake/parrotcart.cmake)
project(c64 C CXX ASM)
parrotcart_init()

# The same source makes the same file, whenever and wherever it's built (your
# Mac today, GitHub's release build tomorrow): __DATE__ and __TIME__ come from
# SOURCE_DATE_EPOCH, fixed here (2026-12-08).
set(BUILD_EPOCH 1796688000)
set(CMAKE_C_COMPILER_LAUNCHER ${CMAKE_COMMAND} -E env SOURCE_DATE_EPOCH=${BUILD_EPOCH})
set(CMAKE_CXX_COMPILER_LAUNCHER ${CMAKE_COMMAND} -E env SOURCE_DATE_EPOCH=${BUILD_EPOCH})

add_executable(c64 src/main.c src/machine.c src/screen.c src/sid.c src/sidpcm.c src/sound.c src/input.c src/palntsc.c
    src/autorun.c src/disks.c src/drive.c src/iec.c src/roms.c ${PARROTCART_SDK}/sdk/swzip.c
    vendor/frodo/cpu.c vendor/frodo/vic.c vendor/frodo/cia.c vendor/frodo/cart.c
    ${PARROTCART_DIR}/lib/arcade/arclist.c ${PARROTCART_DIR}/lib/arcade/arcdac.c ${PARROTCART_DIR}/lib/arcade/arcscreen.c
    ${PARROTCART_DIR}/lib/scalen/scalen.c)
target_include_directories(c64 PRIVATE src vendor/frodo)
# the C64's core is the hot code: fast, whatever the build type
set_source_files_properties(vendor/frodo/cpu.c vendor/frodo/vic.c vendor/frodo/cia.c
    vendor/frodo/cart.c src/machine.c src/screen.c src/sidpcm.c PROPERTIES COMPILE_OPTIONS "-O3")
# the pages, and the disk's parts (they wait for a program that loads, or run once): small
set_source_files_properties(src/main.c src/autorun.c src/disks.c src/drive.c src/iec.c src/roms.c ${PARROTCART_SDK}/sdk/swzip.c
    PROPERTIES COMPILE_OPTIONS "-Os")
# and the card's file system, as the NES's and the Atari's plugins have it
set_property(SOURCE ${PARROTCART_SDK}/sdplayer/fsro.c TARGET_DIRECTORY c64 APPEND PROPERTY COMPILE_OPTIONS -Os)
# a list every TV frame (the frame kernel), back to back with samples, and controller 2
parrotcart_frames(c64 CONTROLLER2 BACK_TO_BACK)

# The features (docs/features.md). Each one links its code, sets up the
# USB port with only what it needs, and puts its flag in the .CVP's USES:
#   PADS KEYBOARD MOUSE MIDI_IN   the USB port as a host, through a powered hub
#   MIDI_OUT                      the USB port as a MIDI device, on a computer
#   PSRAM                         the 8 MB PSRAM
#   CARD                          the card: files and saves (a plugin with
#                                 OPENS needs it to read its file)
# To add one later, add its word here and its code to src/main.c.
cvcart_features(c64 PADS KEYBOARD PSRAM CARD)

# The plugin (docs/plugin-rules.md): the ID is yours for good; the version
# is the release's tag without its v.
cvcart_plugin(c64 ID parrotcart.c64 NAME "C64" VERSION 0.1.6 BY "Parrot Cart"
              ICON src/icon.txt README README.md FILE C64.CVP
              HOME /C64 OPENS .crt .prg .d64 .zip FILE_ICON src/file_icon.txt
              USES standalone)
# (No NEEDS: the menu looks for those by their exact names before it starts
# the plugin, and src/roms.c finds the C64's ROMs under any name.)

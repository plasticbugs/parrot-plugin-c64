#!/bin/sh
# test/run.sh -- everything about the kit that a Mac can check.
#
#   test/run.sh [example ...]      default: the template's plugin and every example
#
# For each plugin:
#   1. its own main.c is built for the Mac and run against models of the
#      console, the card, the pads and the PSRAM (test/host/host.c), with a
#      script of inputs; what it showed, played, sent and wrote is checked
#   2. the lists it sent the console are played to the SDK's real Z80
#      kernel in headless MAME (tools/mame-replay.sh), and MAME's picture
#      must be the model's, pixel for pixel
# and for the card examples, on FAT16, FAT32 and exFAT images made by
# tools/mkcard.sh (hdiutil on a Mac), macOS's own fsck and a mount afterwards.
# On Linux, with dosfstools and mtools, the FAT16 and FAT32 cards in an MBR
# (the ones tools/new-plugin.py's tests make) work too: fsck.fat checks
# them and mtools reads the save. exFAT and GPT images need a Mac, and are
# skipped elsewhere. NO_HDIUTIL=1 takes the Linux way on a Mac.
#
# Output in $TMPDIR/parrotcart-test (pictures: */screen.png).
# NO_MAME=1 skips step 2. Step 2 needs mame, sjasmplus and the ColecoVision
# BIOS, coleco.zip (MAME's name for it), which the kit doesn't have. Put
# coleco.zip in a folder of your own and name that folder in MAME_ROMPATH:
#   MAME_ROMPATH=$HOME/mame/roms test/run.sh
# or put it where MAME already looks: the rompath in its mame.ini, or with
# no mame.ini, a roms folder in the folder you run this from. Without it,
# step 2 is skipped and the script says why.
# What this can't check is the cart itself: USB, the real card, the PSRAM
# chip, timing on the bus. docs/testing.md has the console test plan.
set -e
kit=$(cd "$(dirname "$0")/.." && pwd)
out=${TMPDIR:-/tmp}/parrotcart-test
mkdir -p "$out"
# a name that isn't a test here would run nothing and pass: say so instead
names=$(sed -n 's/^if wanted \([A-Za-z0-9_-]*\);.*/\1/p' "$0" | sort -u)
for want in "$@"; do
    printf '%s\n' "$names" | grep -qx -- "$want" || {
        echo "test/run.sh: no test called \"$want\". The tests:" $names >&2
        exit 2
    }
done
nl='
'
status=0
have_mame=1
[ -n "$NO_MAME" ] && have_mame=0
command -v mame >/dev/null 2>&1 && command -v sjasmplus >/dev/null 2>&1 || have_mame=0
[ $have_mame = 1 ] || echo "(no MAME step: NO_MAME is set, or mame or sjasmplus isn't installed)"
# is the BIOS where MAME looks? (asked headless, as tools/mame-replay.sh runs MAME)
. "$kit/tools/mame/bios.sh"
if [ $have_mame = 1 ] && ! bios_check; then
    have_mame=0
    echo "(no MAME step, so the lists aren't played to the real kernel:"
    printf '%s\n' "$bios_why" | sed 's/^/  /'
    echo "  docs/testing.md has more.)"
fi

# run NAME DIR [build options] [patterns] -- with PC_* in the environment;
# then the log must match each pattern (grep -E), and must not match a
# pattern that starts with ! ('!psg.* F0': no such line). The build options come
# first, as test/host/build.sh and sim/run.sh take them, for a plugin with
# sources outside DIR: --src PATTERN, --vendor PATTERN (someone else's
# code: no UBSan, no warnings), --include DIR, --define NAME[=V]. (sh keeps
# a function's PC_*=... after it returns: they are cleared, so one run's
# script isn't the next's.)
# A frame plugin whose lists run back to back says so in its CMakeLists.txt
# (parrotcart_frames(TARGET BACK_TO_BACK)), or PC_BACK_TO_BACK=1 here: the
# model and the MAME step then check that the console goes straight from
# one list into the next, instead of failing lists longer than a frame.
run() {
    run_one "$@"
    unset PC_SCRIPT PC_END PC_CARD PC_OPEN PC_ID PC_NO_PSRAM PC_NO_LAUNCH PC_BACK_TO_BACK PC_B2B_T PC_B2B_PSG PC_NEED0 PC_NEED1 PC_NEED2 PC_NEED3
}
run_one() {
    name=$1; dir=$2; shift 2
    o=$out/$name
    rm -rf "$o"; mkdir -p "$o"
    printf '%s\n' "$name"
    # the build's options, a line each (so a value keeps its spaces), and no globbing until build.sh
    bopts=
    while [ $# -gt 1 ]; do
        case "$1" in --src|--vendor|--include|--define) bopts="$bopts$1$nl$2$nl"; shift 2 ;; *) break ;; esac
    done
    [ -d "$dir" ] || { echo "  (not here: $dir)"; return 0; }
    set -f; IFS=$nl
    # shellcheck disable=SC2086
    if ! "$kit/test/host/build.sh" "$dir" "$o/run" $bopts 2>"$o/build.log"; then built=0; else built=1; fi
    set +f; IFS=' 	'"$nl"
    if [ $built = 0 ]; then
        echo "  the Mac build FAILED:"; sed 's/^/    /' "$o/build.log" | head -20; status=1
        unset PC_SCRIPT PC_OPEN PC_CARD PC_NO_PSRAM PC_END PC_BACK_TO_BACK PC_B2B_T PC_B2B_PSG PC_NEED0 PC_NEED1 PC_NEED2 PC_NEED3; return 0
    fi
    if grep -v '^ld: warning' "$o/build.log" | grep -q 'warning:'; then echo "  FAIL: warnings:"; grep 'warning:' "$o/build.log" | sed 's/^/    /' | head; status=1; fi
    PC_OUT=$o "$o/run" || status=1
    # (sh keeps a function's VAR=value prefixes set after it: not into the next run)
    unset PC_SCRIPT PC_OPEN PC_CARD PC_NO_PSRAM PC_END PC_BACK_TO_BACK PC_B2B_T PC_B2B_PSG PC_NEED0 PC_NEED1 PC_NEED2 PC_NEED3
    log_check "$o/log.txt" "$@" || status=1
    python3 -I "$kit/tools/png256.py" check "$o/screen.png" >/dev/null || { echo "  FAIL: screen.png isn't a 256x192 screenshot"; status=1; }
    if [ $have_mame = 1 ]; then
        if "$kit/tools/mame-replay.sh" "$o/lists.bin" "$o" 120 >"$o/mame.log" 2>&1 &&
           python3 -I "$kit/tools/png256.py" same "$o/screen.png" "$o/mame-256x192.png" >>"$o/mame.log" 2>&1; then
            echo "  MAME: the real kernel shows the same picture ($(grep -o '[0-9]* of [0-9]* lists run' "$o/mame.log"))"
            if grep -q 'longer than their TV frame' "$o/mame.log" && ! grep -q 'replay: 0 lists took longer' "$o/mame.log"; then
                echo "  FAIL in MAME: $(grep 'longer than' "$o/mame.log")"; status=1
            fi
            if grep -q 'lists back to back' "$o/mame.log"; then
                if grep -q ' 0 of them followed by a wait' "$o/mame.log"; then
                    echo "  MAME: $(grep -o '[0-9]* lists back to back' "$o/mame.log"), none followed by a wait"
                else echo "  FAIL in MAME: $(grep 'back to back' "$o/mame.log" | sed 's/^replay: //')"; status=1; fi
            fi
        else
            echo "  FAIL in MAME:"; tail -3 "$o/mame.log" | sed 's/^/    /'; status=1
        fi
    fi
}

# log_check LOG PATTERN... -- LOG must match each pattern (grep -E), and
# not one that starts with !; 1 if it doesn't, saying why
log_check() (
    log=$1; shift
    ok=0
    for want in "$@"; do
        case $want in
        !*) ! grep -Eq -- "${want#!}" "$log" ||
                { echo "  FAIL: $log has: ${want#!}"; grep -E -- "${want#!}" "$log" | head -3 | sed 's/^/    /'; ok=1; } ;;
        *) grep -Eq -- "$want" "$log" || { echo "  FAIL: nothing in $log matches: $want"; ok=1; } ;;
        esac
    done
    exit $ok
)

wanted() { [ -z "$ONLY" ] && return 0; case " $ONLY " in *" $1 "*) return 0 ;; esac; return 1; }
ONLY="$*"

# The card helpers leave the caller's variables alone: each runs in a
# subshell, ( ... ), so the names it uses are its own, and a check that
# fails sets status=1 through its exit code.

# a card image: FILESYSTEM:LAYOUT:NAME -> $out/card-NAME.cdr, from a small
# tree, with more folders and files if asked:
#   card SPEC [/FOLDER ...] [FILE=/PATH ...]
# a FILE=/PATH copies FILE (on this computer) to /PATH on the card, making
# its folders: card "MS-DOS FAT32:MBRSPUD:game" "$out/game.rom=/GAMES/Game one.rom".
# FILESYSTEM and LAYOUT are hdiutil's names; tools/mkcard.sh makes it (a
# plugin's own cards too: it gives the volume a name, which hdiutil needs
# when the folder's name is longer than 11 characters)
card() (
    fsname=${1%%:*}; rest=${1#*:}; layout=${rest%%:*}; cname=${rest#*:}
    shift
    tree=$out/tree
    rm -rf "$tree" "$out/card-$cname.cdr"
    mkdir -p "$tree/NOTES" "$tree/PLUGINS"
    for d in "$@"; do
        case $d in
        *=/*) src=${d%%=/*}; dst=/${d#*=/}     # (first: FILE is often a full path)
            [ -f "$src" ] || { echo "  FAIL: card: no file $src"; exit 1; }
            mkdir -p "$tree$(dirname "$dst")"; cp "$src" "$tree$dst" ;;
        /*) mkdir -p "$tree$d" ;;
        *) echo "  FAIL: card: $d is neither /FOLDER nor FILE=/PATH"; exit 1 ;;
        esac
    done
    printf 'Hello from the card.\nThis is the first file.\n' > "$tree/A first file.txt"
    i=1; : > "$tree/NOTES/Long story.txt"
    while [ $i -le 60 ]; do echo "Line $i of a story long enough to scroll, and to wrap around the screen's 30 columns." >> "$tree/NOTES/Long story.txt"; i=$((i + 1)); done
    case $fsname in "MS-DOS FAT16") fs=fat16 ;; "MS-DOS FAT32") fs=fat32 ;; *) fs=exfat ;; esac
    case $layout in GPT*) lay=gpt ;; *) lay=mbr ;; esac
    "$kit/tools/mkcard.sh" "$tree" "$out/card-$cname.cdr" $fs $lay
)

# hdiutil detach, again with -force if the disk is busy (Spotlight, or
# another test's attach at the same moment)
detach() { hdiutil detach -quiet "$1" 2>/dev/null || { sleep 1; hdiutil detach -quiet -force "$1"; }; }

# without hdiutil (Linux): the first partition's byte offset in an MBR image
part_offset() { python3 -I -c 'import struct,sys; d=open(sys.argv[1],"rb").read(512); print(struct.unpack_from("<I", d, 454)[0] * 512 if d[510:512] == b"\x55\xaa" else 0)' "$1"; }
# (NO_HDIUTIL=1: the Linux way on a Mac too, with Homebrew's dosfstools
# and mtools)
have_hdiutil=0
[ -n "${NO_HDIUTIL:-}" ] || ! command -v hdiutil >/dev/null 2>&1 || have_hdiutil=1
# a card spec only a Mac can make (exFAT, or GPT): say so, and skip it
mac_only() {
    [ $have_hdiutil = 0 ] || return 1
    case $1 in ExFAT:*|*:GPT*) echo "  (skipped on this computer: $1 needs a Mac's hdiutil)"; return 0 ;; esac
    return 1
}

# macOS's opinion of an image the plugin wrote to: fsck (card_fsck NAME FS,
# FS as hdiutil names it: "MS-DOS FAT32", ExFAT)
card_fsck() { fsck_card "$@" || status=1; }
fsck_card() (
    cname=$1; fs=$2
    img=$out/card-$cname.cdr
    if [ $have_hdiutil = 0 ]; then
        # (Linux: fsck.fat on a copy of the partition, as it takes no offset)
        case $fs in ExFAT) echo "  FAIL: an exFAT card needs a Mac's hdiutil"; exit 1 ;; esac
        command -v fsck.fat >/dev/null 2>&1 || { echo "  FAIL: no fsck.fat: install dosfstools (and mtools)"; exit 1; }
        off=$(part_offset "$img")
        dd if="$img" of="$out/fsck-$cname.part" bs=512 skip=$((off / 512)) 2>/dev/null
        fsck_ok=1
        fsck.fat -n "$out/fsck-$cname.part" >"$out/fsck-$cname.log" 2>&1 || { echo "  FAIL: fsck.fat"; fsck_ok=0; }
        rm -f "$out/fsck-$cname.part"
        [ $fsck_ok = 1 ] && [ $# = 2 ] && echo "  fsck.fat: clean"
        [ $fsck_ok = 1 ]
        exit
    fi
    dev=$(hdiutil attach -nomount -readonly "$img" | awk '$1 ~ /s[0-9]+$/ {d = $1} END {print d}')
    whole=${dev%s*}
    fsck_ok=1
    case $fs in ExFAT) fsck_exfat -n "$dev" >"$out/fsck-$cname.log" 2>&1 || { echo "  FAIL: fsck_exfat"; fsck_ok=0; } ;;
                *) fsck_msdos -n "$dev" >"$out/fsck-$cname.log" 2>&1 || { echo "  FAIL: fsck_msdos"; fsck_ok=0; } ;; esac
    detach "$whole"
    [ $fsck_ok = 1 ] && [ $# = 2 ] && echo "  macOS: fsck clean"
    [ $fsck_ok = 1 ]
)

# card_fsck, then the save file's bytes: 512 of them, starting with MAGIC,
# a run count at byte 8 (card_check NAME FS RUNS [/PATH/OF.SAV MAGIC]:
# /SDCARD.SAV and PCSAVE1)
card_check() { check_card "$@" || status=1; }
check_card() (
    cname=$1; fs=$2; runs=$3; save=${4:-/SDCARD.SAV}; magic=${5:-PCSAVE1}
    ok=1
    fsck_card "$cname" "$fs" quiet || ok=0
    img=$out/card-$cname.cdr
    mnt=$out/mnt-$cname
    mkdir -p "$mnt"
    if [ $have_hdiutil = 1 ]; then
        hdiutil attach -quiet -readonly -nobrowse -mountpoint "$mnt" "$img"
        file=$mnt$save
    else
        # (Linux: mtools copies the save out, the partition at its byte offset)
        file=$out/save-$cname.bin
        rm -f "$file"
        MTOOLS_SKIP_CHECK=1 mcopy -n -i "$img@@$(part_offset "$img")" "::$save" "$file" 2>/dev/null || true
    fi
    got=$(python3 -I -c 'import struct,sys; d=open(sys.argv[1],"rb").read(); print(len(d), d[:len(sys.argv[2])].decode(), struct.unpack_from("<I", d, 8)[0])' "$file" "$magic" 2>&1) || true
    [ $have_hdiutil = 0 ] || detach "$mnt"
    if [ "$got" = "512 $magic $runs" ]; then echo "  $([ $have_hdiutil = 1 ] && echo macOS || echo fsck.fat): fsck clean, $save is 512 bytes, run $runs"
    else echo "  FAIL: $save on the card: $got (wanted run $runs)"; ok=0; fi
    [ $ok = 1 ]
)

# test/b2b, made wrong on purpose: the model must fail it with PATTERN
# (b2b_fails NAME LIST_T BLANK_WRITES PATTERN [K]: K, its sound as 100
# writes of K bytes), and MAME see the gaps
b2b_fails() {
    o=$out/$1
    rm -rf "$o"; mkdir -p "$o"
    printf '%s\n' "$1"
    "$kit/test/host/build.sh" "$kit/test/b2b" "$o/run" 2>"$o/build.log" || { echo "  the Mac build FAILED"; status=1; return 0; }
    if PC_OUT=$o PC_END=500 PC_BACK_TO_BACK=1 PC_B2B_T=$2 PC_B2B_VB=$3 PC_B2B_PSG=${5:-0} "$o/run" >"$o/out.txt"; then
        echo "  FAIL: the model passed it"; status=1
    elif grep -q "$4" "$o/out.txt"; then
        echo "  the model fails it, as it should: $(grep -o "$4" "$o/out.txt" | head -1)"
    else
        echo "  FAIL: the model failed it for something else:"; head -3 "$o/out.txt" | sed 's/^/    /'; status=1
    fi
    if [ $have_mame = 1 ] && [ "$3" = 0 ]; then
        "$kit/tools/mame-replay.sh" "$o/lists.bin" "$o" 60 >"$o/mame.log" 2>&1 || true
        if grep -q ' [1-9][0-9]* of them followed by a wait' "$o/mame.log"; then
            echo "  MAME: $(grep -o '[0-9]* of them followed by a wait' "$o/mame.log")"
        else echo "  FAIL in MAME: no wait seen"; tail -3 "$o/mame.log" | sed 's/^/    /'; status=1; fi
    fi
}

# ---- the plugin in src/ (tools/new-plugin.py rewrites this part) ----
# Each run fails on any rule the models see (test/host/host.c). After a
# run's folder, add what your plugin's log must show, as grep -E patterns:
# its note ('note "Saved"'), PSG bytes ('psg 9F'), MIDI ('midi 90 3C'). A
# pattern that starts with ! must not show ('!psg.* F0').
# card() puts files of yours on a card image too, FILE=/PATH:
#   card "MS-DOS FAT32:MBRSPUD:fat32" "$out/game.rom=/GAMES/GAME.ROM"
# The C64's build: its core (vendor/frodo) and the kit's libraries
c64() {
    name=$1; shift
    run "$name" "$kit/src" --vendor '../vendor/frodo/*.c' --include ../vendor/frodo \
        --src ../lib/arcade/arclist.c --src ../lib/arcade/arcdac.c --src ../lib/arcade/arcscreen.c --src ../lib/scalen/scalen.c "$@"
}
# (no sanitizers in Windows' MinGW)
case $(uname -s) in MINGW*|MSYS*) C64_SAN= ;; *) C64_SAN="-fsanitize=address,undefined" ;; esac
# PAL or NTSC for each game (src/palntsc.c), on card images here: the file
# name rules, the choices saved, and the power cut at each write
if wanted c64-palntsc; then
    echo c64-palntsc
    if ${CC:-cc} -std=gnu11 -g -O1 -Wall -Wextra -fsanitize=address,undefined -o "$out/palntsc" "$kit/test/palntsc.c" \
        "$kit/src/palntsc.c" "$kit/sdk/firmware/revc/sdplayer/fsro.c" 2>"$out/palntsc.log"; then
        for spec in "MS-DOS FAT16:MBRSPUD:pn16" "MS-DOS FAT32:MBRSPUD:pn32" "ExFAT:MBRSPUD:pnex"; do
            mac_only "$spec" && continue
            echo "  ${spec%%:*}"
            card "$spec"
            "$out/palntsc" "$out/card-${spec##*:}.cdr" "$out/card-${spec##*:}out.cdr" || status=1
            card_fsck "${spec##*:}out" "${spec%%:*}"
        done
    else echo "  the Mac build FAILED:"; head -20 "$out/palntsc.log"; status=1; fi
fi
# The disk drive (src/drive.c) against a real 1541's answers, and the look for
# the ROMs (src/roms.c) on small cards with made-up ones: no ROMs needed.
py=python3; $py -c "" 2>/dev/null || py=python
if wanted c64-drive; then
    echo c64-drive
    for k in files files40 many; do $py "$kit/test/mkdisk.py" "$out/$k.d64" $k; done
    if ${CC:-cc} -std=gnu11 -g -O1 -Wall -Wextra $C64_SAN -I"$kit/src" -I"$kit/vendor/frodo" -o "$out/drivetest" \
        "$kit/test/drive.c" "$kit/src/drive.c" "$kit/src/autorun.c" "$kit/src/disks.c" \
        "$kit/sdk/firmware/revc/sdplayer/fsro.c" "$kit/sdk/firmware/revc/sdk/swzip.c" 2>"$out/drivetest.log"; then
        "$out/drivetest" "$out/files.d64" "$out/files40.d64" "$out/many.d64" || status=1
    else echo "  the build FAILED:"; head -20 "$out/drivetest.log"; status=1; fi
fi
if wanted c64-roms; then
    echo c64-roms
    if ${CC:-cc} -std=gnu11 -g -O1 -Wall -Wextra $C64_SAN -I"$kit/src" -o "$out/romstest" "$kit/test/roms.c" "$kit/src/roms.c" \
        "$kit/sdk/firmware/revc/sdplayer/fsro.c" "$kit/sdk/firmware/revc/sdk/swzip.c" 2>"$out/romstest.log"; then
        mkdir -p "$out/roms"
        $py "$kit/test/roms.py" "$out/romstest" "$out/roms" ${C64_BIOS:+"$C64_BIOS"} || status=1
    else echo "  the build FAILED:"; head -20 "$out/romstest.log"; status=1; fi
fi
# Disks in the plugin, with the C64's ROMs: a program that loads another, the
# page of the programs (both fires and 0), a game of two disks, a zip, and a
# program with code for the drive's processor. The disks are made here.
if wanted c64-disk; then
    if [ -n "$C64_BIOS" ]; then
        for k in red two blue code many; do $py "$kit/test/mkdisk.py" "$out/$k.d64" $k; done
        (cd "$out" && rm -f red.zip && $py -c "import zipfile; z = zipfile.ZipFile('red.zip', 'w', zipfile.ZIP_DEFLATED); z.write('red.d64')")
        card "MS-DOS FAT32:MBRSPUD:c64disk" "$C64_BIOS/C64_Kernal.bin=/BIOS/any name.rom" \
            "$C64_BIOS/C64_Basic.bin=/BIOS/C64/basic" "$C64_BIOS/C64_Chargen.bin=/BIOS/901225-01.u5" \
            "$out/red.d64=/C64/Red.d64" "$out/red.zip=/C64/Red.zip" "$out/two.d64=/C64/Two (Disk 1) (PAL).d64" \
            "$out/blue.d64=/C64/Two (Disk 2) (PAL).d64" "$out/code.d64=/C64/Code (PAL).d64" "$out/many.d64=/C64/Many (PAL).d64"
        PC_CARD=$out/card-c64disk.cdr PC_OPEN=/C64/Red.d64 PC_END=9000 PC_SCRIPT="1000:joy=fire 1200:joy=" \
            c64 c64-disk-red 'note "C64 PAL [0-9]+/s [0-9]+ pics 0 late' 'note "C64 Red.d64 disk"'
        PC_CARD=$out/card-c64disk.cdr PC_OPEN=/C64/Red.zip PC_END=9000 PC_SCRIPT="1000:joy=fire 1200:joy=" \
            c64 c64-disk-zip 'note "C64 PAL [0-9]+/s [0-9]+ pics 0 late'
        PC_CARD=$out/card-c64disk.cdr PC_OPEN="/C64/Two (Disk 1) (PAL).d64" PC_END=14000 \
            PC_SCRIPT="6000:snap=asks 6100:joy=fire+fire2 6200:key=0 6400:key= 6500:joy= 7500:snap=page 7600:joy=fire 7800:joy= 9000:key=0 9200:key= " \
            c64 c64-disk-two 'note "C64 PAL [0-9]+/s [0-9]+ pics 0 late'
        PC_CARD=$out/card-c64disk.cdr PC_OPEN="/C64/Code (PAL).d64" PC_END=14000 PC_SCRIPT="12000:snap=page 12100:joy=fire2 12300:joy=" \
            c64 c64-disk-code 'note "C64 PAL [0-9]+/s [0-9]+ pics 0 late'
        PC_CARD=$out/card-c64disk.cdr PC_OPEN="/C64/Many (PAL).d64" PC_END=14000 \
            PC_SCRIPT="1000:pad= 5000:pad=l+r+zr 5200:pad= 6000:pad=right 6100:pad= 6300:pad=down 6400:pad= 6500:snap=page 6600:pad=south 6700:pad=" \
            c64 c64-disk-many 'note "C64 PAL [0-9]+/s [0-9]+ pics 0 late'
    else
        echo "c64-disk (skipped: C64_BIOS isn't set)"
    fi
fi
# the SID as samples (src/sidpcm.c): notes of the test's own, measured
if wanted c64-sid; then
    echo c64-sid
    if ${CC:-cc} -std=gnu11 -g -O1 -Wall -Wextra -fsanitize=address,undefined -DCVF_CTRL2=1 -I"$kit/src" -I"$kit/lib" \
        -o "$out/sidpcm" "$kit/test/sidpcm.c" "$kit/src/sidpcm.c" -lm 2>"$out/sidpcm.log"; then
        "$out/sidpcm" || status=1
    else echo "  the Mac build FAILED:"; head -20 "$out/sidpcm.log"; status=1; fi
fi
# No ROMs or games here. Without the C64's ROMs the plugin says which are
# missing; with them (C64_BIOS=folder of C64_Kernal.bin, C64_Basic.bin and
# C64_Chargen.bin) it starts BASIC, runs a program made here, and a game
# (C64_CRT=game.crt, C64_MS=its milliseconds) if it's given one: F1, fire
# and 1 (Bubble Bobble starts with those), then fire and right.
if wanted c64; then
    card "MS-DOS FAT32:MBRSPUD:c64none"
    PC_CARD=$out/card-c64none.cdr PC_END=600 \
        c64 c64 'note "C64: no /BIOS/C64_Kernal.bin"'
fi
if wanted c64-basic; then
    if [ -n "$C64_BIOS" ]; then
        # a program of our own: at $C000, the border and background red, then a loop
        printf '\000\300\251\002\215\040\320\215\041\320\114\010\300' > "$out/red.prg"
        card "MS-DOS FAT32:MBRSPUD:c64" "$C64_BIOS/C64_Kernal.bin=/BIOS/C64_Kernal.bin" \
            "$C64_BIOS/C64_Basic.bin=/BIOS/C64_Basic.bin" "$C64_BIOS/C64_Chargen.bin=/BIOS/C64_Chargen.bin" \
            "$out/red.prg=/C64/RED.PRG"
        PC_CARD=$out/card-c64.cdr PC_END=3000 PC_SCRIPT="1500:keydown=0B 1600:keyup=0B 1700:keydown=0C 1800:keyup=0C 2000:key=5 2100:key=" \
            c64 c64-basic 'note "C64 PAL [0-9]+/s'
        PC_CARD=$out/card-c64.cdr PC_OPEN=/C64/RED.PRG PC_END=9000 \
            c64 c64-prg 'note "C64 PAL [0-9]+/s'
    else
        echo "c64-basic (skipped: C64_BIOS isn't set)"
    fi
fi
# PAL <-> NTSC with each of the keys, the choice there the next time (the
# same card, cpN: BASIC, a program), and what the file's name says
if wanted c64-std; then
    if [ -n "$C64_BIOS" ]; then
        printf '\000\300\251\002\215\040\320\215\041\320\114\010\300' > "$out/red.prg"
        card "MS-DOS FAT32:MBRSPUD:c64std" "$C64_BIOS/C64_Kernal.bin=/BIOS/C64_Kernal.bin" \
            "$C64_BIOS/C64_Basic.bin=/BIOS/C64_Basic.bin" "$C64_BIOS/C64_Chargen.bin=/BIOS/C64_Chargen.bin" \
            "$out/red.prg=/C64/Red.prg" "$out/red.prg=/C64/Red (USA).prg" \
            "$out/red.prg=/C64/Red (Europe).prg" "$out/red.prg=/C64/Blue.prg"
        # BASIC: the console's keys (held on: once only), F12, Ctrl+F12 twice, a pad's
        PC_CARD=$out/card-c64std.cdr PC_END=24000 \
            PC_SCRIPT="1000:joy=fire+fire2 1050:key=# 2700:key= 2750:joy= 4500:joy=fire+fire2 4550:key=# 11500:key= 11550:joy= 12000:keydown=45 12100:keyup=45 12500:mods=01 12600:keydown=45 12700:keyup=45 18000:keydown=45 18100:keyup=45 18200:mods=0 23500:snap=ntsc" \
            c64 c64-std-basic 'note "C64 PAL [0-9]+/s' 'note "C64 NTSC [0-9]+/s'
        PC_CARD=$out/card-c64std.cdr PC_END=3000 c64 c64-std-again 'note "C64 NTSC' '!note "C64 PAL'
        PC_CARD=$out/card-c64std.cdr PC_END=9000 PC_SCRIPT="1000:pad= 1100:pad=l+r+minus 3500:pad=" c64 c64-std-pad 'note "C64 NTSC' 'note "C64 PAL'
        PC_CARD=$out/card-c64std.cdr PC_END=3000 c64 c64-std-pal 'note "C64 PAL' '!note "C64 NTSC'
        PC_CARD=$out/card-c64std.cdr PC_OPEN="/C64/Red (USA).prg" PC_END=8000 PC_SCRIPT="4500:keydown=45 4600:keyup=45" \
            c64 c64-std-usa 'note "C64 NTSC' '!note "C64 PAL'
        # a name that doesn't say: the page asks, and goes on by itself; fire skips it; 2 is
        # NTSC for all of them; then no page, except for a game of its own choice
        PC_CARD=$out/card-c64std.cdr PC_OPEN=/C64/Red.prg PC_END=9000 PC_SCRIPT="3000:snap=ask" \
            c64 c64-rest-wait 'note "C64 PAL' '!note "C64 NTSC'
        PC_CARD=$out/card-c64std.cdr PC_OPEN=/C64/Red.prg PC_END=4500 PC_SCRIPT="2000:joy=fire 2200:joy=" \
            c64 c64-rest-fire 'note "C64 PAL' '!note "C64 NTSC'
        PC_CARD=$out/card-c64std.cdr PC_OPEN=/C64/Red.prg PC_END=9000 PC_SCRIPT="2000:key=2 2300:key= 3000:snap=set" \
            c64 c64-rest-ntsc 'note "C64 NTSC' '!note "C64 PAL'
        PC_CARD=$out/card-c64std.cdr PC_OPEN=/C64/Blue.prg PC_END=3000 c64 c64-rest-kept 'note "C64 NTSC' '!note "C64 PAL'
        PC_CARD=$out/card-c64std.cdr PC_OPEN="/C64/Red (Europe).prg" PC_END=3000 c64 c64-rest-europe 'note "C64 PAL' '!note "C64 NTSC'
        # this one game to PAL, and with a pad's L all the others too
        PC_CARD=$out/card-c64std.cdr PC_OPEN=/C64/Red.prg PC_END=11000 \
            PC_SCRIPT="1000:pad= 1800:mods=01 1900:keydown=45 2000:keyup=45 2100:mods=0 3000:snap=page 3300:pad=l 3600:pad=" \
            c64 c64-std-prg 'note "C64 PAL' 'note "C64 NTSC'
        PC_CARD=$out/card-c64std.cdr PC_OPEN=/C64/Blue.prg PC_END=3000 c64 c64-rest-pal 'note "C64 PAL' '!note "C64 NTSC'
        card_fsck c64std "MS-DOS FAT32"
    else
        echo "c64-std (skipped: C64_BIOS isn't set)"
    fi
fi
# samples and tones: a beep of BASIC's own POKEs, so of the machine code
# here: a held note on voice 1. The lists carry samples ("S" at the end of
# the note) until both fires and 5 ask for tones, which the card keeps; a
# pad's keys and Ctrl+F10 bring the samples back.
if wanted c64-sound; then
    if [ -n "$C64_BIOS" ]; then
        # LDA #15 STA $D418; LDA #$20 STA $D401; LDA #$F0 STA $D406; LDA #$21 STA $D404; JMP *
        printf '\000\300\251\017\215\030\324\251\040\215\001\324\251\360\215\006\324\251\041\215\004\324\114\024\300' > "$out/beep.prg"
        card "MS-DOS FAT32:MBRSPUD:c64snd" "$C64_BIOS/C64_Kernal.bin=/BIOS/C64_Kernal.bin" \
            "$C64_BIOS/C64_Basic.bin=/BIOS/C64_Basic.bin" "$C64_BIOS/C64_Chargen.bin=/BIOS/C64_Chargen.bin" \
            "$out/beep.prg=/C64/Beep.prg"
        PC_CARD=$out/card-c64snd.cdr PC_OPEN=/C64/Beep.prg PC_END=9000 PC_SCRIPT="5000:joy=fire+fire2 5050:key=5 5300:key= 5350:joy=" \
            c64 c64-sound 'note "C64 PAL [0-9]+/s [0-9]+ pics 0 late S"' 'note "C64 PAL [0-9]+/s [0-9]+ pics 0 late"'
        PC_CARD=$out/card-c64snd.cdr PC_OPEN=/C64/Beep.prg PC_END=14000 PC_SCRIPT="1000:pad= 3000:pad=l+r+zl 3300:pad= 9000:pad=l+r+zl 9300:pad=" \
            c64 c64-sound-kept 'note "C64 PAL [0-9]+/s [0-9]+ pics 0 late"' 'note "C64 PAL [0-9]+/s [0-9]+ pics 0 late S"'
        PC_CARD=$out/card-c64snd.cdr PC_OPEN=/C64/Beep.prg PC_END=9000 PC_SCRIPT="6000:mods=01 6100:keydown=43 6200:keyup=43 6300:mods=0" \
            c64 c64-sound-keyboard 'note "C64 PAL [0-9]+/s [0-9]+ pics 0 late S"' 'note "C64 PAL [0-9]+/s [0-9]+ pics 0 late"'
        card_fsck c64snd "MS-DOS FAT32"
    else
        echo "c64-sound (skipped: C64_BIOS isn't set)"
    fi
fi
if wanted c64-crt; then
    if [ -n "$C64_BIOS" ] && [ -n "$C64_CRT" ]; then
        card "MS-DOS FAT32:MBRSPUD:c64crt" "$C64_BIOS/C64_Kernal.bin=/BIOS/C64_Kernal.bin" \
            "$C64_BIOS/C64_Basic.bin=/BIOS/C64_Basic.bin" "$C64_BIOS/C64_Chargen.bin=/BIOS/C64_Chargen.bin" \
            "$C64_CRT=/C64/GAME.CRT"
        PC_CARD=$out/card-c64crt.cdr PC_OPEN=/C64/GAME.CRT PC_END=${C64_MS:-20000} \
            PC_SCRIPT="6000:key=1 6100:key= 7000:joy=fire 7100:joy= 8000:key=2 8100:key= 12000:joy=fire 12100:joy= 13000:joy=right 15000:joy=" \
            c64 c64-crt "note \"C64 ${C64_STD:-PAL} [0-9]+/s"
    else
        echo "c64-crt (skipped: C64_BIOS and C64_CRT aren't both set)"
    fi
fi
# ---- the examples ----
# (left out with examples/: tools/new-plugin.py --examples keeps them)

[ $status = 0 ] && if [ $have_mame = 1 ]; then echo "all checks passed (pictures: $out/*/screen.png)"
else echo "all checks passed on the models, with no MAME step (above: why) (pictures: $out/*/screen.png)"; fi
exit $status

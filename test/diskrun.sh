#!/bin/sh
# test/diskrun.sh OUT -- builds test/diskrun.c (which says what it does)
set -e
kit=$(cd "$(dirname "$0")/.." && pwd)
${CC:-cc} -std=gnu11 -O2 -Wall -Wextra -DCVF_CTRL2=1 -I"$kit/src" -I"$kit/vendor/frodo" -I"$kit/lib" -I"$kit/sdk/firmware/revc/sdk" \
    -Wno-unused-parameter -o "${1:?usage: test/diskrun.sh OUT}" "$kit/test/diskrun.c" "$kit/src/drive.c" "$kit/src/iec.c" "$kit/src/autorun.c" \
    "$kit/src/machine.c" "$kit/src/sid.c" "$kit/src/sidpcm.c" "$kit/src/input.c" "$kit"/vendor/frodo/*.c -lm

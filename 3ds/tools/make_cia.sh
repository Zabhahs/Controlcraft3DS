#!/bin/sh
# Builds the installable Controlcraft3DS.cia from the files `make` produced.
# Needs makerom on the PATH (or MAKEROM=/path/to/makerom). The banner
# (banner/banner.bnr) is checked in; see banner/make_banner_model.py to rebuild it.
set -e
cd "$(dirname "$0")/.."
[ -f 3dspad.elf ] && [ -f 3dspad.smdh ] || { echo "run make first" >&2; exit 1; }
"${MAKEROM:-makerom}" -f cia -o Controlcraft3DS.cia -elf 3dspad.elf -rsf cia.rsf \
    -icon 3dspad.smdh -banner banner/banner.bnr -logo logo/blank.lz11 -exefslogo -target t -ver 1073
ls -l Controlcraft3DS.cia

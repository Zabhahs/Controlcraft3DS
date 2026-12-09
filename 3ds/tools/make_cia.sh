#!/bin/sh
# Builds the installable Controlcraft3DS.cia from the files `make` produced.
# Needs makerom on the PATH (or MAKEROM=/path/to/makerom).
#
# The banner (banner/banner.bnr) is checked in and only packed here. It was
# made by hand from banner/banner.glb (pycgfx -> banner.cgfx) and
# banner/audio.wav (bannertool -> banner.bnr); rerunning
# banner/make_banner_model.py alone does NOT change the banner in the CIA.
set -e
cd "$(dirname "$0")/.."
[ -f 3dspad.elf ] && [ -f 3dspad.smdh ] || { echo "run make first" >&2; exit 1; }
[ -f banner/banner.bnr ] || { echo "banner/banner.bnr is missing" >&2; exit 1; }

# Title version from UI_APP_VERSION "major.minor.micro" (the one the waiting
# screen shows): major << 10 | minor << 4 | micro.
set -- $(sed -n 's/^#define UI_APP_VERSION "\([0-9]*\)\.\([0-9]*\)\.\([0-9]*\)".*/\1 \2 \3/p' source/ui.h)
[ $# -eq 3 ] && [ "$1" -lt 64 ] && [ "$2" -lt 64 ] && [ "$3" -lt 16 ] \
    || { echo "cannot read UI_APP_VERSION from source/ui.h" >&2; exit 1; }
VER=$(( $1 * 1024 + $2 * 16 + $3 ))
echo "version $1.$2.$3 (title version $VER)"

"${MAKEROM:-makerom}" -f cia -o Controlcraft3DS.cia -elf 3dspad.elf -rsf cia.rsf \
    -icon 3dspad.smdh -banner banner/banner.bnr -exefslogo -target t -ver "$VER"
ls -l Controlcraft3DS.cia

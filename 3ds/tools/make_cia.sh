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

# makerom loses the minor number (1.3.2 went out stamped 1.0.2, 1.4.0 would
# become 1.0.0 and look older than what is installed). Write the version into
# the ticket and the TMD ourselves: big-endian u16 at ticket+0xA6 and
# TMD+0x9C, both after a 0x140-byte RSA-2048 signature block. Homebrew CIAs
# are not validly signed anyway, so nothing else changes.
u32() { od -An -tu4 -j "$1" -N4 Controlcraft3DS.cia | tr -d ' '; }
u16be() { od -An -tu1 -j "$1" -N2 Controlcraft3DS.cia | awk '{print $1 * 256 + $2}'; }
al() { echo $(( ($1 + 63) / 64 * 64 )); }
TIK=$(( $(al "$(u32 0)") + $(al "$(u32 8)") ))
TMD=$(( TIK + $(al "$(u32 12)") ))
BAD=$(( ($1 * 1024) | $3 ))
for OFF in $(( TIK + 0x140 + 0xA6 )) $(( TMD + 0x140 + 0x9C )); do
    CUR=$(u16be "$OFF")
    if [ "$CUR" -ne "$VER" ]; then
        [ "$CUR" -eq "$BAD" ] || { echo "unexpected title version $CUR at $OFF" >&2; exit 1; }
        printf "\\$(printf %o $(( VER >> 8 )))\\$(printf %o $(( VER & 255 )))" \
            | dd of=Controlcraft3DS.cia bs=1 seek="$OFF" conv=notrunc 2>/dev/null
    fi
    [ "$(u16be "$OFF")" -eq "$VER" ] || { echo "could not set the title version" >&2; exit 1; }
done
ls -l Controlcraft3DS.cia

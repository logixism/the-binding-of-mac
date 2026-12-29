#!/bin/sh
# Build and run test_display.m. The game's shaders are unpacked from the
# installed game (ISAAC_GAME_DIR) into .scratch. --fullscreen adds the trip into
# a full-screen space and back; VERBOSE=1 prints every check.
set -e
cd "$(dirname "$0")/../../../.."
out=.scratch/display-test
game="${ISAAC_GAME_DIR:-$HOME/Library/Application Support/Steam/steamapps/common/The Binding of Isaac Rebirth}"
mkdir -p "$out/shaders"
python3 - "$game" "$out/shaders" <<'PY'
import os, sys
sys.path.insert(0, "scripts/recomp/assets")
from archive import Archive
game, out = sys.argv[1:]
names = [l.strip() for l in open(game + "/tools/ResourceExtractor/filelist.txt") if "resources/shaders/" in l]
with Archive(game + "/resources/packed/afterbirthp.a") as a:
    for n in names:
        e = a.find(n)
        if e:
            open(os.path.join(out, os.path.basename(n)), "wb").write(a.decode(e))
PY
flags="-std=gnu11 -O1 -g -Wall -Wno-unused-parameter -ffp-contract=off -fno-strict-aliasing -DISAAC_NATIVE=1
 -Werror=pointer-to-int-cast -Werror=int-to-pointer-cast -Werror=int-to-void-pointer-cast
 -Werror=implicit-function-declaration -I scripts/recomp/macos/include -I scripts/recomp/macos/compat
 -I scripts/recomp/host/include -I scripts/recomp/host/generated -I scripts/recomp/lift"
objs=
for f in scripts/recomp/macos/src/mac_window.m scripts/recomp/macos/src/mac_gl.c scripts/recomp/macos/src/mac_gamepad.m \
         scripts/recomp/host/src/host_shims_win.c scripts/recomp/host/src/host_shims_gl.c \
         scripts/recomp/host/src/host_shims_xinput.c scripts/recomp/host/src/host_shims_dinput8.c \
         scripts/recomp/macos/tests/test_display.m; do
    o="$out/$(basename "${f%.*}").o"
    case $f in *.m) arc=-fobjc-arc ;; *) arc= ;; esac
    clang $flags $arc -c "$f" -o "$o"
    objs="$objs $o"
done
clang $objs -o "$out/test_display" -framework Cocoa -framework Carbon -framework OpenGL -framework ImageIO \
    -framework UniformTypeIdentifiers -framework GameController -framework CoreHaptics
ISAAC_HEADLESS=1 "$out/test_display" - -
exec "$out/test_display" "$out/shaders" "$out" "$@"

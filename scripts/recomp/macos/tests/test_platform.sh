#!/bin/bash
# Build and run test_platform.c. Everything it writes is under .scratch/.
#   test_platform.sh [files] [files-case] [game] [audio] [audio-apple] [audio-silent] [curl]
# $ISAAC_OPENAL_LIB: libopenal.1.dylib (default: .scratch/tc/openal/lib)
set -euo pipefail
cd "$(dirname "$0")/../../../.."
W=$PWD/.scratch/test_platform
H=scripts/recomp/host
rm -rf "$W"; mkdir -p "$W"
clang -std=gnu11 -O2 -g -Wall -Wno-unused-parameter -ffp-contract=off -fno-strict-aliasing -DISAAC_NATIVE=1 \
  -fsanitize=address,undefined -fno-sanitize=alignment \
  -Werror=pointer-to-int-cast -Werror=int-to-pointer-cast -Werror=int-to-void-pointer-cast -Werror=implicit-function-declaration \
  -I scripts/recomp/macos/include -I scripts/recomp/macos/compat -I $H/include -I output/recomp/macos/gen -I scripts/recomp/lift \
  scripts/recomp/macos/tests/test_platform.c scripts/recomp/macos/src/mac_fs.c scripts/recomp/macos/src/mac_curl.c \
  $H/src/host_shims_fs.c $H/src/host_shims_al.c $H/src/host_audio.c -lcurl -o "$W/test_platform"
export ISAAC_SAVE_DIR="$W/save" ISAAC_OPENAL_LIB="${ISAAC_OPENAL_LIB:-$PWD/.scratch/tc/openal/lib/libopenal.1.dylib}"
made_up() { ISAAC_GAME_DIR="$1/game" ISAAC_WORKSHOP_DIR="$1/shop" ISAAC_SAVE_DIR="$1/save" "$W/test_platform" files; }
[ $# -gt 0 ] || set -- files files-case game audio audio-apple audio-silent curl
for t in "$@"; do
  echo "== $t"
  case $t in
  files) mkdir -p "$W/f/game" "$W/f/shop"; made_up "$W/f" ;;
  files-case)                                   # a volume that tells case apart
    hdiutil create -quiet -size 40m -fs 'Case-sensitive APFS' -volname isaac-test "$W/case.dmg"
    mkdir "$W/case"; hdiutil attach -quiet -nobrowse -mountpoint "$W/case" "$W/case.dmg"
    trap 'hdiutil detach -quiet -force "$W/case"' EXIT
    mkdir -p "$W/case/game" "$W/case/shop"; made_up "$W/case" ;;
  game|audio) "$W/test_platform" $t ;;
  audio-apple) ISAAC_OPENAL_LIB=/System/Library/Frameworks/OpenAL.framework/OpenAL "$W/test_platform" audio ;;
  audio-silent) ISAAC_HEADLESS_AUDIO=1 "$W/test_platform" audio ;;
  curl)
    python3 - > "$W/port" <<'PY' &
import http.server
class H(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        b = self.rfile.read(int(self.headers['Content-Length']))
        self.send_response(200); self.send_header('Content-Length', str(len(b))); self.end_headers(); self.wfile.write(b)
    def log_message(self, *a): pass
s = http.server.HTTPServer(('127.0.0.1', 0), H)
print(s.server_port, flush=True)
s.timeout = 60
s.handle_request()
PY
    srv=$!
    while [ ! -s "$W/port" ]; do sleep 0.05; done
    TEST_UPLOAD_URL="http://127.0.0.1:$(cat "$W/port")/" "$W/test_platform" curl || { kill $srv 2>/dev/null; exit 1; } ;;
  *) echo "unknown test $t"; exit 2 ;;
  esac
done

#!/usr/bin/env bash
# Ka-flip install.
#   ./install.sh              -> ~/.local (no sudo)
#   ./install.sh --release   build an optimised copy in build-release/, install that
#   ./install.sh --system     -> /usr/local (sudo if needed)
#   ./install.sh --prefix DIR -> DIR
#   --build                   -> run ./build.sh first
set -e
cd "$(dirname "${BASH_SOURCE[0]}")"

# --release (see above) may go anywhere on the line: note it, drop it from the
# options the rest of this script reads.
RELEASE=0
BUILD_TREE=build
rel_args=()
for a in "$@"; do
    if [ "$a" = --release ]; then RELEASE=1; BUILD_TREE=build-release; else rel_args+=("$a"); fi
done
set -- ${rel_args[@]+"${rel_args[@]}"}

# A build-release/ made in another folder (the project moved) makes CMake refuse.
# It is only a build folder: start it fresh.
if [ "$RELEASE" = 1 ] && [ -f build-release/CMakeCache.txt ]; then
    was="$(sed -n 's/^CMAKE_HOME_DIRECTORY:INTERNAL=//p' build-release/CMakeCache.txt)"
    if [ "$(realpath -m "$was")" != "$(realpath .)" ]; then
        echo "build-release/ was made for $was -- starting it fresh"
        rm -rf build-release
    fi
fi
APP=kaflip
ID=io.github.scott8420.Kaflip
PREFIX="$HOME/.local"; DO_BUILD=0
while [[ $# -gt 0 ]]; do
  case "$1" in
    --system) PREFIX=/usr/local ;;
    --prefix) PREFIX="$2"; shift ;;
    --build)  DO_BUILD=1 ;;
    -h|--help) sed -n 2,7p "$0"; exit 0 ;;
    *) echo "unknown option: $1"; exit 2 ;;
  esac; shift
done
if [ "$RELEASE" = 1 ]; then
    [ "${SKIP_DEPS:-0}" = 1 ] || ./build.sh --deps
    cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release
    cmake --build build-release --target kaflip kaflip-convert -j"$(nproc)"
else
    [[ $DO_BUILD == 1 ]] && ./build.sh
fi
[[ -x $BUILD_TREE/$APP ]] || { echo "$BUILD_TREE/$APP missing -- run ./build.sh (or pass --build)"; exit 1; }

SUDO=""
mkdir -p "$PREFIX" 2>/dev/null || true
[[ -w "$PREFIX" ]] || SUDO=sudo

BIN="$PREFIX/bin/$APP"
CONV="$PREFIX/bin/$APP-convert"   # s014: the headless converter
DESK="$PREFIX/share/applications/$ID.desktop"
ICON="$PREFIX/share/icons/hicolor/scalable/apps/$ID.svg"
SYM="$PREFIX/share/icons/hicolor/symbolic/apps/$ID-symbolic.svg"
MAN="$PREFIX/share/$APP/install-manifest.txt"

$SUDO install -Dm755 "$BUILD_TREE/$APP" "$BIN"
[[ -x "$BUILD_TREE/$APP-convert" ]] || { echo "$BUILD_TREE/$APP-convert missing -- run ./build.sh"; exit 1; }
$SUDO install -Dm755 "$BUILD_TREE/$APP-convert" "$CONV"
TMP=$(mktemp); sed "s#@BINDIR@#$PREFIX/bin#g" "data/$ID.desktop.in" > "$TMP"
$SUDO install -Dm644 "$TMP" "$DESK"; rm -f "$TMP"
$SUDO install -Dm644 "data/$ID.svg" "$ICON"
$SUDO install -Dm644 "data/$ID-symbolic.svg" "$SYM"
printf '%s\n' "$BIN" "$CONV" "$DESK" "$ICON" "$SYM" "$MAN" | $SUDO install -Dm644 /dev/stdin "$MAN"

command -v gtk-update-icon-cache >/dev/null && $SUDO gtk-update-icon-cache -qtf "$PREFIX/share/icons/hicolor" || true
command -v update-desktop-database >/dev/null && $SUDO update-desktop-database -q "$PREFIX/share/applications" || true
echo "Installed Ka-flip to $PREFIX (kaflip, kaflip-convert in $PREFIX/bin)"

#!/bin/sh
# Build padbridge and install it to ~/.local:
#   lib/padbridge.dylib    the bridge, inserted into the game's Wine processes
#   bin/padbridge          the Steam launch option wrapper
#   bin/padbridge-rumble   motor test, for tuning rumble settings
#   bin/padbridge-mode     switches the game between the Xbox and DualSense methods
#   lib/padbridge/*.dll    the Xbox method (xinput9_1_0.dll, xinput1_3.dll,
#                          gameinput.dll), built with mingw-w64 when present
set -e
cd "$(dirname "$0")"
PREFIX="${PREFIX:-$HOME/.local}"
mkdir -p build "$PREFIX/lib" "$PREFIX/bin"
CFLAGS="-O2 -Wall -Wextra -Wno-unused-parameter -Wno-nonnull -mmacosx-version-min=11.0"
# Wine runs as x86_64 under Rosetta; arm64 is there for native tools.
clang -dynamiclib -arch x86_64 -arch arm64 $CFLAGS -framework CoreFoundation -framework IOKit \
      -install_name @rpath/padbridge.dylib -o build/padbridge.dylib src/padbridge.c
clang -arch arm64 -arch x86_64 $CFLAGS -framework CoreFoundation -framework IOKit \
      -o build/padbridge-rumble src/padbridge-rumble.c
codesign -f -s - build/padbridge.dylib build/padbridge-rumble
# The Xbox method's DLL runs inside the game, under Wine: a Windows x86_64 build.
WINCC=x86_64-w64-mingw32-gcc
if command -v $WINCC >/dev/null 2>&1; then
  $WINCC -O2 -Wall -Wextra -Wno-unused-parameter -shared -static-libgcc -o build/xinput9_1_0.dll \
         win/xinput.c win/pad.c win/xinput9_1_0.def -lhid -lsetupapi
  $WINCC -O2 -Wall -Wextra -Wno-unused-parameter -shared -static-libgcc -o build/xinput1_3.dll \
         win/xinput.c win/pad.c win/xinput1_3.def -lhid -lsetupapi
  $WINCC -O2 -Wall -Wextra -Wno-unused-parameter -shared -static-libgcc -o build/gameinput.dll \
         win/gameinput.c win/gameinput.def
  $WINCC -O2 -Wall -o build/xinput-test.exe win/xinput-test.c
  $WINCC -O2 -Wall -o build/gameinput-test.exe win/gameinput-test.c
else
  echo "note: $WINCC not found (brew install mingw-w64); skipping the Xbox method's DLL"
fi
[ "${1:-}" = "--no-install" ] && exit 0
install -m 0644 build/padbridge.dylib "$PREFIX/lib/padbridge.dylib"
install -m 0755 scripts/padbridge-launch "$PREFIX/bin/padbridge"
install -m 0755 build/padbridge-rumble "$PREFIX/bin/padbridge-rumble"
install -m 0755 scripts/padbridge-mode "$PREFIX/bin/padbridge-mode"
for dll in xinput9_1_0.dll xinput1_3.dll gameinput.dll; do
  [ -f "build/$dll" ] || continue
  mkdir -p "$PREFIX/lib/padbridge"
  install -m 0644 "build/$dll" "$PREFIX/lib/padbridge/$dll"
  echo "installed $PREFIX/lib/padbridge/$dll"
done
echo "installed $PREFIX/lib/padbridge.dylib"
echo "installed $PREFIX/bin/padbridge"
echo "installed $PREFIX/bin/padbridge-rumble"
echo
echo "Steam launch option for the game (Properties > General > Launch Options):"
echo "  $PREFIX/bin/padbridge %command%"

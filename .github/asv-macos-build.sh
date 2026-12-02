#!/bin/sh
# Build this fork's Hatari.app for macOS arm64 with its libraries bundled.
# The "ASV fork builds" workflow runs it, and it works the same on any
# Apple-silicon Mac with Homebrew:
#     sh .github/asv-macos-build.sh
# Output: hatari-asv-<version>-macos-arm64.zip in the source directory.
# arm64 only: libslirp and its glib come from Homebrew, which has no
# universal binaries, so the upstream universal bundle recipe
# (ci/macos-build.sh) is not used here.
set -e
for p in pkgconf sdl3 libpng capstone portmidi libslirp dylibbundler; do
	brew list --versions $p >/dev/null 2>&1 || brew install $p
done
rm -rf build
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
	-DCMAKE_OSX_ARCHITECTURES:STRING=arm64 \
	-DCMAKE_PREFIX_PATH="$(brew --prefix)"
cmake --build build -j"$(sysctl -n hw.ncpu)" -t Hatari
grep -E 'HAVE_(SLIRP|PCAP)' build/config.h
app=build/src/Hatari.app
mkdir -p $app/Contents/Frameworks
dylibbundler -od -b -x $app/Contents/MacOS/Hatari \
	-d $app/Contents/Frameworks -p @executable_path/../Frameworks
codesign --force --deep -s - --entitlements src/gui-osx/hatari.app.xcent $app
otool -L $app/Contents/MacOS/Hatari
ver=$(git describe --tags --always)
name=hatari-asv-$ver-macos-arm64
rm -rf "$name" "$name.zip"
mkdir "$name"
cp -a $app "$name/"
cp -a doc gpl.txt readme.txt "$name/"
git rev-parse HEAD > "$name/version.txt"
date -u >> "$name/version.txt"
zip -qr "$name.zip" "$name"
echo "$name.zip"

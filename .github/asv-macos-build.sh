#!/bin/sh
# Build this fork's Hatari.app for macOS arm64 with its libraries bundled.
# The "ASV fork builds" workflow runs it, and it works the same on any
# Apple-silicon Mac with Homebrew:
#     sh .github/asv-macos-build.sh
# Output: hatari-asv-<version>-macos<N>plus-arm64.zip in the source directory,
# N being the oldest macOS the bundle runs on.  The libraries are built from
# source by asv-macos-deps.sh for ASV_MACOS_MIN (default 11.0), so the
# bundle runs on any Apple-silicon macOS; Homebrew only supplies the build
# tools.  arm64 only: a universal build would need the libraries built
# twice, which asv-macos-deps.sh does not do (yet).
set -e
for p in cmake meson ninja pkgconf dylibbundler; do
	brew list --versions $p >/dev/null 2>&1 || brew install $p
done
MIN=${ASV_MACOS_MIN:-11.0}
sh .github/asv-macos-deps.sh
prefix=$PWD/deps/arm64-$MIN
export PKG_CONFIG_LIBDIR=$prefix/lib/pkgconfig PKG_CONFIG_PATH=
rm -rf build
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
	-DCMAKE_OSX_ARCHITECTURES:STRING=arm64 \
	-DCMAKE_OSX_DEPLOYMENT_TARGET:STRING=$MIN \
	-DCMAKE_PREFIX_PATH="$prefix" \
	-DCMAKE_IGNORE_PREFIX_PATH="/opt/homebrew;/usr/local"
cmake --build build -j"$(sysctl -n hw.ncpu)" -t Hatari
grep -E 'HAVE_(SLIRP|PCAP)' build/config.h
app=build/src/Hatari.app
mkdir -p $app/Contents/Frameworks
dylibbundler -od -b -x $app/Contents/MacOS/Hatari \
	-d $app/Contents/Frameworks -p @executable_path/../Frameworks -s $prefix/lib
otool -L $app/Contents/MacOS/Hatari
# The app needs the newest minimum macOS among its executable and the
# bundled libraries (ASV_MACOS_MIN when they all came from
# asv-macos-deps.sh).  Upstream's Info.plist says 10.9, which would let an
# older macOS open the app and then die in dyld; set the real minimum so
# it refuses up front.  (Must happen before signing, the plist is part of
# the seal.)
minos=$(otool -l $app/Contents/MacOS/Hatari $app/Contents/Frameworks/*.dylib |
	awk '/^ *minos / {print $2} /LC_VERSION_MIN_MACOSX/ {f=1} f && /^ *version / {print $2; f=0}' |
	sort -t. -k1,1n -k2,2n -k3,3n | tail -1)
echo "minimum macOS of the bundle: $minos"
/usr/libexec/PlistBuddy -c "Set :LSMinimumSystemVersion $minos" $app/Contents/Info.plist
codesign --force --deep -s - --entitlements src/gui-osx/hatari.app.xcent $app
codesign --verify --deep --strict $app
ver=$(git describe --tags --always)
name=hatari-asv-$ver-macos${minos%%.*}plus-arm64
rm -rf "$name" "$name.zip"
mkdir "$name"
cp -a $app "$name/"
cp -a doc gpl.txt readme.txt "$name/"
git rev-parse HEAD > "$name/version.txt"
date -u >> "$name/version.txt"
echo "needs macOS $minos or newer (arm64)" >> "$name/version.txt"
zip -qr "$name.zip" "$name"
echo "$name.zip"

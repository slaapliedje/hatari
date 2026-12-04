#!/bin/sh
# Build Hatari's macOS libraries from source for an old macOS.
# Homebrew's bottles are built for the macOS that built them, so a bundle
# made from them runs only on that release or newer (macOS 26 on today's
# GitHub runners).  This builds the same libraries with a deployment
# target of ASV_MACOS_MIN (default 11.0, the first macOS on Apple silicon)
# into deps/<arch>-<min>/, where asv-macos-build.sh picks them up.
#     sh .github/asv-macos-deps.sh
# Host tools from Homebrew: cmake, meson, ninja, pkgconf (their own minos
# does not matter, nothing of theirs ends up in the bundle).  Sources are
# cached in dl_cache/, the result is kept until this script changes.
set -e
MIN=${ASV_MACOS_MIN:-11.0}
ARCH=${ASV_MACOS_ARCH:-arm64}
top=$(pwd)
dl=$top/dl_cache
prefix=$top/deps/$ARCH-$MIN
me=$(shasum -a 256 "$0" | cut -c1-16)
if [ -f "$prefix/.done" ] && [ "$(cat "$prefix/.done")" = "$me" ]; then
	echo "deps for macOS $MIN $ARCH already built in $prefix"
	exit 0
fi
rm -rf "$prefix"
mkdir -p "$dl" "$prefix" "$top/deps/src"
export MACOSX_DEPLOYMENT_TARGET=$MIN
# only our own .pc files: a stray Homebrew one would pull its library in
export PKG_CONFIG_LIBDIR=$prefix/lib/pkgconfig
export PKG_CONFIG_PATH=
NCPU=$(sysctl -n hw.ncpu)
# no install rpath: dylibbundler rewrites every load path anyway, and a
# baked-in $prefix/lib only made its install_name_tool calls complain
CMAKE_COMMON="-DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=$prefix \
	-DCMAKE_PREFIX_PATH=$prefix -DCMAKE_IGNORE_PREFIX_PATH=/opt/homebrew;/usr/local \
	-DCMAKE_OSX_DEPLOYMENT_TARGET=$MIN -DCMAKE_OSX_ARCHITECTURES=$ARCH"

# fetch NAME URL SHA256: into dl_cache, verified
fetch() {
	if [ ! -f "$dl/$1" ]; then
		curl -fsSL -o "$dl/$1.part" "$2" && mv "$dl/$1.part" "$dl/$1"
	fi
	echo "$3  $dl/$1" | shasum -a 256 -c -
}
# unpack NAME DIR: a fresh source tree deps/src/DIR
unpack() {
	rm -rf "$top/deps/src/$2"
	tar -xf "$dl/$1" -C "$top/deps/src"
	test -d "$top/deps/src/$2"
}
cmake_build() {	# cmake_build DIR [options]
	d=$top/deps/src/$1; shift
	cmake -S "$d" -B "$d/b" $CMAKE_COMMON "$@"
	cmake --build "$d/b" -j"$NCPU"
	cmake --install "$d/b"
}
meson_build() {	# meson_build DIR [options]
	d=$top/deps/src/$1; shift
	meson setup "$d/b" "$d" --prefix="$prefix" --libdir=lib --buildtype=release \
		-Ddefault_library=shared "$@"
	ninja -C "$d/b" -j"$NCPU"
	ninja -C "$d/b" install
}

SDL=3.4.4; PNG=1.6.48; PORTMIDI=2.0.8; CAPSTONE=5.0.9; GLIB=2.90.2; SLIRP=4.9.8

fetch SDL3-$SDL.tar.gz \
	https://github.com/libsdl-org/SDL/releases/download/release-$SDL/SDL3-$SDL.tar.gz \
	ee712dbe6a89bb140bbfc2ce72358fb5ee5cc2240abeabd54855012db30b3864
fetch libpng-$PNG.tar.xz \
	https://downloads.sourceforge.net/project/libpng/libpng16/$PNG/libpng-$PNG.tar.xz \
	46fd06ff37db1db64c0dc288d78a3f5efd23ad9ac41561193f983e20937ece03
fetch portmidi-$PORTMIDI.tar.gz \
	https://github.com/PortMidi/portmidi/archive/refs/tags/v$PORTMIDI.tar.gz \
	f21201d4cc233638d7bb6ee29ee6dece54f6c9c1aeb7989bc978001caaf2f666
fetch capstone-$CAPSTONE.tar.gz \
	https://github.com/capstone-engine/capstone/archive/refs/tags/$CAPSTONE.tar.gz \
	0619da31af08152600af95c481527ef6d756c0a8404fca7544a4fdf6dfc2c0f9
fetch glib-$GLIB.tar.xz \
	https://download.gnome.org/sources/glib/${GLIB%.*}/glib-$GLIB.tar.xz \
	edf473b4f5ee70a31d2410622ee605dc4a2c8c46dbc0ec53c9abbaf3960232fd
fetch libslirp-$SLIRP.tar.gz \
	https://gitlab.freedesktop.org/slirp/libslirp/-/archive/v$SLIRP/libslirp-v$SLIRP.tar.gz \
	8e6419aba575d9b35a188ae3c1f2c4ba5140469100823561122bd890e5b94bae

unpack SDL3-$SDL.tar.gz SDL3-$SDL
cmake_build SDL3-$SDL -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TEST_LIBRARY=OFF \
	-DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF -DSDL_INSTALL_DOCS=OFF

unpack libpng-$PNG.tar.xz libpng-$PNG
cmake_build libpng-$PNG -DPNG_SHARED=ON -DPNG_STATIC=OFF -DPNG_FRAMEWORK=OFF \
	-DPNG_TESTS=OFF -DPNG_TOOLS=OFF -DPNG_EXECUTABLES=OFF

# (the 2.0.8 release still says VERSION 2.0.7 in its CMakeLists, so the
# dylib is named libportmidi.2.0.7; the sources are 2.0.8)
unpack portmidi-$PORTMIDI.tar.gz portmidi-$PORTMIDI
cmake_build portmidi-$PORTMIDI -DBUILD_SHARED_LIBS=ON -DBUILD_PORTMIDI_TESTS=OFF

# capstone's CMakeLists overrides CMAKE_OSX_ARCHITECTURES with a universal
# build unless told otherwise through cibuildwheel's ARCHFLAGS
unpack capstone-$CAPSTONE.tar.gz capstone-$CAPSTONE
export ARCHFLAGS="-arch $ARCH"
cmake_build capstone-$CAPSTONE -DBUILD_SHARED_LIBS=ON -DCAPSTONE_BUILD_TESTS=OFF \
	-DCAPSTONE_BUILD_CSTOOL=OFF -DCAPSTONE_ARCHITECTURE_DEFAULT=OFF \
	-DCAPSTONE_M68K_SUPPORT=ON -DCAPSTONE_INSTALL=ON
unset ARCHFLAGS

# glib: pcre2, libffi and the libintl stand-in come from meson's wrapdb
# (downloaded at setup) and are linked in statically, so the bundle gets
# glib's dylibs and nothing else; zlib and iconv are the system's
unpack glib-$GLIB.tar.xz glib-$GLIB
meson_build glib-$GLIB --force-fallback-for=pcre2,libffi,intl \
	-Dpcre2:default_library=static -Dlibffi:default_library=static \
	-Dproxy-libintl:default_library=static \
	-Dtests=false -Dnls=disabled -Dintrospection=disabled -Dglib_debug=disabled \
	-Dsysprof=disabled -Dselinux=disabled -Dlibmount=disabled -Dman-pages=disabled \
	-Ddocumentation=false -Dinstalled_tests=false

unpack libslirp-$SLIRP.tar.gz libslirp-v$SLIRP
meson_build libslirp-v$SLIRP

rm -rf "$top/deps/src"
echo "$me" > "$prefix/.done"
echo "built into $prefix for macOS $MIN ($ARCH):"
for f in "$prefix"/lib/*.dylib; do
	[ -L "$f" ] || printf '  %s minos %s\n' "$(basename "$f")" "$(otool -l "$f" | awk '/^ *minos / {print $2; exit}')"
done

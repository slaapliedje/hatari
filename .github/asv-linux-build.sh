#!/bin/sh
# Build this fork's Hatari for Linux x86_64 so that it runs on any distribution
# from glibc 2.35 on (Ubuntu 22.04, Debian 12, Fedora 36 and newer) with
# nothing installed: the "ASV fork builds" workflow runs it in an ubuntu:22.04
# container, and by hand it is
#     podman run --rm -v "$PWD":/src -w /src ubuntu:22.04 sh .github/asv-linux-build.sh
# Output: hatari-asv-<version>-linux-x86_64.tar.gz in the source directory.
#
# SDL2 is built from source as a static library: built that way it opens
# X11, Wayland, ALSA, PulseAudio and PipeWire with dlopen when it starts, so
# none of them is a hard dependency. libslirp (and its glib) and libpng
# ship in lib/ beside the binary, found through its RUNPATH
# ($ORIGIN/lib). The C library, libm and the display and sound libraries
# stay the system's. Left out: libpcap (Ubuntu's pulls in D-Bus and
# systemd; SLIRP and TAP need no library), X11 (only for embedding Hatari
# in its Python UI), readline (the debugger's line editing), capstone (its
# disassembler), portmidi, libarchive, udev.
set -e
SDL=2.32.8
if [ "$(id -u)" = 0 ] && command -v apt-get >/dev/null; then
	export DEBIAN_FRONTEND=noninteractive
	apt-get update -q
	# SDL's build wants the headers of everything it may dlopen
	apt-get install -y -q --no-install-recommends ca-certificates curl git cmake make gcc g++ \
		pkg-config patchelf python3 file zlib1g-dev libpng-dev libslirp-dev \
		libx11-dev libxext-dev libxcursor-dev libxi-dev libxrandr-dev libxss-dev \
		libxfixes-dev libxkbcommon-dev libwayland-dev wayland-protocols libegl1-mesa-dev \
		libgl1-mesa-dev libdrm-dev libgbm-dev libasound2-dev libpulse-dev libdbus-1-dev
	git config --global --add safe.directory "$PWD"
fi
top=$PWD
dep=$top/deps/linux; mkdir -p "$dep" "$top/dl_cache"
if [ ! -f "$dep/lib/libSDL2.a" ]; then
	f=$top/dl_cache/SDL2-$SDL.tar.gz
	[ -f "$f" ] || curl -sfL -o "$f" https://github.com/libsdl-org/SDL/releases/download/release-$SDL/SDL2-$SDL.tar.gz
	rm -rf "$dep/src"; mkdir -p "$dep/src"; tar xzf "$f" -C "$dep/src"
	cmake -S "$dep/src/SDL2-$SDL" -B "$dep/src/build" -DCMAKE_BUILD_TYPE=Release \
		-DCMAKE_INSTALL_PREFIX="$dep" -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
		-DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_TEST=OFF -DSDL_RPATH=OFF
	cmake --build "$dep/src/build" -j"$(nproc)"
	cmake --install "$dep/src/build"
fi
export PKG_CONFIG_PATH=$dep/lib/pkgconfig
rm -rf build-linux
cmake -S . -B build-linux -DCMAKE_BUILD_TYPE=Release -DENABLE_SDL3=OFF -DCMAKE_PREFIX_PATH="$dep" \
	-DCMAKE_DISABLE_FIND_PACKAGE_X11=ON -DENABLE_TOOLS=OFF -DENABLE_MAN_PAGES=OFF
cmake --build build-linux -j"$(nproc)" -t hatari
grep -E 'HAVE_(SLIRP|PCAP|TAP)' build-linux/config.h

ver=$(git describe --tags --always)
name=hatari-asv-$ver-linux-x86_64
rm -rf "$name"; mkdir -p "$name/lib"
cp build-linux/src/hatari "$name/"
strip "$name/hatari"
# the libraries that ship: everything ldd finds except the C library and
# the display, GL and sound stacks (SDL opens those itself, from the system)
keep() {
	case "$1" in
	libc.so*|libm.so*|libdl.so*|libpthread.so*|librt.so*|ld-linux*|libresolv.so*|\
	libX*|libxcb*|libGL*|libEGL*|libdrm*|libgbm*|libwayland*|libxkbcommon*|\
	libasound*|libpulse*|libdbus*|libsystemd*|libstdc++*|libgcc_s*) return 1 ;;
	esac
}
for so in $(ldd "$name/hatari" | awk '$3 ~ /^\// {print $3}'); do
	b=$(basename "$so")
	keep "$b" && cp -L "$so" "$name/lib/$b"
done
patchelf --set-rpath '$ORIGIN/lib' "$name/hatari"
for so in "$name"/lib/*; do patchelf --set-rpath '$ORIGIN' "$so"; done
echo "== shipped"; ls -l "$name/lib"
echo "== needed from the system"; ldd "$name/hatari" | grep -v "$name/lib" || true
git rev-parse HEAD > "$name/version.txt"; date -u >> "$name/version.txt"
cp gpl.txt readme.txt "$name/"
cat > "$name/README-linux.txt" <<EOF
Hatari (sp1's fork: DaynaPORT SCSI networking, VME cards, ATW800/2) for
Linux x86_64, built on Ubuntu 22.04 so it runs on glibc 2.35 and newer.
SDL2 is linked in and opens X11 or Wayland and ALSA, PulseAudio or PipeWire
from the system; libslirp, glib and libpng are in lib/. Networking: SLIRP
and TAP (no pcap).
SDL $SDL; source: https://github.com/slaapliedje/hatari, commit in version.txt.
EOF
tar czf "$name.tar.gz" "$name"
"$name/hatari" --version
echo "$name.tar.gz"

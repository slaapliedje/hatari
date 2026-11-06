#!/bin/sh
# Runs a program that takes screenshots with XBIOS Scrdmp, and compares
# each, by its pixels' signature, with results/<test>-<n>.png

if [ $# -lt 4 ] || [ "$1" = "-h" ] || [ "$1" = "--help" ]; then
	echo "Usage: $0 <hatari> <test> <machine> <vme card> [hatari options]"
	exit 1
fi

if command -v gm >/dev/null 2>&1; then
	identify="gm identify"
elif command -v identify >/dev/null 2>&1; then
	identify=identify
else
	echo "Need either 'gm' (GraphicsMagick) or 'identify' (ImageMagick)"
	exit 1
fi

hatari=$1
shift
if [ ! -x "$hatari" ]; then
	echo "First parameter must point to valid hatari executable."
	exit 1
fi;

test=$1
machine=$2
card=$3
shift 3
basedir=$(dirname "$0")
testdir=$(mktemp -d)

remove_temp() {
  rm -rf "$testdir"
}
trap remove_temp EXIT

export HATARI_TEST=vme
export SDL_VIDEODRIVER=dummy
export SDL_AUDIODRIVER=dummy
unset TERM

cp "$basedir/$test.tos" "$testdir"
HOME="$testdir" $hatari --log-level fatal --sound off -z 1 \
	--bios-intercept on --statusbar off --drive-led off --fast-forward on \
	--run-vbls 500 --frameskips 0 --tos none --screenshot-dir "$testdir" \
	--machine "$machine" --vme "$card" "$@" "$testdir/$test.tos" \
	> "$testdir/log.txt" 2>&1
exitstat=$?
if [ $exitstat -ne 0 ]; then
	echo "Test FAILED, Hatari returned error status ${exitstat}."
	cat "$testdir/log.txt"
	exit 1
fi

n=1
while [ -e "$basedir/results/$test-$n.png" ]; do
	ref="$basedir/results/$test-$n.png"
	# PNG, or BMP from a Hatari built without libpng
	shot=$(ls "$testdir"/grab"$(printf %04d $n)".* 2>/dev/null)
	if [ -z "$shot" ]; then
		echo "Test FAILED: screenshot $n has not been taken."
		exit 1
	fi
	if [ "$($identify -format "%#" "$ref")" != "$($identify -format "%#" "$shot")" ]; then
		echo "Test FAILED: screenshot $n differs from $ref."
		exit 1
	fi
	n=$((n + 1))
done
if [ $n -eq 1 ]; then
	echo "Test FAILED: no reference images for $test."
	exit 1
fi

echo "Test PASSED."
exit 0

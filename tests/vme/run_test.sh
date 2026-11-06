#!/bin/sh

if [ $# -lt 4 ] || [ "$1" = "-h" ] || [ "$1" = "--help" ]; then
	echo "Usage: $0 <hatari> <test> <machine> <vme card> [<variant>] [hatari options]"
	exit 1;
fi

hatari=$1
shift
if [ ! -x "$hatari" ]; then
	echo "First parameter must point to valid hatari executable."
	exit 1;
fi;

test=$1
machine=$2
card=$3
shift 3
# a variant name tells results of other card settings apart
variant=""
case "$1" in
	""|-*) ;;
	*) variant="-$1"; shift ;;
esac
basedir=$(dirname "$0")
testdir=$(mktemp -d)

remove_temp() {
  rm -rf "$testdir"
}
trap remove_temp EXIT

export HATARI_TEST=vme
export SDL_VIDEODRIVER=dummy
export SDL_AUDIODRIVER=dummy

cp "$basedir/$test.tos" "$testdir"
HOME="$testdir" $hatari --log-level fatal --fast-forward on --sound off \
	--run-vbls 500 --tos none --machine "$machine" --vme "$card" "$@" \
	"$testdir/$test.tos" > "$testdir/log.txt" 2>&1
exitstat=$?
if [ $exitstat -ne 0 ]; then
	echo "Test FAILED, Hatari returned error status ${exitstat}."
	cat "$testdir/log.txt"
	exit 1
fi

# the program writes TOS line ends (CR LF), the results are plain text
expected="$basedir/results/$test-$machine-$card$variant.txt"
tr -d '\r' < "$testdir/$(echo "$test" | tr a-z A-Z).TXT" > "$testdir/output.txt"
if ! diff -q "$expected" "$testdir/output.txt"; then
	echo "Test FAILED, output differs:"
	diff -u "$expected" "$testdir/output.txt"
	exit 1
fi

echo "Test PASSED."
exit 0

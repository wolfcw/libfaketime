# libfaketime-specific common support routines for tests

# say which *_fakecmd wrapper to use
platform()
{
	# may want to expand the pattern for linuxlike
	typeset out=$(uname)
	case "$out" in
	*Darwin*) echo "mac" ;;
	*Linux*) echo "linuxlike" ;;
    GNU|GNU/kFreeBSD) echo "linuxlike" ;;
        *SunOS*) echo "sunos" ;;
	*) echo 1>&2 unsupported platform, uname=\"$out\" ;;
	esac
}

# run faked command on a mac
# UNTESTED
mac_fakecmd()
{
	typeset timestring="$1"; shift
	typeset fakelib=../src/libfaketime.1.dylib
	DYLD_INSERT_LIBRARIES="$fakelib" \
	DYLD_FORCE_FLAT_NAMESPACE=1 \
	FAKETIME="$timestring" \
	"$@"
}

sunos_fakecmd()
{
        typeset timestring="$1"; shift
        typeset fakelib=../src/libfaketime.so.1
	LD_PRELOAD="$fakelib" \
	FAKETIME="$timestring" \
        "$@"
}

# run faked command on linuxlike OS
linuxlike_fakecmd()
{
	typeset timestring="$1"; shift
	FTPL="${FAKETIME_TESTLIB:-../src/libfaketime.so.1}"
	typeset fakelib="$FTPL"
	LD_PRELOAD="$fakelib" \
	FAKETIME="$timestring" \
	"$@"
}

# run a command with libfaketime using the given timestring
fakecmd()
{
	${PLATFORM}_fakecmd "$@"
}

# Caller-sensitive tests need libfaketime to see the application or probe
# directly. ASan's time interceptors would otherwise appear as the caller.
caller_sensitive_linux_env()
{
	typeset preload="${FAKETIME_TESTLIB:-../src/libfaketime.so.1}"
	if [ -n "${FAKETIME_SANITIZER_LIB:-}" ]; then
		# The sanitizer harness supplies libasan:libfaketime. Reverse only
		# these two libraries for this command and keep both loaded.
		preload="${FAKETIME_SANITIZER_LIB#*:}:${FAKETIME_SANITIZER_LIB%%:*}"
		env "ASAN_OPTIONS=${ASAN_OPTIONS:+$ASAN_OPTIONS:}verify_asan_link_order=0" \
			"LD_PRELOAD=$preload" "$@"
	else
		env "LD_PRELOAD=$preload" "$@"
	fi
}

# generate a sequence of numbers from a to b
range()
{
	typeset a=$1 b=$2
	typeset i=$a
	while ((i <= b)); do
		echo $i
		((i = i+1))
	done
}

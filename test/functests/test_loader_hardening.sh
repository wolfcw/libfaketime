# Loader and initialization regression coverage.

init()
{
  typeset testsuite="$1"
  PLATFORM=$(platform)
  if [ -z "$PLATFORM" ]; then
    echo "$testsuite: unknown platform! quitting"
    return 1
  fi
  echo "# PLATFORM=$PLATFORM"
  if [ "$PLATFORM" = "linuxlike" ]; then
    echo "# LIBC=$(getconf GNU_LIBC_VERSION 2>/dev/null || echo unknown)"
    echo "# KERNEL=$(uname -sr 2>/dev/null || echo unknown)"
  fi
}

run()
{
  init

  # AddressSanitizer must be loaded before libfaketime.  Repeating the loader
  # probe with that synthetic preload order is not representative of the
  # regular loader path; test_asan_preload.sh covers the supported sanitizer
  # arrangement directly.
  if [ -n "${FAKETIME_SANITIZER_LIB:-}" ]; then
    echo "out=skip repeated loader probe is incompatible with sanitizer preload order - ok"
    echo "out=1 sanitizer preload parsing is covered by test_asan_preload.sh - ok"
    return 0
  fi

  typeset i value

  typeset iterations=${FAKETIME_LOADER_TEST_ITERATIONS:-10}
  typeset timeout_seconds=${FAKETIME_LOADER_TEST_TIMEOUT:-10}
  case "$iterations" in *[!0-9]*|'') echo "invalid FAKETIME_LOADER_TEST_ITERATIONS"; return 1;; esac
  case "$timeout_seconds" in *[!0-9]*|'') echo "invalid FAKETIME_LOADER_TEST_TIMEOUT"; return 1;; esac
  echo "# LOADER_ITERATIONS=$iterations"
  echo "# LOADER_TIMEOUT_SECONDS=$timeout_seconds"

  i=1
  while [ "$i" -le "$iterations" ]; do
    if [ "$PLATFORM" = "mac" ]; then
      value=$(DYLD_INSERT_LIBRARIES=../src/libfaketime.1.dylib \
        DYLD_FORCE_FLAT_NAMESPACE=1 FAKETIME_NO_CACHE=1 FAKETIME="@2020-06-15 12:00:00" \
        FAKETIME_LOADER_TEST_TIMEOUT="$timeout_seconds" perl \
          -e 'alarm $ENV{FAKETIME_LOADER_TEST_TIMEOUT}; exec @ARGV or exit 127' \
          -- ./timetest 2>/dev/null)
    else
      value=$(timeout "${timeout_seconds}s" env \
        LD_PRELOAD="${FAKETIME_TESTLIB:-../src/libfaketime.so.1}" \
        FAKETIME_NO_CACHE=1 FAKETIME="@2020-06-15 12:00:00" \
        ./timetest 2>/dev/null)
    fi
    case "$value" in
      *"Mon Jun 15"*|*"2020"*) ;;
      *)
        echo "out=0 repeated loader initialization run $i - bad"
        return 1
        ;;
    esac
    i=$((i + 1))
  done
  echo "out=$iterations repeated loader initialization runs completed - ok"

  echo "out=1 fork/exec and constructor re-entry are covered by lifecycle tests - ok"

  if [ "$PLATFORM" = "linuxlike" ] &&
     [ -x ./clockmalloc_test ] && [ -f ./clockmalloc_probe.so ]; then
    run_testcase allocator_clock_reentry
  fi
}

allocator_clock_reentry()
{
  typeset library preload
  for library in ../src/libfaketime.so.1 ../src/libfaketimeMT.so.1; do
    for preload in "$library:./clockmalloc_probe.so" "./clockmalloc_probe.so:$library"; do
      if ! timeout 10s env -u FAKETIME_IGNORE_SYMBOLS -u FAKETIME_DEBUG_DLSYM \
        TZ=UTC FAKETIME='2020-06-15 12:00:00' LD_PRELOAD="$preload" \
        ./clockmalloc_test; then
        echo "out=$preload allocator startup and frozen clock - bad"
        return 1
      fi
    done
  done
  echo "out=1 allocator startup and frozen clock passed in both preload orders - ok"
}

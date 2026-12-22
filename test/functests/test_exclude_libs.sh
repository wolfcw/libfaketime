# FAKETIME_EXCLUDE_LIBS gives real time to callers inside the listed shared
# objects, while the rest of the process keeps the fake time.

init()
{
  PLATFORM=$(platform)
  if [ -z "$PLATFORM" ]; then
    echo "${TESTSUITE_NAME:-test_exclude_libs.sh}: unknown platform"
    return 1
  fi
  echo "# PLATFORM=$PLATFORM"
}

run_exclude_test()
{
  if [ "$PLATFORM" = "mac" ]; then
    env TZ=UTC DYLD_INSERT_LIBRARIES=../src/libfaketime.1.dylib \
      DYLD_FORCE_FLAT_NAMESPACE=1 EXCLUDE_LIBS_PROBE=./exclude_libs_probe.dylib \
      FAKETIME='@2000-01-01 00:00:00' "$@" ./exclude_libs_test
  else
    caller_sensitive_linux_env TZ=UTC \
      EXCLUDE_LIBS_PROBE=./exclude_libs_probe.so \
      FAKETIME='@2000-01-01 00:00:00' "$@" ./exclude_libs_test
  fi
}

run_case()
{
  typeset description="$1"
  shift
  if run_exclude_test "$@"; then
    echo "out=1 $description - ok"
  else
    echo "out=0 $description - bad"
    return 1
  fi
}

run()
{
  typeset probe=exclude_libs_probe.so
  init || return 1
  if [ "$PLATFORM" = "mac" ]; then
    probe=exclude_libs_probe.dylib
  fi

  run_testcase run_case "without EXCLUDE_LIBS the probe library sees fake time" \
    EXPECT_PROBE_REAL=0
  run_testcase run_case "an excluded library sees real time" \
    EXPECT_PROBE_REAL=1 FAKETIME_EXCLUDE_LIBS="$probe"
  run_testcase run_case "a name followed by a dot matches as a prefix" \
    EXPECT_PROBE_REAL=1 FAKETIME_EXCLUDE_LIBS=exclude_libs_probe
  run_testcase run_case "a prefix must end at a dot" \
    EXPECT_PROBE_REAL=0 FAKETIME_EXCLUDE_LIBS=exclude_libs
  run_testcase run_case "the library can be anywhere in the list" \
    EXPECT_PROBE_REAL=1 FAKETIME_EXCLUDE_LIBS="libnothing.so,$probe"
  run_testcase run_case "exclusion holds with caching disabled" \
    EXPECT_PROBE_REAL=1 FAKETIME_NO_CACHE=1 FAKETIME_EXCLUDE_LIBS="$probe"
  return 0
}

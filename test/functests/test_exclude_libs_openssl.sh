# OpenSSL checks certificate dates against the clock it reads from libcrypto.
# With a fake date before the certificate's start date, verification fails
# unless FAKETIME_EXCLUDE_LIBS gives libcrypto the real time.

init()
{
  typeset testsuite="$1"
  PLATFORM=$(platform)
  if [ -z "$PLATFORM" ]; then
    echo "$testsuite: unknown platform! quitting"
    return 1
  fi
  echo "# PLATFORM=$PLATFORM"
}

run_verify_test()
{
  if [ "$PLATFORM" = "mac" ]; then
    env TZ=UTC DYLD_INSERT_LIBRARIES=../src/libfaketime.1.dylib \
      DYLD_FORCE_FLAT_NAMESPACE=1 FAKETIME='@2010-01-01 00:00:00' \
      "$@" ./openssl_verify_test
  else
    env TZ=UTC LD_PRELOAD="${FAKETIME_TESTLIB:-../src/libfaketime.so.1}" \
      FAKETIME='@2010-01-01 00:00:00' "$@" ./openssl_verify_test
  fi
}

run_case()
{
  typeset description="$1"
  shift
  if run_verify_test "$@"; then
    echo "out=1 $description - ok"
  else
    echo "out=0 $description - bad"
    return 1
  fi
}

run()
{
  init
  if [ ! -x ./openssl_verify_test ]; then
    echo "out=skip OpenSSL development files are unavailable - ok"
    return 0
  fi

  run_case "OpenSSL sees the fake date without EXCLUDE_LIBS" \
    EXPECT_VERIFY=not_yet_valid
  run_case "OpenSSL sees the real date when libcrypto is excluded" \
    EXPECT_VERIFY=ok FAKETIME_EXCLUDE_LIBS=libcrypto
}

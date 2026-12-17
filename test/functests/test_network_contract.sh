# TCP time configuration contract. Each case runs a fresh preloaded process.

run()
{
  if [ "$(uname -s)" != Linux ]; then
    echo '# TCP contract tests require Linux'
    return 0
  fi
  run_testcase network_default_binding
  run_testcase network_disabled_remote_binding
  run_testcase network_non_one_remote_binding
  run_testcase network_remote_binding
  run_testcase network_transitions
  run_testcase network_invalid_frames
  run_testcase network_stop_rate
  run_testcase network_concurrent_updates
  run_testcase network_follow_no_cache
  run_testcase network_environment_precedence
  run_testcase network_file_fallback
  run_testcase network_framing
  run_testcase network_oversize
  run_testcase network_fork
  return 0
}

network_case()
{
  typeset scenario="$1" library output status failed=0
  typeset -a libraries
  if [ "${FAKETIME_NETWORK_BOTH_VARIANTS:-0}" = 1 ]; then
    libraries=("${FAKETIME_NETWORK_LIBDIR:-../src}/libfaketime.so.1"
               "${FAKETIME_NETWORK_LIBDIR:-../src}/libfaketimeMT.so.1")
  else
    libraries=("${FAKETIME_TESTLIB:-../src/libfaketime.so.1}")
  fi
  for library in "${libraries[@]}"; do
    output=$(env -u LD_PRELOAD -u FAKETIME FAKETIME_TESTLIB="$library" \
      timeout -k 2s 20s ./network_contract_test "$scenario" 2>&1)
    status=$?
    if [ "$status" -eq 0 ]; then
      echo "out=1 TCP $scenario ($library) - ok"
    else
      echo "out=0 TCP $scenario ($library), status=$status: $output - bad"
      failed=1
    fi
  done
  return "$failed"
}

network_default_binding() { network_case default_binding; }
network_disabled_remote_binding() { network_case disabled_remote_binding; }
network_non_one_remote_binding() { network_case non_one_remote_binding; }
network_remote_binding() { network_case remote_binding; }
network_transitions() { network_case transitions; }
network_invalid_frames() { network_case invalid_frames; }
network_stop_rate() { network_case stop_rate; }
network_concurrent_updates() { network_case concurrent_updates; }
network_follow_no_cache() { network_case follow_no_cache; }
network_environment_precedence() { network_case environment_precedence; }
network_file_fallback() { network_case file_fallback; }
network_framing() { network_case framing; }
network_oversize() { network_case oversize; }
network_fork() { network_case fork; }
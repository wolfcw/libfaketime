# Cross-platform checks for the basic clock and wait contract.

init()
{
	typeset testsuite="$1"
	PLATFORM=$(platform)
	if [ -z "$PLATFORM" ]; then
		echo "$testsuite: unknown platform! quitting"
		return 1
	fi
	echo "# PLATFORM=$PLATFORM"
	return 0
}

run()
{
	init
	run_testcase realtime_absolute_value
	run_testcase realtime_negative_fraction
	run_testcase monotonic_is_non_decreasing
	run_testcase sleep_returns
	run_testcase invalid_clock_id_fails
	run_testcase null_clock_output_fails
	run_testcase past_wait_deadlines_timeout
	run_testcase semaphore_deadlines
	run_testcase semaphore_deadlines_absolute
	run_testcase semaphore_deadlines_rate
	run_testcase c11_deadlines_past
	run_testcase c11_deadlines_future
	run_testcase c11_deadlines_absolute
	run_testcase c11_deadlines_rate
	run_testcase c11_deadlines_time64
	run_testcase positive_poll_timeout
	run_testcase select_timeout_contract
}

positive_poll_timeout()
{
	typeset result
	result=$(FAKETIME_DONT_FAKE_MONOTONIC=1 fakecmd "+0 x2" ./wait_timeout_contract_test)
	asserteq "$result" "positive poll timeout was preserved" \
		"positive poll timeout should not be truncated to zero"
}

select_timeout_contract()
{
	typeset result
	result=$(FAKETIME_DONT_FAKE_MONOTONIC=1 fakecmd "+0 x2" ./wait_api_contract_test)
	if [ "$PLATFORM" = "mac" ]; then
		asserteq "$result" "select and pselect timeout contracts passed" \
			"select and pselect timeout contracts should be preserved"
	else
		asserteq "$result" "select, pselect, and ppoll timeout contracts passed" \
			"select, pselect, and ppoll timeout contracts should be preserved"
	fi
}

semaphore_deadlines()
{
	semaphore_deadlines_with_config "+0"
}

semaphore_deadlines_absolute()
{
	semaphore_deadlines_with_config "2030-01-01 00:00:00"
}

semaphore_deadlines_rate()
{
	semaphore_deadlines_with_config "+0 x2"
}

semaphore_deadlines_with_config()
{
	typeset result
	if [ "$PLATFORM" = "mac" ]; then
		echo "out=skip sem_timedwait is unavailable on macOS - ok"
		return 0
	fi
	result=$(fakecmd "$1" ./sem_contract_test)
	asserteq "$result" "semaphore realtime, monotonic, and null handling passed" \
		"semaphore timed-wait contract should be preserved"
}

c11_deadlines_past()
{
	c11_deadlines_with_config ./cnd_contract_test "-30d" "$(($(date +%s) - 30 * 86400))" 50
}

c11_deadlines_future()
{
	c11_deadlines_with_config ./cnd_contract_test "+30d" "$(($(date +%s) + 30 * 86400))" 50
}

c11_deadlines_absolute()
{
	c11_deadlines_with_config ./cnd_contract_test "2030-01-01 00:00:00" 1893456000 50
}

c11_deadlines_rate()
{
	# 200 fake ms at x0.25 take about 800 real ms.
	c11_deadlines_with_config ./cnd_contract_test "+0 x0.25" "$(date +%s)" 500
}

c11_deadlines_time64()
{
	typeset abi expected
	if [ "$PLATFORM" != linuxlike ]; then
		echo "out=skip 32-bit glibc time64 ABI is unavailable - ok"
		return 0
	fi
	abi=$(./abi_info_test) || return 1
	if ! echo "$abi" | grep -qx 'libc=glibc' || ! echo "$abi" | grep -qx 'time_t_bits=32'; then
		echo "out=skip 32-bit glibc time64 ABI is unavailable - ok"
		return 0
	fi

	expected=$(($(date +%s) - 30 * 86400))
	c11_deadlines_with_config ./cnd_time64_contract_test "-30d" "$expected" 50 || return 1
	expected=$(($(date +%s) + 30 * 86400))
	c11_deadlines_with_config ./cnd_time64_contract_test "+30d" "$expected" 50 || return 1
	FAKETIME_TESTLIB="../src/libfaketime-time64.so.1" \
		c11_deadlines_with_config ./cnd_time64_contract_test "@2040-01-01 00:00:00" 2208988800 50
}

c11_deadlines_with_config()
{
	typeset binary="$1" config="$2" expected="$3" minimum="$4" result
	if [ "$PLATFORM" != linuxlike ]; then
		echo "out=skip C11 wait interposition is Linux-only - ok"
		return 0
	fi
	if ! result=$(TZ=UTC FAKETIME_DONT_FAKE_MONOTONIC=1 fakecmd "$config" "$binary" "$expected" "$minimum"); then
		echo "out=0 $binary failed with FAKETIME=$config - bad"
		return 1
	fi
	case "$result" in
	"cnd_timedwait unavailable") echo "out=skip $result - ok" ;;
	*) asserteq "$result" "cnd_timedwait deadlines passed" \
		"C11 timed waits should use the faked clock's deadline ($binary, $config)" ;;
	esac
}

realtime_absolute_value()
{
	typeset actual
	actual=$(fakecmd "2020-06-15 12:00:00" perl -MPOSIX -e \
		'print strftime("%Y-%m-%d %H:%M:%S", localtime(time))')
	asserteq "$actual" "2020-06-15 12:00:00" \
		"realtime clock should honor absolute configuration"
}

realtime_negative_fraction()
{
	typeset actual
	actual=$(fakecmd "@2020-01-01 00:00:00.750000000" perl -MPOSIX -e \
		'my @local = localtime(time); print $local[5] + 1900')
	asserteq "$actual" "2020" \
		"fractional realtime values should retain the calendar second"
}

monotonic_is_non_decreasing()
{
	typeset result
	result=$(fakecmd "+0" perl -MTime::HiRes=clock_gettime,CLOCK_MONOTONIC -e \
		'my $a = clock_gettime(CLOCK_MONOTONIC); my $b = clock_gettime(CLOCK_MONOTONIC); print($b >= $a ? "ok" : "bad")')
	asserteq "$result" "ok" "monotonic clock should not move backwards"
}

sleep_returns()
{
	typeset result
	result=$(fakecmd "+0" perl -e 'select undef, undef, undef, 0.01; print "ok"')
	asserteq "$result" "ok" "short relative sleep should return"
}

invalid_clock_id_fails()
{
	typeset result
	result=$(fakecmd "+0" perl -MPOSIX -e \
		'my $ok = !eval { clock_gettime(-1); 1 }; print($ok ? "ok" : "bad")')
	asserteq "$result" "ok" "invalid clock id should fail"
}

null_clock_output_fails()
{
	typeset result
	result=$(fakecmd "+0" ./clock_error_test)
	asserteq "$result" "clock_gettime(NULL) returned EFAULT" \
		"null clock output should fail with EFAULT"
}

past_wait_deadlines_timeout()
{
	typeset result
	result=$(fakecmd "+0" ./wait_contract_test)
	if [ "$PLATFORM" = "mac" ]; then
		asserteq "$result" "realtime past deadline returned ETIMEDOUT" \
			"past realtime deadline should time out"
	else
		asserteq "$result" "realtime and monotonic past deadlines returned ETIMEDOUT" \
			"past realtime and monotonic deadlines should time out"
	fi
}

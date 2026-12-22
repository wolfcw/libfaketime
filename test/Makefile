CC = gcc

CFLAGS += -std=gnu99 -Wall -DFAKE_STAT -Werror -Wextra $(FAKETIME_COMPILE_CFLAGS) -U_FILE_OFFSET_BITS -U_TIME_BITS
LDFLAGS += -lrt -lpthread
TEST_DEMO ?= 1

SRC = timetest.c
OBJ = ${SRC:.c=.o}

TEST_SNIPPETS = $(notdir $(basename $(wildcard snippets/*.c)))
EXPECTATIONS = $(notdir $(basename $(wildcard snippets/*.variable)))

ALL_TESTS = timetest test shm_layout_test abi_info_test set_mtime time_ops_test clock_consistency_test clock_error_test wait_contract_test wait_api_contract_test sem_contract_test cnd_contract_test wait_timeout_contract_test timerfd_contract_test asan_preload_test fd_leak_test fd_liveness_test fd_closure_test privilege_drop_test emfile_clock_test timezone_contract_test stat_entry_points_test command_filter_thread_test rate_transition_test \
  network_contract_test exclude_libs_test exclude_libs_probe.so config_reload_test

TIME64_CFLAGS = -D_FILE_OFFSET_BITS=64 -D_TIME_BITS=64
IS_GLIBC := $(shell $(CC) -dM -E -include features.h - < /dev/null 2>/dev/null | grep -q __GLIBC__ && echo 1 || echo 0)
ifeq ($(IS_GLIBC),1)
TIME64_LIB_DEP = ../src/libfaketime-time64.so.1
CLOCKMALLOC_TEST_DEPS = clockmalloc_probe.so clockmalloc_test
CND_TIME64_TEST = cnd_time64_contract_test
ALL_TESTS += $(CND_TIME64_TEST)
else
TIME64_LIB_DEP =
endif
ALL_TESTS += time64_contract_test

ifneq ($(filter -DINTERCEPT_SYSCALL,${CFLAGS}),)
ALL_TESTS += confirm_variadic_promotion syscall_contract_test
SYSCALL_TEST_DEP = syscall_contract_test
else
TEST_SNIPPETS := $(filter-out syscall%,${TEST_SNIPPETS})
EXPECTATIONS := $(filter-out syscall%,${EXPECTATIONS})
endif

ifneq ($(filter -DINTERCEPT_FUTEX,${CFLAGS}),)
ALL_TESTS += futex_contract_test futex_requeue_test
FUTEX_TEST_DEP = futex_contract_test futex_requeue_test
endif

ifneq ($(filter -DFAKE_PID,${CFLAGS}),)
ALL_TESTS += fake_pid_test fake_pid_contract_test
FAKE_PID_TEST_DEP = fake_pid_contract_test
endif

ifneq ($(filter -DFAKE_RANDOM,${CFLAGS}),)
ALL_TESTS += random_test
RANDOM_TEST_DEP = random_test
endif

ifneq ($(filter -DFAKE_FILE_TIMESTAMPS -DFAKE_UTIME,${CFLAGS}),)
ALL_TESTS += file_timestamp_test
FILE_TIMESTAMP_TEST_DEP = file_timestamp_test
endif

OPENSSL_CFLAGS := $(shell pkg-config --cflags openssl 2>/dev/null)
OPENSSL_LIBS := $(shell pkg-config --libs openssl 2>/dev/null)
ifneq ($(OPENSSL_LIBS),)
ALL_TESTS += openssl_verify_test
OPENSSL_TEST_DEP = openssl_verify_test
endif

all: $(ALL_TESTS) init_reentry.so

.c.o:
	${CC} -c ${CFLAGS} $<

timetest: ${OBJ}
	${CC} -o $@ ${OBJ} ${LDFLAGS}

shm_layout_test: shm_layout_test.c ../src/faketime_common.h
	${CC} -o $@ ${CFLAGS} $<

abi_info_test: abi_info_test.c
	${CC} -o $@ ${CFLAGS} $<

time64_contract_test: time64_contract_test.c ${TIME64_LIB_DEP}
	${CC} -o $@ ${CFLAGS} ${TIME64_CFLAGS} $<

set_mtime: set_mtime.c
	${CC} -o $@ ${CFLAGS} $<

asan_preload_test: asan_preload_test.c
	${CC} -o $@ ${CFLAGS} $< ${LDFLAGS}

fd_leak_test: fd_leak_test.c
	${CC} -o $@ ${CFLAGS} $<

fd_liveness_test: fd_liveness_test.c
	${CC} -o $@ ${CFLAGS} $<

fd_closure_test: fd_closure_test.c
	${CC} -o $@ ${CFLAGS} $< ${LDFLAGS}

privilege_drop_test: privilege_drop_test.c
	${CC} -o $@ ${CFLAGS} $< ${LDFLAGS}

emfile_clock_test: emfile_clock_test.c
	${CC} -o $@ ${CFLAGS} $<

timezone_contract_test: timezone_contract_test.c
	${CC} -o $@ ${CFLAGS} $<

command_filter_thread_test: command_filter_thread_test.c
	${CC} -o $@ ${CFLAGS} $< ${LDFLAGS}

rate_transition_test: rate_transition_test.c
	${CC} -o $@ ${CFLAGS} $< ${LDFLAGS}

network_contract_test: network_contract_test.c
	${CC} -o $@ ${CFLAGS} $< ${LDFLAGS}

time_ops_test: time_ops_test.c ../src/time_ops.h
	${CC} -o $@ ${CFLAGS} $<

clock_consistency_test: clock_consistency_test.c
	${CC} -o $@ ${CFLAGS} $<

clock_error_test: clock_error_test.c
	${CC} -o $@ ${CFLAGS} $<

wait_contract_test: wait_contract_test.c
	${CC} -o $@ ${CFLAGS} $< ${LDFLAGS}

wait_api_contract_test: wait_api_contract_test.c
	${CC} -o $@ ${CFLAGS} $< ${LDFLAGS}

timerfd_contract_test: timerfd_contract_test.c
	${CC} -o $@ ${CFLAGS} $<

sem_contract_test: sem_contract_test.c
	${CC} -o $@ ${CFLAGS} $< ${LDFLAGS}

cnd_contract_test: cnd_contract_test.c
	${CC} -o $@ ${CFLAGS} $< ${LDFLAGS}

cnd_time64_contract_test: cnd_contract_test.c
	${CC} -o $@ ${CFLAGS} ${TIME64_CFLAGS} $< ${LDFLAGS}

wait_timeout_contract_test: wait_timeout_contract_test.c
	${CC} -o $@ ${CFLAGS} $< ${LDFLAGS}

init_reentry.so: init_reentry.c
	${CC} -shared -fPIC -o $@ ${CFLAGS} $<

clockmalloc_probe.so: clockmalloc_probe.c
	${CC} -shared -fPIC -o $@ ${CFLAGS} $< -lrt

clockmalloc_test: clockmalloc_test.c
	${CC} -o $@ ${CFLAGS} $< ${LDFLAGS} -ldl

exclude_libs_probe.so: exclude_libs_probe.c
	${CC} -shared -fPIC -o $@ ${CFLAGS} $< -lrt

exclude_libs_test: exclude_libs_test.c
	${CC} -o $@ ${CFLAGS} $< ${LDFLAGS} -ldl

config_reload_test: config_reload_test.c
	${CC} -o $@ ${CFLAGS} $< ${LDFLAGS}

openssl_verify_test: openssl_verify_test.c
	${CC} -o $@ ${CFLAGS} ${OPENSSL_CFLAGS} $< ${OPENSSL_LIBS}

fake_pid_test: fake_pid_test.c
	${CC} -o $@ ${CFLAGS} $<

fake_pid_contract_test: fake_pid_contract_test.c
	${CC} -o $@ ${CFLAGS} $<

random_test: random_test.c
	${CC} -o $@ ${CFLAGS} $<

file_timestamp_test: file_timestamp_test.c
	${CC} -o $@ ${CFLAGS} $<

syscall_contract_test: syscall_contract_test.c
	${CC} -o $@ ${CFLAGS} $<

futex_contract_test: futex_contract_test.c
	${CC} -o $@ ${CFLAGS} $<

futex_requeue_test: futex_requeue_test.c
	${CC} -o $@ ${CFLAGS} $<

# Helpers used by the functional tests. Ensure they are built before
# functest runs.
TEST_HELPERS = timetest abi_info_test shm_layout_test time64_contract_test \
  time_ops_test clock_consistency_test set_mtime clock_error_test wait_contract_test \
  wait_api_contract_test sem_contract_test cnd_contract_test wait_timeout_contract_test \
  timerfd_contract_test asan_preload_test fd_leak_test fd_liveness_test \
  fd_closure_test privilege_drop_test emfile_clock_test \
  timezone_contract_test stat_entry_points_test command_filter_thread_test \
  rate_transition_test network_contract_test exclude_libs_test exclude_libs_probe.so \
  config_reload_test \
  init_reentry.so ${RANDOM_TEST_DEP} \
  ${FILE_TIMESTAMP_TEST_DEP} ${FAKE_PID_TEST_DEP} ${SYSCALL_TEST_DEP} \
  ${FUTEX_TEST_DEP} ${CLOCKMALLOC_TEST_DEPS} ${OPENSSL_TEST_DEP} ${CND_TIME64_TEST}

test: functest
	@echo
	@./abi_info_test
	@./time64_contract_test
	@./time_ops_test
	@if [ "$(TEST_DEMO)" != 0 ]; then ./test.sh; fi

# run functional tests
functest: ${TEST_HELPERS}
	./testframe.sh functests

%_test: %_test.c
	${CC} -o $@ ${CFLAGS} $<

randomtest: repeat_random
	./randomtest.sh

# ensure our variadic argument unpacking/repacking works as expected
confirm_variadic_promotion: variadic_promotion
	./variadic_promotion
variadic_promotion: variadic/main.o variadic/outer.o variadic/inner.o
	${CC} -o $@ ${CFLAGS} $^
variadic/%.o: variadic/%.c
	${CC} -c -o $@ ${CFLAGS} $<

# run snippet tests
snippets: test_variable_data test_library_constructors

## test snippet behavior across env var setting over time:
test_variable_data: test_variable_data.sh $(foreach f,${EXPECTATIONS},run_${f})
	./test_variable_data.sh ${EXPECTATIONS}

run_%: _run_test.c snippets/%.c
	sed s/SNIPPET_NAME/$*/g < _run_test.c | ${CC} -o $@ ${CFLAGS} -x c - 

## test snippets in other library constructors:
test_library_constructors: $(foreach f,${TEST_SNIPPETS},test_lib_${f})
test_lib_%: test_constructors.sh use_lib_% lib%.so
	./test_constructors.sh $*

lib%.so: _libtest.c snippets/%.c
	sed s/SNIPPET_NAME/$*/g < _libtest.c | ${CC} -shared -o $@ -fpic ${CFLAGS} -x c -

use_lib_%: _use_lib_test.c snippets/%.c lib%.so
	sed s/SNIPPET_NAME/$*/g < _use_lib_test.c | ${CC} -L. -o $@ ${CFLAGS} -x c - -l$*


## cleanup and metainformation

clean:
	@rm -f clockmalloc_probe.so clockmalloc_test cnd_time64_contract_test
	@rm -f network_contract_test exclude_libs_probe.so exclude_libs_test openssl_verify_test config_reload_test
	@rm -f ${OBJ} timetest shm_layout_test abi_info_test time64_contract_test set_mtime clock_error_test time_ops_test clock_consistency_test wait_contract_test wait_api_contract_test sem_contract_test cnd_contract_test wait_timeout_contract_test timerfd_contract_test asan_preload_test fd_leak_test fd_liveness_test fd_closure_test privilege_drop_test emfile_clock_test timezone_contract_test command_filter_thread_test rate_transition_test futex_contract_test futex_requeue_test init_reentry.so fake_pid_test fake_pid_contract_test random_test file_timestamp_test stat_entry_points_test syscall_contract_test getrandom_test syscall_test $(foreach f,${TEST_SNIPPETS},use_lib_${f} lib${f}.so run_${f}) variadic_promotion variadic/*.o repeat_random libmallocintercept.so

distclean: clean
	@echo

.PHONY: all test clean distclean randomtest snippets test_variable_data test_library_constructors

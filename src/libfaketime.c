/*
 *  This file is part of libfaketime, version 0.9.14
 *
 *  libfaketime is free software; you can redistribute it and/or modify it
 *  under the terms of the GNU General Public License v2 as published by the
 *  Free Software Foundation.
 *
 *  libfaketime is distributed in the hope that it will be useful, but WITHOUT
 *  ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 *  FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 *  more details.
 *
 *  You should have received a copy of the GNU General Public License v2 along
 *  with the libfaketime; if not, write to the Free Software Foundation,
 *  Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

/*
 *      =======================================================================
 *      Global settings, includes, and macros                          === HEAD
 *      =======================================================================
 */

#define _GNU_SOURCE             /* required to get RTLD_NEXT defined */

#define _LARGEFILE64_SOURCE 1   /* required for stat64 on musl */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#ifdef __linux__
#include <sys/epoll.h>
#endif
#ifdef __GLIBC__
#ifndef __APPLE__
#include <gnu/libc-version.h>
#endif
#endif
#include <time.h>
#ifdef MACOS_DYLD_INTERPOSE
#include <pthread.h>
#include <sys/time.h>
#include <utime.h>
#endif
#include <math.h>
#include <ctype.h>
#include <sched.h>
#include <errno.h>
#include <string.h>
#include <semaphore.h>
#if defined FAKE_PTHREAD && defined __linux__ && defined __has_include
#if __has_include(<threads.h>)
#include <threads.h>
#define FAKE_C11_THREADS
#endif
#endif
#include <sys/mman.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <ftw.h>
#include <netinet/in.h>
#include <limits.h>
#include <signal.h>
#ifdef INTERCEPT_SYSCALL
#ifdef __linux__
#include <stdarg.h>
#include <sys/syscall.h>
#ifdef INTERCEPT_FUTEX
#include <linux/futex.h>
#endif
#else
#error INTERCEPT_SYSCALL should only be defined on GNU/Linux systems.
#endif
#endif
#ifdef __linux__
#include <sys/timerfd.h>
#endif

#include "uthash.h"

#include "android_compat.h"
#include "time_ops.h"
#include "faketime_common.h"
#include "ft_sem.h"

#if defined PTHREAD_SINGLETHREADED_TIME && defined FAKE_STATELESS
#undef PTHREAD_SINGLETHREADED_TIME
#endif

/* pthread-handling contributed by David North, TDI in version 0.7 */
#if defined PTHREAD_SINGLETHREADED_TIME || defined FAKE_PTHREAD
#include <pthread.h>
#ifdef __aarch64__
#ifndef _SYS_TIME_H
#define _SYS_TIME_H 1
#endif
#endif
#endif

#ifdef __ANDROID__
#include <dlfcn.h>
struct timeb {
  time_t time;
  unsigned short millitm;
  short timezone;
  short dstflag;
};
#else
#include <sys/timeb.h>
#include <dlfcn.h>
#endif

#ifdef FAKETIME_TIME64_BUILD
/* glibc redirects these public names to the time64 ABI when _TIME_BITS=64.
 * The dedicated test library still provides the public wrappers and the
 * internal versioned entry points itself, so suppress those header aliases
 * while compiling it. */
#ifdef clock_gettime
#undef clock_gettime
#endif
#ifdef gettimeofday
#undef gettimeofday
#endif
#ifdef time
#undef time
#endif
#ifdef stat
#undef stat
#endif
#ifdef stat64
#undef stat64
#endif
#endif

#define BUFFERLEN   256

#if defined __ARM_ARCH || defined FORCE_PTHREAD_NONVER
#define FT_PTHREAD_NONVER
#endif

#ifdef __has_attribute
#if __has_attribute (__symver__)
#define SYMVER(FUNCTION_NAME, EXPORTED_SYMBOL) __attribute__ (( __symver__ (#EXPORTED_SYMBOL)))
#endif
#endif
#ifndef SYMVER
#define SYMVER(FUNCTION_NAME, EXPORTED_SYMBOL) __asm__(".symver " #FUNCTION_NAME ", " #EXPORTED_SYMBOL);
#endif

static long stat_mtime_nsec(const struct stat *st);

static long parse_long_setting(const char *name, const char *value)
{
  char *end;
  long result;

  errno = 0;
  result = strtol(value, &end, 10);
  if (value == end || *end != '\0' || errno == ERANGE)
  {
    fprintf(stderr, "libfaketime: invalid numeric value for %s: %s\n", name, value);
    exit(EXIT_FAILURE);
  }
  return result;
}

static long parse_nonnegative_long_setting(const char *name, const char *value)
{
  long result = parse_long_setting(name, value);
  if (result < 0)
  {
    fprintf(stderr, "libfaketime: negative value for %s: %s\n", name, value);
    exit(EXIT_FAILURE);
  }
  return result;
}

static bool parse_finite_double_prefix(const char *value, double *result,
                                       char **endptr)
{
  char *end;

  errno = 0;
  *result = strtod(value, &end);
  if (endptr != NULL)
  {
    *endptr = end;
  }
  return value != end && errno != ERANGE && isfinite(*result);
}

static bool parse_finite_double(const char *value, double *result)
{
  char *end;
  return parse_finite_double_prefix(value, result, &end) && *end == '\0';
}

static bool scale_finite_double(double *value, double factor)
{
  double scaled = *value * factor;
  if (!isfinite(scaled))
  {
    return false;
  }
  *value = scaled;
  return true;
}

static bool double_to_timespec(double value, struct timespec *result)
{
  const time_t max_time = (time_t)(((uintmax_t)1 <<
                                    (sizeof(time_t) * CHAR_BIT - 1)) - 1);
  const time_t min_time = (time_t)(-max_time - 1);
  long double whole;
  long double fraction;
  long nsec;

  if (!isfinite(value))
  {
    return false;
  }
  whole = floorl((long double)value);
  /* Use strict bounds here: converting a value at a rounded floating-point
   * representation of a time_t limit must never invoke undefined behavior. */
  if ((whole >= 0 && whole >= (long double)max_time) ||
      (whole < 0 && whole <= (long double)min_time))
  {
    return false;
  }
  result->tv_sec = (time_t)whole;
  fraction = ((long double)value - whole) * SEC_TO_nSEC;
  nsec = (long)fraction;
  if (nsec >= SEC_TO_nSEC)
  {
    result->tv_sec++;
    nsec = 0;
  }
  result->tv_nsec = nsec;
  return true;
}

#ifndef __APPLE__
extern char *__progname;
#ifdef __sun
#include "sunos_endian.h"
#elif defined(__ANDROID__)
#include <sys/endian.h>
#else
#include <endian.h>
#endif
#else
/* endianness related macros */
#ifndef OSSwapHostToBigInt64
#define OSSwapHostToBigInt64(x) ((uint64_t)(x))
#endif
#define htobe64(x) OSSwapHostToBigInt64(x)
#ifndef OSSwapHostToLittleInt64
#define OSSwapHostToLittleInt64(x) OSSwapInt64(x)
#endif
#define htole64(x) OSSwapHostToLittleInt64(x)
#ifndef OSSwapBigToHostInt64
#define OSSwapBigToHostInt64(x) ((uint64_t)(x))
#endif
#define be64toh(x) OSSwapBigToHostInt64(x)
#ifndef OSSwapLittleToHostInt64
#define OSSwapLittleToHostInt64(x) OSSwapInt64(x)
#endif
#define le64toh(x) OSSwapLittleToHostInt64(x)

/* clock_gettime() and related clock definitions are missing on __APPLE__ */
#ifndef CLOCK_REALTIME
/* from GNU C Library time.h */
/* Identifier for system-wide realtime clock. ( == 1) */
#define CLOCK_REALTIME               CALENDAR_CLOCK
/* Monotonic system-wide clock. (== 0) */
#define CLOCK_MONOTONIC              SYSTEM_CLOCK
/* High-resolution timer from the CPU.  */
#define CLOCK_PROCESS_CPUTIME_ID     2
/* Thread-specific CPU-time clock.  */
#define CLOCK_THREAD_CPUTIME_ID      3
/* Monotonic system-wide clock, not adjusted for frequency scaling.  */
#define CLOCK_MONOTONIC_RAW          4
typedef int clockid_t;
#include <mach/clock.h>
#include <mach/mach.h>
#endif

#ifdef MACOS_DYLD_INTERPOSE
void do_macos_dyld_interpose(void);
#define DYLD_INTERPOSE(_new,_target) \
   __attribute__((used)) static struct{ const void* new; const void* target; } _interpose_##_target \
            __attribute__ ((section ("__DATA,__interpose"))) = { (const void*)(unsigned long)&_new, (const void*)(unsigned long)&_target };
#endif

#endif

/* some systems lack raw clock */
#ifndef CLOCK_MONOTONIC_RAW
#define CLOCK_MONOTONIC_RAW (CLOCK_MONOTONIC + 1)
#endif

#if defined FAKE_UTIME && !defined FAKE_FILE_TIMESTAMPS
#define FAKE_FILE_TIMESTAMPS
#endif

#ifdef FAKE_FILE_TIMESTAMPS
#ifndef __APPLE__
struct utimbuf {
  time_t actime;       /* access time */
  time_t modtime;      /* modification time */
};
#endif
#endif

#ifdef FAKE_RANDOM
#include <sys/random.h>
#endif

#if defined(__GLIBC__) && __TIMESIZE == 32
#if defined(__USE_TIME_BITS64) || defined(__USE_TIME64_REDIRECTS)
#define FT_GLIBC_TIME64_NATIVE
#else
#define FT_GLIBC_TIME64_COMPAT
/* glibc's time64 timespec on a platform whose default time_t is 32 bits. */
struct ft_glibc_timespec64
{
  int64_t tv_sec;
#if __BYTE_ORDER == __BIG_ENDIAN
  int32_t : 32;
#endif
  int32_t tv_nsec;
#if __BYTE_ORDER == __LITTLE_ENDIAN
  int32_t : 32;
#endif
};
#endif
#endif

/* These are glibc-internal ABI types used by the 32-bit time64 wrappers. */
#ifdef __GLIBC__
struct __timespec64
{
  uint64_t tv_sec;         /* Seconds */
  uint32_t tv_nsec;        /* this is 32-bit, apparently! */
};

struct __timeval64
{
  uint64_t tv_sec;         /* Seconds */
  uint64_t tv_usec;        /* this is 64-bit, apparently! */
};
#endif

/*
 * Per thread variable, which we turn on inside real_* calls to avoid modifying
 * time multiple times of for the whole process to prevent faking time
 */
static __thread bool dont_fake_thread = false;
/* Command filtering is decided once during process initialization.  Unlike
 * dont_fake_thread, it must apply to every thread created by that process. */
static bool command_excluded = false;
#define dont_fake (dont_fake_thread || command_excluded)

/* Wrapper for function calls, which we want to return system time */
#define DONT_FAKE_TIME(call)          \
  do {                                \
    bool dont_fake_orig = dont_fake_thread; \
    if (!dont_fake_thread)            \
    {                                 \
      dont_fake_thread = true;        \
    }                                 \
    call;                             \
    dont_fake_thread = dont_fake_orig; \
  } while (0)

/*
 * FAKETIME_EXCLUDE_LIBS: callers inside the listed shared objects get the real
 * time. The immediate caller is identified by the return address of the
 * exported time function; dladdr() maps it to a shared object once per call
 * site, and the answer is kept in a lock-free table shared by all threads.
 */
#define FT_EXCLUDE_LIBS_MAX 32
#define FT_CALLER_CACHE_SIZE 512 /* must be a power of two */

enum ft_caller_decision
{
  FT_CALLER_UNKNOWN = 0,
  FT_CALLER_FAKED = 1,
  FT_CALLER_EXCLUDED = 2
};

static char *exclude_libs_buffer = NULL;
static const char *exclude_libs[FT_EXCLUDE_LIBS_MAX];
static size_t exclude_libs_count = 0;
static bool exclude_libs_enabled = false;
static bool exclude_libs_debug = false;
static uintptr_t caller_cache_keys[FT_CALLER_CACHE_SIZE];
static unsigned char caller_cache_decisions[FT_CALLER_CACHE_SIZE];
static bool caller_cache_full_reported = false;
static __thread bool caller_lookup_active = false;

static void parse_exclude_libs(const char *value)
{
  char *entry, *saveptr;

  exclude_libs_buffer = strdup(value);
  if (exclude_libs_buffer == NULL)
  {
    fprintf(stderr, "Error: Could not copy the environment variable value.\n");
    exit(EXIT_FAILURE);
  }

  entry = strtok_r(exclude_libs_buffer, ",", &saveptr);
  while (entry != NULL)
  {
    if (exclude_libs_count == FT_EXCLUDE_LIBS_MAX)
    {
      fprintf(stderr, "libfaketime: FAKETIME_EXCLUDE_LIBS lists more than %d libraries; "
              "ignoring the rest\n", FT_EXCLUDE_LIBS_MAX);
      break;
    }
    exclude_libs[exclude_libs_count++] = entry;
    entry = strtok_r(NULL, ",", &saveptr);
  }
  exclude_libs_enabled = (exclude_libs_count > 0);
}

/* An entry matches the object's file name exactly, or as a prefix followed by
 * a dot, so "libssl.so" matches "libssl.so.3". */
static bool lib_name_excluded(const char *path)
{
  const char *base = strrchr(path, '/');
  size_t i;

  base = (base != NULL) ? base + 1 : path;
  for (i = 0; i < exclude_libs_count; i++)
  {
    size_t len = strlen(exclude_libs[i]);
    if (strncmp(base, exclude_libs[i], len) == 0
        && (base[len] == '\0' || base[len] == '.'))
    {
      return true;
    }
  }
  return false;
}

static unsigned char lookup_caller(const void *return_address)
{
  Dl_info info;
  bool excluded = false;

  caller_lookup_active = true;
  DONT_FAKE_TIME(
    if (dladdr(return_address, &info) != 0 && info.dli_fname != NULL)
    {
      excluded = lib_name_excluded(info.dli_fname);
    }
  );
  caller_lookup_active = false;

  if (excluded && exclude_libs_debug)
  {
    fprintf(stderr, "libfaketime: real time for caller %p in %s\n",
            return_address, info.dli_fname);
  }
  return excluded ? FT_CALLER_EXCLUDED : FT_CALLER_FAKED;
}

static bool ft_caller_excluded(const void *return_address)
{
  uintptr_t key = (uintptr_t)return_address;
  size_t slot, probe;
  unsigned char decision;

  /* Calls made while faking is already off, or from inside a lookup (an
   * allocator that reads the clock, for example), need no decision. */
  if (!exclude_libs_enabled || dont_fake_thread || caller_lookup_active || key == 0)
  {
    return false;
  }

  slot = (size_t)((key ^ (key >> 16)) * 0x9E3779B1u) & (FT_CALLER_CACHE_SIZE - 1);
  for (probe = 0; probe < FT_CALLER_CACHE_SIZE; probe++)
  {
    uintptr_t current = __atomic_load_n(&caller_cache_keys[slot], __ATOMIC_ACQUIRE);

    if (current == 0)
    {
      uintptr_t expected = 0;
      decision = lookup_caller(return_address);
      if (__atomic_compare_exchange_n(&caller_cache_keys[slot], &expected, key, false,
                                      __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)
          || expected == key)
      {
        __atomic_store_n(&caller_cache_decisions[slot], decision, __ATOMIC_RELEASE);
        return decision == FT_CALLER_EXCLUDED;
      }
      current = expected; /* another call site took the slot; keep probing */
    }

    if (current == key)
    {
      decision = __atomic_load_n(&caller_cache_decisions[slot], __ATOMIC_ACQUIRE);
      if (decision == FT_CALLER_UNKNOWN)
      {
        /* The thread that claimed the slot has not stored its answer yet. */
        decision = lookup_caller(return_address);
      }
      return decision == FT_CALLER_EXCLUDED;
    }
    slot = (slot + 1) & (FT_CALLER_CACHE_SIZE - 1);
  }

  if (exclude_libs_debug
      && !__atomic_exchange_n(&caller_cache_full_reported, true, __ATOMIC_RELAXED))
  {
    fprintf(stderr, "libfaketime: FAKETIME_EXCLUDE_LIBS call site cache is full\n");
  }
  return lookup_caller(return_address) == FT_CALLER_EXCLUDED;
}

/* Used at the top of each exported function that reads the current time: for
 * a caller in an excluded library, run the same call with faking turned off. */
#define RETURN_REAL_TIME_FOR_EXCLUDED_CALLER(type, call)       \
  do {                                                        \
    if (ft_caller_excluded(__builtin_return_address(0)))      \
    {                                                         \
      type real_time_result;                                  \
      DONT_FAKE_TIME(real_time_result = (call));              \
      return real_time_result;                                \
    }                                                         \
  } while (0)

/* pointers to real (not faked) functions */
#ifndef MACOS_DYLD_INTERPOSE
static int          (*real_stat)            (const char *, struct stat *);
static int          (*real_fstat)           (int, struct stat *);
static int          (*real_lstat)           (const char *, struct stat *);
#endif
#if defined(FAKE_STAT) && !defined(MACOS_DYLD_INTERPOSE)
static int          (*real_nftw)            (const char *,
                                              int (*)(const char *, const struct stat *, int, struct FTW *),
                                              int, int);
#endif
#ifndef __ANDROID__
static int          (*real_xstat)           (int, const char *, struct stat *);
static int          (*real_fxstat)          (int, int, struct stat *);
static int          (*real_fxstatat)        (int, int, const char *, struct stat *, int);
static int          (*real_lxstat)          (int, const char *, struct stat *);
#endif
#if !defined(__APPLE__) || !__DARWIN_ONLY_64_BIT_INO_T
#ifndef __ANDROID__
static int          (*real_stat64)          (const char *, struct stat64 *);
static int          (*real_lstat64)         (const char *, struct stat64 *);
static int          (*real_fstat64)         (int, struct stat64 *);
static int          (*real_fstatat)         (int, const char *, struct stat *, int);
static int          (*real_fstatat64)       (int, const char *, struct stat64 *, int);
static int          (*real_xstat64)         (int, const char *, struct stat64 *);
static int          (*real_fxstat64)        (int, int , struct stat64 *);
static int          (*real_fxstatat64)      (int, int , const char *, struct stat64 *, int);
static int          (*real_lxstat64)        (int, const char *, struct stat64 *);
#endif
#endif
#ifdef STATX_TYPE
static int          (*real_statx)           (int dirfd, const char *pathname, int flags, unsigned int mask, struct statx *statxbuf);
#endif
static time_t       (*real_time)            (time_t *);
#ifndef __ANDROID__
static int          (*real_ftime)           (struct timeb *);
#endif
static int          (*real_gettimeofday)    (struct timeval *, void *);
static int          (*real_clock_gettime)   (clockid_t clk_id, struct timespec *tp);
#ifdef __GLIBC__
static int          (*real_clock_gettime64) (clockid_t clk_id, struct __timespec64 *tp);
#endif
#ifdef TIME_UTC
static int          (*real_timespec_get)    (struct timespec *ts, int base);
#endif
#ifdef FAKE_INTERNAL_CALLS
#ifndef __ANDROID__
static int          (*real___ftime)           (struct timeb *);
#endif
static int          (*real___gettimeofday)    (struct timeval *, void *);
static int          (*real___clock_gettime)   (clockid_t clk_id, struct timespec *tp);
#endif
#ifdef FAKE_PTHREAD
static int          (*real_pthread_cond_timedwait_225)  (pthread_cond_t *, pthread_mutex_t*, struct timespec *);
static int          (*real_pthread_cond_timedwait_232)  (pthread_cond_t *, pthread_mutex_t*, struct timespec *);
static int          (*real_pthread_cond_init_232) (pthread_cond_t *restrict, const pthread_condattr_t *restrict);
#ifdef FAKE_C11_THREADS
static int          (*real_cnd_timedwait) (cnd_t *restrict, mtx_t *restrict, const struct timespec *restrict);
#ifdef FT_GLIBC_TIME64_COMPAT
static int          (*real_cnd_timedwait64) (cnd_t *, mtx_t *, const struct ft_glibc_timespec64 *);
#endif
#endif
static int          (*real_pthread_cond_destroy_232) (pthread_cond_t *);
static pthread_rwlock_t monotonic_conds_lock;
#endif

#ifndef __APPLE__
#ifdef FAKE_TIMERS
#ifndef __ANDROID__
static int          (*real_timer_settime_22)   (int timerid, int flags, const struct itimerspec *new_value,
                                                struct itimerspec * old_value);
static int          (*real_timer_settime_233)  (timer_t timerid, int flags,
                                                const struct itimerspec *new_value,
                                                struct itimerspec * old_value);
static int          (*real_timer_gettime_22)   (int timerid,
                                                struct itimerspec *curr_value);
static int          (*real_timer_gettime_233)  (timer_t timerid,
                                                struct itimerspec *curr_value);
#else
static int          (*real_timer_settime_233)  (timer_t timerid, int flags,
                                                const struct itimerspec *new_value,
                                                struct itimerspec * old_value);
static int          (*real_timer_gettime_233)  (timer_t timerid,
                                                struct itimerspec *curr_value);
#endif
static int          (*real_timerfd_settime)    (int fd, int flags,
                                                const struct itimerspec *new_value,
                                                struct itimerspec *old_value);
static int          (*real_timerfd_gettime)    (int fd,
                                                struct itimerspec *curr_value);
static int          (*real_timerfd_create)     (int clockid, int flags);
#endif
#endif
#ifdef FAKE_SLEEP
static int          (*real_nanosleep)       (const struct timespec *req, struct timespec *rem);
#ifndef __APPLE__
static int          (*real_clock_nanosleep) (clockid_t clock_id, int flags, const struct timespec *req, struct timespec *rem);
#endif
static int          (*real_usleep)          (useconds_t usec);
static unsigned int (*real_sleep)           (unsigned int seconds);
static unsigned int (*real_alarm)           (unsigned int seconds);
static int          (*real_poll)            (struct pollfd *, nfds_t, int);
static int          (*real_ppoll)           (struct pollfd *, nfds_t, const struct timespec *, const sigset_t *);
#ifdef __linux__
static int          (*real_epoll_wait)      (int epfd, struct epoll_event *events, int maxevents, int timeout);
static int          (*real_epoll_pwait)     (int epfd, struct epoll_event *events, int maxevents, int timeout, const sigset_t *sigmask);
#endif
static int          (*real_select)          (int nfds, fd_set *restrict readfds,
                                             fd_set *restrict writefds,
                                             fd_set *restrict errorfds,
                                             struct timeval *restrict timeout);
#ifdef __linux__
static int          (*real_pselect)         (int nfds, fd_set *restrict readfds,
                                             fd_set *restrict writefds,
                                             fd_set *restrict errorfds,
                                             const struct timespec *timeout,
                                             const sigset_t *sigmask);
#endif
static int          (*real_sem_timedwait)   (sem_t*, const struct timespec*);
#ifndef __ANDROID__
static int          (*real_sem_clockwait)   (sem_t *sem, clockid_t clockid, const struct timespec *abstime);
#endif
#endif
#ifdef __APPLE__
static int          (*real_clock_get_time)  (clock_serv_t clock_serv, mach_timespec_t *cur_timeclockid_t);
static int          apple_clock_gettime     (clockid_t clk_id, struct timespec *tp);
static clock_serv_t clock_serv_real;
#endif

#ifdef FAKE_FILE_TIMESTAMPS
static int          (*real_utimes)          (const char *filename, const struct timeval times[2]);
static int          (*real_utime)           (const char *filename, const struct utimbuf *times);
static int          (*real_utimensat)       (int dirfd, const char *filename, const struct timespec times[2], int flags);
static int          (*real_futimens)        (int fd, const struct timespec times[2]);
#endif

#ifdef FAKE_RANDOM
static ssize_t     (*real_getrandom)        (void *buf, size_t buflen, unsigned int flags);
static int         (*real_getentropy)       (void *buffer, size_t length);
#endif
#ifdef FAKE_PID
static pid_t       (*real_getpid)        (void);
#endif

#ifdef INTERCEPT_SYSCALL
static long        (*real_syscall)        (long, ...);
#endif

static bool check_missing_real(const char *name, bool missing)
{
  if (missing)
  { /* dlsym() failed */
    errno = ENOSYS;
#ifdef DEBUG
    (void) fprintf(stderr, "faketime problem: original %s not found.\n", name);
#else
    (void) name; /* unused */
#endif
    return false;
  }
  return true;
}
#define CHECK_MISSING_REAL(name) \
  check_missing_real(#name, (NULL == real_##name))

static pthread_mutex_t initialized_once_mutex;
static pthread_once_t initialized_once_control = PTHREAD_ONCE_INIT;

/* prototypes */
static int    fake_gettimeofday(struct timeval *tv);
static int    fake_clock_gettime(clockid_t clk_id, struct timespec *tp);

static void normalize_timespec_value(struct timespec *tp)
{
  long long nanoseconds;
  long long seconds;

  if (tp == NULL || (tp->tv_nsec >= 0 && tp->tv_nsec < SEC_TO_nSEC))
    return;

  nanoseconds = (long long)tp->tv_nsec;
  seconds = nanoseconds / SEC_TO_nSEC;
  nanoseconds %= SEC_TO_nSEC;
  if (nanoseconds < 0)
  {
    seconds--;
    nanoseconds += SEC_TO_nSEC;
  }
  tp->tv_sec += (time_t)seconds;
  tp->tv_nsec = (long)nanoseconds;
}
#ifdef FAKE_FILE_TIMESTAMPS
static int    fake_current_realtime(struct timespec *tp);
static int    fake_current_timeval(struct timeval *tv);
#endif
static int    read_config_file(void);
static bool   str_array_contains(const char *haystack, const char *needle);
static void *ft_dlvsym(void *handle, const char *symbol, const char *version, const char *full_name, char *ignore_list, bool should_debug_dlsym);


/** Semaphore protecting shared data */
static ft_sem_t shared_sem;
static bool shared_sem_initialized = false;

/** Data shared among faketime-spawned processes */
static struct ft_shared_s *ft_shared = NULL;

/** Storage format for timestamps written to file. Big endian. */
struct saved_timestamp
{
  int64_t sec;
  uint64_t nsec;
};

static inline void timespec_from_saved (struct timespec *tp,
  struct saved_timestamp *saved)
{
  /* read as big endian */
  tp->tv_sec = be64toh(saved->sec);
  tp->tv_nsec = be64toh(saved->nsec);
}

static inline bool saved_timestamp_valid(const struct saved_timestamp *saved)
{
  return be64toh(saved->nsec) < SEC_TO_nSEC;
}

/** Saved timestamps */
static struct saved_timestamp *stss = NULL;
static size_t infile_size;
static bool infile_set = false;

/** File fd to save timestamps to */
static int outfile = -1;

static bool limited_faking = false;
static long callcounter = 0;
static long ft_start_after_secs = -1;
static long ft_stop_after_secs = -1;
static long ft_start_after_ncalls = -1;
static long ft_stop_after_ncalls = -1;

static bool spawnsupport = false;
static bool spawn_exec_support = false;
static int spawned = 0;
#define FT_SPAWN_VALUE_SIZE 1024
#define FT_SPAWN_MAX_ARGS 8
static char ft_spawn_target[FT_SPAWN_VALUE_SIZE];
static char ft_spawn_exec[FT_SPAWN_VALUE_SIZE];
static char ft_spawn_args[FT_SPAWN_MAX_ARGS][FT_SPAWN_VALUE_SIZE];
static char *ft_spawn_argv[FT_SPAWN_MAX_ARGS + 2];
#define FT_SPAWN_MAX_ENV 4096
static char *ft_spawn_env[FT_SPAWN_MAX_ENV];
static long ft_spawn_secs = -1;
static long ft_spawn_ncalls = -1;

#ifdef __APPLE__
#include <crt_externs.h>
#define environ (*_NSGetEnviron())
#else
extern char **environ;
#endif

static void parse_spawn_limits(void)
{
  const char *value;

  value = getenv("FAKETIME_SPAWN_SECONDS");
  if (value != NULL)
  {
    ft_spawn_secs = parse_long_setting("FAKETIME_SPAWN_SECONDS", value);
  }
  value = getenv("FAKETIME_SPAWN_NUMCALLS");
  if (value != NULL)
  {
    ft_spawn_ncalls = parse_long_setting("FAKETIME_SPAWN_NUMCALLS", value);
  }
}

static bool is_spawn_environment_entry(const char *entry)
{
  return strncmp(entry, "FAKETIME_SPAWN_", strlen("FAKETIME_SPAWN_")) == 0;
}

static void run_spawn_exec(void)
{
  pid_t child_pid;
  int child_status;
  int spawn_result;
  unsigned int env_index;
  unsigned int env_count = 0;
  pid_t waited;

  for (env_index = 0; environ[env_index] != NULL; env_index++)
  {
    if (!is_spawn_environment_entry(environ[env_index]))
    {
      if (env_count + 1 >= FT_SPAWN_MAX_ENV)
      {
        return;
      }
      ft_spawn_env[env_count++] = environ[env_index];
    }
  }
  ft_spawn_env[env_count] = NULL;

  spawn_result = posix_spawn(&child_pid, ft_spawn_exec, NULL, NULL,
                             ft_spawn_argv, ft_spawn_env);
  if (spawn_result != 0)
  {
    return;
  }

  do
  {
    waited = waitpid(child_pid, &child_status, 0);
  }
  while (waited == -1 && errno == EINTR);
}

#ifdef __ARM_ARCH
static int fake_monotonic_clock = 0;
#else
static int fake_monotonic_clock = 1;
#endif
static int cache_enabled = 1;
static int cache_duration = 10;     /* cache fake time input for 10 seconds */
static int force_cache_expiration = 0;
/* FAKETIME_XRESET is set; only then are ftpl_timecache/ftpl_faketimecache kept */
static bool xreset_enabled = false;
#ifndef PTHREAD_SINGLETHREADED_TIME
/* The regular library normally avoids a process-wide clock lock.  XRESET,
 * however, updates a shared rate-transition snapshot and must publish it as
 * one transaction to keep concurrent realtime readers monotonic. */
static pthread_mutex_t xreset_mutex = PTHREAD_MUTEX_INITIALIZER;
#endif

/*
 * Static timespec to store our startup time, followed by a load-time library
 * initialization declaration.
 */
#ifndef CLOCK_BOOTTIME
static struct system_time_s ftpl_starttime = {{0, -1}, {0, -1}, {0, -1}};
static struct system_time_s ftpl_timecache = {{0, -1}, {0, -1}, {0, -1}};
static struct system_time_s ftpl_faketimecache = {{0, -1}, {0, -1}, {0, -1}};
#else
static struct system_time_s ftpl_starttime = {{0, -1}, {0, -1}, {0, -1}, {0, -1}};
static struct system_time_s ftpl_timecache = {{0, -1}, {0, -1}, {0, -1}, {0, -1}};
static struct system_time_s ftpl_faketimecache = {{0, -1}, {0, -1}, {0, -1}, {0, -1}};
#endif

static char user_faked_time_fmt[BUFSIZ] = {0};

/* User supplied base time to fake */
static struct timespec user_faked_time_timespec = {0, -1};
/* User supplied base time is set */
static bool user_faked_time_set = false;
static char user_faked_time_saved[BUFFERLEN] = {0};

/* Fractional user offset provided through FAKETIME env. var. */
static struct timespec user_offset = {0, -1};
/* Speed up or slow down clock */
static _Atomic double user_rate = 1.0;
static _Atomic bool user_rate_set = false;
static struct timespec user_per_tick_inc = {0, -1};
static _Atomic bool user_per_tick_inc_set = false;

#ifdef FAKE_SLEEP
static int scale_timeout_milliseconds(int timeout)
{
  long double scaled_timeout;

  if (timeout <= 0 || !user_rate_set || dont_fake)
    return timeout;
  scaled_timeout = ceill((long double)timeout / (long double)user_rate);
  if (scaled_timeout >= (long double)INT_MAX)
    return INT_MAX;
  if (scaled_timeout < 1.0L)
    return 1;
  return (int)scaled_timeout;
}
#endif
enum ft_mode_t {FT_FREEZE, FT_START_AT, FT_NOOP} ft_mode = FT_FREEZE;

/* Time to fake is not provided through FAKETIME env. var. */
static bool parse_config_file = true;

/* Remote control serializes clock calculations when enabled. */
static pthread_mutex_t ft_remote_clock_mutex = PTHREAD_MUTEX_INITIALIZER;
static bool ft_remote_enabled = false;
static bool ft_remote_active = false;
static bool ft_remote_stopped = false;
static bool ft_remote_saved_rate_set = false;
static bool ft_remote_saved_tick_set = false;
static __thread bool ft_remote_in_clock = false;
static __thread bool ft_remote_in_stat = false;
static char ft_remote_last_command[BUFFERLEN];

#include "ft_remote.h"

static void ft_cleanup (void) __attribute__ ((destructor));
static void ftpl_init (void) __attribute__ ((constructor));

/*
 *      =======================================================================
 *      Shared memory related functions                                 === SHM
 *      =======================================================================
 */

static void system_time_to_shared(const struct system_time_s *src,
                                  struct ft_shared_s *dst)
{
  dst->start_time_real.sec  = (int64_t)src->real.tv_sec;
  dst->start_time_real.nsec = (int64_t)src->real.tv_nsec;
  dst->start_time_mon.sec   = (int64_t)src->mon.tv_sec;
  dst->start_time_mon.nsec  = (int64_t)src->mon.tv_nsec;
  dst->start_time_mon_raw.sec  = (int64_t)src->mon_raw.tv_sec;
  dst->start_time_mon_raw.nsec = (int64_t)src->mon_raw.tv_nsec;
#ifdef CLOCK_BOOTTIME
  dst->start_time_boot.sec  = (int64_t)src->boot.tv_sec;
  dst->start_time_boot.nsec = (int64_t)src->boot.tv_nsec;
#endif
}

static void shared_to_system_time(const struct ft_shared_s *src,
                                  struct system_time_s *dst)
{
  dst->real.tv_sec     = (time_t)src->start_time_real.sec;
  dst->real.tv_nsec    = (long)src->start_time_real.nsec;
  dst->mon.tv_sec      = (time_t)src->start_time_mon.sec;
  dst->mon.tv_nsec     = (long)src->start_time_mon.nsec;
  dst->mon_raw.tv_sec  = (time_t)src->start_time_mon_raw.sec;
  dst->mon_raw.tv_nsec = (long)src->start_time_mon_raw.nsec;
#ifdef CLOCK_BOOTTIME
  dst->boot.tv_sec     = (time_t)src->start_time_boot.sec;
  dst->boot.tv_nsec    = (long)src->start_time_boot.nsec;
#endif
}

static bool shmCreator = false;

static bool valid_shared_name(const char *name, const char *prefix)
{
  size_t prefix_len = strlen(prefix);

  if (strncmp(name, prefix, prefix_len) != 0 || name[prefix_len] == '\0')
    return false;
  for (const char *p = name + prefix_len; *p != '\0'; p++)
  {
    if (*p < '0' || *p > '9')
      return false;
  }
  return true;
}

static bool parse_shared_objects(const char *value, char *sem_name,
                                 char *shm_name)
{
  char extra[2];

  if (sscanf(value, "%255s %255s %1s", sem_name, shm_name, extra) != 2)
    return false;
  return valid_shared_name(sem_name, "/faketime_sem_") &&
    valid_shared_name(shm_name, "/faketime_shm_");
}

static bool valid_shared_header(const struct ft_shared_s *shared)
{
  return ft_shared_header_valid(shared);
}

#if defined(MACOS_DYLD_INTERPOSE)
/* Use the SDK declarations to match the ABI of struct stat. On Intel
 * macOS these may bind to $INODE64 symbols instead of the legacy ones.
 * dyld leaves calls from the interposing image bound to the originals. */
static int ft_real_stat(const char *path, struct stat *buf)
{
  return stat(path, buf);
}

static int ft_real_fstat(int fd, struct stat *buf)
{
  return fstat(fd, buf);
}
#elif defined(__GLIBC__) && !defined(__ANDROID__)
static int ft_real_stat(const char *path, struct stat *buf)
{
  if (real_stat != NULL)
    return real_stat(path, buf);

#ifdef _STAT_VER
  if (real_xstat != NULL)
    return real_xstat(_STAT_VER, path, buf);
#else
  if (real_xstat != NULL)
    return real_xstat(1, path, buf);
#endif
  errno = ENOSYS;
  return -1;
}

static int ft_real_fstat(int fd, struct stat *buf)
{
  if (real_fstat != NULL)
    return real_fstat(fd, buf);

  /* glibc 2.31 may not expose the direct fstat symbol through RTLD_NEXT
     during preload initialization, while the legacy ABI remains available. */
#ifdef _STAT_VER
  if (real_fxstat != NULL)
    return real_fxstat(_STAT_VER, fd, buf);
#else
  if (real_fxstat != NULL)
    return real_fxstat(1, fd, buf);
#endif
  errno = ENOSYS;
  return -1;
}
#else
static int ft_real_stat(const char *path, struct stat *buf)
{
  if (real_stat == NULL)
  {
    errno = ENOSYS;
    return -1;
  }
  return real_stat(path, buf);
}

static int ft_real_fstat(int fd, struct stat *buf)
{
  if (real_fstat == NULL)
  {
    errno = ENOSYS;
    return -1;
  }
  return real_fstat(fd, buf);
}
#endif

static void ft_shm_cleanup_created(ft_sem_t *sem, int *shm_fd,
                                   struct ft_shared_s **mapping,
                                   const char *shm_name, bool locked)
{
  if (locked)
    (void)ft_sem_unlock(sem);
  if (*mapping != MAP_FAILED)
  {
    (void)munmap(*mapping, sizeof(struct ft_shared_s));
    *mapping = MAP_FAILED;
  }
  if (*shm_fd >= 0)
  {
    (void)close(*shm_fd);
    *shm_fd = -1;
  }
  (void)ft_sem_close(sem);
  (void)ft_sem_unlink(sem);
  (void)shm_unlink(shm_name);
}

static void ft_shm_create(void) {
  char sem_name[256], shm_name[256], sem_nameT[256], shm_nameT[256];
  int shm_fdN = -1;
  ft_sem_t semN;
  struct ft_shared_s *ft_sharedN = MAP_FAILED;
  char shared_objsN[513];
  ft_sem_t shared_semT;
  pid_t pid;
  int length;

#ifdef FAKE_PID
  if (!CHECK_MISSING_REAL(getpid))
  {
    return;
  }
  pid = real_getpid();
#else
  pid = getpid();
#endif
  length = snprintf(sem_name, sizeof(sem_name), "/faketime_sem_%ld", (long)pid);
  if (length < 0 || (size_t)length >= sizeof(sem_name))
  {
    return;
  }
  length = snprintf(shm_name, sizeof(shm_name), "/faketime_shm_%ld", (long)pid);
  if (length < 0 || (size_t)length >= sizeof(shm_name))
  {
    return;
  }
  if (-1 == ft_sem_create(sem_name, &semN))
  { /* silently fail on platforms that do not support semaphores */
    return;
  }
  /* create shm */
  if (-1 == (shm_fdN = shm_open(shm_name, O_CREAT|O_EXCL|O_RDWR, S_IWUSR|S_IRUSR)))
  {
#ifdef DEBUG
    perror("libfaketime: In ft_shm_create(), shm_open failed");
#endif
    ft_sem_close(&semN);
    ft_sem_unlink(&semN);
    return;
  }
  /* set shm size */
  if (-1 == ftruncate(shm_fdN, sizeof(struct ft_shared_s)))
  {
    perror("libfaketime: In ft_shm_create(), ftruncate failed");
    ft_shm_cleanup_created(&semN, &shm_fdN, &ft_sharedN, shm_name, false);
    exit(EXIT_FAILURE);
  }
  /* map shm */
  if (MAP_FAILED == (ft_sharedN = mmap(NULL, sizeof(struct ft_shared_s), PROT_READ|PROT_WRITE,
                     MAP_SHARED, shm_fdN, 0)))
  {
    perror("libfaketime: In ft_shm_create(), mmap failed");
    ft_shm_cleanup_created(&semN, &shm_fdN, &ft_sharedN, shm_name, false);
    exit(EXIT_FAILURE);
  }
  if (close(shm_fdN) == -1)
  {
    perror("libfaketime: In ft_shm_create(), close failed");
    shm_fdN = -1;
    ft_shm_cleanup_created(&semN, &shm_fdN, &ft_sharedN, shm_name, false);
    exit(EXIT_FAILURE);
  }
  shm_fdN = -1;
  if (ft_sem_lock(&semN) == -1)
  {
    perror("libfaketime: In ft_shm_create(), ft_sem_lock failed");
    ft_shm_cleanup_created(&semN, &shm_fdN, &ft_sharedN, shm_name, false);
    exit(EXIT_FAILURE);
  }
  /* init elapsed time ticks to zero */
  ft_sharedN->magic = FT_SHARED_MAGIC;
  ft_sharedN->version = FT_SHARED_VERSION;
  ft_sharedN->size = sizeof(struct ft_shared_s);
  ft_sharedN->ticks = 0;
  ft_sharedN->file_idx = 0;
  ft_sharedN->start_time_real.sec = 0;
  ft_sharedN->start_time_real.nsec = -1;
  ft_sharedN->start_time_mon.sec = 0;
  ft_sharedN->start_time_mon.nsec = -1;
  ft_sharedN->start_time_mon_raw.sec = 0;
  ft_sharedN->start_time_mon_raw.nsec = -1;
#ifdef CLOCK_BOOTTIME
  ft_sharedN->start_time_boot.sec = 0;
  ft_sharedN->start_time_boot.nsec = -1;
#endif

  if (ft_sem_unlock(&semN) == -1)
  {
    perror("libfaketime: In ft_shm_create(), ft_sem_unlock failed");
    ft_shm_cleanup_created(&semN, &shm_fdN, &ft_sharedN, shm_name, true);
    exit(EXIT_FAILURE);
  }
  if (-1 == munmap(ft_sharedN, (sizeof(struct ft_shared_s))))
  {
    perror("libfaketime: In ft_shm_create(), munmap failed");
    ft_sharedN = MAP_FAILED;
    ft_shm_cleanup_created(&semN, &shm_fdN, &ft_sharedN, shm_name, false);
    exit(EXIT_FAILURE);
  }
  ft_sharedN = MAP_FAILED;

  length = snprintf(shared_objsN, sizeof(shared_objsN), "%s %s", sem_name, shm_name);
  if (length < 0 || (size_t)length >= sizeof(shared_objsN))
  {
    (void)ft_sem_unlink(&semN);
    (void)shm_unlink(shm_name);
    return;
  }

  bool sem_safety_check_passed = false;
  if (ft_sem_close(&semN) == -1)
  {
    (void)ft_sem_unlink(&semN);
    (void)shm_unlink(shm_name);
    return;
  }

  sscanf(shared_objsN, "%255s %255s", sem_nameT, shm_nameT);
  if (-1 == ft_sem_open(sem_nameT, &shared_semT))
  {
      fprintf(stderr, "libfaketime: In ft_shm_create(), non-fatal ft_sem_open issue with %s\n", sem_nameT);
  }
  else {
    sem_safety_check_passed = true;
    ft_sem_close(&shared_semT);
  }

  if (sem_safety_check_passed) {
    if (setenv("FAKETIME_SHARED", shared_objsN, true) == -1)
    {
      perror("libfaketime: In ft_shm_create(), setting FAKETIME_SHARED failed");
      (void)ft_sem_unlink(&semN);
      (void)shm_unlink(shm_name);
      return;
    }
    shmCreator = true;
  }
  else
  {
    (void)ft_sem_unlink(&semN);
    (void)shm_unlink(shm_name);
  }
}

static void ft_shm_cleanup_attached(int shm_fd)
{
  if (ft_shared != NULL && ft_shared != MAP_FAILED)
  {
    (void)munmap(ft_shared, sizeof(struct ft_shared_s));
  }
  ft_shared = NULL;
  if (shm_fd >= 0)
    (void)close(shm_fd);
  if (shared_sem_initialized)
  {
    (void)ft_sem_close(&shared_sem);
    shared_sem_initialized = false;
  }
}

static void ft_shm_destroy(void)
{
  char sem_name[256], shm_name[256], *ft_shared_env = getenv("FAKETIME_SHARED");
  ft_sem_t ft_sem;

  if (ft_shared_env != NULL)
  {
    if (!parse_shared_objects(ft_shared_env, sem_name, shm_name))
    {
      printf("libfaketime: In ft_shm_destroy(), error parsing semaphore name and shared memory id from string: %s", ft_shared_env);
      exit(1);
    }
    /*
       To avoid shared memory / semaphores left after quitting, we have to clean
       up here similar to how the faketime wrapper does.
       However, there is no guarantee that all child processes have quit before
       we clean up here, which potentially leaves us in a stale state.
       Since there is no easy solution for this problem (see issue #56),
       ft_shm_init() below at least tries to handle this carefully.
    */
    if (0 == ft_sem_open(sem_name, &ft_sem))
    {
      // Only delete the semaphore (and shared memory) if we're the owner.
      pid_t sem_owner_pid;
      int num_matched = sscanf(sem_name, "/faketime_sem_%d", &sem_owner_pid);
      if (num_matched != 1)
      {
        fprintf(stderr, "libfaketime: failed to parse semaphore owner pid from sem_name %s\n", sem_name);
        exit(1);
      }
      if (getpid() == sem_owner_pid)
      {
        ft_sem_unlink(&ft_sem);
        shm_unlink(shm_name);
        unsetenv("FAKETIME_SHARED");
      }
      ft_sem_close(&ft_sem);
    }
  }
}

static void ft_initialize_errorcheck_mutex (pthread_mutex_t* mutex)
{
  pthread_mutexattr_t attr;
  int ret = pthread_mutexattr_init(&attr);
  if (ret != 0) {
    fprintf(stderr, "libfaketime: failed to initialize mutex attribute: %d\n", ret);
    exit(-1);
  }
  ret = pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
  if (ret != 0) {
    fprintf(stderr, "libfaketime: failed to set errorcheck mutex attribute: %d\n", ret);
    exit(-1);
  }
  ret = pthread_mutex_init(mutex, &attr);
  if (ret != 0) {
    fprintf(stderr, "libfaketime: failed to initialize errorcheck mutex: %d\n", ret);
    exit(-1);
  }
}

enum ft_init_state
{
  FT_INIT_UNINITIALIZED,
  FT_INIT_INITIALIZING,
  FT_INIT_READY,
  FT_INIT_FAILED
};

/* ftpl_init runs on every intercepted call, and taking the mutex each time
   serializes all threads, so *state is checked for FT_INIT_READY without the
   mutex first.  Every access to *state is therefore atomic, and the release
   store of FT_INIT_READY publishes what the initializer wrote. */
static bool ft_init_once_generic (enum ft_init_state* state,
                                  pthread_once_t* once_control,
                                  pthread_mutex_t* mutex,
                                  void (*init_mutex_cb)(void),
                                  void (*initializer_cb)(void))
{
  if (__atomic_load_n(state, __ATOMIC_ACQUIRE) == FT_INIT_READY)
    return true;

  int ret = pthread_once(once_control, init_mutex_cb);
  if (ret != 0)
  {
    __atomic_store_n(state, FT_INIT_FAILED, __ATOMIC_RELAXED);
    errno = ret;
    return false;
  }

  if (__atomic_load_n(state, __ATOMIC_RELAXED) == FT_INIT_FAILED)
    return false;

  ret = pthread_mutex_lock(mutex);
  if (ret == EDEADLK && __atomic_load_n(state, __ATOMIC_RELAXED) == FT_INIT_INITIALIZING)
  {
    /* The initializer called back into an intercepted function.  The
       required real symbols have already been resolved, so let the
       recursive call use the partially initialized state rather than
       deadlocking on this thread's error-checking mutex. */
    return true;
  }
  if (ret == 0) {
    bool ready;
    if (__atomic_load_n(state, __ATOMIC_RELAXED) == FT_INIT_UNINITIALIZED) {
      /* Mark initialization before calling out so recursive calls are safe. */
      __atomic_store_n(state, FT_INIT_INITIALIZING, __ATOMIC_RELAXED);
      // If anything that they use calls back to a time function
      // it will get some not- or partially-set-up faketime state.
      //  We are betting that that's good enough.
      // (Empirically, on some platforms the shm functions call `statx`;
      // we think the timestamps in that call probably don't matter.)
      initializer_cb();
      __atomic_store_n(state, FT_INIT_READY, __ATOMIC_RELEASE);
    }
    ready = (__atomic_load_n(state, __ATOMIC_RELAXED) == FT_INIT_READY);
    pthread_mutex_unlock(mutex);
    return ready;
  }
  __atomic_store_n(state, FT_INIT_FAILED, __ATOMIC_RELAXED);
  errno = ret;
  return false;
}

static pthread_mutex_t ft_shm_initialized_once_mutex;
static pthread_once_t ft_shm_initialized_once_control = PTHREAD_ONCE_INIT;

static void ft_shm_init_mutex (void)
{
  ft_initialize_errorcheck_mutex(&ft_shm_initialized_once_mutex);
}

static void ft_shm_really_init (void);
static void ft_shm_init (void)
{
  static enum ft_init_state state = FT_INIT_UNINITIALIZED;
  ft_init_once_generic(&state, &ft_shm_initialized_once_control, &ft_shm_initialized_once_mutex, &ft_shm_init_mutex, &ft_shm_really_init);
}

static void ft_shm_really_init (void)
{
  enum { FT_SHM_RETRY_LIMIT = 3 };
  int ticks_shm_fd;
  char sem_name[256], shm_name[256], *ft_shared_env = getenv("FAKETIME_SHARED");
  ft_sem_t shared_semR;
  int retry_count = 1;

  /* create semaphore and shared memory locally unless it has been passed along */
  if (ft_shared_env == NULL)
  {
    ft_shm_create();
    ft_shared_env = getenv("FAKETIME_SHARED");
  }

  /* check for stale semaphore / shared memory information */
  if (ft_shared_env != NULL)
  {
    if (!parse_shared_objects(ft_shared_env, sem_name, shm_name))
    {
      printf("libfaketime: In ft_shm_init(), error parsing semaphore name and shared memory id from string: %s", ft_shared_env);
      exit(1);
    }
    if (-1 == ft_sem_open(sem_name, &shared_semR)) /* gone stale? */
    {
      ft_shm_create();
      ft_shared_env = getenv("FAKETIME_SHARED");
    }
    else
    {
      ft_sem_close(&shared_semR);
    }
  }

retry_shared_objects:
  /* process the semaphore / shared memory information */
  if (ft_shared_env != NULL)
  {
    if (sscanf(ft_shared_env, "%255s %255s", sem_name, shm_name) < 2)
    {
      printf("libfaketime: In ft_shm_init(), error parsing semaphore name and shared memory id from string: %s", ft_shared_env);
      exit(1);
    }

    if (-1 == ft_sem_open(sem_name, &shared_sem))
    {
      if (shmCreator)
      {
        perror("libfaketime: In ft_shm_init(), sem_open failed");
        fprintf(stderr, "libfaketime: sem_name was %s, created locally: %s\n", sem_name, shmCreator ? "true":"false");
        fprintf(stderr, "libfaketime: parsed from env: %s\n", ft_shared_env);
        exit(1);
      }
      else
      {
        retry_count++;
        if (retry_count > FT_SHM_RETRY_LIMIT)
        {
          perror("libfaketime: In ft_shm_init(), sem_open failed and recreation attempts failed");
          fprintf(stderr, "libfaketime: sem_name was %s, created locally: %s\n", sem_name, shmCreator ? "true":"false");
          exit(1);
        }
        else
        {
          /* Drop the stale pair before creating a replacement for this PID. */
          unsetenv("FAKETIME_SHARED");
          ft_shm_create();
          ft_shared_env = getenv("FAKETIME_SHARED");
          goto retry_shared_objects;
        }

      }
    }
    shared_sem_initialized = true;

    /* An inherited pair must already exist; never attach by creating a
       same-named object after validation has failed. */
    if (-1 == (ticks_shm_fd = shm_open(shm_name, O_RDWR, S_IWUSR|S_IRUSR)))
    {
      perror("libfaketime: In ft_shm_init(), shm_open failed");
      ft_shm_cleanup_attached(-1);
      exit(1);
    }

    struct stat shm_stat;
    if (ft_real_fstat(ticks_shm_fd, &shm_stat) == -1)
    {
      perror("libfaketime: In ft_shm_init(), fstat on shared memory failed");
      ft_shm_cleanup_attached(ticks_shm_fd);
      exit(1);
    }
    /* macOS reports POSIX shared-memory sizes rounded to its page size. */
    if (shm_stat.st_size < 0 ||
        (uintmax_t)shm_stat.st_size < sizeof(struct ft_shared_s))
    {
      fprintf(stderr,
              "libfaketime: In ft_shm_init(), shared memory is too small (%lld bytes, expected at least %zu)\n",
              (long long)shm_stat.st_size, sizeof(struct ft_shared_s));
      ft_shm_cleanup_attached(ticks_shm_fd);
      exit(1);
    }

    if (MAP_FAILED == (ft_shared = mmap(NULL, sizeof(struct ft_shared_s), PROT_READ|PROT_WRITE,
            MAP_SHARED, ticks_shm_fd, 0)))
    {
      perror("libfaketime: In ft_shm_init(), mmap failed");
      ft_shm_cleanup_attached(ticks_shm_fd);
      exit(1);
    }
    if (!valid_shared_header(ft_shared))
    {
      fprintf(stderr, "libfaketime: In ft_shm_init(), incompatible shared-memory header\n");
      ft_shm_cleanup_attached(ticks_shm_fd);
      exit(1);
    }
    int close_result = close(ticks_shm_fd);
    ticks_shm_fd = -1;
    if (close_result == -1)
    {
      perror("libfaketime: In ft_shm_init(), close failed");
      ft_shm_cleanup_attached(-1);
      exit(1);
    }
  }
  if (getenv("FAKETIME_FLSHM") != NULL)
  { /* force the deletion of the shm sync env variable */
    unsetenv("FAKETIME_SHARED");
  }
}

static void ft_cleanup (void)
{
  ft_remote_cleanup();
  /* detach from shared memory */
  if (ft_shared != NULL)
  {
    munmap(ft_shared, sizeof(struct ft_shared_s));
    ft_shared = NULL;
  }
  if (stss != NULL)
  {
    munmap(stss, infile_size);
    stss = NULL;
    infile_size = 0;
    infile_set = false;
  }
  if (shared_sem_initialized)
  {
    ft_sem_close(&shared_sem);
    shared_sem_initialized = false;
  }
  if (outfile != -1)
  {
    (void)close(outfile);
    outfile = -1;
  }
#ifdef FAKE_PTHREAD
  if (pthread_rwlock_destroy(&monotonic_conds_lock) != 0) {
    fprintf(stderr, "libfaketime: In ft_cleanup(), monotonic_conds_lock destroy failed\n");
    exit(-1);
  }
#endif
#ifdef __APPLE__
  if (clock_serv_real != MACH_PORT_NULL)
  {
    mach_port_deallocate(mach_task_self(), clock_serv_real);
    clock_serv_real = MACH_PORT_NULL;
  }
#endif
  if (shmCreator == true)
  {
    ft_shm_destroy();
    shmCreator = false;
  }
}


/*
 *      =======================================================================
 *      Get monotonic faketime setting                               === GETENV
 *      =======================================================================
 */

static void get_fake_monotonic_setting(int* current_value)
{
  char *tmp_env;
  if ((tmp_env = getenv("FAKETIME_DONT_FAKE_MONOTONIC")) != NULL
    || (tmp_env = getenv("DONT_FAKE_MONOTONIC")) != NULL)
  {
    if (0 == strcmp(tmp_env, "1"))
    {
      (*current_value) = 0;
    }
    else
    {
      (*current_value) = 1;
    }
  }
}


/*
 *      =======================================================================
 *      Internal time retrieval                                     === INTTIME
 *      =======================================================================
 */

/* Get system time from system for all clocks */
static void system_time_from_system (struct system_time_s * systime)
{
#ifdef __APPLE__
  /* from https://stackoverflow.com/questions/5167269/clock-gettime-alternative-in-mac-os-x */
  clock_serv_t cclock;
  mach_timespec_t mts;
  if (clock_serv_real == MACH_PORT_NULL)
  {
    if (host_get_clock_service(mach_host_self(), CALENDAR_CLOCK, &clock_serv_real) != KERN_SUCCESS)
    {
      return;
    }
  }
  (*real_clock_get_time)(clock_serv_real, &mts);
  systime->real.tv_sec = mts.tv_sec;
  systime->real.tv_nsec = mts.tv_nsec;
  if (host_get_clock_service(mach_host_self(), SYSTEM_CLOCK, &cclock) == KERN_SUCCESS)
  {
    (*real_clock_get_time)(cclock, &mts);
    mach_port_deallocate(mach_task_self(), cclock);
  }
  systime->mon.tv_sec = mts.tv_sec;
  systime->mon.tv_nsec = mts.tv_nsec;
  systime->mon_raw.tv_sec = mts.tv_sec;
  systime->mon_raw.tv_nsec = mts.tv_nsec;
#else
  DONT_FAKE_TIME((*real_clock_gettime)(CLOCK_REALTIME, &systime->real))
   ;
  DONT_FAKE_TIME((*real_clock_gettime)(CLOCK_MONOTONIC, &systime->mon))
   ;
  DONT_FAKE_TIME((*real_clock_gettime)(CLOCK_MONOTONIC_RAW, &systime->mon_raw))
   ;
#ifdef CLOCK_BOOTTIME
  DONT_FAKE_TIME((*real_clock_gettime)(CLOCK_BOOTTIME, &systime->boot))
   ;
#endif
#endif
}

static void next_time(struct timespec *tp, struct timespec *ticklen)
{
  if (shared_sem_initialized)
  {
    struct timespec inc;
    /* lock */
    if (ft_sem_lock(&shared_sem) == -1)
    {
      if (errno == EINTR)
      {
        next_time(tp, ticklen);
        return;
      }
      else
      {
        perror("libfaketime: In next_time(), ft_sem_lock failed");
        exit(1);
      }
    }
    /* calculate and update elapsed time */
    timespecmul(ticklen, ft_shared->ticks, &inc);
    timespecadd(&user_faked_time_timespec, &inc, tp);
    (ft_shared->ticks)++;
    /* unlock */
    if (ft_sem_unlock(&shared_sem) == -1)
    {
      perror("libfaketime: In next_time(), ft_sem_unlock failed");
      exit(1);
    }
  }
}

static void reset_time(void)
{
  system_time_from_system(&ftpl_starttime);
  if (shared_sem_initialized)
  {
    if (ft_sem_lock(&shared_sem) == -1)
    {
      perror("libfaketime: In reset_time(), ft_sem_lock failed");
      exit(1);
    }
    system_time_to_shared(&ftpl_starttime, ft_shared);
    if (ft_sem_unlock(&shared_sem) == -1)
    {
      perror("libfaketime: In reset_time(), ft_sem_unlock failed");
      exit(1);
    }
  }
}


/*
 *      =======================================================================
 *      Saving & loading time                                          === SAVE
 *      =======================================================================
 */

static bool write_all(int fd, const void *buffer, size_t count)
{
  const char *bytes = buffer;
  size_t written_total = 0;
  unsigned int interrupted = 0;

  while (written_total < count)
  {
    ssize_t written = write(fd, bytes + written_total, count - written_total);
    if (written < 0)
    {
      if (errno == EINTR)
      {
        if (++interrupted >= 1000)
        {
          errno = EINTR;
          return false;
        }
        continue;
      }
      return false;
    }
    interrupted = 0;
    if (written == 0)
    {
      errno = EIO;
      return false;
    }
    if ((size_t)written > count - written_total)
    {
      errno = EIO;
      return false;
    }
    written_total += (size_t)written;
  }
  return true;
}

static void save_time(struct timespec *tp)
{
  if (shared_sem_initialized && (outfile != -1))
  {
    struct saved_timestamp time_write;
    bool locked = false;

    time_write.sec = htobe64(tp->tv_sec);
    time_write.nsec = htobe64(tp->tv_nsec);

    /* lock */
    while (!locked)
    {
      if (ft_sem_lock(&shared_sem) == 0)
      {
        locked = true;
      }
      else if (errno != EINTR)
      {
        perror("libfaketime: In save_time(), ft_sem_lock failed");
        exit(1);
      }
    }

    if (!write_all(outfile, &time_write, sizeof(time_write)))
    {
      perror("libfaketime: In save_time(), saving timestamp to file failed");
    }

    /* unlock */
    if (ft_sem_unlock(&shared_sem) == -1)
    {
      perror("libfaketime: In save_time(), ft_sem_unlock failed");
      exit(1);
    }
  }
}

/*
 * Provide faked time from file.
 * @return time is set from filen
 */
static bool load_time(struct timespec *tp)
{
  bool ret = false;
  if (shared_sem_initialized && (infile_set))
  {
    const size_t timestamp_count = infile_size / sizeof(stss[0]);

    /* lock */
    if (ft_sem_lock(&shared_sem) == -1)
    {
      if (errno == EINTR)
      {
        return load_time(tp);
      }
      else
      {
        perror("libfaketime: In load_time(), ft_sem_lock failed");
        exit(1);
      }
    }

    if (ft_shared->file_idx >= timestamp_count)
    {
      /* we are out of timestamps to replay, return to faking time by rules
       * using last timestamp from file as the user provided timestamp */
      timespec_from_saved(&user_faked_time_timespec, &stss[(infile_size / sizeof(stss[0])) - 1 ]);

      if (ft_shared->ticks == 0)
      {
        /* we set shared memory to stop using infile */
        ft_shared->ticks = 1;
        system_time_from_system(&ftpl_starttime);
        system_time_to_shared(&ftpl_starttime, ft_shared);
      }
      else
      {
        shared_to_system_time(ft_shared, &ftpl_starttime);
      }

      munmap(stss, infile_size);
      infile_set = false;
    }
    else
    {
      timespec_from_saved(tp, &stss[ft_shared->file_idx]);
      ft_shared->file_idx++;
      ret = true;
    }

    /* unlock */
    if (ft_sem_unlock(&shared_sem) == -1)
    {
      perror("libfaketime: In load_time(), ft_sem_unlock failed");
      exit(1);
    }
  }
  return ret;
}


/*
 *      =======================================================================
 *      Faked system functions: file related                     === FAKE(FILE)
 *      =======================================================================
 */
#ifdef FAKE_FILE_TIMESTAMPS
static int fake_utime_disabled = 1;
#endif


#ifdef FAKE_STAT

#ifndef NO_ATFILE
#ifndef _ATFILE_SOURCE
#define _ATFILE_SOURCE
#endif
#include <fcntl.h> /* Definition of AT_* constants */
#endif

#include <sys/stat.h>

static int fake_stat_disabled = 0;
static bool user_per_tick_inc_set_backup = false;

static void lock_for_stat(void)
{
  if (ft_remote_enabled)
  {
    ft_remote_in_stat = true;
    return;
  }
  if (shared_sem_initialized)
  {
    if (ft_sem_lock(&shared_sem) == -1)
    {
      if (errno == EINTR)
      {
        lock_for_stat();
        return;
      }
      else
      {
        perror("libfaketime: In lock_for_stat(), ft_sem_lock failed");
        exit(1);
      }
    }
  }
  user_per_tick_inc_set_backup = user_per_tick_inc_set;
  user_per_tick_inc_set = false;
  return;
}

static void unlock_for_stat(void)
{
  if (ft_remote_enabled)
  {
    ft_remote_in_stat = false;
    return;
  }
  user_per_tick_inc_set = user_per_tick_inc_set_backup;

  if (shared_sem_initialized)
  {
    if (ft_sem_unlock(&shared_sem) == -1)
    {
      perror("libfaketime: In unlock_for_stat(), ft_sem_unlock failed");
      exit(1);
    }
  }
  return;
}

#define FAKE_STRUCT_STAT_TIME(which) {                \
    struct timespec t = {buf->st_##which##time,       \
                         buf->st_##which##timensec};  \
    fake_clock_gettime(CLOCK_REALTIME, &t);           \
    buf->st_##which##time = t.tv_sec;                 \
    buf->st_##which##timensec = t.tv_nsec;            \
  } while (0)

static inline void fake_statbuf (struct stat *buf) {
#ifndef st_atime
  lock_for_stat();
  FAKE_STRUCT_STAT_TIME(c);
  FAKE_STRUCT_STAT_TIME(a);
  FAKE_STRUCT_STAT_TIME(m);
  unlock_for_stat();
#else
  lock_for_stat();
#ifndef __APPLE__
  fake_clock_gettime(CLOCK_REALTIME, &buf->st_ctim);
  fake_clock_gettime(CLOCK_REALTIME, &buf->st_atim);
  fake_clock_gettime(CLOCK_REALTIME, &buf->st_mtim);
#else
  fake_clock_gettime(CLOCK_REALTIME, &buf->st_ctimespec);
  fake_clock_gettime(CLOCK_REALTIME, &buf->st_atimespec);
  fake_clock_gettime(CLOCK_REALTIME, &buf->st_mtimespec);
#endif
  unlock_for_stat();
#endif
}

#if !defined(__APPLE__) && !defined(__ANDROID__)
static inline void fake_stat64buf (struct stat64 *buf) {
#ifndef st_atime
  lock_for_stat();
  FAKE_STRUCT_STAT_TIME(c);
  FAKE_STRUCT_STAT_TIME(a);
  FAKE_STRUCT_STAT_TIME(m);
  unlock_for_stat();
#else
  lock_for_stat();
  fake_clock_gettime(CLOCK_REALTIME, &buf->st_ctim);
  fake_clock_gettime(CLOCK_REALTIME, &buf->st_atim);
  fake_clock_gettime(CLOCK_REALTIME, &buf->st_mtim);
  unlock_for_stat();
#endif
}
#endif /* !__APPLE__ && !__ANDROID__ */

/* macOS dyld interposing uses the function's real name instead of real_name */
#ifdef MACOS_DYLD_INTERPOSE
#define STAT_HANDLER_COMMON(name, buf, fake_statbuf, ...) \
  ftpl_init(); \
  \
  int result; \
  DONT_FAKE_TIME(result = name(__VA_ARGS__)); \
  if (result == -1) \
  { \
    return -1; \
  } \
  \
  if (buf != NULL) \
  { \
    if (!fake_stat_disabled) \
    { \
      if (!dont_fake) fake_statbuf(buf); \
    } \
  } \
  \
  return result;
#else
#define STAT_HANDLER_COMMON(name, buf, fake_statbuf, ...) \
  ftpl_init(); \
  if (!CHECK_MISSING_REAL(name)) return -1; \
  \
  int result; \
  DONT_FAKE_TIME(result = real_##name(__VA_ARGS__)); \
  if (result == -1) \
  { \
    return -1; \
  } \
  \
  if (buf != NULL) \
  { \
    if (!fake_stat_disabled) \
    { \
      if (!dont_fake) fake_statbuf(buf); \
    } \
  } \
  \
  return result;
#endif
#define STAT_HANDLER(name, buf, ...) \
  STAT_HANDLER_COMMON(name, buf, fake_statbuf, __VA_ARGS__)
#define STAT64_HANDLER(name, buf, ...) \
  STAT_HANDLER_COMMON(name, buf, fake_stat64buf, __VA_ARGS__)

#ifdef MACOS_DYLD_INTERPOSE
int macos_stat (const char *path, struct stat *buf)
#else
int stat (const char *path, struct stat *buf)
#endif
{
  STAT_HANDLER(stat, buf, path, buf);
}

#ifdef MACOS_DYLD_INTERPOSE
int macos_fstat (int fildes, struct stat *buf)
#else
int fstat (int fildes, struct stat *buf)
#endif
{
  STAT_HANDLER(fstat, buf, fildes, buf);
}

#ifdef MACOS_DYLD_INTERPOSE
int macos_lstat (const char *path, struct stat *buf)
#else
int lstat (const char *path, struct stat *buf)
#endif
{
  STAT_HANDLER(lstat, buf, path, buf);
}

/* nftw() may obtain metadata through libc-private entry points, bypassing the
 * public stat() interposers. Give callbacks a private faked copy instead.
 * The context is thread-local so a callback can safely start a nested walk. */
struct nftw_callback_context
{
  int (*callback)(const char *, const struct stat *, int, struct FTW *);
  struct nftw_callback_context *previous;
};

static __thread struct nftw_callback_context *nftw_callback_context;

static int fake_nftw_callback(const char *path, const struct stat *st,
                              int type, struct FTW *state)
{
  struct nftw_callback_context *context = nftw_callback_context;

  if (context == NULL)
  {
    errno = EINVAL;
    return -1;
  }
  if (st != NULL && !fake_stat_disabled && !command_excluded)
  {
    struct stat faked_stat = *st;
    bool dont_fake_orig = dont_fake_thread;

    /* The real walk runs with recursion protection enabled. Its callback is
     * nevertheless user-visible API output, so fake this copied metadata. */
    dont_fake_thread = false;
    fake_statbuf(&faked_stat);
    dont_fake_thread = dont_fake_orig;
    return context->callback(path, &faked_stat, type, state);
  }
  return context->callback(path, st, type, state);
}

static int fake_nftw(const char *path,
                     int (*callback)(const char *, const struct stat *, int, struct FTW *),
                     int descriptors, int flags)
{
  struct nftw_callback_context context;
  int result;

  ftpl_init();
#ifndef MACOS_DYLD_INTERPOSE
  if (!CHECK_MISSING_REAL(nftw)) return -1;
#endif
  context.callback = callback;
  context.previous = nftw_callback_context;
  nftw_callback_context = &context;
#ifdef MACOS_DYLD_INTERPOSE
  DONT_FAKE_TIME(result = nftw(path, fake_nftw_callback, descriptors, flags));
#else
  DONT_FAKE_TIME(result = real_nftw(path, fake_nftw_callback, descriptors, flags));
#endif
  nftw_callback_context = context.previous;
  return result;
}

#ifdef MACOS_DYLD_INTERPOSE
int macos_nftw(const char *path,
               int (*callback)(const char *, const struct stat *, int, struct FTW *),
               int descriptors, int flags)
#else
int nftw(const char *path,
         int (*callback)(const char *, const struct stat *, int, struct FTW *),
         int descriptors, int flags)
#endif
{
  return fake_nftw(path, callback, descriptors, flags);
}

#ifndef __APPLE__
/* Contributed by Philipp Hachtmann in version 0.6 */
#ifndef __ANDROID__
int __xstat (int ver, const char *path, struct stat *buf)
{
  STAT_HANDLER(xstat, buf, ver, path, buf);
}
#endif
#endif

#ifndef __APPLE__
/* Contributed by Philipp Hachtmann in version 0.6 */
#ifndef __ANDROID__
int __fxstat (int ver, int fildes, struct stat *buf)
{
  STAT_HANDLER(fxstat, buf, ver, fildes, buf);
}
#endif
#endif

#ifndef __APPLE__
/* Added in v0.8 as suggested by Daniel Kahn Gillmor */
#ifndef NO_ATFILE
#ifndef __ANDROID__
int __fxstatat(int ver, int fildes, const char *filename, struct stat *buf, int flag)
{
  STAT_HANDLER(fxstatat, buf, ver, fildes, filename, buf, flag);
}
#endif
#endif
#endif

#ifndef __APPLE__
/* Contributed by Philipp Hachtmann in version 0.6 */
#ifndef __ANDROID__
int __lxstat (int ver, const char *path, struct stat *buf)
{
  STAT_HANDLER(lxstat, buf, ver, path, buf);
}
#endif

#ifdef __GLIBC__
#if (_TIME_BITS != 64)
int stat64 (const char *path, struct stat64 *buf)
{
  STAT64_HANDLER(stat64, buf, path, buf);
}

/* Since glibc 2.33, these are exported as regular functions and called
 * directly instead of going through the __*xstat*() wrappers below. */
int lstat64 (const char *path, struct stat64 *buf)
{
  STAT64_HANDLER(lstat64, buf, path, buf);
}

int fstat64 (int fildes, struct stat64 *buf)
{
  STAT64_HANDLER(fstat64, buf, fildes, buf);
}

#ifndef NO_ATFILE
int fstatat (int dirfd, const char *path, struct stat *buf, int flags)
{
  STAT_HANDLER(fstatat, buf, dirfd, path, buf, flags);
}

int fstatat64 (int dirfd, const char *path, struct stat64 *buf, int flags)
{
  STAT64_HANDLER(fstatat64, buf, dirfd, path, buf, flags);
}
#endif
#endif
#endif

/* Contributed by Philipp Hachtmann in version 0.6 */
#ifndef __ANDROID__
int __xstat64 (int ver, const char *path, struct stat64 *buf)
{
  STAT64_HANDLER(xstat64, buf, ver, path, buf);
}

/* Contributed by Philipp Hachtmann in version 0.6 */
int __fxstat64 (int ver, int fildes, struct stat64 *buf)
{
  STAT64_HANDLER(fxstat64, buf, ver, fildes, buf);
}

/* Added in v0.8 as suggested by Daniel Kahn Gillmor */
#ifndef NO_ATFILE
int __fxstatat64 (int ver, int fildes, const char *filename, struct stat64 *buf, int flag)
{
  STAT64_HANDLER(fxstatat64, buf, ver, fildes, filename, buf, flag);
}
#endif

/* Contributed by Philipp Hachtmann in version 0.6 */
int __lxstat64 (int ver, const char *path, struct stat64 *buf)
{
  STAT64_HANDLER(lxstat64, buf, ver, path, buf);
}
#endif /* __ANDROID__ */
#endif  /* ifndef __APPLE__ */

#ifdef STATX_TYPE
static inline void fake_statx_timestamp(struct statx_timestamp* p)
{
  struct timespec t = {p->tv_sec,p->tv_nsec};
  fake_clock_gettime(CLOCK_REALTIME, &t);
  p->tv_sec = t.tv_sec;
  p->tv_nsec = t.tv_nsec;
}

static inline void fake_statxbuf (struct statx *buf) {
  lock_for_stat();
  if (buf->stx_mask & STATX_ATIME) {
    fake_statx_timestamp(&buf->stx_atime);
  }
  if (buf->stx_mask & STATX_CTIME) {
    fake_statx_timestamp(&buf->stx_ctime);
  }
  if (buf->stx_mask & STATX_MTIME) {
    fake_statx_timestamp(&buf->stx_mtime);
  }
  if (buf->stx_mask & STATX_BTIME) {
    fake_statx_timestamp(&buf->stx_btime);
  }
  unlock_for_stat();
}

int statx(int dirfd, const char *pathname, int flags, unsigned int mask, struct statx *statxbuf)
{
  STAT_HANDLER_COMMON(statx, statxbuf, fake_statxbuf, dirfd, pathname, flags, mask, statxbuf)
}
#endif
#endif  /* ifdef FAKE_STAT */

#ifdef FAKE_FILE_TIMESTAMPS
#ifdef MACOS_DYLD_INTERPOSE
int macos_utime(const char *filename, const struct utimbuf *times)
#else
int utime(const char *filename, const struct utimbuf *times)
#endif
{
  ftpl_init();
  if (!CHECK_MISSING_REAL(utime)) return -1;

  int result;
  struct utimbuf ntbuf;
  if (fake_utime_disabled)
  {
    if (times == NULL)
    { /* The user wants their given fake times left alone but they requested NOW, so turn it into fake NOW */
      struct timespec now;
      if (fake_current_realtime(&now) == -1)
      {
        return -1;
      }
      ntbuf.actime = ntbuf.modtime = now.tv_sec;
      times = &ntbuf;
    }
  }
  else if (times != NULL)
  {
    ntbuf.actime = times->actime - user_offset.tv_sec;
    ntbuf.modtime = times->modtime - user_offset.tv_sec;
    times = &ntbuf;
  }
#ifdef MACOS_DYLD_INTERPOSE
  DONT_FAKE_TIME(result = utime(filename, times));
#else
  DONT_FAKE_TIME(result = real_utime(filename, times));
#endif
  return result;
}

#ifdef MACOS_DYLD_INTERPOSE
int macos_utimes(const char *filename, const struct timeval times[2])
#else
int utimes(const char *filename, const struct timeval times[2])
#endif
{
  ftpl_init();
  if (!CHECK_MISSING_REAL(utimes)) return -1;

  int result;
  struct timeval tn[2];
  if (fake_utime_disabled)
  {
    if (times == NULL)
    { /* The user wants their given fake times left alone but they requested NOW, so turn it into fake NOW */
      if (fake_current_timeval(&tn[0]) == -1)
      {
        return -1;
      }
      tn[1] = tn[0];
      times = tn;
    }
  }
  else if (times != NULL)
  {
    struct timeval user_offset2;
    user_offset2.tv_sec = user_offset.tv_sec;
    user_offset2.tv_usec = user_offset.tv_nsec / 1000;
    timersub(&times[0], &user_offset2, &tn[0]);
    timersub(&times[1], &user_offset2, &tn[1]);
    times = tn;
  }
#ifdef MACOS_DYLD_INTERPOSE
  DONT_FAKE_TIME(result = utimes(filename, times));
#else
  DONT_FAKE_TIME(result = real_utimes(filename, times));
#endif
  return result;
}

static int fake_current_realtime(struct timespec *tp)
{
  int result;

  DONT_FAKE_TIME(result = (*real_clock_gettime)(CLOCK_REALTIME, tp));
  if (result == -1)
  {
    return -1;
  }

  return fake_clock_gettime(CLOCK_REALTIME, tp);
}

static int fake_current_timeval(struct timeval *tv)
{
  struct timespec ts;
  int result;

  result = fake_current_realtime(&ts);
  if (result == -1)
  {
    return -1;
  }

  tv->tv_sec = ts.tv_sec;
  tv->tv_usec = ts.tv_nsec / 1000;
  return 0;
}

/* This conditionally offsets 2 timespec values. The caller's out_times array
 * always contains valid translated values, even if in_times was NULL. */
static int fake_two_timespec(const struct timespec in_times[2], struct timespec out_times[2])
{
  if (in_times == NULL) /* Translate NULL into 2 UTIME_NOW values */
  {
    out_times[0].tv_sec = out_times[1].tv_sec = 0;
    out_times[0].tv_nsec = out_times[1].tv_nsec = UTIME_NOW;
    in_times = out_times;
  }
  struct timespec now;
  int have_fake_now = 0;
  int j;
  for (j = 0; j <= 1; j++)
  {
    /* We need to preserve 2 special time values in addition to when the user disables utime offsets */
    if (fake_utime_disabled || in_times[j].tv_nsec == UTIME_OMIT || in_times[j].tv_nsec == UTIME_NOW)
    {
      if (fake_utime_disabled && in_times[j].tv_nsec == UTIME_NOW)
      { /* The user wants their given fake times left alone but they requested NOW, so turn it into fake NOW */
        if (!have_fake_now)
        {
          if (fake_current_realtime(&now) == -1)
          {
            return -1;
          }
          have_fake_now = 1;
        }
        out_times[j] = now;
      }
      else if (out_times != in_times)
      { /* Just preserve the input value */
        out_times[j] = in_times[j];
      }
    }
    else
    {
      timersub2(&in_times[j], &user_offset, &out_times[j], n);
    }
  }
  return 0;
}

#ifdef MACOS_DYLD_INTERPOSE
int macos_utimensat(int dirfd, const char *filename, const struct timespec times[2], int flags)
#else
int utimensat(int dirfd, const char *filename, const struct timespec times[2], int flags)
#endif
{
  ftpl_init();
  if (!CHECK_MISSING_REAL(utimensat)) return -1;

  int result;
  struct timespec tn[2];
  if (fake_two_timespec(times, tn) == -1)
  {
    return -1;
  }
#ifdef MACOS_DYLD_INTERPOSE
  DONT_FAKE_TIME(result = utimensat(dirfd, filename, tn, flags));
#else
  DONT_FAKE_TIME(result = real_utimensat(dirfd, filename, tn, flags));
#endif
  return result;
}

#ifdef MACOS_DYLD_INTERPOSE
int macos_futimens(int fd, const struct timespec times[2])
#else
int futimens(int fd, const struct timespec times[2])
#endif
{
  ftpl_init();
  if (!CHECK_MISSING_REAL(futimens)) return -1;

  int result;
  struct timespec tn[2];
  if (fake_two_timespec(times, tn) == -1)
  {
    return -1;
  }
#ifdef MACOS_DYLD_INTERPOSE
  DONT_FAKE_TIME(result = futimens(fd, tn));
#else
  DONT_FAKE_TIME(result = real_futimens(fd, tn));
#endif
  return result;
}
#endif

/*
 *      =======================================================================
 *      Faked system functions: sleep/alarm/poll/timer related  === FAKE(SLEEP)
 *      =======================================================================
 *      Contributed by Balint Reczey in v0.9.5
 */

#ifdef FAKE_SLEEP
/*
 * Faked nanosleep()
 */
#ifdef MACOS_DYLD_INTERPOSE
int macos_nanosleep(const struct timespec *req, struct timespec *rem)
#else
int nanosleep(const struct timespec *req, struct timespec *rem)
#endif
{
  int result;
  struct timespec real_req;

  ftpl_init();
  if (real_nanosleep == NULL)
  {
    return -1;
  }
  if (req != NULL)
  {
    if (user_rate_set && !dont_fake)
    {
      timespecmul(req, 1.0 / user_rate, &real_req);
    }
    else
    {
      real_req = *req;
    }
  }
  else
  {
    return -1;
  }

#ifdef MACOS_DYLD_INTERPOSE
  DONT_FAKE_TIME(result = (*nanosleep)(&real_req, rem));
#else
  DONT_FAKE_TIME(result = (*real_nanosleep)(&real_req, rem));
#endif
  if (result == -1)
  {
    return result;
  }

  /* fake returned parts */
  if ((rem != NULL) && ((rem->tv_sec != 0) || (rem->tv_nsec != 0)))
  {
    if (user_rate_set && !dont_fake)
    {
      timespecmul(rem, user_rate, rem);
    }
  }
  /* return the result to the caller */
  return result;
}

#ifndef __APPLE__
/*
 * Faked clock_nanosleep()
 */
int clock_nanosleep(clockid_t clock_id, int flags, const struct timespec *req, struct timespec *rem)
{
  int result;
  struct timespec real_req;

  ftpl_init();
  if (real_clock_nanosleep == NULL)
  {
    return -1;
  }
  if (req != NULL)
  {
    if (flags & TIMER_ABSTIME) /* sleep until absolute time */
    {
      struct timespec tdiff, timeadj;
      timespecsub(req, &user_faked_time_timespec, &timeadj);
      if (user_rate_set)
      {
        timespecmul(&timeadj, 1.0/user_rate, &tdiff);
      }
      else
      {
        tdiff = timeadj;
      }

      if (clock_id == CLOCK_REALTIME)
      {
        timespecadd(&ftpl_starttime.real, &tdiff, &real_req);
      }
      else if (clock_id == CLOCK_MONOTONIC)
      {
        get_fake_monotonic_setting(&fake_monotonic_clock);
        if (fake_monotonic_clock)
        {
          timespecadd(&ftpl_starttime.mon, &tdiff, &real_req);
        }
        else
        { /* leave untouched if CLOCK_MONOTONIC but faking monotonic clock disabled */
            real_req = *req;
        }
      }
      else /* presumably only CLOCK_PROCESS_CPUTIME_ID, leave untouched */
      {
       real_req = *req;
      }
    }
    else /* sleep for a relative time interval */
    {
      if (user_rate_set && !dont_fake && ((clock_id == CLOCK_REALTIME) || (clock_id == CLOCK_MONOTONIC))) /* don't touch CLOCK_PROCESS_CPUTIME_ID */
      {
        timespecmul(req, 1.0 / user_rate, &real_req);
      }
      else
      {
        real_req = *req;
      }
    }
  }
  else
  {
    return -1;
  }

  DONT_FAKE_TIME(result = (*real_clock_nanosleep)(clock_id, flags, &real_req, rem));
  if (result == -1)
  {
    return result;
  }
  /* fake returned parts */
  if ((rem != NULL) && ((rem->tv_sec != 0) || (rem->tv_nsec != 0)))
  {
    if (user_rate_set && !dont_fake)
    {
      timespecmul(rem, user_rate, rem);
    }
  }
  /* return the result to the caller */
  return result;
}
#endif

/*
 * Faked usleep()
 */
#ifdef MACOS_DYLD_INTERPOSE
int macos_usleep(useconds_t usec)
#else
int usleep(useconds_t usec)
#endif
{
  int result;

  ftpl_init();
  if (user_rate_set && !dont_fake)
  {
    struct timespec real_req;

    if (real_nanosleep == NULL)
    {
      /* fall back to usleep() */
      if (real_usleep == NULL)
      {
        return -1;
      }
#ifdef MACOS_DYLD_INTERPOSE
      DONT_FAKE_TIME(result = (*usleep)((1.0 / user_rate) * usec));
#else
      DONT_FAKE_TIME(result = (*real_usleep)((1.0 / user_rate) * usec));
#endif
      return result;
    }

    real_req.tv_sec = usec / 1000000;
    real_req.tv_nsec = (usec % 1000000) * 1000;
    timespecmul(&real_req, 1.0 / user_rate, &real_req);
#ifdef MACOS_DYLD_INTERPOSE
    DONT_FAKE_TIME(result = (*nanosleep)(&real_req, NULL));
#else
    DONT_FAKE_TIME(result = (*real_nanosleep)(&real_req, NULL));
#endif
  }
  else
  {
#ifdef MACOS_DYLD_INTERPOSE
    DONT_FAKE_TIME(result = (*usleep)(usec));
#else
    DONT_FAKE_TIME(result = (*real_usleep)(usec));
#endif
  }
  return result;
}

/*
 * Faked sleep()
 */
#ifdef MACOS_DYLD_INTERPOSE
unsigned int macos_sleep(unsigned int seconds)
#else
unsigned int sleep(unsigned int seconds)
#endif
{
  ftpl_init();
  if (user_rate_set && !dont_fake)
  {
    if (real_nanosleep == NULL)
    {
      /* fall back to sleep */
      unsigned int ret;
      if (real_sleep == NULL)
      {
        return 0;
      }
#ifdef MACOS_DYLD_INTERPOSE
      DONT_FAKE_TIME(ret = (*sleep)((1.0 / user_rate) * seconds));
#else
      DONT_FAKE_TIME(ret = (*real_sleep)((1.0 / user_rate) * seconds));
#endif
      return (user_rate_set && !dont_fake)?(user_rate * ret):ret;
    }
    else
    {
      int result;
      struct timespec real_req = {seconds, 0}, rem;
      timespecmul(&real_req, 1.0 / user_rate, &real_req);
#ifdef MACOS_DYLD_INTERPOSE
      DONT_FAKE_TIME(result = (*nanosleep)(&real_req, &rem));
#else
      DONT_FAKE_TIME(result = (*real_nanosleep)(&real_req, &rem));
#endif
      if (result == -1)
      {
        return 0;
      }

      /* fake returned parts */
      if ((rem.tv_sec != 0) || (rem.tv_nsec != 0))
      {
        timespecmul(&rem, user_rate, &rem);
      }
      /* return the result to the caller */
      return rem.tv_sec;
    }
  }
  else
  {
    /* no need to fake anything */
    unsigned int ret;
#ifdef MACOS_DYLD_INTERPOSE
    DONT_FAKE_TIME(ret = (*sleep)(seconds));
#else
    DONT_FAKE_TIME(ret = (*real_sleep)(seconds));
#endif
    return ret;
  }
}

/*
 * Faked alarm()
 * @note due to rounding alarm(2) with faketime -f '+0 x7' won't wait 2/7
 * wall clock seconds but 0 seconds
 */
#ifdef MACOS_DYLD_INTERPOSE
unsigned int macos_alarm(unsigned int seconds)
#else
unsigned int alarm(unsigned int seconds)
#endif
{
  unsigned int ret;
  unsigned int seconds_real = (user_rate_set && !dont_fake)?((1.0 / user_rate) * seconds):seconds;

  ftpl_init();
  if (real_alarm == NULL)
  {
    return -1;
  }

#ifdef MACOS_DYLD_INTERPOSE
  DONT_FAKE_TIME(ret = (*alarm)(seconds_real));
#else
  DONT_FAKE_TIME(ret = (*real_alarm)(seconds_real));
#endif
  return (user_rate_set && !dont_fake)?(user_rate * ret):ret;
}

/*
 * Faked ppoll()
 */
int ppoll(struct pollfd *fds, nfds_t nfds,
    const struct timespec *timeout_ts, const sigset_t *sigmask)
{
  struct timespec real_timeout, *real_timeout_pt;
  int ret;

  ftpl_init();
  if (real_ppoll == NULL)
  {
    return -1;
  }
  if (timeout_ts != NULL)
  {
    if (user_rate_set && !dont_fake && ((timeout_ts->tv_sec > 0) || (timeout_ts->tv_nsec > 0)))
    {
      timespecmul(timeout_ts, 1.0 / user_rate, &real_timeout);
      real_timeout_pt = &real_timeout;
    }
    else
    {
      /* cast away constness */
      real_timeout_pt = (struct timespec *)timeout_ts;
    }
  }
  else
  {
    real_timeout_pt = NULL;
  }

  DONT_FAKE_TIME(ret = (*real_ppoll)(fds, nfds, real_timeout_pt, sigmask));
  return ret;
}

#ifdef __linux__
/*
 * Faked epoll_wait()
 */
int epoll_wait(int epfd, struct epoll_event *events, int maxevents, int timeout)
{
  int ret, real_timeout;

  ftpl_init();
  if (real_epoll_wait == NULL)
  {
    return -1;
  }
  real_timeout = scale_timeout_milliseconds(timeout);
  DONT_FAKE_TIME(ret = (*real_epoll_wait)(epfd, events, maxevents, real_timeout));
  return ret;
}

/*
 * Faked epoll_pwait()
 */
int epoll_pwait(int epfd, struct epoll_event *events, int maxevents, int timeout, const sigset_t *sigmask)
{
  int ret, real_timeout;

  ftpl_init();
  if (real_epoll_pwait == NULL)
  {
    return -1;
  }
  real_timeout = scale_timeout_milliseconds(timeout);
  DONT_FAKE_TIME(ret = (*real_epoll_pwait)(epfd, events, maxevents, real_timeout, sigmask));
  return ret;
}
#endif

/*
 * Faked poll()
 */
#ifdef MACOS_DYLD_INTERPOSE
int macos_poll(struct pollfd *fds, nfds_t nfds, int timeout)
#else
int poll(struct pollfd *fds, nfds_t nfds, int timeout)
#endif
{
  int ret;
  int timeout_real;

  ftpl_init();
  if (real_poll == NULL)
  {
    return -1;
  }
  timeout_real = scale_timeout_milliseconds(timeout);

#ifdef MACOS_DYLD_INTERPOSE
  DONT_FAKE_TIME(ret = (*poll)(fds, nfds, timeout_real));
#else
  DONT_FAKE_TIME(ret = (*real_poll)(fds, nfds, timeout_real));
#endif
  return ret;
}

/*
 * Faked select()
 */
#ifdef MACOS_DYLD_INTERPOSE
int macos_select(int nfds, fd_set *readfds,
           fd_set *writefds,
           fd_set *errorfds,
           struct timeval *timeout)
#else
int select(int nfds, fd_set *readfds,
           fd_set *writefds,
           fd_set *errorfds,
           struct timeval *timeout)
#endif
{
  int ret;
  struct timeval timeout_real;

  ftpl_init();

  if (real_select == NULL)
  {
    return -1;
  }

  if (timeout != NULL)
  {
    if (user_rate_set && !dont_fake && (timeout->tv_sec > 0 || timeout->tv_usec > 0))
    {
      struct timespec ts;

      ts.tv_sec = timeout->tv_sec;
      ts.tv_nsec = timeout->tv_usec * 1000;

      timespecmul(&ts, 1.0 / user_rate, &ts);

      timeout_real.tv_sec = ts.tv_sec;
      timeout_real.tv_usec = ts.tv_nsec / 1000;
    }
    else
    {
      timeout_real.tv_sec = timeout->tv_sec;
      timeout_real.tv_usec = timeout->tv_usec;
    }
  }

#ifdef MACOS_DYLD_INTERPOSE
  DONT_FAKE_TIME(ret = (*select)(nfds, readfds, writefds, errorfds, timeout == NULL ? timeout : &timeout_real));
#else
  DONT_FAKE_TIME(ret = (*real_select)(nfds, readfds, writefds, errorfds, timeout == NULL ? timeout : &timeout_real));
#endif

  /* scale timeout back if user rate is set, #382 */
  if (user_rate_set && (timeout != NULL))
  {
    struct timespec ts;

    ts.tv_sec = timeout_real.tv_sec;
    ts.tv_nsec = timeout_real.tv_usec * 1000;

    timespecmul(&ts, user_rate, &ts);

    timeout->tv_sec = ts.tv_sec;
    timeout->tv_usec = ts.tv_nsec / 1000;
  }

  return ret;
}

#ifdef __linux__
/*
 * Faked pselect()
 */
int pselect(int nfds, fd_set *readfds,
            fd_set *writefds,
            fd_set *errorfds,
            const struct timespec *timeout,
            const sigset_t *sigmask)
{
  int ret;
  struct timespec timeout_real;

  ftpl_init();

  if (real_pselect == NULL)
  {
    return -1;
  }

  if (timeout != NULL)
  {
    if (user_rate_set && !dont_fake && (timeout->tv_sec > 0 || timeout->tv_nsec > 0))
    {
      timespecmul(timeout, 1.0 / user_rate, &timeout_real);
    }
    else
    {
      timeout_real.tv_sec = timeout->tv_sec;
      timeout_real.tv_nsec = timeout->tv_nsec;
    }
  }

  DONT_FAKE_TIME(ret = (*real_pselect)(nfds, readfds, writefds, errorfds, timeout == NULL ? timeout : &timeout_real, sigmask));
  return ret;
}
#endif

int sem_timedwait(sem_t *sem, const struct timespec *abs_timeout)
{
  int result;
  struct timespec real_abs_timeout, *real_abs_timeout_pt;

  ftpl_init();

  /* sanity check */
  if (ft_is_null_pointer(abs_timeout))
  {
    errno = EINVAL;
    return -1;
  }

  if (!CHECK_MISSING_REAL(sem_timedwait)) return -1;

  if (!dont_fake)
  {
    struct timespec tdiff, timeadj;

    timespecsub(abs_timeout, &user_faked_time_timespec, &tdiff);

    if (user_rate_set)
    {
      timespecmul(&tdiff, user_rate, &timeadj);
    }
    else
    {
        timeadj = tdiff;
    }
    timespecadd(&ftpl_starttime.real, &timeadj, &real_abs_timeout);
    real_abs_timeout_pt = &real_abs_timeout;
  }
  else
  {
    /* cast away constness */
    real_abs_timeout_pt = (struct timespec *)abs_timeout;
  }

  DONT_FAKE_TIME(result = (*real_sem_timedwait)(sem, real_abs_timeout_pt));
  return result;
}

#ifndef __ANDROID__
/* EXPERIMENTAL */
static int sem_clockwait_common(sem_t *sem, clockid_t clockid,
                                const struct timespec *abstime)
{
  int result;
  struct timespec real_abstime, *real_abstime_pt;

  ftpl_init();

  if (!CHECK_MISSING_REAL(sem_clockwait)) return -1;

  if ((!fake_monotonic_clock) && (clockid == CLOCK_MONOTONIC))
  {
    DONT_FAKE_TIME(result = (*real_sem_clockwait)(sem, clockid, abstime));
    return result;
  }

  /* sanity check */
  if (abstime == NULL)
  {
    errno = EINVAL;
    return -1;
  }

  if (clockid != CLOCK_REALTIME && clockid != CLOCK_MONOTONIC)
  {
    DONT_FAKE_TIME(result = (*real_sem_clockwait)(sem, clockid, abstime));
    return result;
  }

  if (!dont_fake)
  {
    struct timespec tdiff, timeadj, fake_now;

    if (clockid == CLOCK_MONOTONIC)
    {
      DONT_FAKE_TIME(result = (*real_clock_gettime)(CLOCK_MONOTONIC, &fake_now));
      if (result == -1)
        return -1;
      if (fake_clock_gettime(CLOCK_MONOTONIC, &fake_now) == -1)
        return -1;
      timespecsub(abstime, &fake_now, &tdiff);
    }
    else
    {
      timespecsub(abstime, &user_faked_time_timespec, &tdiff);
    }

    if (user_rate_set)
    {
      timespecmul(&tdiff, 1.0 / user_rate, &timeadj);
    }
    else
    {
        timeadj = tdiff;
    }
    if (clockid == CLOCK_REALTIME)
    {
      timespecadd(&ftpl_starttime.real, &timeadj, &real_abstime);
      DONT_FAKE_TIME(result = (*real_sem_clockwait)(sem, clockid, &real_abstime));
    }
    else
    {
      /* Keep the converted deadline in the monotonic clock domain.  Using
       * a realtime deadline here is incorrect when the two clocks have
       * different epochs, and old glibc versions can otherwise wait far
       * past an already-expired monotonic deadline. */
      timespecadd(&ftpl_starttime.mon, &timeadj, &real_abstime);
      DONT_FAKE_TIME(result = (*real_sem_clockwait)(sem, CLOCK_MONOTONIC,
                                                    &real_abstime));
    }
    return result;
  }
  else
  {
    /* cast away constness */
    real_abstime_pt = (struct timespec *)abstime;
  }

  DONT_FAKE_TIME(result = (*real_sem_clockwait)(sem, clockid, real_abstime_pt));
  return result;
}

#ifdef __GLIBC__
SYMVER(sem_clockwait_230, sem_clockwait@GLIBC_2.30)
int sem_clockwait_230(sem_t *sem, clockid_t clockid,
                      const struct timespec *abstime)
{
  return sem_clockwait_common(sem, clockid, abstime);
}

SYMVER(sem_clockwait_234, sem_clockwait@@GLIBC_2.34)
int sem_clockwait_234(sem_t *sem, clockid_t clockid,
                      const struct timespec *abstime)
{
  return sem_clockwait_common(sem, clockid, abstime);
}

#else
int sem_clockwait(sem_t *sem, clockid_t clockid,
                  const struct timespec *abstime)
{
  return sem_clockwait_common(sem, clockid, abstime);
}
#endif
#endif /* __ANDROID__ */
#endif

#ifndef __APPLE__
#ifdef FAKE_TIMERS

/* timer related functions and structures */
typedef union {
  int int_member;
  timer_t timer_t_member;
} timer_t_or_int;

/*
 * Faketime's function implementation's compatibility mode
 */
typedef enum {
  FT_COMPAT_GLIBC_2_2,
  FT_COMPAT_GLIBC_2_3_3,
  FT_FD,
} ft_lib_compat_timer;

struct timerfd_clock_entry {
  int fd;
  clockid_t clock_id;
};

#define FT_TIMERFD_CLOCK_ENTRIES 64
static struct timerfd_clock_entry timerfd_clocks[FT_TIMERFD_CLOCK_ENTRIES];
static pthread_mutex_t timerfd_clocks_lock = PTHREAD_MUTEX_INITIALIZER;

static void remember_timerfd_clock(int fd, clockid_t clock_id)
{
  size_t i;

  if (pthread_mutex_lock(&timerfd_clocks_lock) != 0)
    return;
  for (i = 0; i < FT_TIMERFD_CLOCK_ENTRIES; i++)
  {
    if (timerfd_clocks[i].fd == fd || timerfd_clocks[i].fd == 0)
    {
      timerfd_clocks[i].fd = fd;
      timerfd_clocks[i].clock_id = clock_id;
      break;
    }
  }
  (void)pthread_mutex_unlock(&timerfd_clocks_lock);
}

static clockid_t timerfd_clock(int fd)
{
  size_t i;
  clockid_t clock_id = CLOCK_REALTIME;

  if (pthread_mutex_lock(&timerfd_clocks_lock) != 0)
    return clock_id;
  for (i = 0; i < FT_TIMERFD_CLOCK_ENTRIES; i++)
  {
    if (timerfd_clocks[i].fd == fd)
    {
      clock_id = timerfd_clocks[i].clock_id;
      break;
    }
  }
  (void)pthread_mutex_unlock(&timerfd_clocks_lock);

#ifdef __linux__
  char path[64];
  char buffer[256];
  char *value;
  char *end;
  long parsed_clock_id;
  int descriptor;
  ssize_t length;

  if (snprintf(path, sizeof(path), "/proc/self/fdinfo/%d", fd) <
      (int)sizeof(path))
  {
    descriptor = open(path, O_RDONLY | O_CLOEXEC);
    if (descriptor != -1)
    {
      length = read(descriptor, buffer, sizeof(buffer) - 1);
      (void)close(descriptor);
      if (length > 0)
      {
        buffer[length] = '\0';
        value = strstr(buffer, "\nclockid:");
        if (value == NULL && strncmp(buffer, "clockid:", 8) == 0)
          value = buffer;
        if (value != NULL)
        {
          value += (value == buffer) ? 8 : 9;
          parsed_clock_id = strtol(value, &end, 10);
          if (end != value && parsed_clock_id >= 0 &&
              parsed_clock_id <= INT_MAX)
            clock_id = (clockid_t)parsed_clock_id;
        }
      }
    }
  }
#endif
  return clock_id;
}


/*
 * Faked timer_settime()
 * Does not affect timer speed when stepping clock with each time() call.
 */
static int
timer_settime_common(timer_t_or_int timerid, int flags,
         const struct itimerspec *new_value,
         struct itimerspec *old_value, ft_lib_compat_timer compat,
         int abstime_flag, clockid_t clock_id)
{
  int result;
  struct itimerspec new_real;
  struct itimerspec *new_real_pt = &new_real;

  ftpl_init();
  if (new_value == NULL)
  {
    new_real_pt = NULL;
  }
  else if (dont_fake)
  {
    /* cast away constness */
    new_real_pt = (struct itimerspec *)new_value;
  }
  else
  {
    /* set it_value */
    if ((new_value->it_value.tv_sec != 0) ||
        (new_value->it_value.tv_nsec != 0))
    {
      if (flags & abstime_flag)
      {
        struct timespec tdiff, timeadj;
        if (clock_id == CLOCK_MONOTONIC && fake_monotonic_clock)
        {
          /* Convert from the stable fake-time base.  Re-reading the fake
           * clock here can advance or refresh it between the caller's
           * clock_gettime() and this timerfd_settime() call. */
          timeadj = new_value->it_value;
          normalize_timespec_value(&user_faked_time_timespec);
          timespecsub(&timeadj, &user_faked_time_timespec, &timeadj);
        }
        else if (clock_id == CLOCK_MONOTONIC)
        {
          new_real.it_value = new_value->it_value;
          timeadj = new_value->it_value;
        }
        else
        {
          timespecsub(&new_value->it_value, &user_faked_time_timespec, &timeadj);
        }
        if (user_rate_set)
        {
          timespecmul(&timeadj, 1.0/user_rate, &tdiff);
        }
        else
        {
          tdiff = timeadj;
        }
        if (clock_id == CLOCK_MONOTONIC && fake_monotonic_clock)
          timespecadd(&ftpl_starttime.mon, &tdiff, &new_real.it_value);
        else if (clock_id != CLOCK_MONOTONIC)
          timespecadd(&ftpl_starttime.real, &tdiff, &new_real.it_value);
      }
      else
      {
        if (user_rate_set)
        {
          timespecmul(&new_value->it_value, 1.0/user_rate, &new_real.it_value);
        }
        else
        {
          new_real.it_value = new_value->it_value;
        }
      }
    }
    else
    {
      new_real.it_value = new_value->it_value;
    }
    /* set it_interval */
    if (user_rate_set && ((new_value->it_interval.tv_sec != 0) ||
       (new_value->it_interval.tv_nsec != 0)))
    {
      timespecmul(&new_value->it_interval, 1.0/user_rate, &new_real.it_interval);
    }
    else
    {
      new_real.it_interval = new_value->it_interval;
    }
  }

  switch (compat)
  {
#ifndef __ANDROID__
    case FT_COMPAT_GLIBC_2_2:
      DONT_FAKE_TIME(result = (*real_timer_settime_22)(timerid.int_member, flags,
                    new_real_pt, old_value));
      break;
#endif
    case FT_COMPAT_GLIBC_2_3_3:
       DONT_FAKE_TIME(result = (*real_timer_settime_233)(timerid.timer_t_member,
                    flags, new_real_pt, old_value));
       break;
    case FT_FD:
       DONT_FAKE_TIME(result = (*real_timerfd_settime)(timerid.int_member,
                    flags, new_real_pt, old_value));
       break;
    default:
      result = -1;
      break;
  }

  if (result == -1)
  {
    return result;
  }

  /* fake returned parts */
  if ((old_value != NULL) && !dont_fake)
  {
    if ((old_value->it_value.tv_sec != 0) ||
        (old_value->it_value.tv_nsec != 0))
    {
      result = fake_clock_gettime(CLOCK_REALTIME, &old_value->it_value);
    }
    if (user_rate_set && ((old_value->it_interval.tv_sec != 0) ||
       (old_value->it_interval.tv_nsec != 0)))
    {
      timespecmul(&old_value->it_interval, user_rate, &old_value->it_interval);
    }
  }

  /* return the result to the caller */
  return result;
}

/*
 * Faked timer_gettime()
 * Does not affect timer speed when stepping clock with each time() call.
 */
int timer_gettime_common(timer_t_or_int timerid, struct itimerspec *curr_value, ft_lib_compat_timer compat)
{
  int result;

  ftpl_init();
  if (real_timer_gettime_233 == NULL)
  {
    return -1;
  }

  switch (compat)
  {
#ifndef __ANDROID__
    case FT_COMPAT_GLIBC_2_2:
      DONT_FAKE_TIME(result = (*real_timer_gettime_22)(timerid.int_member, curr_value));
      break;
#endif
    case FT_COMPAT_GLIBC_2_3_3:
      DONT_FAKE_TIME(result = (*real_timer_gettime_233)(timerid.timer_t_member, curr_value));
      break;
    case FT_FD:
       DONT_FAKE_TIME(result = (*real_timerfd_gettime)(timerid.int_member, curr_value));
       break;
    default:
      result = -1;
      break;
  }

  if (result == -1)
  {
    return result;
  }

  /* fake returned parts */
  if (curr_value != NULL)
  {
    if (user_rate_set && !dont_fake)
    {
      timespecmul(&curr_value->it_interval, user_rate, &curr_value->it_interval);
      timespecmul(&curr_value->it_value, user_rate, &curr_value->it_value);
    }
  }
  /* return the result to the caller */
  return result;
}

#ifdef __ANDROID__
int timer_settime(timer_t timerid, int flags,
      const struct itimerspec *new_value,
      struct itimerspec *old_value)
{
  ftpl_init();
  if (real_timer_settime_233 == NULL)
  {
    return -1;
  }
  else
  {
    timer_t_or_int temp;
    temp.timer_t_member = timerid;
    return (timer_settime_common(temp, flags, new_value, old_value,
            FT_COMPAT_GLIBC_2_3_3, TIMER_ABSTIME));
  }
}

int timer_gettime(timer_t timerid, struct itimerspec *curr_value)
{
  ftpl_init();
  if (real_timer_gettime_233 == NULL)
  {
    return -1;
  }
  else
  {
    timer_t_or_int temp;
    temp.timer_t_member = timerid;
    return (timer_gettime_common(temp, curr_value,
            FT_COMPAT_GLIBC_2_3_3));
  }
}

#else
/*
 * Faked timer_settime() compatible with implementation in GLIBC 2.2
 */
SYMVER(timer_settime_22, timer_settime@GLIBC_2.2)
int timer_settime_22(int timerid, int flags,
         const struct itimerspec *new_value,
         struct itimerspec *old_value)
{
  ftpl_init();
  if (real_timer_settime_22 == NULL)
  {
    return -1;
  }
  else
  {
    timer_t_or_int temp;
    temp.int_member = timerid;
    return (timer_settime_common(temp, flags, new_value, old_value,
                                 FT_COMPAT_GLIBC_2_2, TIMER_ABSTIME,
                                 CLOCK_REALTIME));
  }
}

/*
 * Faked timer_settime() compatible with implementation in GLIBC 2.3.3
 */
SYMVER(timer_settime_233, timer_settime@@GLIBC_2.3.3)
int timer_settime_233(timer_t timerid, int flags,
      const struct itimerspec *new_value,
      struct itimerspec *old_value)
{
  ftpl_init();
  if (real_timer_settime_233 == NULL)
  {
    return -1;
  }
  else
  {
    timer_t_or_int temp;
    temp.timer_t_member = timerid;
    return (timer_settime_common(temp, flags, new_value, old_value,
                                 FT_COMPAT_GLIBC_2_3_3, TIMER_ABSTIME,
                                 CLOCK_REALTIME));
  }
}

/*
 * Faked timer_gettime() compatible with implementation in GLIBC 2.2
 */
SYMVER(timer_gettime_22, timer_gettime@GLIBC_2.2)
int timer_gettime_22(timer_t timerid, struct itimerspec *curr_value)
{
  ftpl_init();
  if (real_timer_gettime_22 == NULL)
  {
    return -1;
  }
  else
  {
    timer_t_or_int temp;
    temp.timer_t_member = timerid;
    return (timer_gettime_common(temp, curr_value,
         FT_COMPAT_GLIBC_2_2));
  }
}

/*
 * Faked timer_gettime() compatible with implementation in GLIBC 2.3.3
 */
SYMVER(timer_gettime_233, timer_gettime@@GLIBC_2.3.3)
int timer_gettime_233(timer_t timerid, struct itimerspec *curr_value)
{
  ftpl_init();
  if (real_timer_gettime_233 == NULL)
  {
    return -1;
  }
  else
  {
    timer_t_or_int temp;
    temp.timer_t_member = timerid;
    return (timer_gettime_common(temp, curr_value,
            FT_COMPAT_GLIBC_2_3_3));
  }
}
#endif /* __ANDROID__ */

#ifdef __linux__
int timerfd_create(int clockid, int flags)
{
  int fd;

  ftpl_init();
  if (real_timerfd_create == NULL)
  {
    errno = ENOSYS;
    return -1;
  }
  DONT_FAKE_TIME(fd = (*real_timerfd_create)(clockid, flags));
  if (fd != -1)
    remember_timerfd_clock(fd, (clockid_t)clockid);
  return fd;
}

/*
 * Faked timerfd_settime
 */
int timerfd_settime(int fd, int flags,
         const struct itimerspec *new_value,
         struct itimerspec *old_value)
{
  ftpl_init();
  if (real_timerfd_settime == NULL)
  {
    return -1;
  }
  else
  {
    timer_t_or_int temp;
    temp.int_member = fd;
    return (timer_settime_common(temp, flags, new_value, old_value, FT_FD,
                                 TFD_TIMER_ABSTIME, timerfd_clock(fd)));
  }
}

/*
 * Faked timerfd_gettime()
 */
int timerfd_gettime(int fd, struct itimerspec *curr_value)
{
  ftpl_init();
  if (real_timerfd_gettime == NULL)
  {
    return -1;
  }
  else
  {
    timer_t_or_int temp;
    temp.int_member = fd;
    return (timer_gettime_common(temp, curr_value, FT_FD));
  }
}
#endif

#endif
#endif


/*
 *      =======================================================================
 *      Faked system functions: basic time functions             === FAKE(TIME)
 *      =======================================================================
 */

/*
 * time() implementation using clock_gettime()
 * @note Does not check for EFAULT, see man 2 time
 */
#ifdef MACOS_DYLD_INTERPOSE
time_t macos_time(time_t *time_tptr)
#else
time_t time(time_t *time_tptr)
#endif
{
  struct timespec tp;
  int result;

  ftpl_init();
  RETURN_REAL_TIME_FOR_EXCLUDED_CALLER(time_t, time(time_tptr));
#ifdef MACOS_DYLD_INTERPOSE
  DONT_FAKE_TIME(result = (*clock_gettime)(CLOCK_REALTIME, &tp));
#else
  DONT_FAKE_TIME(result = (*real_clock_gettime)(CLOCK_REALTIME, &tp));
#endif
  if (result == -1) return -1;

  /* pass the real current time to our faking version, overwriting it */
  (void)fake_clock_gettime(CLOCK_REALTIME, &tp);

  if (time_tptr != NULL)
  {
    *time_tptr = tp.tv_sec;
  }
  return tp.tv_sec;
}

#ifdef MACOS_DYLD_INTERPOSE
int macos_ftime(struct timeb *tb)
{
  struct timespec tp;
  int result;

  ftpl_init();
  /* sanity check */
  if (tb == NULL)
    return 0;               /* ftime() always returns 0, see manpage */

  /* Check whether we've got a pointer to the real ftime() function yet */
  if (!CHECK_MISSING_REAL(ftime)) return 0;
  RETURN_REAL_TIME_FOR_EXCLUDED_CALLER(int, (*ftime)(tb));

  DONT_FAKE_TIME(result = (*ftime)(tb));
  if (result == -1)
  {
    return result;
  }

  DONT_FAKE_TIME(result = (*real_clock_gettime)(CLOCK_REALTIME, &tp));
  if (result == -1) return -1;

  (void)fake_clock_gettime(CLOCK_REALTIME, &tp);

  tb->time = tp.tv_sec;
  tb->millitm = tp.tv_nsec / 1000000;

  return result;
}
#elif !defined(__ANDROID__)
int ftime(struct timeb *tb)
{
  struct timespec tp;
  int result;

  ftpl_init();
  if (tb == NULL)
    return 0;

  if (!CHECK_MISSING_REAL(ftime)) return 0;
  RETURN_REAL_TIME_FOR_EXCLUDED_CALLER(int, (*real_ftime)(tb));

  DONT_FAKE_TIME(result = (*real_ftime)(tb));
  if (result == -1)
  {
    return result;
  }

  DONT_FAKE_TIME(result = (*real_clock_gettime)(CLOCK_REALTIME, &tp));
  if (result == -1) return -1;

  /* pass the real current time to our faking version, overwriting it */
  (void)fake_clock_gettime(CLOCK_REALTIME, &tp);

  tb->time = tp.tv_sec;
  tb->millitm = tp.tv_nsec / 1000000;

  /* return the result to the caller */
  return result; /* will always be 0 (see manpage) */
}
#endif

#ifdef MACOS_DYLD_INTERPOSE
int macos_gettimeofday(struct timeval *tv, void *tz)
#else
#ifdef __ANDROID__
int gettimeofday(struct timeval *tv, struct timezone *tz)
#else
int gettimeofday(struct timeval *tv, void *tz)
#endif
#endif
{
  int result;

  ftpl_init();
  RETURN_REAL_TIME_FOR_EXCLUDED_CALLER(int, gettimeofday(tv, tz));
  /* sanity check */
  if (ft_is_null_pointer(tv))
  {
    return -1;
  }

  /* Check whether we've got a pointer to the real ftime() function yet */
  if (!CHECK_MISSING_REAL(gettimeofday)) return -1;

  /* initialize our result with the real current time */
#ifdef MACOS_DYLD_INTERPOSE
  DONT_FAKE_TIME(result = (*gettimeofday)(tv, tz));
#else
  DONT_FAKE_TIME(result = (*real_gettimeofday)(tv, tz));
#endif
  if (result == -1) return result; /* original function failed */

  /* pass the real current time to our faking version, overwriting it */
  result = fake_gettimeofday(tv);

  /* return the result to the caller */
  return result;
}

#ifdef MACOS_DYLD_INTERPOSE
int macos_clock_gettime(clockid_t clk_id, struct timespec *tp)
#else
int clock_gettime(clockid_t clk_id, struct timespec *tp)
#endif
{
  int result;

  ftpl_init();
  RETURN_REAL_TIME_FOR_EXCLUDED_CALLER(int, clock_gettime(clk_id, tp));
  // If ftpl_init ends up recursing, pthread_once will deadlock.
  // (Previously we attempted to detect this situation, and bomb out,
  // but the approach taken wasn't thread-safe and broke in practice.)

  /* sanity check */
  if (ft_is_null_pointer(tp))
  {
    errno = EFAULT;
    return -1;
  }

  if (!CHECK_MISSING_REAL(clock_gettime)) return -1;

  /* initialize our result with the real current time */
#ifdef MACOS_DYLD_INTERPOSE
  DONT_FAKE_TIME(result = (*clock_gettime)(clk_id, tp));
#else
  DONT_FAKE_TIME(result = (*real_clock_gettime)(clk_id, tp));
#endif
  if (result == -1) return result; /* original function failed */

  /* pass the real current time to our faking version, overwriting it */
  if (fake_monotonic_clock || (clk_id != CLOCK_MONOTONIC && clk_id != CLOCK_MONOTONIC_RAW
#ifdef CLOCK_MONOTONIC_COARSE
      && clk_id != CLOCK_MONOTONIC_COARSE
#endif
#ifdef CLOCK_BOOTTIME
      && clk_id != CLOCK_BOOTTIME
#endif
      ))
  {
    result = fake_clock_gettime(clk_id, tp);
  }

  /* return the result to the caller */
  return result;
}

#ifdef __GLIBC__
/* This is used by glibc 32-bit architectures only. */
#if (_TIME_BITS != 64)
/* glibc's 32-bit time64 ABI references these symbols with GLIBC_2.34. */
SYMVER(__clock_gettime64, __clock_gettime64@GLIBC_2.34)
int __clock_gettime64(clockid_t clk_id, struct __timespec64 *tp64)
{
  struct timespec tp;
  int result;

  RETURN_REAL_TIME_FOR_EXCLUDED_CALLER(int, __clock_gettime64(clk_id, tp64));

  if (ft_is_null_pointer(tp64))
  {
    errno = EFAULT;
    return -1;
  }

  result = clock_gettime(clk_id, &tp);
  tp64->tv_sec = tp.tv_sec;
  tp64->tv_nsec = tp.tv_nsec;
  return result;
}

/* This is used by glibc 32-bit architectures only. */
int __gettimeofday64(struct __timeval64 *tv64, void *tz)
{
  struct timeval tv;
  int result;

  RETURN_REAL_TIME_FOR_EXCLUDED_CALLER(int, __gettimeofday64(tv64, tz));

  result = gettimeofday(&tv, tz);
  tv64->tv_sec = tv.tv_sec;
  tv64->tv_usec = tv.tv_usec;
  return result;
}

/* This is used by glibc 32-bit architectures only. */
/* glibc's 32-bit time64 ABI references these symbols with GLIBC_2.34. */
SYMVER(__time64, __time64@GLIBC_2.34)
uint64_t __time64(uint64_t *write_out)
{
  struct timespec tp;
  uint64_t output;
  int error;

  RETURN_REAL_TIME_FOR_EXCLUDED_CALLER(uint64_t, __time64(write_out));

  error = clock_gettime(CLOCK_REALTIME, &tp);
  if (error == -1)
  {
    return (uint64_t)error;
  }
  output = tp.tv_sec;

  if (write_out)
  {
    *write_out = output;
  }
  return output;
}
#endif
#endif

#ifdef TIME_UTC
#ifdef MACOS_DYLD_INTERPOSE
int macos_timespec_get(struct timespec *ts, int base)
#else
int timespec_get(struct timespec *ts, int base)
#endif
{
  int result;

  ftpl_init();
  RETURN_REAL_TIME_FOR_EXCLUDED_CALLER(int, timespec_get(ts, base));
  /* sanity check */
  if (ft_is_null_pointer(ts))
  {
    return 0;
  }

  if (!CHECK_MISSING_REAL(timespec_get)) return 0;

  /* initialize our result with the real current time */
#ifdef MACOS_DYLD_INTERPOSE
  DONT_FAKE_TIME(result = (*timespec_get)(ts, base));
#else
  DONT_FAKE_TIME(result = (*real_timespec_get)(ts, base));
#endif
  if (result == 0) return result; /* original function failed */

  /* pass the real current time to our faking version, overwriting it */
  (void)fake_clock_gettime(CLOCK_REALTIME, ts);

  /* return the result to the caller */
  return result;
}
#endif

#if defined(TIME_UTC) && defined(FT_GLIBC_TIME64_COMPAT)
int __timespec_get64(struct ft_glibc_timespec64 *ts, int base)
{
  struct timespec now;

  ftpl_init();
  RETURN_REAL_TIME_FOR_EXCLUDED_CALLER(int, __timespec_get64(ts, base));
  if (base != TIME_UTC || ts == NULL || clock_gettime(CLOCK_REALTIME, &now) != 0)
    return 0;

  ts->tv_sec = now.tv_sec;
  ts->tv_nsec = now.tv_nsec;
  return TIME_UTC;
}
#endif


/*
 *      =======================================================================
 *      Parsing the user's faketime requests                          === PARSE
 *      =======================================================================
 */

static void parse_ft_xreset(struct timespec *parsed_time)
{
  if (xreset_enabled && ftpl_timecache.real.tv_nsec >= 0)
  {
    *parsed_time = ftpl_faketimecache.real;
    ftpl_starttime.real = ftpl_timecache.real;
    ftpl_starttime.mon = ftpl_timecache.mon;
    ftpl_starttime.mon_raw = ftpl_timecache.mon_raw;
#ifdef CLOCK_BOOTTIME
    ftpl_starttime.boot = ftpl_timecache.boot;
#endif
  }
}

/* Validate the entire network suffix rather than searching the whole input
 * for a modifier, which may occur in a custom date format or in junk. */
static bool network_time_suffix(const char *suffix, const char **modifier)
{
  double value;
  struct timespec increment;

  while (isspace((unsigned char)*suffix)) suffix++;
  *modifier = NULL;
  if (*suffix == '\0') return true;
  if (*suffix != 'x' && *suffix != 'i') return false;
  *modifier = suffix;
  if (!parse_finite_double(suffix + 1, &value)) return false;
  if (*suffix == 'x') return value > 0;
  return double_to_timespec(value, &increment);
}

static bool network_date_suffix(const char *suffix, struct timespec *parsed_time,
                                const char **modifier)
{
  if (*suffix == '.')
  {
    long place = SEC_TO_nSEC / 10;
    suffix++;
    if (*suffix < '0' || *suffix > '9') return false;
    while (*suffix >= '0' && *suffix <= '9')
    {
      parsed_time->tv_nsec += (*suffix++ - '0') * place;
      place /= 10;
    }
  }
  return network_time_suffix(suffix, modifier);
}

static bool network_mktime(struct tm *parsed_tm, time_t *result)
{
  struct tm original = *parsed_tm;
  int saved_errno = errno;
  bool valid;

  errno = 0;
  *result = mktime(parsed_tm);
  valid = !(*result == (time_t)-1 && errno == EOVERFLOW);
  errno = saved_errno;
  /* Do not accept calendar dates or clock times that mktime normalizes.  A
   * zero day is retained for custom formats that intentionally omit it. */
  return valid && original.tm_hour == parsed_tm->tm_hour &&
    original.tm_min == parsed_tm->tm_min && original.tm_sec == parsed_tm->tm_sec &&
    (original.tm_mday == 0 ||
    (original.tm_year == parsed_tm->tm_year &&
     original.tm_mon == parsed_tm->tm_mon &&
     original.tm_mday == parsed_tm->tm_mday));
}

static bool network_timespec_add(const struct timespec *a,
                                 const struct timespec *b,
                                 struct timespec *result)
{
  time_t seconds;
  long nanoseconds = a->tv_nsec + b->tv_nsec;
  int carry = 0;

  if (nanoseconds >= SEC_TO_nSEC)
  {
    nanoseconds -= SEC_TO_nSEC;
    carry = 1;
  }
  else if (nanoseconds < 0)
  {
    nanoseconds += SEC_TO_nSEC;
    carry = -1;
  }
  if (__builtin_add_overflow(a->tv_sec, b->tv_sec, &seconds))
  {
    time_t adjusted;
    /* A nanosecond borrow/carry can bring an intermediate sum back into
     * range, so incorporate it before retrying the seconds addition. */
    if (carry == 0 || __builtin_add_overflow(b->tv_sec, carry, &adjusted) ||
        __builtin_add_overflow(a->tv_sec, adjusted, &seconds)) return false;
  }
  else if (__builtin_add_overflow(seconds, carry, &seconds)) return false;
  result->tv_sec = seconds;
  result->tv_nsec = nanoseconds;
  return true;
}

/*
 * Publishing a new fake time setting
 *
 * A timestamp file is re-read while other threads keep reading the clock.
 * Re-reads are serialized by config_refresh_mutex: a thread that finds it
 * taken keeps using the current setting instead of waiting. Every change to
 * the setting is bracketed by a sequence counter that is odd while the change
 * is in progress, so readers can take a consistent snapshot without a lock and
 * retry if a change overlapped their copy.
 */
static pthread_mutex_t config_refresh_mutex = PTHREAD_MUTEX_INITIALIZER;
static unsigned int config_seq = 0;
static __thread int config_write_depth = 0;
/* A configuration file was read successfully; a later failed re-read keeps
 * the setting it gave instead of reverting to the default. */
static bool config_file_loaded = false;
/* That file was the one named by FAKETIME_TIMESTAMP_FILE. */
static bool config_file_custom = false;

struct ft_clock_config
{
  enum ft_mode_t mode;
  bool faked_time_set;
  bool rate_set;
  bool tick_inc_set;
  double rate;
  struct timespec faked_time;
  struct system_time_s starttime;
};

static int config_write_begin(void)
{
  int old_cancel_state = PTHREAD_CANCEL_ENABLE;

  if (config_write_depth++ == 0)
  {
    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old_cancel_state);
    __atomic_store_n(&config_seq, __atomic_load_n(&config_seq, __ATOMIC_RELAXED) + 1,
                     __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
  }
  return old_cancel_state;
}

static void config_write_end(int old_cancel_state)
{
  if (--config_write_depth == 0)
  {
    __atomic_store_n(&config_seq, __atomic_load_n(&config_seq, __ATOMIC_RELAXED) + 1,
                     __ATOMIC_RELEASE);
    pthread_setcancelstate(old_cancel_state, NULL);
  }
}

static void config_copy(struct ft_clock_config *config)
{
  config->mode = ft_mode;
  config->faked_time_set = user_faked_time_set;
  config->rate_set = user_rate_set;
  config->tick_inc_set = user_per_tick_inc_set;
  config->rate = user_rate;
  config->faked_time = user_faked_time_timespec;
  config->starttime = ftpl_starttime;
}

static void config_snapshot(struct ft_clock_config *config)
{
  unsigned int before, spins = 0;

  /* A signal handler that interrupts a change on this thread reads the
   * partly updated setting rather than waiting for itself. */
  if (config_write_depth > 0)
  {
    config_copy(config);
    return;
  }
  for (;;)
  {
    before = __atomic_load_n(&config_seq, __ATOMIC_ACQUIRE);
    if ((before & 1) == 0)
    {
      config_copy(config);
      __atomic_thread_fence(__ATOMIC_ACQUIRE);
      if (__atomic_load_n(&config_seq, __ATOMIC_RELAXED) == before) return;
    }
    if (++spins % 64 == 0) sched_yield();
  }
}

/* A child forked while another thread was changing the setting inherits a
 * held mutex and an odd counter from a thread it does not have. */
static void config_after_fork_child(void)
{
  pthread_mutex_init(&config_refresh_mutex, NULL);
  if (__atomic_load_n(&config_seq, __ATOMIC_RELAXED) & 1)
    __atomic_store_n(&config_seq, __atomic_load_n(&config_seq, __ATOMIC_RELAXED) + 1,
                     __ATOMIC_RELAXED);
  config_write_depth = 0;
}

/* In safe mode all input-dependent failures occur before any state is
 * committed. Validation also avoids resetting clocks or shared memory. */
static bool parse_ft_string_internal(const char *user_faked_time, bool safe,
                                     bool apply)
{
  struct tm user_faked_time_tm = { 0 };
  const char * tmp_time_fmt;
  char * nstime_str;
  struct timespec staged_time = user_faked_time_timespec;
  struct timespec staged_offset = user_offset;
  struct timespec staged_tick_inc = user_per_tick_inc;
  double staged_rate = user_rate;
  bool staged_time_set = user_faked_time_set;
  bool staged_rate_set = user_rate_set;
  bool staged_tick_inc_set = user_per_tick_inc_set;
  enum ft_mode_t staged_mode = ft_mode;
  struct timespec *parsed_time = safe ? &staged_time : &user_faked_time_timespec;
  struct timespec *parsed_offset = safe ? &staged_offset : &user_offset;
  struct timespec *parsed_tick_inc = safe ? &staged_tick_inc : &user_per_tick_inc;
  double *parsed_rate = &staged_rate;
  bool *parsed_time_set = safe ? &staged_time_set : &user_faked_time_set;
  bool *parsed_rate_set = &staged_rate_set;
  bool *parsed_tick_inc_set = &staged_tick_inc_set;
  enum ft_mode_t *parsed_mode = safe ? &staged_mode : &ft_mode;
  bool reset_pending = false;
  bool xreset_pending = false;
  const char *network_modifier = NULL;

  if (safe && (user_faked_time == NULL || user_faked_time[0] == '\0'))
    return false;

  if (!safe && !strncmp(user_faked_time, user_faked_time_saved, BUFFERLEN))
  {
      /* No change but eventually when using FAKETIME_FOLLOW_FILE */
      if (user_faked_time[0] != '%')
        return true;
  }

  /* check whether the user gave us an absolute time to fake */
  switch (user_faked_time[0])
  {

    default:  /* Try and interpret this as a specified time */
      if (*parsed_mode != FT_NOOP) *parsed_mode = FT_FREEZE;
      user_faked_time_tm.tm_isdst = -1;
      nstime_str = strptime(user_faked_time, user_faked_time_fmt, &user_faked_time_tm);

      if (NULL != nstime_str)
      {
        if (safe && nstime_str == user_faked_time) return false;
        if (safe)
        {
          if (!network_mktime(&user_faked_time_tm, &parsed_time->tv_sec)) return false;
        }
        else parsed_time->tv_sec = mktime(&user_faked_time_tm);
        parsed_time->tv_nsec = 0;

        if (safe)
        {
          if (!network_date_suffix(nstime_str, parsed_time, &network_modifier)) return false;
        }
        else if (nstime_str[0] == '.')
        {
          double nstime;
          if (safe && nstime_str == user_faked_time)
            return false;
          if (!parse_finite_double_prefix(--nstime_str, &nstime, NULL))
          {
            if (safe) return false;
            fprintf(stderr, "libfaketime: invalid fractional timestamp: %s\n", user_faked_time);
            exit(EXIT_FAILURE);
          }
          parsed_time->tv_nsec = (nstime - floor(nstime)) * SEC_TO_nSEC;
        }
        *parsed_time_set = true;
      }
      else
      {
        if (safe) return false;
        fprintf(stderr, "libfaketime: In parse_ft_string(), failed to parse FAKETIME timestamp.\n"
                "Please check specification %s with format %s\n", user_faked_time, user_faked_time_fmt);
        exit(EXIT_FAILURE);
      }
      goto parse_modifiers;
      break;

    case '+':
    case '-': /* User-specified offset */
      if (*parsed_mode != FT_NOOP) *parsed_mode = FT_START_AT;
      /* fractional time offsets contributed by Karl Chen in v0.8 */
      double frac_offset;
      char *offset_end;
      if (!parse_finite_double_prefix(user_faked_time, &frac_offset, &offset_end))
      {
        if (safe) return false;
        fprintf(stderr, "libfaketime: invalid time offset: %s\n", user_faked_time);
        exit(EXIT_FAILURE);
      }

      char offset_unit = '\0';
      if (*offset_end == 'm' || *offset_end == 'h' ||
          *offset_end == 'd' || *offset_end == 'y')
      {
        offset_unit = *offset_end++;
      }
      while (isspace((unsigned char)*offset_end))
      {
        offset_end++;
      }
      if (*offset_end != '\0' && *offset_end != 'x' && *offset_end != 'i')
      {
        if (safe) return false;
        fprintf(stderr, "libfaketime: invalid time offset: %s\n", user_faked_time);
        exit(EXIT_FAILURE);
      }
      if (safe && !network_time_suffix(offset_end, &network_modifier)) return false;

      /* offset is in seconds by default, but the string may contain
       * multipliers...
       */
      if ((offset_unit == 'm' && !scale_finite_double(&frac_offset, 60.0)) ||
          (offset_unit == 'h' && !scale_finite_double(&frac_offset, 60.0 * 60.0)) ||
          (offset_unit == 'd' && !scale_finite_double(&frac_offset, 60.0 * 60.0 * 24.0)) ||
          (offset_unit == 'y' && !scale_finite_double(&frac_offset, 60.0 * 60.0 * 24.0 * 365.0)))
      {
        if (safe) return false;
        fprintf(stderr, "libfaketime: time offset is out of range: %s\n", user_faked_time);
        exit(EXIT_FAILURE);
      }

      if (!double_to_timespec(frac_offset, parsed_offset))
      {
        if (safe) return false;
        fprintf(stderr, "libfaketime: time offset is out of range: %s\n", user_faked_time);
        exit(EXIT_FAILURE);
      }
      if (safe)
      {
        if (!network_timespec_add(&ftpl_starttime.real, parsed_offset, parsed_time)) return false;
      }
      else timespecadd(&ftpl_starttime.real, parsed_offset, parsed_time);
      goto parse_modifiers;
      break;

      /* Contributed by David North, TDI in version 0.7 */
    case '@': /* Specific time, but clock along relative to that starttime */
      if (*parsed_mode != FT_NOOP) *parsed_mode = FT_START_AT;
      user_faked_time_tm.tm_isdst = -1;
      nstime_str = strptime(&user_faked_time[1], user_faked_time_fmt, &user_faked_time_tm);
      if (NULL != nstime_str)
      {
        if (safe && nstime_str == &user_faked_time[1]) return false;
        if (safe)
        {
          if (!network_mktime(&user_faked_time_tm, &parsed_time->tv_sec)) return false;
        }
        else parsed_time->tv_sec = mktime(&user_faked_time_tm);
        parsed_time->tv_nsec = 0;

        if (safe)
        {
          if (!network_date_suffix(nstime_str, parsed_time, &network_modifier)) return false;
        }
        else if (nstime_str[0] == '.')
        {
          double nstime;
          if (safe && nstime_str == &user_faked_time[1])
            return false;
          if (!parse_finite_double_prefix(--nstime_str, &nstime, NULL))
          {
            if (safe) return false;
            fprintf(stderr, "libfaketime: invalid fractional timestamp: %s\n", user_faked_time);
            exit(EXIT_FAILURE);
          }
          parsed_time->tv_nsec = (nstime - floor(nstime)) * SEC_TO_nSEC;
        }
      }
      else
      {
        if (safe) return false;
        fprintf(stderr, "libfaketime: In parse_ft_string(), failed to parse FAKETIME timestamp.\n");
        exit(EXIT_FAILURE);
      }

      /* Reset starttime */
      if (NULL == getenv("FAKETIME_DONT_RESET"))
      {
        if (safe) reset_pending = true;
        else reset_time();
      }
      goto parse_modifiers;
      break;

    case '%': /* follow file timestamp as suggested by Hitoshi Harada (umitanuki) */
      if (safe && !network_time_suffix(user_faked_time + 1, &network_modifier)) return false;
      *parsed_mode = FT_START_AT;
      struct stat master_file_stats;
      int ret;
      if (NULL == getenv("FAKETIME_FOLLOW_FILE"))
      {
        if (safe) return false;
        fprintf(stderr, "libfaketime: %% operator in FAKETIME setting requires environment variable FAKETIME_FOLLOW_FILE set.\n");
        exit(1);
      }
      else
      {
        DONT_FAKE_TIME(ret = ft_real_stat(getenv("FAKETIME_FOLLOW_FILE"), &master_file_stats));
        if (ret == -1)
        {
          if (safe) return false;
          fprintf(stderr, "libfaketime: Cannot get timestamp of file %s as requested by %% operator.\n", getenv("FAKETIME_FOLLOW_FILE"));
          exit(1);
        }
        else
        {
          parsed_time->tv_sec = master_file_stats.st_mtime;
          if (NULL == getenv("FAKETIME_FOLLOW_ABSOLUTE"))
          {
            /* Normal FAKETIME_FOLLOW_FILE behavior; fake time coasts between mtime updates */
            parsed_time->tv_nsec = 0;
          }
          else
          {
            /* Set fake time to nanosecond-precision mtime */
            parsed_time->tv_nsec = stat_mtime_nsec(&master_file_stats);

            /* Freeze fake time (mtime is absolute truth in this mode) */
            if (*parsed_mode != FT_NOOP)
            {
              *parsed_mode = FT_FREEZE;
            }

            /* Bypass parse_modifiers since we have absolute time */
            *parsed_time_set = true;
          }
        }
      }
      if (NULL == getenv("FAKETIME_DONT_RESET"))
      {
        if (safe) reset_pending = true;
        else reset_time();
      }
      if (!*parsed_time_set)
      {
        goto parse_modifiers;
      }
      break;

    case 'i':
    case 'x': /* Only modifiers are passed, don't fall back to strptime */
      if (safe && !network_time_suffix(user_faked_time, &network_modifier)) return false;
parse_modifiers:
      /* Speed-up / slow-down contributed by Karl Chen in v0.8 */
      tmp_time_fmt = safe ? network_modifier : strchr(user_faked_time, 'x');
      if (tmp_time_fmt != NULL && *tmp_time_fmt == 'x')
      {
        if (!parse_finite_double(tmp_time_fmt + 1, parsed_rate) || *parsed_rate <= 0)
        {
          if (safe) return false;
          fprintf(stderr, "libfaketime: invalid clock rate in FAKETIME: %s\n", user_faked_time);
          exit(EXIT_FAILURE);
        }
        *parsed_rate_set = true;
        if (safe) xreset_pending = true;
        else parse_ft_xreset(parsed_time);
      }
      else if (NULL != (tmp_time_fmt = safe ? network_modifier : strchr(user_faked_time, 'i')))
      {
        double tick_inc;
        if (!parse_finite_double(tmp_time_fmt + 1, &tick_inc))
        {
          if (safe) return false;
          fprintf(stderr, "libfaketime: invalid tick increment in FAKETIME: %s\n", user_faked_time);
          exit(EXIT_FAILURE);
        }
        /* increment time with every time() call */
        if (!double_to_timespec(tick_inc, parsed_tick_inc))
        {
          if (safe) return false;
          fprintf(stderr, "libfaketime: tick increment is out of range: %s\n", user_faked_time);
          exit(EXIT_FAILURE);
        }
        *parsed_tick_inc_set = true;
      }
      break;
  } // end of switch

  if (safe)
  {
    if (!apply) return true;
    if (user_faked_time[0] != '%' &&
        !strncmp(user_faked_time, user_faked_time_saved, BUFFERLEN))
      return true;
    user_faked_time_timespec = staged_time;
    user_offset = staged_offset;
    user_per_tick_inc = staged_tick_inc;
    user_faked_time_set = staged_time_set;
    ft_mode = staged_mode;
    if (reset_pending) reset_time();
    if (xreset_pending) parse_ft_xreset(&user_faked_time_timespec);
  }

  user_rate = staged_rate;
  user_rate_set = staged_rate_set;
  user_per_tick_inc_set = staged_tick_inc_set;
  strncpy(user_faked_time_saved, user_faked_time, BUFFERLEN-1);
  user_faked_time_saved[BUFFERLEN-1] = 0;
#ifdef DEBUG
  fprintf(stderr, "new FAKETIME: %s\n", user_faked_time_saved);
#endif
  return true;
}

static void parse_ft_string(const char *user_faked_time)
{
  int cancel_state;

  /* An unchanged setting needs no update; skip it before readers are made
   * to retry. */
  if (user_faked_time[0] != '%' &&
      !strncmp(user_faked_time, user_faked_time_saved, BUFFERLEN))
    return;
  cancel_state = config_write_begin();
  (void)parse_ft_string_internal(user_faked_time, false, true);
  config_write_end(cancel_state);
}

/* Callers must serialize application with other parser/clock state accesses. */
static bool __attribute__((unused)) validate_network_time_string(const char *input)
{
  return parse_ft_string_internal(input, true, false);
}

static bool __attribute__((unused)) parse_network_ft_string(const char *input)
{
  int cancel_state = config_write_begin();
  bool applied = parse_ft_string_internal(input, true, true);

  config_write_end(cancel_state);
  return applied;
}


/*
 *      =======================================================================
 *      Initialization                                                 === INIT
 *      =======================================================================
 */

static void ftpl_really_init(void)
{
  char *tmp_env;
  bool dont_fake_final;

  /* moved up here from below the dlsym calls #130 */
  dont_fake_thread = true; // Do not fake times during initialization
  dont_fake_final = false;
  pthread_atfork(NULL, NULL, config_after_fork_child);

#ifdef __APPLE__
  const char *progname = getprogname();
#elif defined(__ANDROID__)
  const char *progname = getprogname();
#else
  const char *progname = __progname;
#endif

  char *ignore_list = getenv("FAKETIME_IGNORE_SYMBOLS");
  bool should_debug_dlsym = getenv("FAKETIME_DEBUG_DLSYM");
#define dlsym(handle, symbol) ft_dlvsym(handle, symbol, NULL, symbol, ignore_list, should_debug_dlsym)
#define dlvsym(handle, symbol, version) ft_dlvsym(handle, symbol, version, symbol "@" version, ignore_list, should_debug_dlsym)

#ifndef __APPLE__
  /* Failed optional lookups can allocate in the loader. Have the real
   * clock ready first in case the allocator calls clock_gettime (#577). */
#ifdef FT_GLIBC_TIME64_NATIVE
  real_clock_gettime = dlsym(RTLD_NEXT, "__clock_gettime64");
#else
  real_clock_gettime = dlsym(RTLD_NEXT, "__clock_gettime");
  if (real_clock_gettime == NULL)
  {
    real_clock_gettime = dlsym(RTLD_NEXT, "clock_gettime");
  }
#endif
#endif

  /* Look up all real_* functions. NULL will mark missing ones. */
#ifndef MACOS_DYLD_INTERPOSE
  real_stat =               dlsym(RTLD_NEXT, "stat");
  real_lstat =              dlsym(RTLD_NEXT, "lstat");
  real_fstat =              dlsym(RTLD_NEXT, "fstat");
#endif
#if defined(FAKE_STAT) && !defined(MACOS_DYLD_INTERPOSE)
  real_nftw =               dlsym(RTLD_NEXT, "nftw");
#endif
#ifndef __ANDROID__
  real_xstat =              dlsym(RTLD_NEXT, "__xstat");
  real_fxstat =             dlsym(RTLD_NEXT, "__fxstat");
  real_fxstatat =           dlsym(RTLD_NEXT, "__fxstatat");
  real_lxstat =             dlsym(RTLD_NEXT, "__lxstat");
#endif
#if !defined(__APPLE__) || !__DARWIN_ONLY_64_BIT_INO_T
#ifndef __ANDROID__
  real_stat64 =             dlsym(RTLD_NEXT, "stat64");
  real_lstat64 =            dlsym(RTLD_NEXT, "lstat64");
  real_fstat64 =            dlsym(RTLD_NEXT, "fstat64");
  real_fstatat =            dlsym(RTLD_NEXT, "fstatat");
  real_fstatat64 =          dlsym(RTLD_NEXT, "fstatat64");
  real_xstat64 =            dlsym(RTLD_NEXT,"__xstat64");
  real_fxstat64 =           dlsym(RTLD_NEXT, "__fxstat64");
  real_fxstatat64 =         dlsym(RTLD_NEXT, "__fxstatat64");
  real_lxstat64 =           dlsym(RTLD_NEXT, "__lxstat64");
#endif
#endif
#ifdef STATX_TYPE
  real_statx =              dlsym(RTLD_NEXT, "statx");
#endif
  real_time =               dlsym(RTLD_NEXT, "time");
#ifndef __ANDROID__
  real_ftime =              dlsym(RTLD_NEXT, "ftime");
#endif
#ifdef TIME_UTC
#ifdef FT_GLIBC_TIME64_NATIVE
  real_timespec_get =       dlsym(RTLD_NEXT, "__timespec_get64");
#else
  real_timespec_get =       dlsym(RTLD_NEXT, "timespec_get");
#endif
#endif
#ifdef FAKE_FILE_TIMESTAMPS
  real_utimes  =            dlsym(RTLD_NEXT, "utimes");
  real_utime   =            dlsym(RTLD_NEXT, "utime");
  real_utimensat =          dlsym(RTLD_NEXT, "utimensat");
  real_futimens =           dlsym(RTLD_NEXT, "futimens");
#endif
#if defined(__alpha__) && defined(__GLIBC__)
  real_gettimeofday =       dlvsym(RTLD_NEXT, "gettimeofday", "GLIBC_2.1");
#else
  real_gettimeofday =       dlsym(RTLD_NEXT, "gettimeofday");
#endif
#ifdef FAKE_SLEEP
  real_nanosleep =          dlsym(RTLD_NEXT, "nanosleep");
#ifndef __APPLE__
  real_clock_nanosleep =    dlsym(RTLD_NEXT, "clock_nanosleep");
#endif
  real_usleep =             dlsym(RTLD_NEXT, "usleep");
  real_sleep =              dlsym(RTLD_NEXT, "sleep");
  real_alarm =              dlsym(RTLD_NEXT, "alarm");
  real_poll =               dlsym(RTLD_NEXT, "poll");
  real_ppoll =              dlsym(RTLD_NEXT, "ppoll");
#ifdef __linux__
  real_epoll_wait =         dlsym(RTLD_NEXT, "epoll_wait");
  real_epoll_pwait =        dlsym(RTLD_NEXT, "epoll_pwait");
#endif
  real_select =             dlsym(RTLD_NEXT, "select");
#ifdef __linux__
  real_pselect =            dlsym(RTLD_NEXT, "pselect");
#endif
  real_sem_timedwait =      dlsym(RTLD_NEXT, "sem_timedwait");
#ifndef __ANDROID__
  real_sem_clockwait =      dlsym(RTLD_NEXT, "sem_clockwait");
#endif
#endif
#ifdef FAKE_INTERNAL_CALLS
#ifndef __ANDROID__
  real___ftime =              dlsym(RTLD_NEXT, "__ftime");
#endif
#  if defined(__alpha__) && defined(__GLIBC__)
  real___gettimeofday =       dlvsym(RTLD_NEXT, "__gettimeofday", "GLIBC_2.1");
#  else
  real___gettimeofday =       dlsym(RTLD_NEXT, "__gettimeofday");
#  endif
  real___clock_gettime  =     dlsym(RTLD_NEXT, "__clock_gettime");
#endif

#ifdef FAKE_RANDOM
  real_getrandom = dlsym(RTLD_NEXT, "getrandom");
  real_getentropy = dlsym(RTLD_NEXT, "getentropy");
#endif

#ifdef FAKE_PID
  real_getpid = dlsym(RTLD_NEXT, "getpid");
#endif

#ifdef INTERCEPT_SYSCALL
  real_syscall = dlsym(RTLD_NEXT, "syscall");
#endif

#ifdef FAKE_PTHREAD

#ifdef __GLIBC__
  real_pthread_cond_timedwait_225 = dlvsym(RTLD_NEXT, "pthread_cond_timedwait", "GLIBC_2.2.5");

  real_pthread_cond_timedwait_232 = dlvsym(RTLD_NEXT, "pthread_cond_timedwait", "GLIBC_2.3.2");
  real_pthread_cond_init_232 = dlvsym(RTLD_NEXT, "pthread_cond_init", "GLIBC_2.3.2");
  real_pthread_cond_destroy_232 = dlvsym(RTLD_NEXT, "pthread_cond_destroy", "GLIBC_2.3.2");
#endif

  if (NULL == real_pthread_cond_timedwait_232)
  {
    real_pthread_cond_timedwait_232 =  dlsym(RTLD_NEXT, "pthread_cond_timedwait");
  }
  if (NULL == real_pthread_cond_init_232)
  {
    real_pthread_cond_init_232 =  dlsym(RTLD_NEXT, "pthread_cond_init");
  }
  if (NULL == real_pthread_cond_destroy_232)
  {
    real_pthread_cond_destroy_232 =  dlsym(RTLD_NEXT, "pthread_cond_destroy");
  }
#ifdef FAKE_C11_THREADS
#ifdef FT_GLIBC_TIME64_NATIVE
  real_cnd_timedwait = dlsym(RTLD_NEXT, "__cnd_timedwait64");
#else
  real_cnd_timedwait = dlsym(RTLD_NEXT, "cnd_timedwait");
#ifdef FT_GLIBC_TIME64_COMPAT
  real_cnd_timedwait64 = dlsym(RTLD_NEXT, "__cnd_timedwait64");
#endif
#endif
#endif

  if (pthread_rwlock_init(&monotonic_conds_lock,NULL) != 0) {
    fprintf(stderr,"monotonic_conds_lock init failed\n");
    exit(-1);
  }
#endif
#ifdef __APPLE__
  real_clock_get_time =     dlsym(RTLD_NEXT, "clock_get_time");
  real_clock_gettime  =     apple_clock_gettime;
#else
#ifdef __GLIBC__
  real_clock_gettime64 =    dlsym(RTLD_NEXT, "clock_gettime64");
  if (NULL == real_clock_gettime64)
  {
    real_clock_gettime64 =  dlsym(RTLD_NEXT, "__clock_gettime64");
  }
#endif
#ifdef FAKE_TIMERS
#if defined(__sun)
    real_timer_gettime_233 =  dlsym(RTLD_NEXT, "timer_gettime");
    real_timer_settime_233 =  dlsym(RTLD_NEXT, "timer_settime");
#else
#ifndef __ANDROID__
#ifdef __GLIBC__
  real_timer_settime_22 =   dlvsym(RTLD_NEXT, "timer_settime","GLIBC_2.2");
  real_timer_settime_233 =  dlvsym(RTLD_NEXT, "timer_settime","GLIBC_2.3.3");
#endif
  if (NULL == real_timer_settime_233)
  {
    real_timer_settime_233 =  dlsym(RTLD_NEXT, "timer_settime");
  }
#ifdef __GLIBC__
  real_timer_gettime_22 =   dlvsym(RTLD_NEXT, "timer_gettime","GLIBC_2.2");
  real_timer_gettime_233 =  dlvsym(RTLD_NEXT, "timer_gettime","GLIBC_2.3.3");
#endif
  if (NULL == real_timer_gettime_233)
  {
    real_timer_gettime_233 =  dlsym(RTLD_NEXT, "timer_gettime");
  }
#else
  real_timer_settime_233 =  dlsym(RTLD_NEXT, "timer_settime");
  real_timer_gettime_233 =  dlsym(RTLD_NEXT, "timer_gettime");
#endif
#endif
#ifdef __linux__
  real_timerfd_create = dlsym(RTLD_NEXT, "timerfd_create");
  real_timerfd_gettime =  dlsym(RTLD_NEXT, "timerfd_gettime");
  real_timerfd_settime =  dlsym(RTLD_NEXT, "timerfd_settime");
#endif
#endif
#endif

#ifdef MACOS_DYLD_INTERPOSE
  do_macos_dyld_interpose();
#endif

#if FT_SEMAPHORE_BACKEND == FT_FLOCK
  /* ft_sem must inspect its flock descriptor without re-entering fstat()
   * while shared-memory initialization is still in progress. */
  ft_sem_set_fstat(ft_real_fstat);
#endif

#undef dlsym
#undef dlvsym

#ifdef FAKE_STATELESS
  if (0) ft_shm_init();
#else
  tmp_env = getenv("FAKETIME_DISABLE_SHM");
  if (!tmp_env || tmp_env[0] == '0') {
    ft_shm_init();
  }
#endif
#ifdef FAKE_STAT
  if (getenv("NO_FAKE_STAT")!=NULL)
  {
    fake_stat_disabled = 1;  //Note that this is NOT re-checked
  }
#endif
#if defined FAKE_FILE_TIMESTAMPS
#ifdef FAKE_UTIME
  // fake_utime_disabled is 0 by default
  if ((tmp_env = getenv("FAKE_UTIME")) != NULL) //Note that this is NOT re-checked
  {
    if (!*tmp_env || *tmp_env == 'y' || *tmp_env == 'Y' || *tmp_env == 't' || *tmp_env == 'T')
    { /* an empty string or a yes/true value turns off disabling */
      fake_utime_disabled = 0;
    }
    else
    { /* Any other non-number disables the utime functions, but we also support FAKE_UTIME=1 to enable */
      fake_utime_disabled = !parse_long_setting("FAKE_UTIME", tmp_env);
    }
  }
#else
  // compiled without FAKE_UTIME support, so don't allow it to be controlled by the env var
  fake_utime_disabled = 1;
#endif
#endif

  if ((tmp_env = getenv("FAKETIME_CACHE_DURATION")) != NULL)
  {
    long value = parse_long_setting("FAKETIME_CACHE_DURATION", tmp_env);
    if (value < INT_MIN || value > INT_MAX)
    {
      fprintf(stderr, "libfaketime: FAKETIME_CACHE_DURATION is out of range: %s\n", tmp_env);
      exit(EXIT_FAILURE);
    }
    cache_duration = (int)value;
  }
  if ((tmp_env = getenv("FAKETIME_NO_CACHE")) != NULL)
  {
    if (0 == strcmp(tmp_env, "1"))
    {
      cache_enabled = 0;
    }
  }
  xreset_enabled = (getenv("FAKETIME_XRESET") != NULL);
  get_fake_monotonic_setting(&fake_monotonic_clock);
  /* Check whether we actually should be faking the returned timestamp. */

  /* We can prevent faking time for specified commands */
  if ((tmp_env = getenv("FAKETIME_SKIP_CMDS")) != NULL)
  {
    char *skip_cmd, *saveptr, *tmpvar;
    /* Don't mess with the env variable directly. */
    tmpvar = strdup(tmp_env);
    if (tmpvar != NULL)
    {
      skip_cmd = strtok_r(tmpvar, ",", &saveptr);
      while (skip_cmd != NULL)
      {
        if (0 == strcmp(progname, skip_cmd))
        {
          ft_mode = FT_NOOP;
          command_excluded = true;
          dont_fake_final = true;
          break;
        }
        skip_cmd = strtok_r(NULL, ",", &saveptr);
      }
      free(tmpvar);
      tmpvar = NULL;
    }
    else
    {
      fprintf(stderr, "Error: Could not copy the environment variable value.\n");
      exit(EXIT_FAILURE);
    }
  }

  /* We can limit faking time to specified commands */
  if ((tmp_env = getenv("FAKETIME_ONLY_CMDS")) != NULL)
  {
    char *only_cmd, *saveptr, *tmpvar;
    bool cmd_matched = false;

    if (getenv("FAKETIME_SKIP_CMDS") != NULL)
    {
      fprintf(stderr, "Error: Both FAKETIME_SKIP_CMDS and FAKETIME_ONLY_CMDS can't be set.\n");
      exit(EXIT_FAILURE);
    }

    /* Don't mess with the env variable directly. */
    tmpvar = strdup(tmp_env);
    if (tmpvar != NULL) {
      only_cmd = strtok_r(tmpvar, ",", &saveptr);
      while (only_cmd != NULL)
      {
        if (0 == strcmp(progname, only_cmd))
        {
          cmd_matched = true;
          break;
        }
        only_cmd = strtok_r(NULL, ",", &saveptr);
      }

      if (!cmd_matched)
      {
        ft_mode = FT_NOOP;
        command_excluded = true;
        dont_fake_final = true;
      }
      free(tmpvar);
    } else {
      fprintf(stderr, "Error: Could not copy the environment variable value.\n");
      exit(EXIT_FAILURE);
    }
  }

  /* Callers inside these shared objects get the real time */
  if ((tmp_env = getenv("FAKETIME_EXCLUDE_LIBS")) != NULL && !command_excluded)
  {
    exclude_libs_debug = (getenv("FAKETIME_DEBUG") != NULL);
    parse_exclude_libs(tmp_env);
  }

  if ((tmp_env = getenv("FAKETIME_START_AFTER_SECONDS")) != NULL)
  {
    ft_start_after_secs = parse_long_setting("FAKETIME_START_AFTER_SECONDS", tmp_env);
    limited_faking = true;
  }
  if ((tmp_env = getenv("FAKETIME_STOP_AFTER_SECONDS")) != NULL)
  {
    ft_stop_after_secs = parse_long_setting("FAKETIME_STOP_AFTER_SECONDS", tmp_env);
    limited_faking = true;
  }
  if ((tmp_env = getenv("FAKETIME_START_AFTER_NUMCALLS")) != NULL)
  {
    ft_start_after_ncalls = parse_long_setting("FAKETIME_START_AFTER_NUMCALLS", tmp_env);
    limited_faking = true;
  }
  if ((tmp_env = getenv("FAKETIME_STOP_AFTER_NUMCALLS")) != NULL)
  {
    ft_stop_after_ncalls = parse_long_setting("FAKETIME_STOP_AFTER_NUMCALLS", tmp_env);
    limited_faking = true;
  }

  /* check whether we should spawn an external command */
  if ((tmp_env = getenv("FAKETIME_SPAWN_TARGET")) != NULL)
  {
    if (getenv("FAKETIME_SPAWN_EXEC") != NULL)
    {
      fprintf(stderr, "libfaketime: FAKETIME_SPAWN_TARGET and FAKETIME_SPAWN_EXEC are mutually exclusive\n");
      exit(EXIT_FAILURE);
    }
    spawnsupport = true;
    (void) strncpy(ft_spawn_target, tmp_env, sizeof(ft_spawn_target) - 1);
    ft_spawn_target[sizeof(ft_spawn_target) - 1] = 0;
  }
  if ((tmp_env = getenv("FAKETIME_SPAWN_EXEC")) != NULL)
  {
    char arg_name[32];
    bool missing_argument = false;
    unsigned int arg_index;

    if (getenv("FAKETIME_SPAWN_TARGET") != NULL || tmp_env[0] == '\0' ||
        strlen(tmp_env) >= sizeof(ft_spawn_exec))
    {
      fprintf(stderr, "libfaketime: invalid FAKETIME_SPAWN_EXEC configuration\n");
      exit(EXIT_FAILURE);
    }
    (void) strncpy(ft_spawn_exec, tmp_env, sizeof(ft_spawn_exec) - 1);
    ft_spawn_exec[sizeof(ft_spawn_exec) - 1] = '\0';
    ft_spawn_argv[0] = ft_spawn_exec;
    for (arg_index = 1; arg_index <= FT_SPAWN_MAX_ARGS; arg_index++)
    {
      const char *argument;
      (void) snprintf(arg_name, sizeof(arg_name), "FAKETIME_SPAWN_ARG_%u", arg_index);
      argument = getenv(arg_name);
      if (argument == NULL)
      {
        missing_argument = true;
        continue;
      }
      if (missing_argument || strlen(argument) >= sizeof(ft_spawn_args[0]))
      {
        fprintf(stderr, "libfaketime: invalid FAKETIME_SPAWN_ARG configuration\n");
        exit(EXIT_FAILURE);
      }
      (void) strncpy(ft_spawn_args[arg_index - 1], argument,
                     sizeof(ft_spawn_args[0]) - 1);
      ft_spawn_args[arg_index - 1][sizeof(ft_spawn_args[0]) - 1] = '\0';
      ft_spawn_argv[arg_index] = ft_spawn_args[arg_index - 1];
    }
    ft_spawn_argv[arg_index] = NULL;
    spawn_exec_support = true;
    spawnsupport = true;
  }
  if (spawnsupport)
  {
    parse_spawn_limits();
  }

  if ((tmp_env = getenv("FAKETIME_SAVE_FILE")) != NULL)
  {
    if (-1 == (outfile = open(tmp_env, O_RDWR | O_APPEND | O_CLOEXEC | O_CREAT,
                              S_IWUSR | S_IRUSR)))
    {
      perror("libfaketime: In ftpl_init(), opening file for saving timestamps failed");
      exit(EXIT_FAILURE);
    }
  }

  /* load file only if reading timestamps from it is not finished yet */
  if ((tmp_env = getenv("FAKETIME_LOAD_FILE")) != NULL)
  {
    int infile = -1;
    struct stat sb;
    if (-1 == (infile = open(tmp_env, O_RDONLY|O_CLOEXEC)))
    {
      perror("libfaketime: In ftpl_init(), opening file for loading timestamps failed");
      exit(EXIT_FAILURE);
    }

    if (ft_real_fstat(infile, &sb) == -1)
    {
      perror("libfaketime: In ftpl_init(), inspecting timestamp file failed");
      close(infile);
      exit(EXIT_FAILURE);
    }
    if (sb.st_size < 0 || (uintmax_t)sb.st_size > SIZE_MAX ||
        sizeof(stss[0]) > (infile_size = (size_t)sb.st_size))
    {
      printf("There are no timestamps in the provided file to load timestamps from");
      close(infile);
      exit(EXIT_FAILURE);
    }

    if ((infile_size % sizeof(stss[0])) != 0)
    {
      printf("File size is not multiple of timestamp size. It is probably damaged.");
      close(infile);
      exit(EXIT_FAILURE);
    }

    stss = mmap(NULL, infile_size, PROT_READ, MAP_SHARED, infile, 0);
    if (stss == MAP_FAILED)
    {
      perror("libfaketime: In ftpl_init(), mapping file for loading timestamps failed");
      close(infile);
      exit(EXIT_FAILURE);
    }

    for (size_t i = 0; i < infile_size / sizeof(stss[0]); i++)
    {
      if (!saved_timestamp_valid(&stss[i]))
      {
        fprintf(stderr, "libfaketime: invalid nanoseconds in timestamp load file\n");
        munmap(stss, infile_size);
        close(infile);
        exit(EXIT_FAILURE);
      }
    }

    close(infile);
    infile_set = true;
  }

  tmp_env = getenv("FAKETIME_FMT");
  if (tmp_env == NULL)
  {
    strcpy(user_faked_time_fmt, "%Y-%m-%d %T");
  }
  else
  {
    size_t format_length = strlen(tmp_env);
    if (format_length >= sizeof(user_faked_time_fmt))
    {
      fprintf(stderr, "libfaketime: FAKETIME_FMT is too long\n");
      exit(EXIT_FAILURE);
    }
    memcpy(user_faked_time_fmt, tmp_env, format_length + 1);
  }

  if (shared_sem_initialized)
  {
    if (ft_sem_lock(&shared_sem) == -1)
    {
      perror("libfaketime: In ftpl_init(), ft_sem_lock failed");
      exit(1);
    }
    if (ft_shared->start_time_real.nsec == -1)
    {
      /* set up global start time */
      system_time_from_system(&ftpl_starttime);
      system_time_to_shared(&ftpl_starttime, ft_shared);
    }
    else
    {
      /** get preset start time */
      shared_to_system_time(ft_shared, &ftpl_starttime);
    }
    if (ft_sem_unlock(&shared_sem) == -1)
    {
      perror("libfaketime: In ftpl_init(), ft_sem_unlock failed");
      exit(1);
    }
  }
  else
  {
    system_time_from_system(&ftpl_starttime);
  }
  /* fake time supplied as environment variable? */
  if (NULL != (tmp_env = getenv("FAKETIME")))
  {
    parse_config_file = false;
    parse_ft_string(tmp_env);
  }
  else
  {
    read_config_file();
  }

  if (getenv("FAKETIME_SERVER_PORT") != NULL)
  {
    if (ft_remote_init())
      ft_remote_enabled = true;
    else
      perror("libfaketime: cannot start remote time server");
  }
  dont_fake_thread = dont_fake_final;
}

static void init_initialized_once_mutex (void)
{
  ft_initialize_errorcheck_mutex(&initialized_once_mutex);
}

inline static void ftpl_init(void) {
  static enum ft_init_state state = FT_INIT_UNINITIALIZED;
  ft_init_once_generic(&state, &initialized_once_control, &initialized_once_mutex, &init_initialized_once_mutex, &ftpl_really_init);
}

static void *ft_dlvsym(void *handle, const char *symbol, const char *version,
    const char *full_name, char *ignore_list, bool should_debug_dlsym)
{
  // dlsym or dlvsym with a non-resolving symbol results in a malloc call,
  // which can trigger infinite recursion or deadlock, as seen in
  // https://github.com/wolfcw/libfaketime/issues/130
  // As a work-around, enable users to identify the list of calls,
  // FAKETIME_DEBUG_DLSYM=1 faketime ...
  // and then repeat the faketime call again to skip dlsym/dlvsym calls
  // for these symbols, for example:
  // FAKETIME_IGNORE_SYMBOLS=__ftime,timer_settime@GLIBC_2.2,timer_gettime@GLIBC_2.2 faketime ...
  if (ignore_list && str_array_contains(ignore_list, full_name)) {
    return NULL;
  }
  void *addr = NULL;
#ifdef __GLIBC__
  if (version) {
    addr = dlvsym(handle, symbol, version);
  } else {
    addr = dlsym(handle, symbol);
  }
#else
  // dlvsym does not exists, version is always NULL at compile time.
  addr = dlsym(handle, symbol);
  if (version != NULL) fprintf(stderr, "ft_dlvsym(): version is not NULL\n");
#endif
  if (!addr && should_debug_dlsym) {
    fprintf(stderr, "[FAKETIME_DEBUG_DLSYM] Cannot find symbol: %s\n", full_name);
  }
  return addr;
}


/*
 *      =======================================================================
 *      Helper functions                                             === HELPER
 *      =======================================================================
 */

static void prepare_config_contents(char *contents)
{
  char *read_position = contents;
  char *write_position = contents;

  while (*read_position != '\0') {
    char *line_end = read_position;
    char *first_content;

    while (*line_end != '\0' && *line_end != '\r' && *line_end != '\n') {
      line_end++;
    }
    first_content = read_position;
    while (first_content < line_end &&
           (*first_content == ' ' || *first_content == '\t')) {
      first_content++;
    }
    if (first_content == line_end ||
        (*first_content != '#' && *first_content != ';')) {
      while (read_position < line_end) {
        *write_position++ = *read_position++;
      }
    }
    read_position = line_end;
    while (*read_position == '\r' || *read_position == '\n') {
      read_position++;
    }
  }
  *write_position = '\0';
}

static long stat_mtime_nsec(const struct stat *st)
{
#ifdef __APPLE__
  return st->st_mtimespec.tv_nsec;
#else
  return st->st_mtim.tv_nsec;
#endif
}

static bool str_array_contains(const char *haystack, const char *needle)
{
  size_t needle_len = strlen(needle);
  const char *pos = strstr(haystack, needle);
  while (pos) {
    if (pos == haystack || *(pos - 1) == ',') {
      char nextc = *(pos + needle_len);
      if (nextc == '\0' || nextc == ',') {
        // Found needle in comma-separated haystack.
        return true;
      }
    }
    pos = strstr(pos + 1, needle);
  }
  return false;
}


/*
 *      =======================================================================
 *      Implementation of faked functions                        === FAKE(FAKE)
 *      =======================================================================
 */

#ifdef PTHREAD_SINGLETHREADED_TIME
/*
 * To avoid a deadlock if a faketime function is interrupted by a signal while
 * holding the lock, we block all signals while the mutex is locked.
 * The original_mask field is used to restore the previous set of signals
 * after the lock has been released.
 * (Prompted by issues with parallel garbage collection in D 2.090. D uses signals
 * to freeze all but one thread. The frozen threads may be in faketime operations.)
 */
struct LockedState {
  pthread_mutex_t *mutex;
  sigset_t original_mask;
};

static void pthread_cleanup_mutex_lock(void *data)
{
  struct LockedState *state = data;
  pthread_mutex_unlock(state->mutex);
  pthread_sigmask(SIG_SETMASK, &state->original_mask, NULL);
}
#endif

static int read_config_file(void)
{
  char user_faked_time[BUFFERLEN];
  /* Locals: several threads may re-read the file at the same time. */
  char custom_filename[BUFSIZ];
  char filename[BUFSIZ];
  const char *custom_env;
  const char *home_env;
  int path_length;
  int faketimerc;
  bool custom_opened;
  /* check whether there's a .faketimerc in the user's home directory, or
   * a system-wide /etc/faketimerc present.
   * The /etc/faketimerc handling has been contributed by David Burley,
   * Jacob Moorman, and Wayne Davison of SourceForge, Inc. in version 0.6 */
  custom_filename[0] = '\0';
  filename[0] = '\0';
  custom_env = getenv("FAKETIME_TIMESTAMP_FILE");
  if (custom_env != NULL && custom_env[0] != '\0')
  {
    path_length = snprintf(custom_filename, BUFSIZ, "%s", custom_env);
    if (path_length < 0 || (size_t)path_length >= sizeof(custom_filename))
    {
      custom_filename[0] = '\0';
    }
  }
  else if (config_file_custom)
  {
    /* The variable was unset, so the setting its file gave no longer applies. */
    config_file_loaded = false;
    config_file_custom = false;
  }
  home_env = getenv("HOME");
  if (home_env != NULL && home_env[0] != '\0')
  {
    path_length = snprintf(filename, BUFSIZ, "%s/.faketimerc", home_env);
    if (path_length < 0 || (size_t)path_length >= sizeof(filename))
    {
      filename[0] = '\0';
    }
  }

  faketimerc = -1;
  if (custom_filename[0] != '\0')
  {
    faketimerc = open(custom_filename, O_RDONLY | O_CLOEXEC);
  }
  custom_opened = (faketimerc != -1);
  if (faketimerc == -1 && filename[0] != '\0')
  {
    faketimerc = open(filename, O_RDONLY | O_CLOEXEC);
  }
  if (faketimerc == -1)
  {
    faketimerc = open("/etc/faketimerc", O_RDONLY | O_CLOEXEC);
  }
  if (faketimerc != -1)
  {
    ssize_t bytes;
    ssize_t length = 0;
    while (length < (ssize_t)(sizeof(user_faked_time) - 1) &&
           (bytes = read(faketimerc, user_faked_time + length,
                         sizeof(user_faked_time) - 1 - (size_t)length)) > 0) {
      length += bytes;
    }
    if (length == (ssize_t)(sizeof(user_faked_time) - 1) && bytes == 0) {
      char extra;
      bytes = read(faketimerc, &extra, sizeof(extra));
    }
    if (close(faketimerc) == -1)
    {
      perror("libfaketime: closing timestamp configuration file failed");
      return -1;
    }
    if (bytes > 0) {
      fprintf(stderr, "libfaketime: timestamp configuration file is too long\n");
      return -1;
    }
    if (bytes < 0) {
      perror("libfaketime: reading timestamp configuration file failed");
      return -1;
    }
    if (memchr(user_faked_time, '\0', (size_t)length) != NULL) {
      fprintf(stderr, "libfaketime: timestamp configuration file contains a NUL byte\n");
      return -1;
    }
    user_faked_time[length] = 0;

    prepare_config_contents(user_faked_time);
    /* A file caught while it is being rewritten in place can be empty. Keep
     * the setting already read from it rather than failing to parse "". If no
     * file's setting applies, let the caller use FAKETIME or the default. */
    if (user_faked_time[0] == '\0' && user_faked_time_saved[0] != '\0')
    {
      return config_file_loaded ? -1 : 0;
    }
    parse_ft_string(user_faked_time);
    config_file_custom = custom_opened;
    config_file_loaded = true;
    return 1;
  }
  return 0;
}

static int fake_clock_gettime_impl(clockid_t clk_id, struct timespec *tp);

int fake_clock_gettime(clockid_t clk_id, struct timespec *tp)
{
  char command[BUFFERLEN];
  int result;
  size_t handled;
  int old_cancel_state;
  sigset_t all_signals, old_signals;

  if (tp == NULL) return -1;
  if (!ft_remote_enabled || dont_fake || ft_remote_in_clock)
    return fake_clock_gettime_impl(clk_id, tp);

  sigfillset(&all_signals);
  pthread_sigmask(SIG_SETMASK, &all_signals, &old_signals);
  pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old_cancel_state);
  ft_remote_in_clock = true;
  pthread_mutex_lock(&ft_remote_clock_mutex);
    for (handled = 0; handled < FT_REMOTE_QUEUE_SIZE &&
      ft_remote_get(command, sizeof(command), NULL); handled++)
  {
    bool valid = false;
    if (!parse_config_file) continue;
    if (!strcmp(command, "STOP_FAKING"))
    {
      if (!ft_remote_stopped)
      {
        ft_remote_saved_rate_set = user_rate_set;
        ft_remote_saved_tick_set = user_per_tick_inc_set;
        user_rate_set = false;
        user_per_tick_inc_set = false;
      }
      ft_remote_active = true;
      ft_remote_stopped = true;
      continue;
    }
    DONT_FAKE_TIME(valid = validate_network_time_string(command));
    if (!valid) continue;
    if (ft_remote_active && !ft_remote_stopped &&
      !strcmp(command, ft_remote_last_command)) continue;
    if (ft_remote_stopped)
    {
      user_rate_set = ft_remote_saved_rate_set;
      user_per_tick_inc_set = ft_remote_saved_tick_set;
      user_faked_time_saved[0] = '\0';
    }
    DONT_FAKE_TIME(valid = parse_network_ft_string(command));
    if (valid)
    {
      ft_remote_stopped = false;
      ft_remote_active = true;
      memcpy(ft_remote_last_command, command, strlen(command) + 1);
    }
    else if (ft_remote_stopped)
    {
      user_rate_set = false;
      user_per_tick_inc_set = false;
    }
  }
  result = ft_remote_stopped && parse_config_file ? 0 :
           fake_clock_gettime_impl(clk_id, tp);
  pthread_mutex_unlock(&ft_remote_clock_mutex);
  ft_remote_in_clock = false;
  pthread_setcancelstate(old_cancel_state, NULL);
  pthread_sigmask(SIG_SETMASK, &old_signals, NULL);
  return result;
}

static int fake_clock_gettime_impl(clockid_t clk_id, struct timespec *tp)
{
  /* variables used for caching, introduced in version 0.6 */
  static time_t last_data_fetch = 0;  /* not fetched previously at first call */

  /* Karl Chan's v0.8 sanity check moved here for 0.9.9 */
  if (tp == NULL) return -1;

  /* create a copy of the timespec containing the real system time for clk_id */
  struct timespec tp_save;
  tp_save.tv_sec = tp->tv_sec;
  tp_save.tv_nsec = tp->tv_nsec;

  if (dont_fake) return 0;
  /* Per process timers are only sped up or slowed down */
  if ((clk_id == CLOCK_PROCESS_CPUTIME_ID ) || (clk_id == CLOCK_THREAD_CPUTIME_ID))
  {
    if (user_rate_set)
    {
      timespecmul(tp, user_rate, tp);
    }
    return 0;
  }

  // {ret = value; goto abort;} to call matching pthread_cleanup_pop and return value
  volatile int ret = INT_MAX;

#ifndef PTHREAD_SINGLETHREADED_TIME
  bool xreset_locked = false;
  if (xreset_enabled)
  {
    pthread_mutex_lock(&xreset_mutex);
    xreset_locked = true;
  }
#endif

#ifdef PTHREAD_SINGLETHREADED_TIME
  static pthread_mutex_t time_mutex = PTHREAD_MUTEX_INITIALIZER;

  // block all signals while locked. prevents deadlocks if signal interrupts in in mid-operation.
  sigset_t all_signals, original_mask;
  sigfillset(&all_signals);
  pthread_sigmask(SIG_SETMASK, &all_signals, &original_mask);
  pthread_mutex_lock(&time_mutex);

  struct LockedState state = { .mutex = &time_mutex, .original_mask = original_mask };
  pthread_cleanup_push(pthread_cleanup_mutex_lock, &state);
#endif

  if ((limited_faking &&
     ((ft_start_after_ncalls != -1) || (ft_stop_after_ncalls != -1))) ||
     (spawnsupport && ft_spawn_ncalls))
  {
    if (callcounter < LONG_MAX) callcounter++;
  }

  if (limited_faking || spawnsupport)
  {
    struct timespec tmp_ts;
    /* For debugging, output #seconds and #calls */
    switch (clk_id)
    {
      case CLOCK_REALTIME:
#ifdef CLOCK_REALTIME_COARSE
      case CLOCK_REALTIME_COARSE:
#endif
        timespecsub(tp, &ftpl_starttime.real, &tmp_ts);
        break;
      case CLOCK_MONOTONIC:
#ifdef CLOCK_MONOTONIC_COARSE
      case CLOCK_MONOTONIC_COARSE:
#endif
        timespecsub(tp, &ftpl_starttime.mon, &tmp_ts);
        break;
      case CLOCK_MONOTONIC_RAW:
        timespecsub(tp, &ftpl_starttime.mon_raw, &tmp_ts);
        break;
#ifdef CLOCK_BOOTTIME
      case CLOCK_BOOTTIME:
        timespecsub(tp, &ftpl_starttime.boot, &tmp_ts);
        break;
#endif
      default:
        timespecsub(tp, &ftpl_starttime.real, &tmp_ts);
        break;
    }

    if (limited_faking)
    {
      /* Check whether we actually should be faking the returned timestamp. */
      /* fprintf(stderr, "(libfaketime limits -> runtime: %lu, callcounter: %lu\n", (*time_tptr - ftpl_starttime), callcounter); */
      if (((ft_start_after_secs != -1)    && (tmp_ts.tv_sec < ft_start_after_secs))
        || ((ft_stop_after_secs != -1)    && (tmp_ts.tv_sec >= ft_stop_after_secs))
        || ((ft_start_after_ncalls != -1) && (callcounter < ft_start_after_ncalls))
        || ((ft_stop_after_ncalls != -1)  && (callcounter >= ft_stop_after_ncalls)))
      {
        ret = 0;
        goto abort;
      }
      /* fprintf(stderr, "(libfaketime limits -> runtime: %lu, callcounter: %lu continues\n", (*time_tptr - ftpl_starttime), callcounter); */
    }

    if (spawnsupport)
    {
      /* check whether we should spawn an external command */
      if (spawned == 0)
      { /* exec external command once only */
        if ((((ft_spawn_secs > -1) && (tmp_ts.tv_sec >= ft_spawn_secs)) || (callcounter == ft_spawn_ncalls)) && (spawned == 0))
        {
          spawned = 1;
          if (spawn_exec_support)
          {
            run_spawn_exec();
          }
          else
          {
            (void) (system(ft_spawn_target) + 1);
          }
        }
      }
    }
  }

  struct timespec current_ts;
  DONT_FAKE_TIME((*real_clock_gettime)(CLOCK_REALTIME, &current_ts));

  /* A local, not a static: a store to shared state on every call makes
   * concurrent callers contend for its cache line. */
  int cache_expired = (last_data_fetch <= 0) ||
                      ((current_ts.tv_sec - last_data_fetch) > cache_duration);

  if (cache_enabled == 0)
  {
    cache_expired = 1;
  }

  if (force_cache_expiration != 0)
  {
    cache_expired = 1;
  }

  /* One thread re-reads the setting at a time; the others keep using the
   * current one instead of waiting for it. Cancellation is held off so a
   * thread cancelled inside read() cannot leave the mutex locked. */
  bool refresh_locked = false;
  int refresh_cancel_state = PTHREAD_CANCEL_ENABLE;
  if (cache_expired == 1)
  {
    if (pthread_mutex_trylock(&config_refresh_mutex) == 0)
    {
      refresh_locked = true;
      pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &refresh_cancel_state);
      force_cache_expiration = 0;
    }
    else
    {
      cache_expired = 0;
    }
  }

  if (cache_expired == 1 && ft_remote_enabled && ft_remote_active &&
      !ft_remote_stopped && parse_config_file && ft_remote_last_command[0] == '%')
  {
    bool valid;
    DONT_FAKE_TIME(valid = parse_network_ft_string(ft_remote_last_command));
    (void)valid;
    last_data_fetch = current_ts.tv_sec;
  }
  else if (cache_expired == 1 && !(ft_remote_enabled && ft_remote_active && parse_config_file))
  {
    char user_faked_time[BUFFERLEN];
    /* initialize with default or env. variable */
    char *tmp_env;

    /* Can be enabled for testing ...
      fprintf(stderr, "***************++ Cache expired ++**************\n");
    */

    if (NULL != (tmp_env = getenv("FAKETIME")))
    {
      strncpy(user_faked_time, tmp_env, BUFFERLEN - 1);
      user_faked_time[BUFFERLEN - 1] = 0;
    }
    else
    {
      snprintf(user_faked_time, BUFFERLEN, "+0");
    }

    last_data_fetch = current_ts.tv_sec;
    /* fake time supplied as environment variable? */
    if (parse_config_file)
    {
      /* Once a file has given a setting, failing to open it again (it was
       * removed, or no descriptor is free) keeps that setting rather than
       * reverting to the default "+0", which would hand out the real time. */
      if (read_config_file() == 0 && !config_file_loaded)
        parse_ft_string(user_faked_time);
    } /* read fake time from file */
    else
    {
      parse_ft_string(user_faked_time);
    }
    /* read monotonic faketime setting from envar */
    get_fake_monotonic_setting(&fake_monotonic_clock);
  } /* cache had expired */
  if (refresh_locked)
  {
    pthread_mutex_unlock(&config_refresh_mutex);
    pthread_setcancelstate(refresh_cancel_state, NULL);
  }

  struct ft_clock_config config;
  config_snapshot(&config);

  if (infile_set)
  {
    if (load_time(tp))
    {
      ret = 0;
      goto abort;
    }
  }

  /* check whether the user gave us an absolute time to fake */
  switch (config.mode)
  {
    case FT_FREEZE:  /* a specified time */
      if (config.faked_time_set)
      {
        *tp = config.faked_time;
      }
      break;

    case FT_START_AT: /* User-specified offset */
      if (config.tick_inc_set && !ft_remote_in_stat)
      {
        /* increment time with every time() call */
        next_time(tp, &user_per_tick_inc);
      }
      else
      {
        /* Speed-up / slow-down contributed by Karl Chen in v0.8 */
        struct timespec tdiff, timeadj;
        switch (clk_id)
        {
          case CLOCK_REALTIME:
#ifdef CLOCK_REALTIME_COARSE
          case CLOCK_REALTIME_COARSE:
#endif
            timespecsub(tp, &config.starttime.real, &tdiff);
            break;
          case CLOCK_MONOTONIC:
#ifdef CLOCK_MONOTONIC_COARSE
          case CLOCK_MONOTONIC_COARSE:
#endif
            timespecsub(tp, &config.starttime.mon, &tdiff);
            break;
          case CLOCK_MONOTONIC_RAW:
            timespecsub(tp, &config.starttime.mon_raw, &tdiff);
            break;
#ifdef CLOCK_BOOTTIME
          case CLOCK_BOOTTIME:
            timespecsub(tp, &config.starttime.boot, &tdiff);
            break;
#endif
          default:
            timespecsub(tp, &config.starttime.real, &tdiff);
            break;
        } // end of switch (clk_id)
        if (config.rate_set)
        {
          timespecmul(&tdiff, config.rate, &timeadj);
        }
        else
        {
          timeadj = tdiff;
        }
        timespecadd(&config.faked_time, &timeadj, tp);
      }
      break;

    case FT_NOOP:
      *tp = tp_save;
      break;

    default:
      ret = -1;
      goto abort;
  } // end of switch(ft_mode)

abort:
#ifdef PTHREAD_SINGLETHREADED_TIME
  pthread_cleanup_pop(1);
#endif
  // came here via goto abort?
  if (ret != INT_MAX)
  {
#ifndef PTHREAD_SINGLETHREADED_TIME
    if (xreset_locked)
      pthread_mutex_unlock(&xreset_mutex);
#endif
    return ret;
  }
  normalize_timespec_value(tp);

  /* A rate transition is serialized above, but its real-time sample may have
   * been obtained immediately before another reader published a later value.
   * XRESET promises a nondecreasing realtime clock, so preserve the last
   * published value in that case. */
  if (xreset_enabled && clk_id == CLOCK_REALTIME &&
      ftpl_faketimecache.real.tv_nsec >= 0 &&
      (tp->tv_sec < ftpl_faketimecache.real.tv_sec ||
       (tp->tv_sec == ftpl_faketimecache.real.tv_sec &&
        tp->tv_nsec < ftpl_faketimecache.real.tv_nsec)))
  {
    tp->tv_sec = ftpl_faketimecache.real.tv_sec;
    tp->tv_nsec = ftpl_faketimecache.real.tv_nsec;
  }
  save_time(tp);

  /* Cache this most recent real and faked time we encountered.
   * Only FAKETIME_XRESET reads it, and storing it on every call makes
   * concurrent callers contend for its cache lines, so skip it otherwise. */
  if (!xreset_enabled)
  {
#ifndef PTHREAD_SINGLETHREADED_TIME
    if (xreset_locked)
      pthread_mutex_unlock(&xreset_mutex);
#endif
    return 0;
  }
  if (clk_id == CLOCK_REALTIME)
  {
    ftpl_timecache.real.tv_sec         = tp_save.tv_sec;
    ftpl_timecache.real.tv_nsec        = tp_save.tv_nsec;
    ftpl_faketimecache.real.tv_sec     = tp->tv_sec;
    ftpl_faketimecache.real.tv_nsec    = tp->tv_nsec;
  }
  else if (clk_id == CLOCK_MONOTONIC)
  {
    ftpl_timecache.mon.tv_sec          = tp_save.tv_sec;
    ftpl_timecache.mon.tv_nsec         = tp_save.tv_nsec;
    ftpl_faketimecache.mon.tv_sec      = tp->tv_sec;
    ftpl_faketimecache.mon.tv_nsec     = tp->tv_nsec;
  }
  else if (clk_id == CLOCK_MONOTONIC_RAW)
  {
    ftpl_timecache.mon_raw.tv_sec      = tp_save.tv_sec;
    ftpl_timecache.mon_raw.tv_nsec     = tp_save.tv_nsec;
    ftpl_faketimecache.mon_raw.tv_sec  = tp->tv_sec;
    ftpl_faketimecache.mon_raw.tv_nsec = tp->tv_nsec;
  }
#ifdef CLOCK_BOOTTIME
  else if (clk_id == CLOCK_BOOTTIME)
  {
    ftpl_timecache.boot.tv_sec         = tp_save.tv_sec;
    ftpl_timecache.boot.tv_nsec        = tp_save.tv_nsec;
    ftpl_faketimecache.boot.tv_sec     = tp->tv_sec;
    ftpl_faketimecache.boot.tv_nsec    = tp->tv_nsec;
  }
#endif

#ifndef PTHREAD_SINGLETHREADED_TIME
  if (xreset_locked)
    pthread_mutex_unlock(&xreset_mutex);
#endif
  return 0;
}

int fake_gettimeofday(struct timeval *tv)
{
  struct timespec ts;
  int ret;
  ts.tv_sec = tv->tv_sec;
  ts.tv_nsec = tv->tv_usec * 1000  + ftpl_starttime.real.tv_nsec % 1000;

  ret = fake_clock_gettime(CLOCK_REALTIME, &ts);
  tv->tv_sec = ts.tv_sec;
  tv->tv_usec =ts.tv_nsec / 1000;

  return ret;
}


/*
 *      =======================================================================
 *      Faked system functions: Apple Mac OS X specific           === FAKE(OSX)
 *      =======================================================================
 */

#ifdef __APPLE__
/*
 * clock_gettime implementation for __APPLE__
 * @note It always behave like being called with CLOCK_REALTIME.
 */
static int apple_clock_gettime(clockid_t clk_id, struct timespec *tp)
{
  int result;
  mach_timespec_t cur_timeclockid_t;
  (void) clk_id; /* unused */

  if (!CHECK_MISSING_REAL(clock_get_time)) return -1;

  DONT_FAKE_TIME(result = (*real_clock_get_time)(clock_serv_real, &cur_timeclockid_t));
  tp->tv_sec =  cur_timeclockid_t.tv_sec;
  tp->tv_nsec = cur_timeclockid_t.tv_nsec;
  return result;
}

int clock_get_time(clock_serv_t clock_serv, mach_timespec_t *cur_timeclockid_t)
{
  int result;
  struct timespec ts;

  RETURN_REAL_TIME_FOR_EXCLUDED_CALLER(int, clock_get_time(clock_serv, cur_timeclockid_t));

  if (cur_timeclockid_t == NULL)
  {
    return KERN_INVALID_ARGUMENT;
  }

  /*
   * Initialize our result with the real current time from CALENDAR_CLOCK.
   * This is a bit of cheating, but we don't keep track of obtained clock
   * services.
   */
  DONT_FAKE_TIME(result = (*real_clock_gettime)(CLOCK_REALTIME, &ts));
  if (result == -1) return result; /* original function failed */

  /* pass the real current time to our faking version, overwriting it */
  result = fake_clock_gettime(CLOCK_REALTIME, &ts);
  cur_timeclockid_t->tv_sec = ts.tv_sec;
  cur_timeclockid_t->tv_nsec = ts.tv_nsec;

  /* return the result to the caller */
  return result;
}
#endif


/*
 *      =======================================================================
 *      Faked system-internal functions                           === FAKE(INT)
 *      =======================================================================
 */

#ifdef FAKE_INTERNAL_CALLS
int __gettimeofday(struct timeval *tv, void *tz)
{
  int result;

  RETURN_REAL_TIME_FOR_EXCLUDED_CALLER(int, __gettimeofday(tv, tz));

  /* sanity check */
  if (tv == NULL)
  {
    return -1;
  }

  /* Check whether we've got a pointer to the real ftime() function yet */
  if (!CHECK_MISSING_REAL(__gettimeofday)) return -1;

  /* initialize our result with the real current time */
  DONT_FAKE_TIME(result = (*real___gettimeofday)(tv, tz));
  if (result == -1) return result; /* original function failed */

  /* pass the real current time to our faking version, overwriting it */
  result = fake_gettimeofday(tv);

  /* return the result to the caller */
  return result;
}

int __clock_gettime(clockid_t clk_id, struct timespec *tp)
{
  int result;

  RETURN_REAL_TIME_FOR_EXCLUDED_CALLER(int, __clock_gettime(clk_id, tp));

  /* sanity check */
  if (tp == NULL)
  {
    errno = EFAULT;
    return -1;
  }

  if (!CHECK_MISSING_REAL(__clock_gettime)) return -1;

  /* initialize our result with the real current time */
  DONT_FAKE_TIME(result = (*real___clock_gettime)(clk_id, tp));
  if (result == -1) return result; /* original function failed */

  /* pass the real current time to our faking version, overwriting it */
  if (fake_monotonic_clock || (clk_id != CLOCK_MONOTONIC && clk_id != CLOCK_MONOTONIC_RAW
#ifdef CLOCK_MONOTONIC_COARSE
      && clk_id != CLOCK_MONOTONIC_COARSE
#endif
#ifdef CLOCK_BOOTTIME
      && clk_id != CLOCK_BOOTTIME
#endif
      ))

  {
    result = fake_clock_gettime(clk_id, tp);
  }

  /* return the result to the caller */
  return result;
}

time_t __time(time_t *time_tptr)
{
  struct timespec tp;
  int result;

  RETURN_REAL_TIME_FOR_EXCLUDED_CALLER(time_t, __time(time_tptr));

  DONT_FAKE_TIME(result = (*real_clock_gettime)(CLOCK_REALTIME, &tp));
  if (result == -1) return -1;

  /* pass the real current time to our faking version, overwriting it */
  (void)fake_clock_gettime(CLOCK_REALTIME, &tp);

  if (time_tptr != NULL)
  {
    *time_tptr = tp.tv_sec;
  }
  return tp.tv_sec;
}

#ifndef __ANDROID__
int __ftime(struct timeb *tb)
{
  struct timespec tp;
  int result;

  RETURN_REAL_TIME_FOR_EXCLUDED_CALLER(int, __ftime(tb));

  /* sanity check */
  if (tb == NULL)
    return 0;               /* ftime() always returns 0, see manpage */

  /* Check whether we've got a pointer to the real ftime() function yet */
  if (!CHECK_MISSING_REAL(__ftime)) return 0;

  /* initialize our TZ result with the real current time */
  DONT_FAKE_TIME(result = (*real___ftime)(tb));
  if (result == -1)
  {
    return result;
  }

  DONT_FAKE_TIME(result = (*real_clock_gettime)(CLOCK_REALTIME, &tp));
  if (result == -1) return -1;

  /* pass the real current time to our faking version, overwriting it */
  (void)fake_clock_gettime(CLOCK_REALTIME, &tp);

  tb->time = tp.tv_sec;
  tb->millitm = tp.tv_nsec / 1000000;

  /* return the result to the caller */
  return result; /* will always be 0 (see manpage) */
}
#endif /* __ANDROID__ */

#endif

/*
 *      =======================================================================
 *      Faked pthread_cond_timedwait                          === FAKE(pthread)
 *      =======================================================================
 */

/* pthread_cond_timedwait

   The specified absolute time in pthread_cond_timedwait is directly
   passed to the kernel via the futex syscall. The kernel, however,
   does not know about the fake time. In 99.9% of cases, the time
   until this function should wait is calculated by an application
   relatively to the current time, which has been faked in the
   application. Hence, we should convert the waiting time back to real
   time.

   pthread_cond_timedwait in GLIBC_2_2_5 only supports
   CLOCK_REALTIME.  Since the init and destroy functions are not
   redefined for GLIBC_2_2_5, a corresponding cond will never be
   added to monotonic_conds and hence the correct branch will
   always be taken.
*/


#ifdef FAKE_PTHREAD

typedef enum {FT_COMPAT_GLIBC_2_2_5, FT_COMPAT_GLIBC_2_3_2} ft_lib_compat_pthread;

struct pthread_cond_monotonic {
    pthread_cond_t *ptr;
    UT_hash_handle hh;
};

static struct pthread_cond_monotonic *monotonic_conds = NULL;

#if !defined __ANDROID__ && !defined FT_PTHREAD_NONVER
SYMVER(pthread_cond_init_232, pthread_cond_init@@GLIBC_2.3.2)
#endif
int pthread_cond_init_232(pthread_cond_t *restrict cond, const pthread_condattr_t *restrict attr)
{
  clockid_t clock_id;
  int result;

  ftpl_init();
  if (!CHECK_MISSING_REAL(pthread_cond_init_232)) return -1;
  result = real_pthread_cond_init_232(cond, attr);

  if (result != 0 || attr == NULL)
    return result;

  result = pthread_condattr_getclock(attr, &clock_id);
  if (result != 0)
    return result;

  if (clock_id == CLOCK_MONOTONIC) {
    struct pthread_cond_monotonic *e = (struct pthread_cond_monotonic*)malloc(sizeof(struct pthread_cond_monotonic));
    if (e == NULL)
    {
      (void)real_pthread_cond_destroy_232(cond);
      return ENOMEM;
    }
    e->ptr = cond;

    result = pthread_rwlock_wrlock(&monotonic_conds_lock);
    if (result != 0) {
      free(e);
      (void)real_pthread_cond_destroy_232(cond);
      return result;
    }
    HASH_ADD_PTR(monotonic_conds, ptr, e);
    result = pthread_rwlock_unlock(&monotonic_conds_lock);
    if (result != 0)
    {
      HASH_DEL(monotonic_conds, e);
      free(e);
      (void)real_pthread_cond_destroy_232(cond);
      return result;
    }
  }

  return result;
}

#if !defined __ANDROID__ && !defined FT_PTHREAD_NONVER
SYMVER(pthread_cond_destroy_232, pthread_cond_destroy@@GLIBC_2.3.2)
#endif
int pthread_cond_destroy_232(pthread_cond_t *cond)
{
  struct pthread_cond_monotonic* e;
  int result;

  ftpl_init();

  result = real_pthread_cond_destroy_232(cond);
  if (result != 0)
    return result;

  result = pthread_rwlock_wrlock(&monotonic_conds_lock);
  if (result != 0)
    return result;
  HASH_FIND_PTR(monotonic_conds, &cond, e);
  if (e) {
    HASH_DEL(monotonic_conds, e);
    free(e);
  }
  result = pthread_rwlock_unlock(&monotonic_conds_lock);

  return result;
}

/*
 * Check whether we need a run-time activation of the
 * forced monotonic fix to avoid faked / unfaked timestamp
 * confusion between the application and glibc internals.
 */
bool needs_forced_monotonic_fix(char *function_name)
{
  bool result = false;
  char *env_var;
#ifdef __GLIBC__
  const char *glibc_version_string = gnu_get_libc_version();
#endif

  if (function_name == NULL) return false;

  /* The forced monotonic fix can be activated by setting an
   * environment variable to 1, or disabled by setting it to 0 */
  if ((env_var = getenv("FAKETIME_FORCE_MONOTONIC_FIX")) != NULL)
  {
    if (env_var[0] == '0')
      result = false;
    else
      result = true;
  }
  else
  {
#ifdef __GLIBC__
    /* Here we try to derive the necessity for a forced monotonic fix *
     * based on glibc version. What could possibly go wrong?          */

    int glibc_major, glibc_minor;
    sscanf(glibc_version_string, "%d.%d", &glibc_major, &glibc_minor);

    /* The following decision logic is yet purely based on experiences
     * with pthread_cond_timedwait(). The used boundaries may still be
     * imprecise. */
    if ( (glibc_major == 2) &&
         ((glibc_minor <= 24) || (glibc_minor >= 30)) )
    {
      result = true;
    }
    else
#endif
#ifdef __linux__
      /* Non-glibc Linux libcs can also disagree with the faked clock. */
      result = true;
#else
      result = false; // avoid forced monotonic fixes unless really necessary
#endif
  }

  if (getenv("FAKETIME_DEBUG") != NULL)
#ifdef __GLIBC__
    fprintf(stderr, "libfaketime: forced monotonic fix for %s = %s (glibc version %s)\n",
		    function_name, result ? "yes":"no", glibc_version_string);
#else
    fprintf(stderr, "libfaketime: forced monotonic fix for %s = %s (not glibc-compiled)\n",
		    function_name, result ? "yes":"no");
#endif

  return result;
}

int pthread_cond_timedwait_common(pthread_cond_t *cond, pthread_mutex_t *mutex, const struct timespec *abstime, ft_lib_compat_pthread compat)
{
  struct timespec tp, tdiff_actual, realtime, faketime, current_monotonic;
  struct timespec *tf = NULL;
  struct pthread_cond_monotonic* e;
  char *tmp_env;
  int wait_ms;
  clockid_t clk_id;
  int result = 0;

  ftpl_init();

  if (abstime != NULL)
  {
    result = pthread_rwlock_rdlock(&monotonic_conds_lock);
    if (result != 0)
      return result;
    HASH_FIND_PTR(monotonic_conds, &cond, e);
    result = pthread_rwlock_unlock(&monotonic_conds_lock);
    if (result != 0)
      return result;
    if (e != NULL)
      clk_id = CLOCK_MONOTONIC;
    else
      clk_id = CLOCK_REALTIME;

    DONT_FAKE_TIME(result = (*real_clock_gettime)(clk_id, &realtime));
    if (result == -1)
    {
      return EINVAL;
    }
    faketime = realtime;
    (void)fake_clock_gettime(clk_id, &faketime);

    if ((tmp_env = getenv("FAKETIME_WAIT_MS")) != NULL)
    {
      wait_ms = parse_nonnegative_long_setting("FAKETIME_WAIT_MS", tmp_env);
      DONT_FAKE_TIME(result = (*real_clock_gettime)(clk_id, &realtime));
      if (result == -1)
      {
        return EINVAL;
      }

      tdiff_actual.tv_sec = wait_ms / 1000;
      tdiff_actual.tv_nsec = (wait_ms % 1000) * 1000000;
      timespecadd(&realtime, &tdiff_actual, &tp);

      tf = &tp;
    }
    else
    {
      if (!fake_monotonic_clock && clk_id == CLOCK_MONOTONIC)
      {
        DONT_FAKE_TIME(result = (*real_clock_gettime)(CLOCK_MONOTONIC, &current_monotonic));
        if (result == -1)
        {
          return -1;
        }
        timespecsub(abstime, &current_monotonic, &tp);
      }
      else
      {
        timespecsub(abstime, &faketime, &tp);
      }
      if (user_rate_set)
      {
        timespecmul(&tp, 1.0 / user_rate, &tdiff_actual);
      }
      else
      {
        tdiff_actual = tp;
      }
    }

    /* For CLOCK_MONOTONIC, pthread_cond_timedwait uses clock_gettime
       internally to calculate the appropriate duration for the
       waiting time. This already uses the faked functions, hence, the
       fake time needs to be passed to pthread_cond_timedwait for
       CLOCK_MONOTONIC. */
#ifndef __ARM_ARCH
#ifndef FORCE_MONOTONIC_FIX
    if (clk_id == CLOCK_MONOTONIC) {
      if (!fake_monotonic_clock) {
        /* When not faking monotonic clock, use real monotonic time as base */
        DONT_FAKE_TIME(result = (*real_clock_gettime)(CLOCK_MONOTONIC, &current_monotonic));
        if (result == -1)
        {
          return -1;
        }
        timespecadd(&current_monotonic, &tdiff_actual, &tp);
      }
      else if (needs_forced_monotonic_fix("pthread_cond_timedwait") == true) {
        timespecadd(&realtime, &tdiff_actual, &tp);
      }
      else {
        timespecadd(&faketime, &tdiff_actual, &tp);
      }
    }
    else
#endif
#endif
      timespecadd(&realtime, &tdiff_actual, &tp);

    tf = &tp;
  }

  switch (compat) {
  case FT_COMPAT_GLIBC_2_3_2:
    result = real_pthread_cond_timedwait_232(cond, mutex, tf);
    break;
  case FT_COMPAT_GLIBC_2_2_5:
    result = real_pthread_cond_timedwait_225(cond, mutex, tf);
    break;
  }
  return result;
}

#ifndef __ANDROID__
SYMVER(pthread_cond_timedwait_225, pthread_cond_timedwait@GLIBC_2.2.5)
#endif
int pthread_cond_timedwait_225(pthread_cond_t *cond, pthread_mutex_t *mutex, const struct timespec *abstime)
{
  return pthread_cond_timedwait_common(cond, mutex, abstime, FT_COMPAT_GLIBC_2_2_5);
}

#if !defined __ANDROID__ && !defined FT_PTHREAD_NONVER
SYMVER(pthread_cond_timedwait_232, pthread_cond_timedwait@@GLIBC_2.3.2)
#endif
int pthread_cond_timedwait_232(pthread_cond_t *cond, pthread_mutex_t *mutex, const struct timespec *abstime)
{
  return pthread_cond_timedwait_common(cond, mutex, abstime, FT_COMPAT_GLIBC_2_3_2);
}

#if !defined __ANDROID__ && defined FT_PTHREAD_NONVER
/* Export the wrappers under their plain, unversioned names so that they
 * interpose any version of the libc symbols. ".symver foo_232, foo@@" with an
 * empty version only does this with GNU ld and gold, lld rejects it. The asm
 * labels keep the exported names stable under glibc's time64 redirects. */
#define FT_UNVERSIONED_ALIAS(FUNCTION_NAME, EXPORTED_SYMBOL) \
  extern __typeof__(FUNCTION_NAME) ft_alias_##EXPORTED_SYMBOL \
    __asm__(#EXPORTED_SYMBOL) __attribute__((alias(#FUNCTION_NAME)));
FT_UNVERSIONED_ALIAS(pthread_cond_timedwait_232, pthread_cond_timedwait)
FT_UNVERSIONED_ALIAS(pthread_cond_init_232, pthread_cond_init)
FT_UNVERSIONED_ALIAS(pthread_cond_destroy_232, pthread_cond_destroy)
#endif

#ifdef __ANDROID__
int pthread_cond_timedwait(pthread_cond_t *cond, pthread_mutex_t *mutex, const struct timespec *abstime)
{
  return pthread_cond_timedwait_common(cond, mutex, abstime, FT_COMPAT_GLIBC_2_3_2);
}
#endif /* __ANDROID__ */

#ifdef FAKE_C11_THREADS
/* libc can implement C11 waits without calling our pthread wrapper. Convert
 * the deadline from the faked TIME_UTC clock before calling libc directly. */
static bool cnd_realtime_deadline(int64_t seconds, long nanoseconds,
                                  int64_t *real_seconds, long *real_nanoseconds)
{
  struct timespec realtime, faketime;
  long double remaining, whole_seconds;
  long nsec;
  int result;

  if (!CHECK_MISSING_REAL(clock_gettime))
    return false;
  DONT_FAKE_TIME(result = (*real_clock_gettime)(CLOCK_REALTIME, &realtime));
  if (result != 0)
    return false;

  faketime = realtime;
  if (fake_clock_gettime(CLOCK_REALTIME, &faketime) != 0)
    return false;

  /* Work on the difference, keeping the seconds wide even when time_t is
   * 32 bits. Normalize before adding the result to the real clock. */
  remaining = (long double)seconds - faketime.tv_sec +
              (long double)(nanoseconds - faketime.tv_nsec) / SEC_TO_nSEC;
  if (user_rate_set)
    remaining /= (long double)user_rate;
  if (!isfinite(remaining))
    return false;

  whole_seconds = floorl(remaining);
  nsec = realtime.tv_nsec + (long)((remaining - whole_seconds) * SEC_TO_nSEC);
  if (nsec >= SEC_TO_nSEC)
  {
    nsec -= SEC_TO_nSEC;
    whole_seconds++;
  }
  whole_seconds += realtime.tv_sec;
  if (whole_seconds < -0x1p63L || whole_seconds >= 0x1p63L)
    return false;

  *real_seconds = (int64_t)whole_seconds;
  *real_nanoseconds = nsec;
  return true;
}

int cnd_timedwait(cnd_t *restrict cond, mtx_t *restrict mutex,
                  const struct timespec *restrict time_point)
{
  struct timespec deadline;
  int64_t seconds;
  long nanoseconds;
  int result;

  ftpl_init();
  if (!CHECK_MISSING_REAL(cnd_timedwait))
    return thrd_error;
  if (dont_fake || time_point == NULL ||
      time_point->tv_nsec < 0 || time_point->tv_nsec >= SEC_TO_nSEC)
  {
    DONT_FAKE_TIME(result = (*real_cnd_timedwait)(cond, mutex, time_point));
    return result;
  }

  if (!cnd_realtime_deadline(time_point->tv_sec, time_point->tv_nsec,
                             &seconds, &nanoseconds) ||
      seconds < FT_TIME_MIN(deadline.tv_sec) || seconds > FT_TIME_MAX(deadline.tv_sec))
    return thrd_error;

  deadline.tv_sec = seconds;
  deadline.tv_nsec = nanoseconds;
  DONT_FAKE_TIME(result = (*real_cnd_timedwait)(cond, mutex, &deadline));
  return result;
}

#ifdef FT_GLIBC_TIME64_COMPAT
int __cnd_timedwait64(cnd_t *cond, mtx_t *mutex, const struct ft_glibc_timespec64 *time_point)
{
  struct ft_glibc_timespec64 deadline = {0};
  long nanoseconds;
  int result;

  ftpl_init();
  if (!CHECK_MISSING_REAL(cnd_timedwait64))
    return thrd_error;
  if (dont_fake || time_point == NULL ||
      time_point->tv_nsec < 0 || time_point->tv_nsec >= SEC_TO_nSEC)
  {
    DONT_FAKE_TIME(result = (*real_cnd_timedwait64)(cond, mutex, time_point));
    return result;
  }

  if (!cnd_realtime_deadline(time_point->tv_sec, time_point->tv_nsec,
                             &deadline.tv_sec, &nanoseconds))
    return thrd_error;

  deadline.tv_nsec = nanoseconds;
  DONT_FAKE_TIME(result = (*real_cnd_timedwait64)(cond, mutex, &deadline));
  return result;
}
#endif
#endif /* FAKE_C11_THREADS */

#endif

/*
 *  Intercept calls to time-setting functions if compiled with FAKE_SETTIME set.
 *  Based on suggestion and prototype by @ojura, see https://github.com/wolfcw/libfaketime/issues/179
 */
#ifdef FAKE_SETTIME
#ifdef MACOS_DYLD_INTERPOSE
int macos_clock_settime(clockid_t clk_id, const struct timespec *tp) {
#else
int clock_settime(clockid_t clk_id, const struct timespec *tp) {
#endif

  /* only CLOCK_REALTIME can be set */
  if (clk_id != CLOCK_REALTIME) {
    errno = EPERM;
    return -1;
  }

  /* sanity check for the pointer */
  if (tp == NULL) {
    errno = EFAULT;
    return -1;
  }

  /* When setting the FAKETIME environment variable to the new timestamp,
     we do not have to care about 'x' or 'i' modifiers given previously,
     as they are not erased when parsing them. */
  struct timespec current_time;
#ifdef MACOS_DYLD_INTERPOSE
  DONT_FAKE_TIME(macos_clock_gettime(clk_id, &current_time))
#else
  DONT_FAKE_TIME(clock_gettime(clk_id, &current_time))
#endif
   ;

  time_t sec_diff = tp->tv_sec - current_time.tv_sec;
  long nsec_diff = tp->tv_nsec - current_time.tv_nsec;
  char newenv_string[256];
  double offset = (double) sec_diff;
  offset += (double) nsec_diff/SEC_TO_nSEC;
  int newenv_length = snprintf(newenv_string, sizeof(newenv_string), "%+f", offset);
  if (newenv_length < 0 || (size_t)newenv_length >= sizeof(newenv_string))
  {
    errno = EOVERFLOW;
    return -1;
  }

  parse_config_file = false; /* #247: make sure environment takes precedence */
  if (setenv("FAKETIME", newenv_string, 1) == -1)
  {
    return -1;
  }
  force_cache_expiration = 1; /* make sure it becomes effective immediately */

  /* If FAKETIME_TIMESTAMP_FILE was given in environment,
   * and if FAKETIME_UPDATE_TIMESTAMP_FILE=1, then update it.
   * This allows other process instances to share the same time. */
  if (    (getenv("FAKETIME_TIMESTAMP_FILE") != NULL)
       && (*getenv("FAKETIME_TIMESTAMP_FILE") != '\0')
       && (getenv("FAKETIME_UPDATE_TIMESTAMP_FILE") != NULL)
       && (strcmp(getenv("FAKETIME_UPDATE_TIMESTAMP_FILE"), "1") == 0))
  {
    const char *error = NULL;
    FILE *envfile;
    int path_length;
    char custom_filename[BUFSIZ];
    path_length = snprintf(custom_filename, sizeof(custom_filename), "%s",
                           getenv("FAKETIME_TIMESTAMP_FILE"));

    if (path_length < 0 || (size_t)path_length >= sizeof(custom_filename))
    {
      error = "to resolve file path";
    }
    else if ((envfile = fopen(custom_filename, "wt")) != NULL)
    {
      if (fprintf(envfile, "%+f\n", offset) < 0)
      {
        error = "to write to file";
      }
      if (fclose(envfile) != 0)
      {
        error = "to close file";
      }
    }
    else
    {
      error = "to open file";
    }
    if (error)
    {
      fprintf(stderr, "libfaketime: In clock_settime(), failed to "
        "%s while updating FAKETIME_TIMESTAMP_FILE (`%s'): %s\n",
        error, getenv("FAKETIME_TIMESTAMP_FILE"), strerror(errno));
    }
  }

  return 0;
}

#ifdef MACOS_DYLD_INTERPOSE
int macos_settimeofday(const struct timeval *tv, void *tz)
#else
int settimeofday(const struct timeval *tv, void *tz)
#endif
{
  /* The use of timezone *tz is obsolete and simply ignored here. */
  if (tz == NULL) tz = NULL;

  if (tv == NULL)
  {
    errno = EFAULT;
    return -1;
  }
  else
  {
    struct timespec tp;
    tp.tv_sec = tv->tv_sec;
    tp.tv_nsec = tv->tv_usec * 1000;
#ifdef MACOS_DYLD_INTERPOSE
    macos_clock_settime(CLOCK_REALTIME, &tp);
#else
    clock_settime(CLOCK_REALTIME, &tp);
#endif
  }
  return 0;
}

#ifdef MACOS_DYLD_INTERPOSE
int macos_adjtime (const struct timeval *delta, struct timeval *olddelta)
#else
int adjtime (const struct timeval *delta, struct timeval *olddelta)
#endif
{
  /* Always signal true full success when olddelta is requested. */
  if (olddelta != NULL)
  {
    olddelta->tv_sec = 0;
    olddelta->tv_usec = 0;
  }

  if (delta != NULL)
  {
    struct timespec tp;
#ifdef MACOS_DYLD_INTERPOSE
    macos_clock_gettime(CLOCK_REALTIME, &tp);
#else
    clock_gettime(CLOCK_REALTIME, &tp);
#endif
    tp.tv_sec += delta->tv_sec;
    tp.tv_nsec += delta->tv_usec * 1000;
    /* This actually will make the clock jump instead of gradually
       adjusting it, but we fulfill the caller's intention and an
       additional thread just for the gradual changes does not seem
       to be worth the effort presently. */
#ifdef MACOS_DYLD_INTERPOSE
    clock_settime(CLOCK_REALTIME, &tp);
#else
    clock_settime(CLOCK_REALTIME, &tp);
#endif
  }
  return 0;
}
#endif

#ifdef FAKE_RANDOM
/*
  Local copy of
  Middle Square Weyl Sequence Random Number Generator
  Copyright (c) 2014-2020 Bernard Widynski
  License: GNU GPL v3
  see https://mswsrng.wixsite.com/rand

  adapted to take the seed s as a parameter and return only a byte
*/
inline static uint8_t fakerandom_msws(uint64_t *x, uint64_t *w, uint64_t s) {
   *x *= *x; *x += (*w += s);
   *x = (*x>>32) | (*x<<32);
   return (uint8_t) (*x & 0xFF);
}

/* return 0 if no FAKERANDOM_SEED was seen */
static int bypass_randomness(void* buf, size_t buflen) {
  char *seedstring = getenv("FAKERANDOM_SEED");
  char *b = buf;

  if (seedstring != NULL) {
    if (buf == NULL && buflen != 0)
    {
      errno = EFAULT;
      return 0;
    }
    char *end;
    unsigned long long int seed;
    errno = 0;
    seed = strtoull(seedstring, &end, 0);
    if (seedstring == end || *end != '\0' || errno == ERANGE)
    {
      errno = EINVAL;
      return 0;
    }
    /* Keep the deterministic stream local to this request.  Process-global
       state is affected by loader and libc startup calls and is also racy
       when multiple threads request random data concurrently. */
    uint64_t x = 0, w = 0;
    for (size_t i = 0; i < buflen; i++) {
      b[i] = fakerandom_msws(&x, &w, (uint64_t) seed);
    }
    return 1;
  }
  return 0;
}
ssize_t getrandom(void *buf, size_t buflen, unsigned int flags) {
  if (bypass_randomness(buf, buflen)) {
      return buflen;
  } else {
    ftpl_init();
    if (!CHECK_MISSING_REAL(getrandom))
    {
      return -1;
    }
    return real_getrandom(buf, buflen, flags);
  }
}
#ifdef MACOS_DYLD_INTERPOSE
int macos_getentropy(void *buffer, size_t length) {
#else
int getentropy(void *buffer, size_t length) {
#endif
  if (bypass_randomness(buffer, length)) {
      return 0;
  } else {
    ftpl_init();
#ifdef MACOS_DYLD_INTERPOSE
    return getentropy(buffer, length);
#else
    if (!CHECK_MISSING_REAL(getentropy))
    {
      return -1;
    }
    return real_getentropy(buffer, length);
#endif
  }
}
#endif

#ifdef FAKE_PID
#ifdef MACOS_DYLD_INTERPOSE
pid_t macos_getpid(void) {
#else
pid_t getpid(void) {
#endif
  const char *pidstring = getenv("FAKETIME_FAKEPID");
  if (pidstring != NULL) {
    char *end;
    long int pid;
    errno = 0;
    pid = strtol(pidstring, &end, 0);
    if (pidstring == end || *end != '\0' || errno == ERANGE || pid < 0 ||
        (pid_t)pid != pid)
    {
      errno = EINVAL;
      return (pid_t)-1;
    }
    return (pid_t)(pid);
  } else {
    ftpl_init();
    if (!CHECK_MISSING_REAL(getpid))
    {
      return (pid_t)-1;
    }
    return real_getpid();
  }
}
#endif

#ifdef INTERCEPT_SYSCALL
#ifdef INTERCEPT_FUTEX
// from linux kernel source
static inline bool futex_cmd_has_timeout(long cmd)
{
  switch (cmd) {
    case FUTEX_WAIT:
    case FUTEX_LOCK_PI:
    case FUTEX_LOCK_PI2:
    case FUTEX_WAIT_BITSET:
    case FUTEX_WAIT_REQUEUE_PI:
      return true;
  }
  return false;
}

static inline long make_futex_syscall(long number, uint32_t* uaddr, int futex_op, uint32_t val, struct timespec* timeout, uint32_t* uaddr2, uint32_t val3) {
  if (futex_cmd_has_timeout(futex_op & FUTEX_CMD_MASK)) {
    if (timeout == NULL) {
      // not timeout related, just call the real syscall
      return real_syscall(number, uaddr, futex_op, val, timeout, uaddr2, val3);
    }
    if (timeout->tv_sec < 0) {
      // fprintf(stderr, "libfaketime: invalid timeout.tv_sec < 0\n");
      timeout->tv_sec = 0;
    }
    if (timeout->tv_nsec < 0) {
      // fprintf(stderr, "libfaketime: invalid timeout.tv_nsec < 0\n");
      timeout->tv_nsec = 0;
    }
  }
  return real_syscall(number, uaddr, futex_op, val, timeout, uaddr2, val3);
}

static inline long handle_futex_syscall(long number, uint32_t* uaddr, int futex_op, uint32_t val, struct timespec* timeout, uint32_t* uaddr2, uint32_t val3) {
  if (timeout == NULL) {
    goto futex_fallback;
  }

  int futex_cmd = futex_op & FUTEX_CMD_MASK;
  clockid_t clk_id = CLOCK_MONOTONIC;
  if (futex_op & FUTEX_CLOCK_REALTIME)
    clk_id = CLOCK_REALTIME;

  if (futex_cmd == FUTEX_WAIT_BITSET) {
    // FUTEX_WAIT_BITSET uses absolute timeout
    struct timespec real_tp, fake_tp;

    DONT_FAKE_TIME((*real_clock_gettime)(clk_id, &real_tp));
    fake_tp = real_tp;
    if (fake_clock_gettime(clk_id, &fake_tp) == -1) {
      goto futex_fallback;
    }
    // Create a corrected timeout by adjusting with the difference between
    // real and fake timestamps
    struct timespec adjusted_timeout, time_diff;
    timespecsub(&fake_tp, &real_tp, &time_diff);
    timespecsub(timeout, &time_diff, &adjusted_timeout);
    long result = make_futex_syscall(number, uaddr, futex_op, val, &adjusted_timeout, uaddr2, val3);
    if (result != 0) {
      return result;
    }

    // Check if the futex timeout has already passed according to fake time
    struct timespec now_fake;
    if (fake_clock_gettime(clk_id, &now_fake) != 0) {
      return result;
    }

    // If the timeout is already passed in fake time, return 0.
    while (!timespeccmp(&now_fake, timeout, >=)) {
      // Calculate how much real time we need to wait
      struct timespec real_now, fake_now, wait_time;
      DONT_FAKE_TIME((*real_clock_gettime)(clk_id, &real_now));
      fake_clock_gettime(clk_id, &fake_now);

      // Calculate how much fake time is left until the timeout
      struct timespec fake_time_left;
      timespecsub(timeout, &fake_now, &fake_time_left);

      // Scale the fake time left by the user rate if set
      if (user_rate_set && !dont_fake) {
        timespecmul(&fake_time_left, 1.0 / user_rate, &wait_time);
      } else {
        wait_time = fake_time_left;
      }

      // Calculate the real timeout by adding the wait time to the current real time
      struct timespec real_timeout;
      timespecadd(&real_now, &wait_time, &real_timeout);

      // Call the real syscall with the recalculated timeout
      result = make_futex_syscall(number, uaddr, futex_op, val, &real_timeout, uaddr2, val3);
      if (result != 0) {
        return result;
      }

      // Check if the futex timeout has already passed according to fake time
      if (fake_clock_gettime(clk_id, &now_fake) != 0) {
        return result;
      }
    }
    return 0;
  } else if (futex_cmd == FUTEX_WAIT) {
    // FUTEX_WAIT uses relative timeout - scale by time rate
    struct timespec adjusted_timeout;

    if (user_rate_set && !dont_fake && ((clk_id == CLOCK_REALTIME) || (clk_id == CLOCK_MONOTONIC))) {
      timespecmul(timeout, 1.0 / user_rate, &adjusted_timeout);
    } else {
      adjusted_timeout = *timeout;
    }

    return make_futex_syscall(number, uaddr, futex_op, val, &adjusted_timeout, uaddr2, val3);
  } else {
    // Other futex operations - pass through unchanged
    goto futex_fallback;
  }

  futex_fallback:
    return make_futex_syscall(number, uaddr, futex_op, val, timeout, uaddr2, val3);
}
#endif

/* see https://github.com/wolfcw/libfaketime/issues/301 */
long syscall(long number, ...) {
  va_list ap;
  va_start(ap, number);
  if (!CHECK_MISSING_REAL(syscall))
  {
    va_end(ap);
    return -1;
  }
#ifdef FAKE_RANDOM
  if (number == __NR_getrandom && getenv("FAKERANDOM_SEED")) {
    void *buf;
    size_t buflen;
    unsigned int flags;
    buf = va_arg(ap, void*);
    buflen = va_arg(ap, size_t);
    flags = va_arg(ap, unsigned int);
    va_end(ap);
    return getrandom(buf, buflen, flags);
  }
#endif
// static int (*real_clock_gettime) (clockid_t clk_id, struct timespec *tp);
  /* Intercept clock_gettime syscall if available */
#ifdef __NR_clock_gettime
  if (number == __NR_clock_gettime && (getenv("FAKETIME") || getenv("FAKETIME_TIMESTAMP_FILE"))) {
    clockid_t clk_id;
    struct timespec *tp;
    clk_id = va_arg(ap, clockid_t);
    tp = va_arg(ap, struct timespec*);
    va_end(ap);
    return clock_gettime(clk_id, tp);
  }
#endif

#ifdef FAKE_SLEEP
#ifdef __NR_clock_nanosleep
  /* Intercept raw clock_nanosleep syscall */
  if (number == __NR_clock_nanosleep && (getenv("FAKETIME") || getenv("FAKETIME_TIMESTAMP_FILE")))
  {
    clockid_t clk_id;
    int flags;
    const struct timespec *req;
    struct timespec *rem;

    clk_id = va_arg(ap, clockid_t);
    flags = va_arg(ap, int);
    req = va_arg(ap, const struct timespec*);
    rem = va_arg(ap, struct timespec*);
    va_end(ap);

    if (req == NULL)
    {
      /* Pass through invalid input to maintain behavior */
      return real_syscall(number, clk_id, flags, req, rem);
    }

    struct timespec real_req;

    if (flags & TIMER_ABSTIME)
    {
      /* Sleep until absolute fake time 'req': convert to corresponding real abstime */
      struct timespec tdiff, timeadj;
      /* time difference between target fake abstime and fake base */
      timespecsub(req, &user_faked_time_timespec, &timeadj);
      if (user_rate_set) {
        timespecmul(&timeadj, 1.0 / user_rate, &tdiff);
      } else {
        tdiff = timeadj;
      }

      if (clk_id == CLOCK_REALTIME)
      {
        timespecadd(&ftpl_starttime.real, &tdiff, &real_req);
      } else if (clk_id == CLOCK_MONOTONIC)
      {
        get_fake_monotonic_setting(&fake_monotonic_clock);
        if (fake_monotonic_clock) {
          timespecadd(&ftpl_starttime.mon, &tdiff, &real_req);
        } else {
          /* leave untouched if monotonic faking disabled */
          real_req = *req;
        }
      } else {
        /* other clocks: leave untouched */
        real_req = *req;
      }
    } else
    {
      /* Relative sleep: scale by 1/rate for realtime/monotonic when faking */
      if (user_rate_set && !dont_fake && ((clk_id == CLOCK_REALTIME) || (clk_id == CLOCK_MONOTONIC)))
      {
        timespecmul(req, 1.0 / user_rate, &real_req);
      } else {
        real_req = *req;
      }
    }

    long rc = real_syscall(number, clk_id, flags, &real_req, rem);
    if (rc != 0)
    {
      return rc;
    }
    if (rem != NULL && (rem->tv_sec != 0 || rem->tv_nsec != 0))
    {
      if (user_rate_set && !dont_fake)
      {
        timespecmul(rem, user_rate, rem);
      }
    }
    return rc;
  }
#endif /* __NR_clock_nanosleep */
#endif /* FAKE_SLEEP */

#ifdef INTERCEPT_FUTEX
  if (number == __NR_futex) {
    uint32_t *uaddr;
    int futex_op;
    uint32_t val;
    struct timespec *timeout;  /* or: uint32_t val2 */
    uint32_t* uaddr2;
    uint32_t val3;

    uaddr = va_arg(ap, uint32_t*);
    futex_op = va_arg(ap, int);
    val = va_arg(ap, uint32_t);
    timeout = va_arg(ap, struct timespec*);
    uaddr2 = va_arg(ap, uint32_t*);
    val3 = va_arg(ap, uint32_t);
    va_end(ap);

    return handle_futex_syscall(number, uaddr, futex_op, val, timeout, uaddr2, val3);
  }
#endif

  variadic_promotion_t a[syscall_max_args];
  for (int i = 0; i < syscall_max_args; i++)
    a[i] = va_arg(ap, variadic_promotion_t);
  va_end(ap);
  ftpl_init();
  return real_syscall(number, a[0], a[1], a[2], a[3], a[4], a[5]);
}
#endif

#ifdef MACOS_DYLD_INTERPOSE
void do_macos_dyld_interpose(void) {
  DYLD_INTERPOSE(macos_clock_gettime, clock_gettime);
  DYLD_INTERPOSE(macos_gettimeofday, gettimeofday);
  DYLD_INTERPOSE(macos_time, time);
  DYLD_INTERPOSE(macos_ftime, ftime);
#ifdef FAKE_SLEEP
  DYLD_INTERPOSE(macos_alarm, alarm);
  DYLD_INTERPOSE(macos_sleep, sleep);
  DYLD_INTERPOSE(macos_usleep, usleep);
  DYLD_INTERPOSE(macos_nanosleep, nanosleep);
  DYLD_INTERPOSE(macos_poll, poll);
#endif
#ifdef TIME_UTC
  DYLD_INTERPOSE(macos_timespec_get, timespec_get);
#endif
  DYLD_INTERPOSE(macos_select, select);
#ifdef FAKE_RANDOM
  DYLD_INTERPOSE(macos_getentropy, getentropy);
#endif
#ifdef FAKE_SETTIME
  DYLD_INTERPOSE(macos_clock_settime, clock_settime);
  DYLD_INTERPOSE(macos_settimeofday, settimeofday);
  DYLD_INTERPOSE(macos_adjtime, adjtime);
#endif
#ifdef FAKE_PID
  DYLD_INTERPOSE(macos_getpid, getpid);
#endif
#ifdef FAKE_STAT
  DYLD_INTERPOSE(macos_stat, stat);
//  DYLD_INTERPOSE(macos_fstat, fstat);
  DYLD_INTERPOSE(macos_lstat, lstat);
  DYLD_INTERPOSE(macos_nftw, nftw);
#endif
#ifdef FAKE_FILE_TIMESTAMPS
  DYLD_INTERPOSE(macos_utime, utime);
  DYLD_INTERPOSE(macos_utimes, utimes);
  DYLD_INTERPOSE(macos_utimensat, utimensat);
  DYLD_INTERPOSE(macos_futimens, futimens);
#endif
}
#endif

/*
 * Editor modelines
 *
 * Local variables:
 * c-basic-offset: 2
 * tab-width: 2
 * indent-tabs-mode: nil
 * End:
 *
 * vi: set shiftwidth=2 tabstop=2 expandtab:
 * :indentSize=2:tabSize=2:noTabs=true:
 */

/* eof */

/*
 * Shared object used by exclude_libs_test: each function reads the clock from
 * inside this library, so FAKETIME_EXCLUDE_LIBS can name it.
 *
 * Every function uses the result after the call on purpose. A tail call such
 * as "return time(NULL);" can compile to a jump, and then the time function
 * would see this library's caller instead of this library.
 */
#define _POSIX_C_SOURCE 200809L
#define _ISOC11_SOURCE /* timespec_get() on glibc */

#include <sys/time.h>
#include <time.h>

int exclude_libs_probe_time(time_t *out)
{
  time_t value = time(NULL);

  *out = value;
  return value == (time_t)-1;
}

int exclude_libs_probe_gettimeofday(time_t *out)
{
  struct timeval value;
  int result = gettimeofday(&value, NULL);

  *out = value.tv_sec;
  return result != 0;
}

int exclude_libs_probe_clock_gettime(time_t *out)
{
  struct timespec value;
  int result = clock_gettime(CLOCK_REALTIME, &value);

  *out = value.tv_sec;
  return result != 0;
}

int exclude_libs_probe_timespec_get(time_t *out)
{
#ifdef TIME_UTC
  struct timespec value;
  int result = timespec_get(&value, TIME_UTC);

  *out = value.tv_sec;
  return result != TIME_UTC;
#else
  return exclude_libs_probe_clock_gettime(out);
#endif
}

/*
 * FAKETIME_EXCLUDE_LIBS contract test.
 *
 * Run with FAKETIME='@2000-01-01 00:00:00'. Calls made directly by this
 * program must always see the year 2000. Calls made from inside the probe
 * library must see the year 2000 when EXPECT_PROBE_REAL=0, and the real time
 * when EXPECT_PROBE_REAL=1. Several threads repeat the checks to exercise the
 * shared call site cache.
 *
 * EXCLUDE_LIBS_PROBE names the probe library to dlopen() (default
 * ./exclude_libs_probe.so), so it is loaded after libfaketime initializes.
 */
#define _POSIX_C_SOURCE 200809L

#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>
#include <time.h>

#define THREADS 8
#define ITERATIONS 2000

typedef int (*probe_fn)(time_t *);

struct probe
{
  const char *name;
  probe_fn fn;
};

static struct probe probes[] = {
  { "exclude_libs_probe_time", NULL },
  { "exclude_libs_probe_gettimeofday", NULL },
  { "exclude_libs_probe_clock_gettime", NULL },
  { "exclude_libs_probe_timespec_get", NULL },
};
#define PROBE_COUNT (sizeof(probes) / sizeof(probes[0]))

static int expect_probe_real;

/* The fake time is in 2000; the real clock is far later. */
static int is_fake_year(time_t value)
{
  struct tm calendar;

  return gmtime_r(&value, &calendar) != NULL && calendar.tm_year == 100;
}

static int check(const char *what, time_t value, int expect_fake)
{
  if (is_fake_year(value) != expect_fake)
  {
    fprintf(stderr, "%s returned %lld, expected %s time\n", what,
            (long long)value, expect_fake ? "fake" : "real");
    return 1;
  }
  return 0;
}

static int check_direct(void)
{
  struct timespec ts;
  struct timeval tv;
  int failed = 0;

  failed |= check("time", time(NULL), 1);
  if (gettimeofday(&tv, NULL) != 0)
  {
    perror("gettimeofday");
    return 1;
  }
  failed |= check("gettimeofday", tv.tv_sec, 1);
  if (clock_gettime(CLOCK_REALTIME, &ts) != 0)
  {
    perror("clock_gettime");
    return 1;
  }
  failed |= check("clock_gettime", ts.tv_sec, 1);
  return failed;
}

static int check_probes(void)
{
  size_t i;
  int failed = 0;

  for (i = 0; i < PROBE_COUNT; i++)
  {
    time_t value = 0;

    if (probes[i].fn(&value) != 0)
    {
      fprintf(stderr, "%s failed\n", probes[i].name);
      return 1;
    }
    failed |= check(probes[i].name, value, !expect_probe_real);
  }
  return failed;
}

static void *worker(void *arg)
{
  int i;

  (void)arg;
  for (i = 0; i < ITERATIONS; i++)
  {
    if (check_direct() != 0 || check_probes() != 0)
    {
      return (void *)1;
    }
  }
  return NULL;
}

int main(void)
{
  const char *path = getenv("EXCLUDE_LIBS_PROBE");
  const char *expect = getenv("EXPECT_PROBE_REAL");
  pthread_t threads[THREADS];
  void *handle;
  size_t i;
  int failed = 0;

  if (path == NULL)
  {
    path = "./exclude_libs_probe.so";
  }
  expect_probe_real = (expect != NULL && expect[0] == '1');

  handle = dlopen(path, RTLD_NOW);
  if (handle == NULL)
  {
    fprintf(stderr, "dlopen(%s): %s\n", path, dlerror());
    return 2;
  }
  for (i = 0; i < PROBE_COUNT; i++)
  {
    *(void **)&probes[i].fn = dlsym(handle, probes[i].name);
    if (probes[i].fn == NULL)
    {
      fprintf(stderr, "dlsym(%s): %s\n", probes[i].name, dlerror());
      return 2;
    }
  }

  if (check_direct() != 0 || check_probes() != 0)
  {
    return 1;
  }

  for (i = 0; i < THREADS; i++)
  {
    if (pthread_create(&threads[i], NULL, worker, NULL) != 0)
    {
      perror("pthread_create");
      return 2;
    }
  }
  for (i = 0; i < THREADS; i++)
  {
    void *result = NULL;

    pthread_join(threads[i], &result);
    failed |= (result != NULL);
  }
  return failed;
}

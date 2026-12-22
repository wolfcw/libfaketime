#ifndef __APPLE__
#define _GNU_SOURCE
#endif
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#if defined(__linux__) && defined(__has_include)
#if __has_include(<threads.h>)
#include <threads.h>
#define HAVE_C11_THREADS 1
#endif
#endif

#ifndef HAVE_C11_THREADS
int main(void)
{
  puts("cnd_timedwait unavailable");
  return EXIT_SUCCESS;
}
#else
/* A C11 deadline comes from the faked TIME_UTC clock, so libfaketime has to
 * convert it before the kernel sees it. Unconverted, a fake time in the past
 * makes every wait time out at once and one in the future blocks for the whole
 * offset; the alarm turns the latter into a failure instead of a hang. */

static cnd_t cond;
static mtx_t mutex;
static int signalled;

static long long elapsed_ms(const struct timespec *before)
{
  struct timespec after;

  clock_gettime(CLOCK_MONOTONIC, &after);
  return (after.tv_sec - before->tv_sec) * 1000LL +
         (after.tv_nsec - before->tv_nsec) / 1000000LL;
}

static void deadline_in(struct timespec *deadline, long ms)
{
  timespec_get(deadline, TIME_UTC);
  deadline->tv_sec += ms / 1000;
  deadline->tv_nsec += (ms % 1000) * 1000000L;
  if (deadline->tv_nsec >= 1000000000L)
  {
    deadline->tv_sec++;
    deadline->tv_nsec -= 1000000000L;
  }
}

static int check_timeout(void)
{
  struct timespec before, deadline;
  long long elapsed;
  int result;

  clock_gettime(CLOCK_MONOTONIC, &before);
  deadline_in(&deadline, 200);
  mtx_lock(&mutex);
  result = cnd_timedwait(&cond, &mutex, &deadline);
  mtx_unlock(&mutex);
  elapsed = elapsed_ms(&before);
  if (result != thrd_timedout || elapsed < 50 || elapsed > 2000)
  {
    fprintf(stderr, "200 ms wait returned %d after %lld ms\n", result, elapsed);
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}

static int signal_later(void *unused)
{
  (void)unused;
  thrd_sleep(&(struct timespec){0, 50000000L}, NULL);
  mtx_lock(&mutex);
  signalled = 1;
  cnd_signal(&cond);
  mtx_unlock(&mutex);
  return 0;
}

static int check_signal(void)
{
  struct timespec deadline;
  thrd_t thread;
  int result = thrd_success;

  if (thrd_create(&thread, signal_later, NULL) != thrd_success)
    return EXIT_FAILURE;
  deadline_in(&deadline, 2000);
  mtx_lock(&mutex);
  while (!signalled && result == thrd_success)
    result = cnd_timedwait(&cond, &mutex, &deadline);
  mtx_unlock(&mutex);
  thrd_join(thread, NULL);
  if (!signalled || result != thrd_success)
  {
    fprintf(stderr, "signalled wait returned %d\n", result);
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}

static int check_past_deadline(void)
{
  struct timespec before, deadline;
  int result;

  clock_gettime(CLOCK_MONOTONIC, &before);
  timespec_get(&deadline, TIME_UTC);
  deadline.tv_sec -= 1;
  mtx_lock(&mutex);
  result = cnd_timedwait(&cond, &mutex, &deadline);
  mtx_unlock(&mutex);
  if (result != thrd_timedout || elapsed_ms(&before) > 500)
  {
    fprintf(stderr, "past deadline returned %d\n", result);
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}

int main(void)
{
  alarm(10);
  if (cnd_init(&cond) != thrd_success || mtx_init(&mutex, mtx_plain) != thrd_success)
    return EXIT_FAILURE;
  if (check_timeout() != EXIT_SUCCESS ||
      check_signal() != EXIT_SUCCESS ||
      check_past_deadline() != EXIT_SUCCESS)
    return EXIT_FAILURE;
  puts("cnd_timedwait deadlines passed");
  return EXIT_SUCCESS;
}
#endif

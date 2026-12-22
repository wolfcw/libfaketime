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

static void monotonic_now(struct timespec *now)
{
  if (clock_gettime(CLOCK_MONOTONIC, now) != 0 ||
      now->tv_nsec < 0 || now->tv_nsec >= 1000000000L)
  {
    fprintf(stderr, "failed to read the monotonic clock\n");
    exit(EXIT_FAILURE);
  }
}

static long long elapsed_ms(const struct timespec *before)
{
  struct timespec after;

  monotonic_now(&after);
  return ((long long)after.tv_sec - before->tv_sec) * 1000LL +
         (after.tv_nsec - before->tv_nsec) / 1000000LL;
}

static void deadline_in(struct timespec *deadline, long ms)
{
  if (timespec_get(deadline, TIME_UTC) != TIME_UTC ||
      deadline->tv_nsec < 0 || deadline->tv_nsec >= 1000000000L)
  {
    fprintf(stderr, "failed to read TIME_UTC\n");
    exit(EXIT_FAILURE);
  }
  deadline->tv_sec += ms / 1000;
  deadline->tv_nsec += (ms % 1000) * 1000000L;
  if (deadline->tv_nsec >= 1000000000L)
  {
    deadline->tv_sec++;
    deadline->tv_nsec -= 1000000000L;
  }
}

static int check_timeout(long min_elapsed_ms)
{
  struct timespec before, deadline;
  long long elapsed;
  int result;

  mtx_lock(&mutex);
  monotonic_now(&before);
  deadline_in(&deadline, 200);
  do
    result = cnd_timedwait(&cond, &mutex, &deadline);
  while (result == thrd_success);
  elapsed = elapsed_ms(&before);
  mtx_unlock(&mutex);
  if (result != thrd_timedout || elapsed < min_elapsed_ms || elapsed > 3000)
  {
    fprintf(stderr, "200 ms wait returned %d after %lld ms\n", result, elapsed);
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}

static int signal_later(void *unused)
{
  (void)unused;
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

  mtx_lock(&mutex);
  if (thrd_create(&thread, signal_later, NULL) != thrd_success)
  {
    mtx_unlock(&mutex);
    return EXIT_FAILURE;
  }
  deadline_in(&deadline, 2000);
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

  monotonic_now(&before);
  deadline_in(&deadline, 0);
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

static int check_invalid_deadline(void)
{
  struct timespec deadline;
  int result;

  deadline_in(&deadline, 0);
  deadline.tv_nsec = 1000000000L;
  mtx_lock(&mutex);
  result = cnd_timedwait(&cond, &mutex, &deadline);
  mtx_unlock(&mutex);
  if (result != thrd_error)
  {
    fprintf(stderr, "invalid deadline returned %d\n", result);
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}

int main(int argc, char **argv)
{
  struct timespec now;

  alarm(10);
  if (argc != 3)
    return EXIT_FAILURE;
  deadline_in(&now, 0);
  long long expected = strtoll(argv[1], NULL, 10);
  if (now.tv_sec < expected - 10 || now.tv_sec > expected + 10)
  {
    fprintf(stderr, "TIME_UTC returned %lld, expected about %lld\n",
            (long long)now.tv_sec, expected);
    return EXIT_FAILURE;
  }

  if (cnd_init(&cond) != thrd_success || mtx_init(&mutex, mtx_plain) != thrd_success)
    return EXIT_FAILURE;
  if (check_timeout(strtol(argv[2], NULL, 10)) != EXIT_SUCCESS ||
      check_signal() != EXIT_SUCCESS ||
      check_past_deadline() != EXIT_SUCCESS ||
      check_invalid_deadline() != EXIT_SUCCESS)
    return EXIT_FAILURE;
  mtx_destroy(&mutex);
  cnd_destroy(&cond);
  alarm(0);
  puts("cnd_timedwait deadlines passed");
  return EXIT_SUCCESS;
}
#endif

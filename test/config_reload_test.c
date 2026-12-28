/*
 * Re-reading FAKETIME_TIMESTAMP_FILE must never hand out the real time.
 *
 * Run with FAKETIME_TIMESTAMP_FILE naming a file that holds
 * "@2000-01-01 00:00:00" and FAKETIME_NO_CACHE=1, so that every clock read
 * re-reads the file. Every result must be in the year 2000, except in the
 * unset mode once the variable no longer names the file.
 *
 *   threads  several threads read the clock at once for two seconds
 *   removed  the file is removed while the program runs
 *   emfile   the clock is read while no file descriptor is free
 *   unset    the variable is unset or emptied while the program runs; HOME
 *            must name a writable directory without a .faketimerc
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#define THREADS 8
#define RUN_SECONDS 2

static long real_results;

static int current_year(void)
{
  struct timespec ts;
  struct tm calendar;

  if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return 0;
  return gmtime_r(&ts.tv_sec, &calendar) != NULL ? calendar.tm_year + 1900 : 0;
}

static int is_fake(void)
{
  return current_year() == 2000;
}

static void *reader(void *arg)
{
  struct timespec start, now;
  long real = 0, calls = 0;

  (void)arg;
  clock_gettime(CLOCK_MONOTONIC, &start);
  for (;;)
  {
    if (!is_fake()) real++;
    if ((++calls & 255) == 0)
    {
      clock_gettime(CLOCK_MONOTONIC, &now);
      if (now.tv_sec - start.tv_sec >= RUN_SECONDS) break;
    }
  }
  __atomic_add_fetch(&real_results, real, __ATOMIC_RELAXED);
  return NULL;
}

static int check_threads(void)
{
  pthread_t threads[THREADS];
  int i;

  for (i = 0; i < THREADS; i++)
  {
    if (pthread_create(&threads[i], NULL, reader, NULL) != 0)
    {
      perror("pthread_create");
      return 2;
    }
  }
  for (i = 0; i < THREADS; i++) pthread_join(threads[i], NULL);
  if (real_results != 0)
  {
    fprintf(stderr, "%ld clock reads returned the real time\n", real_results);
    return 1;
  }
  return 0;
}

static int check_removed(void)
{
  const char *path = getenv("FAKETIME_TIMESTAMP_FILE");

  if (path == NULL || !is_fake()) return 2;
  if (unlink(path) != 0)
  {
    perror("unlink");
    return 2;
  }
  if (!is_fake())
  {
    fprintf(stderr, "the clock returned the real time after the file was removed\n");
    return 1;
  }
  return 0;
}

static int check_emfile(void)
{
  struct rlimit limit;
  int fds[256];
  int count = 0, result = 0, i;

  if (!is_fake() || getrlimit(RLIMIT_NOFILE, &limit) != 0) return 2;
  if (limit.rlim_cur > 64) limit.rlim_cur = 64;
  if (setrlimit(RLIMIT_NOFILE, &limit) != 0) return 2;
  while (count < (int)(sizeof(fds) / sizeof(fds[0])) &&
         (fds[count] = open("/dev/null", O_RDONLY)) != -1)
    count++;
  if (errno != EMFILE)
    result = 2;
  else if (!is_fake())
  {
    fprintf(stderr, "the clock returned the real time with no descriptor free\n");
    result = 1;
  }
  for (i = 0; i < count; i++) close(fds[i]);
  return result;
}

static int expect_year(const char *step, int low, int high)
{
  int year = current_year();

  if (year >= low && year <= high) return 0;
  fprintf(stderr, "%s: the clock returned the year %d\n", step, year);
  return 1;
}

static int write_file(const char *path, const char *contents)
{
  FILE *file = fopen(path, "w");

  if (file == NULL) return -1;
  if (fputs(contents, file) == EOF)
  {
    fclose(file);
    return -1;
  }
  return fclose(file);
}

static int check_unset(void)
{
  const char *home = getenv("HOME");
  const char *env = getenv("FAKETIME_TIMESTAMP_FILE");
  char path[4096], user_file[4096];
  int result = 0;

  if (home == NULL || env == NULL || !is_fake()) return 2;
  snprintf(path, sizeof(path), "%s", env);
  snprintf(user_file, sizeof(user_file), "%s/.faketimerc", home);
  /* The first read after an "@" setting can be slightly before the given
   * time, so stay away from the turn of the year. */
  if (write_file(path, "@2000-07-01 00:00:00\n") != 0) return 2;

  unsetenv("FAKETIME_TIMESTAMP_FILE");
  result |= expect_year("variable unset", 2020, 9999);
  setenv("FAKETIME", "@2005-07-01 00:00:00", 1);
  result |= expect_year("FAKETIME set afterwards", 2005, 2005);
  setenv("FAKETIME_TIMESTAMP_FILE", path, 1);
  result |= expect_year("variable set again", 2000, 2000);
  setenv("FAKETIME_TIMESTAMP_FILE", "", 1);
  result |= expect_year("variable empty", 2005, 2005);

  setenv("FAKETIME_TIMESTAMP_FILE", path, 1);
  result |= expect_year("variable set a third time", 2000, 2000);
  if (write_file(user_file, "# no setting\n") != 0) return 2;
  unsetenv("FAKETIME_TIMESTAMP_FILE");
  result |= expect_year("variable unset, blank .faketimerc", 2005, 2005);
  if (write_file(user_file, "@2010-07-01 00:00:00\n") != 0) return 2;
  result |= expect_year("variable unset, .faketimerc", 2010, 2010);
  if (unlink(user_file) != 0) return 2;
  result |= expect_year(".faketimerc removed", 2010, 2010);
  return result;
}

int main(int argc, char **argv)
{
  if (argc != 2) return 2;
  if (strcmp(argv[1], "threads") == 0) return check_threads();
  if (strcmp(argv[1], "removed") == 0) return check_removed();
  if (strcmp(argv[1], "emfile") == 0) return check_emfile();
  if (strcmp(argv[1], "unset") == 0) return check_unset();
  return 2;
}

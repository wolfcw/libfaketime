/* A glibc allocator shim for the clock re-entry reported in #577. */
#include <errno.h>
#include <stdlib.h>
#include <time.h>

extern void *__libc_malloc(size_t size);

static unsigned int reads;
static int clock_failed;
static __thread int reading_clock __attribute__((tls_model("initial-exec")));

void *malloc(size_t size)
{
  int saved_errno = errno;

  if (!reading_clock)
  {
    struct timespec now;

    reading_clock = 1;
    ++reads;
    if (clock_gettime(CLOCK_REALTIME, &now) != 0)
      clock_failed = 1;
    reading_clock = 0;
  }
  errno = saved_errno;
  return __libc_malloc(size);
}

int clockmalloc_startup_ok(void)
{
  return reads != 0 && !clock_failed;
}

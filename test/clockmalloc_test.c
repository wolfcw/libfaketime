#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1 /* Expose RTLD_DEFAULT on glibc versions that gate it. */
#endif

#include <dlfcn.h>
#include <stdio.h>
#include <time.h>

int main(void)
{
  struct timespec now;
  int (*startup_ok)(void) = dlsym(RTLD_DEFAULT, "clockmalloc_startup_ok");

  if (!startup_ok || !startup_ok())
  {
    fputs("allocator probe was not exercised or a startup clock read failed\n",
          stderr);
    return 1;
  }
  if (clock_gettime(CLOCK_REALTIME, &now) != 0 ||
      now.tv_sec != 1592222400 || now.tv_nsec != 0)
  {
    fputs("clock did not return 2020-06-15 12:00:00 UTC after startup\n", stderr);
    return 1;
  }
  return 0;
}

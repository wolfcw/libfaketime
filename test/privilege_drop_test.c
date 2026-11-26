#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

int main(void)
{
  pid_t child;
  int status;
  struct stat st;

  if (geteuid() != 0)
  {
    puts("privilege-drop test requires root");
    return 77;
  }
  if (stat("/", &st) == -1)
  {
    perror("root stat");
    return EXIT_FAILURE;
  }
  child = fork();
  if (child == -1)
  {
    perror("fork");
    return EXIT_FAILURE;
  }
  if (child == 0)
  {
    if (setgid(65534) == -1 || setuid(65534) == -1)
    {
      perror("drop privileges");
      _exit(EXIT_FAILURE);
    }
    if (stat("/", &st) == -1)
    {
      perror("unprivileged stat");
      _exit(EXIT_FAILURE);
    }
    puts("privilege-drop child completed stat");
    _exit(EXIT_SUCCESS);
  }
  if (waitpid(child, &status, 0) != child)
  {
    perror("waitpid");
    return EXIT_FAILURE;
  }
  if (!WIFEXITED(status) || WEXITSTATUS(status) != EXIT_SUCCESS)
  {
    fprintf(stderr, "privilege-drop child failed\n");
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}

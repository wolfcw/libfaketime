#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* The controller is never preloaded; only its fresh exec'd target is faked. */
#define FIRST "2020-01-01 00:00:00"
#define SECOND "2021-01-01 00:00:00"
#define THIRD "2022-01-01 00:00:00"
#define RUNNING "@2020-01-01 00:00:00 x10"
#define T_FIRST INT64_C(1577836800)
#define T_SECOND INT64_C(1609459200)
#define T_THIRD INT64_C(1640995200)
#define T_FILE INT64_C(1546300800)

static pid_t target = -1;
static int control = -1;
static unsigned short port;
static char config_path[] = "/tmp/faketime-network-XXXXXX";
static int config_created;
static pthread_t workers[2];
static unsigned long worker_counts[2];
static int workers_stop;
static int worker_error;

static void *stat_clock_worker(void *arg)
{
  size_t index = (size_t)(uintptr_t)arg;
  while (!__atomic_load_n(&workers_stop, __ATOMIC_RELAXED)) {
    struct stat st;
    struct timespec now;
    if (stat("/", &st) || clock_gettime(CLOCK_REALTIME, &now)) {
      __atomic_store_n(&worker_error, 1, __ATOMIC_RELAXED);
      break;
    }
    __atomic_add_fetch(&worker_counts[index], 1, __ATOMIC_RELAXED);
  }
  return NULL;
}

static void terminate(int sig)
{
  if (target > 0) kill(-target, SIGKILL);
  if (config_created) unlink(config_path);
  _exit(128 + sig);
}

static void cleanup(void)
{
  if (control >= 0) close(control);
  if (target > 0) {
    kill(-target, SIGKILL);
    while (waitpid(-1, NULL, 0) > 0 || errno == EINTR) { }
  }
  if (config_created) unlink(config_path);
}

static void fail(const char *message)
{
  fprintf(stderr, "%s (errno=%d: %s)\n", message, errno, strerror(errno));
  exit(1);
}

static void pause_ms(long milliseconds)
{
  struct timespec delay = { milliseconds / 1000, (milliseconds % 1000) * 1000000 };
  while (nanosleep(&delay, &delay) < 0 && errno == EINTR) { }
}

static int send_bytes(int fd, const void *data, size_t length)
{
  const char *p = data;
  while (length) {
    ssize_t n = send(fd, p, length, MSG_NOSIGNAL);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return -1;
    p += n;
    length -= (size_t)n;
  }
  return 0;
}

static int read_reply(int fd, int64_t *value)
{
  char *p = (char *)value;
  size_t remaining = sizeof(*value);
  while (remaining) {
    struct pollfd item = { fd, POLLIN, 0 };
    int ready;
    do { ready = poll(&item, 1, 2000); } while (ready < 0 && errno == EINTR);
    if (ready <= 0) return -1;
    ssize_t n = read(fd, p, remaining);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return -1;
    p += n;
    remaining -= (size_t)n;
  }
  return 0;
}

static int target_main(void)
{
  char command;
  while (read(STDIN_FILENO, &command, 1) == 1) {
    int64_t reply;
    if (command == 'F') {
      pid_t child = fork();
      if (child < 0) return 2;
      if (child > 0) _exit(0);
      reply = 1;
    } else if (command == 'W') {
      for (size_t i = 0; i < sizeof(workers) / sizeof(workers[0]); ++i)
        if (pthread_create(&workers[i], NULL, stat_clock_worker, (void *)(uintptr_t)i)) return 2;
      reply = 1;
    } else if (command == 'P' || command == 'Q') {
      if (__atomic_load_n(&worker_error, __ATOMIC_RELAXED)) return 2;
      reply = (int64_t)__atomic_load_n(&worker_counts[command == 'P' ? 0 : 1], __ATOMIC_RELAXED);
    } else if (command == 'J') {
      __atomic_store_n(&workers_stop, 1, __ATOMIC_RELAXED);
      for (size_t i = 0; i < sizeof(workers) / sizeof(workers[0]); ++i)
        if (pthread_join(workers[i], NULL)) return 2;
      if (__atomic_load_n(&worker_error, __ATOMIC_RELAXED)) return 2;
      reply = 1;
    } else if (command == 'T') {
      struct timespec now;
      if (clock_gettime(CLOCK_REALTIME, &now) != 0) return 2;
      reply = (int64_t)now.tv_sec;
    } else if (command == 'S') {
      struct timespec delay = { 0, 400000000L };
      if (nanosleep(&delay, NULL) != 0) return 2;
      reply = 1;
    } else if (command == 'C') {
      struct timespec real, fake;
      int64_t real_ns, fake_ns;
      /* Measure process CPU directly, independently of the interposed clock. */
      do {
        if (syscall(SYS_clock_gettime, CLOCK_PROCESS_CPUTIME_ID, &real)) return 2;
        real_ns = (int64_t)real.tv_sec * 1000000000 + real.tv_nsec;
      } while (real_ns < 40000000);
      if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &fake)) return 2;
      if (syscall(SYS_clock_gettime, CLOCK_PROCESS_CPUTIME_ID, &real)) return 2;
      real_ns = (int64_t)real.tv_sec * 1000000000 + real.tv_nsec;
      fake_ns = (int64_t)fake.tv_sec * 1000000000 + fake.tv_nsec;
      reply = fake_ns * 1000 / real_ns;
    } else {
      return 2;
    }
    if (send_bytes(STDOUT_FILENO, &reply, sizeof(reply)) != 0) return 2;
  }
  return 0;
}

static int64_t query(void)
{
  int64_t result;
  if (send_bytes(control, "T", 1) || read_reply(control, &result))
    fail("target clock query failed or timed out");
  return result;
}

static int64_t real_time(void)
{
  struct timespec now;
  if (clock_gettime(CLOCK_REALTIME, &now)) fail("controller clock");
  return (int64_t)now.tv_sec;
}

static void expect_real_time(const char *stage)
{
  for (int i = 0; i < 100; ++i) {
    int64_t now = query(), real = real_time();
    if (now >= real - 2 && now <= real + 2) return;
    pause_ms(20);
  }
  fprintf(stderr, "%s: clock did not return real time\n", stage);
  exit(1);
}

static void expect_time(int64_t expected, const char *stage)
{
  int64_t value = 0;
  for (int i = 0; i < 100; ++i) {
    value = query();
    if (value == expected) return;
    pause_ms(20);
  }
  fprintf(stderr, "%s: expected %lld, got %lld\n", stage,
          (long long)expected, (long long)value);
  exit(1);
}

static void expect_unchanged(int64_t expected, const char *stage)
{
  /* Observe throughout the window, not only after a possibly transient update. */
  for (int i = 0; i < 20; ++i) {
    int64_t value = query();
    if (value != expected) {
      fprintf(stderr, "%s: expected %lld, got %lld\n", stage,
              (long long)expected, (long long)value);
      exit(1);
    }
    pause_ms(20);
  }
}

static int connect_server(void)
{
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  struct sockaddr_in addr = {0};
  struct timeval timeout = { 2, 0 };
  if (fd < 0) fail("socket");
  if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout))) fail("socket timeout");
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) return fd;
  close(fd);
  return -1;
}

static int wait_server(void)
{
  for (int i = 0; i < 100; ++i) {
    int fd = connect_server();
    if (fd >= 0) return fd;
    pause_ms(20);
  }
  fail("TCP server did not start on loopback");
  return -1;
}

static void frame(int fd, const char *value)
{
  if (send_bytes(fd, value, strlen(value) + 1)) fail("send frame");
}

static void create_config(void)
{
  static const char contents[] = "2019-01-01 00:00:00\n";
  int fd = mkstemp(config_path);
  if (fd < 0) fail("create config file");
  config_created = 1;
  if (write(fd, contents, sizeof(contents) - 1) != (ssize_t)(sizeof(contents) - 1))
    fail("write config file");
  close(fd);
}

static void start_target(const char *program, const char *scenario)
{
  struct sockaddr_in addr = {0};
  socklen_t len = sizeof(addr);
  int pair[2], probe = socket(AF_INET, SOCK_STREAM, 0);
  char port_text[16];
  const char *lib = getenv("FAKETIME_TESTLIB");
  char *lib_copy;
  if (!lib || !*lib) lib = "../src/libfaketime.so.1";
  lib_copy = strdup(lib);
  if (!lib_copy) fail("copy preload library path");
  if (probe < 0) fail("reserve socket");
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (bind(probe, (struct sockaddr *)&addr, sizeof(addr)) ||
      getsockname(probe, (struct sockaddr *)&addr, &len)) fail("reserve port");
  port = ntohs(addr.sin_port);
  close(probe); /* Small unavoidable race: the feature accepts a port, not an fd. */
  snprintf(port_text, sizeof(port_text), "%u", (unsigned)port);
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair)) fail("socketpair");
  target = fork();
  if (target < 0) fail("fork target");
  if (target == 0) {
    close(pair[0]);
    if (setsid() < 0 || dup2(pair[1], STDIN_FILENO) < 0 ||
        dup2(pair[1], STDOUT_FILENO) < 0) _exit(126);
    if (pair[1] > STDOUT_FILENO) close(pair[1]);
    if (clearenv() || setenv("TZ", "UTC", 1) || setenv("HOME", "/nonexistent", 1) ||
        setenv("LD_PRELOAD", lib_copy, 1) || setenv("FAKETIME_SERVER_PORT", port_text, 1) ||
        setenv("FAKETIME_NO_CACHE", "1", 1) ||
        setenv("FAKETIME_DONT_FAKE_MONOTONIC", "1", 1)) _exit(126);
    if (!strcmp(scenario, "remote_binding") && setenv("FAKETIME_REMOTE_ENABLED", "1", 1)) _exit(126);
    if (!strcmp(scenario, "disabled_remote_binding") && setenv("FAKETIME_REMOTE_ENABLED", "0", 1)) _exit(126);
    if (!strcmp(scenario, "non_one_remote_binding") && setenv("FAKETIME_REMOTE_ENABLED", "true", 1)) _exit(126);
    if (!strcmp(scenario, "environment_precedence") && setenv("FAKETIME", FIRST, 1)) _exit(126);
    if (!strcmp(scenario, "file_fallback") && setenv("FAKETIME_TIMESTAMP_FILE", config_path, 1)) _exit(126);
    if (!strcmp(scenario, "follow_no_cache") &&
      (setenv("FAKETIME_FOLLOW_FILE", config_path, 1) ||
       setenv("FAKETIME_FOLLOW_ABSOLUTE", "1", 1))) _exit(126);
    execl(program, program, "--target", (char *)NULL);
    _exit(127);
  }
  free(lib_copy);
  close(pair[1]);
  control = pair[0];
}

static void check_binding(int remote)
{
  FILE *fp = fopen("/proc/net/tcp", "r");
  char line[512];
  unsigned address, candidate_port, state;
  if (!fp) fail("open /proc/net/tcp");
  while (fgets(line, sizeof(line), fp)) {
    if (sscanf(line, " %*d: %x:%x %*x:%*x %x", &address, &candidate_port, &state) == 3 &&
        candidate_port == port && state == 0x0a) {
      fclose(fp);
      if ((remote && address == 0) || (!remote && (address & 0xff) == 127)) return;
      fprintf(stderr, "unexpected listen address %08x, remote=%d\n", address, remote);
      exit(1);
    }
  }
  fclose(fp);
  fail("listening socket not found in /proc/net/tcp");
}

static void test_transitions(int fd)
{
  frame(fd, FIRST);
  expect_time(T_FIRST, "first freeze");
  frame(fd, "not a valid time specification");
  expect_unchanged(T_FIRST, "invalid frame must be ignored");
  frame(fd, "STOP_FAKING");
  expect_real_time("STOP_FAKING");
  frame(fd, FIRST);
  expect_time(T_FIRST, "same frame resumes after STOP_FAKING");
  frame(fd, SECOND);
  expect_time(T_SECOND, "resume faking");

  frame(fd, RUNNING);
  int started = 0;
  for (int i = 0; i < 100; ++i) {
    int64_t value = query();
    if (value >= T_FIRST && value <= T_FIRST + 3) { started = 1; break; }
    pause_ms(20);
  }
  if (!started) fail("running clock frame was not applied");
  pause_ms(700);
  int64_t before = query();
  if (before < T_FIRST + 4 || before > T_FIRST + 30) fail("running clock did not start");
  frame(fd, RUNNING);
  int64_t after = before;
  for (int i = 0; i < 50; ++i) {
    pause_ms(20);
    after = query();
    if (after < before) fail("duplicate frame restarted the running clock");
  }
  if (after < before + 4) fail("running clock stopped after duplicate frame");
}

static void test_invalid_frames(int fd)
{
  static const char *const invalid[] = {
    FIRST " trailing", FIRST ".", FIRST ".123junk", FIRST " x2junk",
    "2021-02-29 00:00:00", "2020-04-31 00:00:00", "2020-01-01 24:00:00",
    FIRST " xnan", FIRST " xinf", "+nan", "+inf", FIRST " i-inf",
    "+1e309", "+1e30d", FIRST " x1e309", FIRST " i1e30",
    "+9223372036854775807"
  };
  frame(fd, FIRST);
  expect_time(T_FIRST, "invalid-frame baseline");
  for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
    frame(fd, invalid[i]);
    expect_unchanged(T_FIRST, invalid[i]);
    /* A following valid frame proves the invalid frame was consumed. */
    frame(fd, SECOND);
    expect_time(T_SECOND, "valid frame after invalid frame");
    frame(fd, FIRST);
    expect_time(T_FIRST, "restore invalid-frame baseline");
  }
}

static int64_t command_reply(char command)
{
  int64_t result;
  if (send_bytes(control, &command, 1) || read_reply(control, &result))
    fail("target command failed or timed out");
  return result;
}

static void set_follow_mtime(int64_t seconds)
{
  struct timespec times[2] = { { (time_t)seconds, 0 }, { (time_t)seconds, 0 } };
  if (utimensat(AT_FDCWD, config_path, times, 0)) fail("set follow file mtime");
}

static void test_follow_no_cache(int fd)
{
  int64_t actual;
  set_follow_mtime(T_FILE);
  frame(fd, "%");
  expect_time(T_FILE, "network follow initial mtime");
  /* Do not resend the frame: each clock read must re-evaluate the file. */
  set_follow_mtime(T_SECOND);
  actual = query();
  if (actual != T_SECOND) {
    fprintf(stderr, "network follow updated mtime: expected %lld, got %lld\n",
            (long long)T_SECOND, (long long)actual);
    exit(1);
  }
  set_follow_mtime(T_THIRD);
  actual = query();
  if (actual != T_THIRD) {
    fprintf(stderr, "network follow second mtime update: expected %lld, got %lld\n",
            (long long)T_THIRD, (long long)actual);
    exit(1);
  }
  expect_unchanged(T_THIRD, "network follow absolute remains frozen");
}

static void test_concurrent_updates(int fd)
{
  if (command_reply('W') != 1) fail("start stat/clock workers");
  int64_t before[2] = { 0, 0 };
  for (int i = 0; i < 100 && (!before[0] || !before[1]); ++i) {
    before[0] = command_reply('P');
    before[1] = command_reply('Q');
    if (!before[0] || !before[1]) pause_ms(10);
  }
  if (!before[0] || !before[1]) fail("stat/clock workers did not start");
  for (int i = 0; i < 24; ++i) {
    int64_t expected = i % 2 ? T_SECOND : T_FIRST;
    int observed = 0;
    frame(fd, i % 2 ? "@" SECOND " i0.000001" : "@" FIRST);
    for (int j = 0; j < 100; ++j) {
      int64_t now = query();
      if (now >= expected && now < expected + 3600) { observed = 1; break; }
      pause_ms(10);
    }
    if (!observed) fail("concurrent @/i update was not applied");
    int64_t after[2] = { 0, 0 };
    for (int j = 0; j < 100; ++j) {
      after[0] = command_reply('P');
      after[1] = command_reply('Q');
      if (after[0] > before[0] && after[1] > before[1]) break;
      pause_ms(10);
    }
    if (after[0] <= before[0] || after[1] <= before[1])
      fail("stat/clock workers made no progress during updates");
    before[0] = after[0];
    before[1] = after[1];
  }
  if (command_reply('J') != 1) fail("join stat/clock workers");
}

static void expect_sleep(int fast)
{
  struct timespec start, end;
  if (clock_gettime(CLOCK_MONOTONIC, &start)) fail("start sleep timing");
  if (command_reply('S') != 1) fail("target nanosleep failed");
  if (clock_gettime(CLOCK_MONOTONIC, &end)) fail("finish sleep timing");
  int64_t elapsed = ((int64_t)end.tv_sec - start.tv_sec) * 1000000000 +
                    end.tv_nsec - start.tv_nsec;
  if ((fast && elapsed >= 250000000) || (!fast && (elapsed < 300000000 || elapsed > 1800000000))) {
    fprintf(stderr, "%s nanosleep: elapsed %lld ns\n", fast ? "x10" : "stopped", (long long)elapsed);
    exit(1);
  }
}

static void expect_cpu_rate(int accelerated)
{
  int64_t ratio = command_reply('C');
  if ((accelerated && (ratio < 8000 || ratio > 11000)) ||
      (!accelerated && (ratio < 800 || ratio > 1100))) {
    fprintf(stderr, "%s process CPU rate: %lld/1000\n",
            accelerated ? "x10" : "stopped", (long long)ratio);
    exit(1);
  }
}

static void test_stop_rate(int fd)
{
  frame(fd, RUNNING);
  int started = 0;
  for (int i = 0; i < 100; ++i) {
    int64_t value = query();
    if (value >= T_FIRST && value <= T_FIRST + 3) { started = 1; break; }
    pause_ms(20);
  }
  if (!started) fail("x10 clock frame was not applied");
  expect_sleep(1);
  expect_cpu_rate(1);
  frame(fd, "STOP_FAKING");
  expect_real_time("STOP_FAKING after x10");
  expect_sleep(0);
  expect_cpu_rate(0);
}

static void test_framing(int fd)
{
  int other = wait_server();
  frame(fd, FIRST);
  expect_time(T_FIRST, "initial frame");
  if (send_bytes(fd, SECOND, strlen(SECOND))) fail("partial frame");
  expect_unchanged(T_FIRST, "unterminated frame");
  frame(other, THIRD);
  expect_time(T_THIRD, "second client while first is partial");
  if (send_bytes(fd, "", 1)) fail("finish partial frame");
  expect_time(T_SECOND, "completed partial frame");
  static const char valid_then_invalid[] = FIRST "\0" "not a valid time specification";
  if (send_bytes(other, valid_then_invalid, sizeof(valid_then_invalid))) fail("coalesced valid and invalid frames");
  expect_time(T_FIRST, "valid coalesced frame before invalid frame");
  static const char combined[] = FIRST "\0" THIRD;
  if (send_bytes(other, combined, sizeof(combined))) fail("coalesced frames");
  expect_time(T_THIRD, "last coalesced frame");
  close(other);
}

static void test_oversize(int fd)
{
  char block[4096];
  frame(fd, FIRST);
  expect_time(T_FIRST, "initial frame");
  memset(block, 'X', sizeof(block));
  /* The server may close a client as soon as the frame becomes too large. */
  for (int i = 0; i < 256; ++i) if (send_bytes(fd, block, sizeof(block))) break;
  (void)send_bytes(fd, "", 1);
  close(fd);
  expect_unchanged(T_FIRST, "oversize frame must not change time");
  fd = wait_server();
  frame(fd, SECOND);
  expect_time(T_SECOND, "valid frame after oversized client");
  close(fd);
}

static void test_fork(void)
{
  int64_t ack;
  if (send_bytes(control, "F", 1) || read_reply(control, &ack) || ack != 1)
    fail("forked target did not respond");
  int status;
  if (waitpid(target, &status, 0) != target || !WIFEXITED(status) || WEXITSTATUS(status))
    fail("original target did not exit cleanly");
  (void)query(); /* Child is still alive and can call the faked clock. */
  for (int i = 0; i < 20; ++i) {
    int fd = connect_server();
    if (fd >= 0) {
      close(fd);
      fail("server remains reachable after parent exit with forked child alive");
    }
    pause_ms(20);
  }
}

int main(int argc, char **argv)
{
  if (argc == 2 && !strcmp(argv[1], "--target")) return target_main();
  if (argc != 2) { fprintf(stderr, "usage: %s SCENARIO\n", argv[0]); return 2; }
  signal(SIGPIPE, SIG_IGN);
  signal(SIGTERM, terminate);
  if (prctl(PR_SET_CHILD_SUBREAPER, 1) || atexit(cleanup)) fail("initialize cleanup");
  if (!strcmp(argv[1], "file_fallback") || !strcmp(argv[1], "follow_no_cache")) create_config();
  start_target(argv[0], argv[1]);
  (void)query(); /* Trigger lazy libfaketime initialization, if any. */
  int fd = wait_server();
  if (!strcmp(argv[1], "default_binding") || !strcmp(argv[1], "disabled_remote_binding") ||
      !strcmp(argv[1], "non_one_remote_binding")) {
    check_binding(0);
  } else if (!strcmp(argv[1], "remote_binding")) {
    check_binding(1);
  } else if (!strcmp(argv[1], "transitions")) {
    test_transitions(fd);
  } else if (!strcmp(argv[1], "invalid_frames")) {
    test_invalid_frames(fd);
  } else if (!strcmp(argv[1], "stop_rate")) {
    test_stop_rate(fd);
  } else if (!strcmp(argv[1], "concurrent_updates")) {
    test_concurrent_updates(fd);
  } else if (!strcmp(argv[1], "follow_no_cache")) {
    test_follow_no_cache(fd);
  } else if (!strcmp(argv[1], "environment_precedence")) {
    expect_time(T_FIRST, "environment value");
    frame(fd, SECOND);
    expect_unchanged(T_FIRST, "environment precedence");
  } else if (!strcmp(argv[1], "file_fallback")) {
    expect_time(T_FILE, "file fallback before network");
    frame(fd, "not a valid time specification");
    expect_unchanged(T_FILE, "file fallback after invalid frame");
    frame(fd, SECOND);
    expect_time(T_SECOND, "valid network value overrides file");
    frame(fd, "STOP_FAKING");
    expect_real_time("STOP_FAKING overrides file");
    for (int i = 0; i < 20; ++i) {
      int64_t now = query(), real = real_time();
      if (now < real - 2 || now > real + 2) fail("file reapplied after STOP_FAKING");
      pause_ms(20);
    }
    frame(fd, SECOND);
    expect_time(T_SECOND, "same network value resumes after STOP_FAKING over file");
  } else if (!strcmp(argv[1], "framing")) {
    test_framing(fd);
  } else if (!strcmp(argv[1], "oversize")) {
    test_oversize(fd);
    fd = -1;
  } else if (!strcmp(argv[1], "fork")) {
    close(fd);
    fd = -1;
    test_fork();
  } else {
    fail("unknown scenario");
  }
  if (fd >= 0) close(fd);
  return 0;
}
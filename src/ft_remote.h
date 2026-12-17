#ifndef FT_REMOTE_H
#define FT_REMOTE_H

/*
 * Include after BUFFERLEN and dont_fake_thread have been defined.  This file
 * only transports frames; the serialized clock path must drain the queue and
 * validate/apply each frame, including handling STOP_FAKING, in order.
 *
 * init returns true only when the listener is running.  A missing/invalid
 * FAKETIME_SERVER_PORT disables it.  Only FAKETIME_REMOTE_ENABLED=1 permits
 * non-loopback connections.  There is no authentication or encryption.
 * The owner must call cleanup before dlclose, and must not race init/get/
 * cleanup or other library calls with dlclose.  Unloading also requires a
 * libc which unregisters a DSO's pthread_atfork handlers on dlclose (tested
 * with glibc); POSIX does not guarantee this for other implementations.
 *
 * get copies and removes one frame; an undersized or NULL destination leaves
 * it queued.  generation, if non-NULL, receives its nonzero enqueue sequence.
 * The sequence wraps from ULONG_MAX to 1.  pending is only a hint: another
 * consumer may remove a frame before get.
 * Consumers must serialize both dequeue and parser state application.
 *
 * At most FT_REMOTE_QUEUE_SIZE complete frames are retained.  When full,
 * socket reads stop until a consumer dequeues a frame (TCP backpressure).
 * Disconnecting a client discards only its unfinished frame.  Cross-client
 * ordering is the order in which the worker completes frames, not send time.
 * cleanup discards queued and partial frames.  The fork child closes all
 * transport descriptors, drops the inherited queue, and cannot restart it.
 */

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#define FT_REMOTE_CLIENTS 16
#define FT_REMOTE_QUEUE_SIZE 64
#define FT_REMOTE_READ_BUDGET 1024

struct ft_remote_frame
{
  char data[BUFFERLEN];
  unsigned long generation;
};

struct ft_remote_client
{
  int fd;
  char data[BUFFERLEN];
  size_t length;
  bool oversized;
};

/* lifecycle is never acquired by the worker.  state guards all descriptors,
 * queue data and stop flag; neither mutex is held across a socket read. */
static pthread_mutex_t ft_remote_lifecycle = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t ft_remote_state = PTHREAD_MUTEX_INITIALIZER;
static int ft_remote_listener = -1;
static int ft_remote_wake[2] = { -1, -1 };
static struct ft_remote_client ft_remote_clients[FT_REMOTE_CLIENTS];
static struct ft_remote_frame ft_remote_queue[FT_REMOTE_QUEUE_SIZE];
static size_t ft_remote_head;
static size_t ft_remote_count;
static unsigned long ft_remote_generation;
static pthread_t ft_remote_thread;
static bool ft_remote_running;
static bool ft_remote_stopping;
static bool ft_remote_atfork_registered;
static bool ft_remote_fork_child;

static void ft_remote_close_fds(void)
{
  size_t i;

  if (ft_remote_listener >= 0) close(ft_remote_listener);
  ft_remote_listener = -1;
  for (i = 0; i < FT_REMOTE_CLIENTS; i++)
  {
    if (ft_remote_clients[i].fd >= 0) close(ft_remote_clients[i].fd);
    ft_remote_clients[i].fd = -1;
    ft_remote_clients[i].length = 0;
    ft_remote_clients[i].oversized = false;
  }
  if (ft_remote_wake[0] >= 0) close(ft_remote_wake[0]);
  if (ft_remote_wake[1] >= 0) close(ft_remote_wake[1]);
  ft_remote_wake[0] = ft_remote_wake[1] = -1;
}

static void ft_remote_fork_prepare(void)
{
  if (!ft_remote_in_clock) pthread_mutex_lock(&ft_remote_clock_mutex);
  pthread_mutex_lock(&ft_remote_lifecycle);
  pthread_mutex_lock(&ft_remote_state);
}

static void ft_remote_fork_parent(void)
{
  pthread_mutex_unlock(&ft_remote_state);
  pthread_mutex_unlock(&ft_remote_lifecycle);
  if (!ft_remote_in_clock) pthread_mutex_unlock(&ft_remote_clock_mutex);
}

static void ft_remote_fork_child_handler(void)
{
  ft_remote_close_fds();
  ft_remote_head = ft_remote_count = 0;
  ft_remote_running = false;
  ft_remote_stopping = false;
  ft_remote_fork_child = true;
  pthread_mutex_unlock(&ft_remote_state);
  pthread_mutex_unlock(&ft_remote_lifecycle);
  if (!ft_remote_in_clock) pthread_mutex_unlock(&ft_remote_clock_mutex);
}

static int ft_remote_set_fd_flags(int fd)
{
  int flags = fcntl(fd, F_GETFL);
  int descriptor_flags = fcntl(fd, F_GETFD);

  if (flags < 0 || descriptor_flags < 0 ||
      fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0 ||
      fcntl(fd, F_SETFD, descriptor_flags | FD_CLOEXEC) < 0)
  {
    return -1;
  }
  return 0;
}

/* Called with state locked.  A full pipe already represents a wakeup. */
static void ft_remote_signal(void)
{
  char byte = 0;
  ssize_t result;

  if (ft_remote_wake[1] < 0) return;
  do
  {
    result = write(ft_remote_wake[1], &byte, 1);
  } while (result < 0 && errno == EINTR);
}

static void ft_remote_drop_client(size_t index)
{
  pthread_mutex_lock(&ft_remote_state);
  if (ft_remote_clients[index].fd >= 0)
  {
    close(ft_remote_clients[index].fd);
    ft_remote_clients[index].fd = -1;
  }
  ft_remote_clients[index].length = 0;
  ft_remote_clients[index].oversized = false;
  pthread_mutex_unlock(&ft_remote_state);
}

static void ft_remote_accept(void)
{
  size_t i;
  int fd;

  /* Descriptor creation and registration are atomic with respect to fork. */
  pthread_mutex_lock(&ft_remote_state);
#if defined(__linux__) && defined(SOCK_CLOEXEC) && defined(SOCK_NONBLOCK) && defined(_GNU_SOURCE)
  fd = accept4(ft_remote_listener, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
#else
  fd = accept(ft_remote_listener, NULL, NULL);
#endif
  if (fd >= 0)
  {
    for (i = 0; i < FT_REMOTE_CLIENTS; i++)
    {
      if (ft_remote_clients[i].fd < 0) break;
    }
    if (i == FT_REMOTE_CLIENTS || ft_remote_set_fd_flags(fd) < 0)
    {
      close(fd);
    }
    else
    {
      ft_remote_clients[i].fd = fd;
      ft_remote_clients[i].length = 0;
      ft_remote_clients[i].oversized = false;
    }
  }
  pthread_mutex_unlock(&ft_remote_state);
}

static void ft_remote_read_client(size_t index)
{
  struct ft_remote_client *client = &ft_remote_clients[index];
  size_t budget;

  for (budget = 0; budget < FT_REMOTE_READ_BUDGET; budget++)
  {
    char byte;
    ssize_t n;
    bool full;

    pthread_mutex_lock(&ft_remote_state);
    full = ft_remote_count == FT_REMOTE_QUEUE_SIZE || ft_remote_stopping;
    pthread_mutex_unlock(&ft_remote_state);
    if (full) return;

    n = recv(client->fd, &byte, 1, 0);
    if (n < 0 && errno == EINTR) continue;
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
    if (n <= 0)
    {
      ft_remote_drop_client(index);
      return;
    }
    if (byte == '\0')
    {
      if (!client->oversized)
      {
        size_t tail;
        pthread_mutex_lock(&ft_remote_state);
        tail = (ft_remote_head + ft_remote_count) % FT_REMOTE_QUEUE_SIZE;
        client->data[client->length] = '\0';
        memcpy(ft_remote_queue[tail].data, client->data, client->length + 1);
        if (++ft_remote_generation == 0) ++ft_remote_generation;
        ft_remote_queue[tail].generation = ft_remote_generation;
        ft_remote_count++;
        pthread_mutex_unlock(&ft_remote_state);
      }
      client->length = 0;
      client->oversized = false;
    }
    else if (!client->oversized)
    {
      if (client->length < BUFFERLEN - 1)
      {
        client->data[client->length++] = byte;
      }
      else
      {
        client->oversized = true;
      }
    }
  }
}

static void *ft_remote_worker(void *unused)
{
  struct pollfd fds[FT_REMOTE_CLIENTS + 2];
  size_t i;
  (void)unused;
  dont_fake_thread = true;

  for (;;)
  {
    bool stopping, full;
    int result;

    pthread_mutex_lock(&ft_remote_state);
    stopping = ft_remote_stopping;
    full = ft_remote_count == FT_REMOTE_QUEUE_SIZE;
    fds[0].fd = ft_remote_wake[0];
    fds[0].events = POLLIN;
    fds[1].fd = full ? -1 : ft_remote_listener;
    fds[1].events = POLLIN;
    for (i = 0; i < FT_REMOTE_CLIENTS; i++)
    {
      fds[i + 2].fd = full ? -1 : ft_remote_clients[i].fd;
      fds[i + 2].events = POLLIN;
    }
    pthread_mutex_unlock(&ft_remote_state);
    if (stopping) break;

    result = poll(fds, FT_REMOTE_CLIENTS + 2, -1);
    if (result < 0)
    {
      if (errno == EINTR) continue;
      break;
    }
    if (fds[0].revents)
    {
      char buffer[128];
      while (read(fds[0].fd, buffer, sizeof(buffer)) > 0) { }
      continue;
    }
    if (fds[1].revents & POLLIN) ft_remote_accept();
    for (i = 0; i < FT_REMOTE_CLIENTS; i++)
    {
      if (fds[i + 2].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))
      {
        ft_remote_read_client(i);
      }
    }
  }
  return NULL;
}

static bool __attribute__((unused)) ft_remote_init(void)
{
  const char *port_text = getenv("FAKETIME_SERVER_PORT");
  const char *remote = getenv("FAKETIME_REMOTE_ENABLED");
  struct sockaddr_in address;
  unsigned long port = 0;
  const char *p;
  int one = 1;
  int error;
  size_t i;
  bool success = false;

  pthread_mutex_lock(&ft_remote_lifecycle);
  if (ft_remote_fork_child)
  {
    errno = EPERM;
    goto done;
  }
  if (ft_remote_running)
  {
    success = true;
    goto done;
  }
  if (port_text == NULL || *port_text == '\0')
  {
    errno = EINVAL;
    goto done;
  }
  for (p = port_text; *p != '\0'; p++)
  {
    if (*p < '0' || *p > '9' || port > 65535 / 10)
    {
      errno = EINVAL;
      goto done;
    }
    port = port * 10 + (unsigned long)(*p - '0');
    if (port > 65535)
    {
      errno = EINVAL;
      goto done;
    }
  }
  if (port == 0)
  {
    errno = EINVAL;
    goto done;
  }
  if (!ft_remote_atfork_registered)
  {
    error = pthread_atfork(ft_remote_fork_prepare, ft_remote_fork_parent,
                           ft_remote_fork_child_handler);
    if (error != 0)
    {
      errno = error;
      goto done;
    }
    ft_remote_atfork_registered = true;
  }

  pthread_mutex_lock(&ft_remote_state);
  for (i = 0; i < FT_REMOTE_CLIENTS; i++) ft_remote_clients[i].fd = -1;
  ft_remote_head = ft_remote_count = 0;
  ft_remote_stopping = false;
#if defined(__linux__) && defined(SOCK_CLOEXEC) && defined(SOCK_NONBLOCK) && defined(_GNU_SOURCE)
  ft_remote_listener = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
#else
  ft_remote_listener = socket(AF_INET, SOCK_STREAM, 0);
#endif
  if (ft_remote_listener < 0 || ft_remote_set_fd_flags(ft_remote_listener) < 0 ||
#if defined(__linux__) && defined(O_CLOEXEC) && defined(_GNU_SOURCE)
      pipe2(ft_remote_wake, O_CLOEXEC | O_NONBLOCK) < 0 ||
#else
      pipe(ft_remote_wake) < 0 || ft_remote_set_fd_flags(ft_remote_wake[0]) < 0 ||
      ft_remote_set_fd_flags(ft_remote_wake[1]) < 0 ||
#endif
      setsockopt(ft_remote_listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) < 0)
  {
    goto fail;
  }
  memset(&address, 0, sizeof(address));
  address.sin_family = AF_INET;
  address.sin_port = htons((unsigned short)port);
  address.sin_addr.s_addr = htonl(remote != NULL && !strcmp(remote, "1") ?
                                  INADDR_ANY : INADDR_LOOPBACK);
  if (bind(ft_remote_listener, (struct sockaddr *)&address, sizeof(address)) < 0 ||
      listen(ft_remote_listener, FT_REMOTE_CLIENTS) < 0)
  {
    goto fail;
  }
  error = pthread_create(&ft_remote_thread, NULL, ft_remote_worker, NULL);
  if (error != 0)
  {
    errno = error;
    goto fail;
  }
  ft_remote_running = true;
  success = true;
  pthread_mutex_unlock(&ft_remote_state);
  goto done;

fail:
  error = errno;
  ft_remote_close_fds();
  pthread_mutex_unlock(&ft_remote_state);
  errno = error;
done:
  pthread_mutex_unlock(&ft_remote_lifecycle);
  return success;
}

static void __attribute__((unused)) ft_remote_cleanup(void)
{
  pthread_mutex_lock(&ft_remote_lifecycle);
  if (ft_remote_running)
  {
    pthread_mutex_lock(&ft_remote_state);
    ft_remote_stopping = true;
    ft_remote_signal();
    pthread_mutex_unlock(&ft_remote_state);
    pthread_join(ft_remote_thread, NULL);
    pthread_mutex_lock(&ft_remote_state);
    ft_remote_close_fds();
    ft_remote_head = ft_remote_count = 0;
    ft_remote_running = false;
    ft_remote_stopping = false;
    pthread_mutex_unlock(&ft_remote_state);
  }
  pthread_mutex_unlock(&ft_remote_lifecycle);
}

static bool __attribute__((unused)) ft_remote_pending(void)
{
  bool pending;
  pthread_mutex_lock(&ft_remote_state);
  pending = ft_remote_count != 0;
  pthread_mutex_unlock(&ft_remote_state);
  return pending;
}

static bool __attribute__((unused)) ft_remote_get(char *out, size_t size,
                                                   unsigned long *generation)
{
  size_t length;
  bool full;

  pthread_mutex_lock(&ft_remote_state);
  if (ft_remote_count == 0)
  {
    pthread_mutex_unlock(&ft_remote_state);
    return false;
  }
  length = strlen(ft_remote_queue[ft_remote_head].data) + 1;
  if (out == NULL || size < length)
  {
    pthread_mutex_unlock(&ft_remote_state);
    errno = EMSGSIZE;
    return false;
  }
  memcpy(out, ft_remote_queue[ft_remote_head].data, length);
  if (generation != NULL)
  {
    *generation = ft_remote_queue[ft_remote_head].generation;
  }
  full = ft_remote_count == FT_REMOTE_QUEUE_SIZE;
  ft_remote_head = (ft_remote_head + 1) % FT_REMOTE_QUEUE_SIZE;
  ft_remote_count--;
  if (full) ft_remote_signal();
  pthread_mutex_unlock(&ft_remote_state);
  return true;
}

#endif
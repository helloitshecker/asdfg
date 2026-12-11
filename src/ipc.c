#include "paths.h"
#include "player.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

int endpoint(bool server) {
  const char *root = getenv("XDG_RUNTIME_DIR");
  struct sockaddr_un addr = {.sun_family = AF_UNIX};
  char dir[sizeof(addr.sun_path)], lockpath[sizeof(addr.sun_path)];
  if (!root || *root != '/') {
    errno = EINVAL;
    return -1;
  }
  if (snprintf(dir, sizeof(dir), "%s/asdfg", root) >= (int)sizeof(dir) ||
      snprintf(lockpath, sizeof(lockpath), "%s/lock", dir) >=
          (int)sizeof(lockpath) ||
      snprintf(addr.sun_path, sizeof(addr.sun_path), "%s/control", dir) >=
          (int)sizeof(addr.sun_path)) {
    errno = ENAMETOOLONG;
    return -1;
  }
  if (server && mkdir(dir, 0700) < 0 && errno != EEXIST)
    return -1;
  struct stat st;
  if (lstat(dir, &st) < 0)
    return -1;
  if (!S_ISDIR(st.st_mode) || st.st_uid != getuid() || (st.st_mode & 077)) {
    errno = EACCES;
    return -1;
  }
  int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
  if (fd < 0)
    return -1;
  if (server) {
    int lock = open(lockpath, O_CREAT | O_NOFOLLOW | O_RDWR | O_CLOEXEC, 0600);
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB) < 0)
      goto fail;
    // The daemon holds the lock for its entire process lifetime.
    if (unlink(addr.sun_path) < 0 && errno != ENOENT)
      goto fail;
    if (bind(fd, (void *)&addr, sizeof(addr)) < 0 || listen(fd, 32) < 0)
      goto fail;
  } else if (connect(fd, (void *)&addr, sizeof(addr)) < 0)
    goto fail;
  return fd;
fail:
  close(fd);
  return -1;
}

int connect_daemon(bool start) {
  int fd = endpoint(false);
  if (fd >= 0 || !start || (errno != ENOENT && errno != ECONNREFUSED))
    return fd;
  int ready[2];
  if (pipe2(ready, O_CLOEXEC) < 0)
    return -1;
  pid_t pid = fork();
  if (!pid) {
    close(ready[0]);
    if (setsid() < 0)
      _exit(1);
    pid_t child = fork();
    if (child < 0)
      _exit(1);
    if (child)
      _exit(0);
    umask(077);
    int null = open("/dev/null", O_RDWR);
    if (null < 0)
      _exit(1);
    for (int i = 0; i < 3; i++)
      if (dup2(null, i) < 0)
        _exit(1);
    close(null);
    char path[PATH_MAX];
    if (app_path(STATE_HOME, "daemon.log", true, path) == 0) {
      int log = open(
          path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW, 0600);
      if (log >= 0) {
        struct stat st;
        if (fstat(log, &st) == 0 && S_ISREG(st.st_mode)) {
          if (st.st_size > 2 * 1024 * 1024 && ftruncate(log, 0) < 0)
            _exit(1);
          if (dup2(log, STDERR_FILENO) < 0)
            _exit(1);
        }
        close(log);
      }
    }
    _exit(serve(ready[1]));
  }
  close(ready[1]);
  char byte;
  if (pid > 0) {
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {
    }
  }
  while (read(ready[0], &byte, 1) < 0 && errno == EINTR) {
  }
  close(ready[0]);
  // Another client may be finishing startup; give the socket a short grace
  // period instead of reporting a spurious failure.
  for (int attempt = 0; attempt < 100; attempt++) {
    fd = endpoint(false);
    if (fd >= 0)
      return fd;
    usleep(10000);
  }
  return -1;
}

int exchange(int fd, Request request, State *reply) {
  static uint32_t serial;
  request.version = 1;
  request.id = ++serial;
  if (send(fd, &request, sizeof(request), MSG_NOSIGNAL) != sizeof(request) ||
      recv(fd, reply, sizeof(*reply), MSG_TRUNC) != sizeof(*reply) ||
      reply->version != 1 || reply->id != serial)
    return -1;
  return 0;
}

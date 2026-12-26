#include <errno.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>

extern char **environ;
static volatile sig_atomic_t child;

static void forward(int number) {
  if (child > 0) kill(child, number);
}

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: orc-buddy <program> [arguments]\n");
    return 64;
  }
  pid_t pid;
  int error = posix_spawn(&pid, argv[1], NULL, NULL, argv + 1, environ);
  if (error) {
    fprintf(stderr, "%s: %s\n", argv[1], strerror(error));
    return 127;
  }
  child = pid;
  signal(SIGTERM, forward);
  signal(SIGINT, forward);
  int status;
  while (waitpid(pid, &status, 0) < 0)
    if (errno != EINTR) return 1;
  return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

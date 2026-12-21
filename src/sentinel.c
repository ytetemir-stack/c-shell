/*
 * Sentinel: makes sure that Ctrl+C in a loop is never lost.
 *
 * The terminal sends Ctrl+C to the foreground process group. When a short job
 * has just exited, that group is still in the foreground until the shell calls
 * tcsetpgrp(), but nobody alive is left in it: the signal goes nowhere, and
 * `while true; do true; done` keeps running.
 *
 * So while an interactive loop runs, one extra process moves from job to job
 * and stays in the group after the job has exited. It passes SIGINT on to the
 * shell. jobs_wait_foreground() ignores that signal if the job keeps running,
 * because then the job got it too and decided to handle it.
 */
#include "shell.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static pid_t sentinel = 0;
static int life_fd = -1; /* closed when the shell dies: the sentinel exits too */
static pid_t shell_pid;

static void forward(int sig)
{
    int err = errno;
    if (getppid() == shell_pid)
        kill(shell_pid, sig);
    errno = err;
}

static void start(void)
{
    int fds[2];
    if (pipe(fds) < 0)
        return;

    shell_pid = getpid();
    pid_t pid = fork_child();
    if (pid == 0) {
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = forward;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGINT, &sa, NULL);
        unblock_sigint();

        close(fds[1]);
        char c;
        while (read(fds[0], &c, 1) < 0 && errno == EINTR)
            ;
        _exit(0);
    }
    close(fds[0]);
    if (pid < 0) {
        close(fds[1]);
        return; /* the loop works without it */
    }
    fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    life_fd = fds[1];
    sentinel = pid;
}

void sentinel_join(pid_t pgid)
{
    if (sentinel == 0)
        start();
    if (sentinel > 0 && setpgid(sentinel, pgid) < 0 && errno == ESRCH)
        sentinel_stop(); /* somebody killed it; the next job gets a new one */
}

void sentinel_stop(void)
{
    if (sentinel == 0)
        return;
    kill(sentinel, SIGKILL);
    while (waitpid(sentinel, NULL, 0) < 0 && errno == EINTR)
        ;
    close(life_fd);
    life_fd = -1;
    sentinel = 0;
}

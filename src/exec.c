/*
 * Executor: runs parsed pipelines with fork / pipe / dup2 / execvp / waitpid.
 *
 * For a pipeline  a | b | c  the shell:
 *   1. creates n-1 pipes,
 *   2. forks one child per stage; each child puts itself into the job's
 *      process group, resets signal handlers, wires stdin/stdout to the
 *      pipes, applies its redirections and calls execvp,
 *   3. closes every pipe end in the parent (otherwise readers never see EOF),
 *   4. either waits for the job (foreground, terminal handed to the job's
 *      process group) or records it in the job table (background, `&`).
 */
#include "shell.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

int   g_last_status = 0;
bool  g_interactive = false;
int   g_terminal_fd = STDIN_FILENO;
pid_t g_shell_pgid  = 0;
struct termios g_shell_tmodes;

static int open_or_report(const char *path, int flags)
{
    int fd = open(path, flags, 0644);
    if (fd < 0)
        fprintf(stderr, "cshell: %s: %s\n", path, strerror(errno));
    return fd;
}

/* Applies <, >, >>, 2> of one command to the current process. */
static int apply_redirections(const command *c)
{
    if (c->in_file) {
        int fd = open_or_report(c->in_file, O_RDONLY);
        if (fd < 0)
            return -1;
        dup2(fd, STDIN_FILENO);
        close(fd);
    }
    if (c->out_file) {
        int flags = O_WRONLY | O_CREAT | (c->append ? O_APPEND : O_TRUNC);
        int fd = open_or_report(c->out_file, flags);
        if (fd < 0)
            return -1;
        dup2(fd, STDOUT_FILENO);
        close(fd);
    }
    if (c->err_file) {
        int fd = open_or_report(c->err_file, O_WRONLY | O_CREAT | O_TRUNC);
        if (fd < 0)
            return -1;
        dup2(fd, STDERR_FILENO);
        close(fd);
    }
    return 0;
}

static void reset_child_signals(void)
{
    signal(SIGINT,  SIG_DFL);
    signal(SIGQUIT, SIG_DFL);
    signal(SIGTSTP, SIG_DFL);
    signal(SIGTTIN, SIG_DFL);
    signal(SIGTTOU, SIG_DFL);
    signal(SIGCHLD, SIG_DFL);
    signal(SIGPIPE, SIG_DFL);
}

/* A builtin alone in the foreground runs inside the shell itself, so that
 * `cd` and `exit` affect the shell. Redirections are applied temporarily. */
static int run_builtin_in_shell(const command *c)
{
    int saved[3] = { dup(STDIN_FILENO), dup(STDOUT_FILENO), dup(STDERR_FILENO) };
    int status;

    fflush(stdout);
    if (apply_redirections(c) < 0)
        status = 1;
    else
        status = run_builtin(c->argv);
    fflush(stdout);
    fflush(stderr);

    for (int i = 0; i < 3; i++) {
        dup2(saved[i], i);
        close(saved[i]);
    }
    return status;
}

static void exec_child(const command *c)
{
    if (apply_redirections(c) < 0)
        _exit(1);

    if (is_builtin(c->argv[0])) {
        int st = run_builtin(c->argv);
        fflush(stdout);
        _exit(st);
    }

    execvp(c->argv[0], c->argv);

    int err = errno;
    if (err == ENOENT)
        fprintf(stderr, "cshell: %s: command not found\n", c->argv[0]);
    else
        fprintf(stderr, "cshell: %s: %s\n", c->argv[0], strerror(err));
    _exit(err == ENOENT ? 127 : 126);
}

static int run_pipeline(pipeline *pl)
{
    size_t n = pl->ncmds;

    for (size_t i = 0; i < n; i++)
        expand_command(&pl->cmds[i]);

    if (n == 1 && !pl->background && is_builtin(pl->cmds[0].argv[0]))
        return run_builtin_in_shell(&pl->cmds[0]);

    pid_t *pids = xmalloc(n * sizeof(pid_t));
    pid_t pgid = 0;
    int prev_read = -1;

    fflush(stdout);
    fflush(stderr);

    for (size_t i = 0; i < n; i++) {
        int fds[2] = { -1, -1 };
        if (i + 1 < n && pipe(fds) < 0) {
            perror("cshell: pipe");
            if (prev_read >= 0)
                close(prev_read);
            n = i; /* wait for what we already started */
            break;
        }

        pid_t pid = fork();
        if (pid < 0) {
            perror("cshell: fork");
            if (fds[0] >= 0) { close(fds[0]); close(fds[1]); }
            if (prev_read >= 0)
                close(prev_read);
            n = i;
            break;
        }

        if (pid == 0) {
            /* ---- child ---- */
            if (g_interactive) {
                setpgid(0, pgid);              /* pgid 0 -> become leader */
                if (!pl->background)
                    tcsetpgrp(g_terminal_fd, pgid ? pgid : getpid());
            }
            reset_child_signals();

            if (prev_read >= 0) {
                dup2(prev_read, STDIN_FILENO);
                close(prev_read);
            } else if (pl->background && !g_interactive) {
                /* Background jobs must not steal the script's stdin. */
                int devnull = open("/dev/null", O_RDONLY);
                if (devnull >= 0) {
                    dup2(devnull, STDIN_FILENO);
                    close(devnull);
                }
            }
            if (fds[1] >= 0) {
                dup2(fds[1], STDOUT_FILENO);
                close(fds[1]);
                close(fds[0]);
            }
            exec_child(&pl->cmds[i]);
        }

        /* ---- parent ---- */
        if (pgid == 0)
            pgid = pid;
        if (g_interactive)
            setpgid(pid, pgid); /* same call as in the child: avoids a race */
        pids[i] = pid;

        if (prev_read >= 0)
            close(prev_read);
        if (fds[1] >= 0)
            close(fds[1]);
        prev_read = fds[0];
    }

    if (n == 0) {
        free(pids);
        return 1;
    }

    job *j = jobs_add(pgid, pids, n, pl->text);
    free(pids);
    if (!j) {
        /* Table full: still wait so we don't leave zombies behind. */
        int st = 0;
        while (waitpid(-pgid, &st, 0) > 0 || errno == EINTR)
            ;
        return 1;
    }

    if (pl->background) {
        if (g_interactive)
            printf("[%d] %d\n", j->id, (int)pgid);
        return 0;
    }

    if (g_interactive)
        tcsetpgrp(g_terminal_fd, pgid);
    return jobs_wait_foreground(j);
}

int run_list(cmd_list *cl)
{
    next_op prev = NEXT_SEQ;

    for (size_t i = 0; i < cl->len && !g_should_exit; i++) {
        pipeline *pl = &cl->items[i];

        bool skip = (prev == NEXT_AND && g_last_status != 0) ||
                    (prev == NEXT_OR  && g_last_status == 0);
        if (!skip)
            g_last_status = run_pipeline(pl);

        prev = pl->next;
    }
    return g_last_status;
}

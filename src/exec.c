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
volatile sig_atomic_t g_interrupted = 0;
bool  g_drop_line  = false;
int   g_loop_depth = 0;
int   g_unwind     = 0;
bool  g_continue   = false;

/* True when lists and loops must stop: exit, Ctrl+C, a bad expansion, break or
 * continue. */
static bool stopping(void)
{
    return g_should_exit || g_interrupted || g_drop_line || g_unwind > 0;
}

static int open_or_report(const char *path, int flags)
{
    int fd = open(path, flags, 0644);
    if (fd < 0)
        fprintf(stderr, "cshell: %s: %s\n", path, strerror(errno));
    return fd;
}

/* Expands the target, opens it and puts it in place of fd `to`. */
static int redirect(const char *word, int flags, int to)
{
    char *path = expand_string(word, NULL);
    int fd = expansion_failed() ? -1 : open_or_report(path, flags);
    free(path);
    if (fd < 0)
        return -1;
    dup2(fd, to);
    close(fd);
    return 0;
}

/* Applies <, >, >>, 2> of one command to the current process. */
static int apply_redirections(const command *c)
{
    int out_flags = O_WRONLY | O_CREAT | (c->append ? O_APPEND : O_TRUNC);

    if (c->in_file && redirect(c->in_file, O_RDONLY, STDIN_FILENO) < 0)
        return -1;
    if (c->out_file && redirect(c->out_file, out_flags, STDOUT_FILENO) < 0)
        return -1;
    if (c->err_file &&
        redirect(c->err_file, O_WRONLY | O_CREAT | O_TRUNC, STDERR_FILENO) < 0)
        return -1;
    return 0;
}

void unblock_sigint(void)
{
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGINT);
    sigprocmask(SIG_UNBLOCK, &set, NULL);
}

static void reset_child_signals(void)
{
    signal(SIGINT,  SIG_DFL);
    signal(SIGQUIT, SIG_DFL);
    if (g_interactive) {
        signal(SIGTSTP, SIG_DFL);
        signal(SIGTTIN, SIG_DFL);
        signal(SIGTTOU, SIG_DFL);
    }
    signal(SIGCHLD, SIG_DFL);
    signal(SIGPIPE, SIG_DFL);
    unblock_sigint(); /* blocked by fork_child() */
}

/* Performs the NAME=value words of a command. Returns the exit status of the
 * last $(...) in the values, `status` if there was none, -1 if a value could
 * not be expanded. */
static int assign(const command *c, bool export, int status)
{
    for (size_t i = 0; i < c->nassign; i++) {
        size_t n = var_name_len(c->argv[i]);
        char *value = expand_string(c->argv[i] + n + 1, &status);
        if (expansion_failed()) {
            free(value);
            return -1;
        }
        char *name = xstrdup(c->argv[i]);
        name[n] = '\0';
        if (export)
            var_export(name, value);
        else
            var_set(name, value);
        free(name);
        free(value);
    }
    return status;
}

/* `X=1 builtin`: X has the new value only while the builtin runs. */
static int run_builtin_with_env(const command *c, char **argv)
{
    typedef struct { char *name, *old; bool exported; } saved_var;
    saved_var *saved = xmalloc(c->nassign * sizeof *saved);

    for (size_t i = 0; i < c->nassign; i++) {
        char *name = saved[i].name = xstrdup(c->argv[i]);
        name[var_name_len(name)] = '\0';
        const char *old = var_get(name);
        saved[i].old = old ? xstrdup(old) : NULL;
        saved[i].exported = getenv(name) != NULL;
    }
    int status = assign(c, true, 0) < 0 ? 1 : run_builtin(argv);

    for (size_t i = c->nassign; i-- > 0; ) {
        var_unset(saved[i].name);
        if (saved[i].old && saved[i].exported)
            var_export(saved[i].name, saved[i].old);
        else if (saved[i].old)
            var_set(saved[i].name, saved[i].old);
        free(saved[i].name);
        free(saved[i].old);
    }
    free(saved);
    return status;
}

static int run_if(command *c)
{
    int st = run_list(&c->cond);
    if (stopping())
        return st;
    if (st == 0)
        return run_list(&c->body);
    return c->else_body.len ? run_list(&c->else_body) : 0;
}

/* Called after each iteration: must the current loop end? Handles break,
 * continue, exit and Ctrl+C. */
static bool loop_ends(void)
{
    if (g_unwind > 0) {
        g_unwind--;
        if (g_unwind > 0 || !g_continue)
            return true;
        g_continue = false;
    }
    return stopping();
}

static void leave_loop(void)
{
    if (--g_loop_depth == 0)
        sentinel_stop();
}

static int run_while(command *c)
{
    int status = 0;

    g_loop_depth++;
    for (;;) {
        int st = run_list(&c->cond);
        if (!stopping()) {
            if (st != 0)
                break;
            st = run_list(&c->body);
        }
        status = st;
        if (loop_ends())
            break;
    }
    leave_loop();
    return status;
}

static int run_for(command *c)
{
    strvec words = {0};
    int status = 0;

    expand_argv(c, &words);
    if (expansion_failed()) {
        sv_free(&words);
        return 1;
    }
    g_loop_depth++;
    for (size_t i = 0; i < words.len && !stopping(); i++) {
        var_set(c->var, words.items[i]);
        status = run_list(&c->body);
        if (loop_ends())
            break;
    }
    leave_loop();
    sv_free(&words);
    return status;
}

static int run_compound(command *c)
{
    switch (c->kind) {
    case CMD_IF:    return run_if(c);
    case CMD_WHILE: return run_while(c);
    case CMD_FOR:   return run_for(c);
    default:        return run_list(&c->body); /* subshell, already forked */
    }
}

/*
 * fork() with SIGINT blocked. A new child still has the shell's SIGINT handler:
 * a Ctrl+C in that moment would only set a flag in the child's own memory and
 * be lost. The child must call reset_child_signals(), which unblocks it: a
 * pending Ctrl+C then kills the child as it should.
 */
pid_t fork_child(void)
{
    sigset_t block, old;
    sigemptyset(&block);
    sigaddset(&block, SIGINT);
    sigprocmask(SIG_BLOCK, &block, &old);

    pid_t pid = fork();
    if (pid != 0) {
        int err = errno;
        sigprocmask(SIG_SETMASK, &old, NULL);
        errno = err;
    }
    return pid;
}

/*
 * Runs a command inside the shell itself: a builtin alone in the foreground, so
 * that `cd` and `exit` affect the shell, or a foreground `if`, `while` or `for`.
 * Redirections are applied to the shell's own fds and undone afterwards.
 *
 * An argv that expanded to nothing only does its assignments and redirections
 * and gives `empty_status`: 0 for `$UNSET`, the status of the substitution for
 * `$(cmd)`.
 */
static int run_in_shell(command *c, char **argv, int empty_status)
{
    const bool used[3] = { c->in_file, c->out_file, c->err_file };
    int saved[3];
    int status;

    fflush(stdout);
    for (int i = 0; i < 3; i++)
        if (used[i]) /* close-on-exec: commands in a loop must not inherit it */
            saved[i] = fcntl(i, F_DUPFD_CLOEXEC, 10);

    if (apply_redirections(c) < 0)
        status = 1;
    else if (c->kind != CMD_SIMPLE)
        status = run_compound(c);
    else if (argv)
        status = run_builtin_with_env(c, argv);
    else if ((status = assign(c, false, empty_status)) < 0)
        status = 1;
    fflush(stdout);
    fflush(stderr);

    for (int i = 0; i < 3; i++) {
        if (!used[i])
            continue;
        if (saved[i] < 0) {
            close(i); /* it was closed before */
        } else {
            dup2(saved[i], i);
            close(saved[i]);
        }
    }
    return status;
}

/* Runs ( list ), or an `if`, `while` or `for` that is part of a pipeline or in
 * the background. The child is already a copy of the shell, so it just runs the
 * lists. Its cd, export and exit cannot affect the parent. */
static void exec_compound(command *c)
{
    if (apply_redirections(c) < 0)
        _exit(1);
    int st = run_compound(c);
    fflush(stdout);
    _exit(g_should_exit ? g_exit_code : st);
}

/* Runs one stage in a forked child. argv is NULL if it is not expanded yet. */
static void exec_child(command *c, char **argv)
{
    if (c->kind != CMD_SIMPLE)
        exec_compound(c);

    strvec words = {0};
    int empty_status = 0;
    if (!argv) {
        empty_status = expand_argv(c, &words);
        argv = words.items;
        if (expansion_failed())
            _exit(1);
    }
    if (apply_redirections(c) < 0)
        _exit(1);
    empty_status = assign(c, true, empty_status);
    if (empty_status < 0)
        _exit(1);
    if (!argv)
        _exit(empty_status);

    if (is_builtin(argv[0])) {
        int st = run_builtin(argv);
        fflush(stdout);
        _exit(st);
    }

    execvp(argv[0], argv);

    int err = errno;
    if (err == ENOENT)
        fprintf(stderr, "cshell: %s: command not found\n", argv[0]);
    else
        fprintf(stderr, "cshell: %s: %s\n", argv[0], strerror(err));
    _exit(err == ENOENT ? 127 : 126);
}

/* Forks one child per stage. argv is the expanded command line when the
 * pipeline is a single foreground command, otherwise NULL: then each child
 * expands its own words. */
static int run_forked(pipeline *pl, char **argv)
{
    size_t n = pl->ncmds;

    jobs_make_room();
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

        pid_t pid = fork_child();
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
            reset_child_signals(); /* after tcsetpgrp, which needs SIGTTOU ignored */
            /* No job control below this point: whatever the child forks
             * stays in its process group. */
            g_interactive = false;
            g_loop_depth = 0; /* `break` cannot reach the parent's loops */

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
            exec_child(&pl->cmds[i], argv);
        }

        /* ---- parent ---- */
        if (pgid == 0)
            pgid = pid;
        if (g_interactive) {
            setpgid(pid, pgid); /* same call as in the child: avoids a race */
            if (i == 0 && g_loop_depth > 0 && !pl->background)
                sentinel_join(pgid);
        }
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

    if (pl->background) {
        if (g_interactive)
            printf("[%d] %d\n", j->id, (int)pgid);
        return 0;
    }

    if (g_interactive)
        tcsetpgrp(g_terminal_fd, pgid);
    return jobs_wait_foreground(j);
}

static int run_pipeline(pipeline *pl)
{
    if (pl->ncmds > 1 || pl->background || pl->cmds[0].kind == CMD_SUBSHELL)
        return run_forked(pl, NULL);

    command *c = &pl->cmds[0];
    if (c->kind != CMD_SIMPLE)
        return run_in_shell(c, NULL, 0);

    /* A single foreground command: only its expanded name tells whether it
     * is a builtin, so the shell expands it before deciding to fork. */
    strvec words = {0};
    int empty_status = expand_argv(c, &words);

    int status;
    if (expansion_failed())
        status = 1;
    else if (g_interrupted) /* Ctrl+C during a $(...) */
        status = 128 + SIGINT;
    else if (words.len == 0 || is_builtin(words.items[0]))
        status = run_in_shell(c, words.items, empty_status);
    else
        status = run_forked(pl, words.items);
    sv_free(&words);
    return status;
}

int run_list(cmd_list *cl)
{
    next_op prev = NEXT_SEQ;

    for (size_t i = 0; i < cl->len && !stopping(); i++) {
        pipeline *pl = &cl->items[i];

        bool skip = (prev == NEXT_AND && g_last_status != 0) ||
                    (prev == NEXT_OR  && g_last_status == 0);
        if (!skip)
            g_last_status = run_pipeline(pl);

        prev = pl->next;
    }
    return g_last_status;
}

int run_source(const char *src)
{
    cmd_list cl;
    src_status st = parse_source(src, &cl);

    if (st == SRC_INCOMPLETE)
        report_incomplete();
    if (st != SRC_OK)
        return 2;
    int status = run_list(&cl); /* an empty list keeps $? */
    cmd_list_free(&cl);
    return status;
}

/*
 * $(...): the child runs src with stdout connected to a pipe, the shell reads
 * the pipe until every writer has closed it.
 *
 * The child stays in the shell's own process group, so Ctrl+C reaches both:
 * it kills the child and sets g_interrupted in the shell. Ctrl+Z stays
 * ignored in the child, because the shell could not continue without it.
 */
int capture_output(const char *src, sbuf *out)
{
    int fds[2];
    size_t base = out->len;

    if (pipe(fds) < 0) {
        perror("cshell: pipe");
        return 1;
    }
    fflush(stdout);
    fflush(stderr);

    pid_t pid = fork_child();
    if (pid < 0) {
        perror("cshell: fork");
        close(fds[0]);
        close(fds[1]);
        return 1;
    }
    if (pid == 0) {
        g_interactive = false;
        g_loop_depth = 0;
        reset_child_signals();
        close(fds[0]);
        if (fds[1] != STDOUT_FILENO) {
            dup2(fds[1], STDOUT_FILENO);
            close(fds[1]);
        }
        int st = run_source(src);
        fflush(stdout);
        _exit(g_should_exit ? g_exit_code : st);
    }

    close(fds[1]);
    char buf[4096];
    for (;;) {
        ssize_t n = read(fds[0], buf, sizeof buf);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        for (ssize_t i = 0; i < n; i++)
            if (buf[i]) /* a C string cannot hold NUL bytes */
                sb_putc(out, buf[i]);
    }
    close(fds[0]);

    while (out->len > base && out->buf[out->len - 1] == '\n')
        out->buf[--out->len] = '\0';

    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
        ;
    return WIFSIGNALED(st) ? 128 + WTERMSIG(st) : WEXITSTATUS(st);
}

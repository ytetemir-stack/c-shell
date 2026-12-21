/*
 * Entry point: REPL, script mode and `-c` mode, plus shell signal setup.
 *
 *   cshell                interactive if stdin is a terminal, otherwise reads commands from stdin
 *   cshell -c 'cmd'       runs one command line
 *   cshell script.sh      runs a file
 *
 * Input is read line by line. A line that leaves something open (a quote,
 * `if` without `fi`, a trailing `&&`) is joined with the following ones.
 */
#include "shell.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

static void on_sigint(int sig)
{
    (void)sig;
    g_interrupted = 1;
}

/*
 * In interactive mode the shell itself must survive Ctrl+C / Ctrl+Z:
 *  - SIGINT gets a handler WITHOUT SA_RESTART, so a Ctrl+C at the prompt
 *    interrupts getline() and we simply draw a fresh prompt;
 *  - SIGTSTP/SIGTTIN/SIGTTOU/SIGQUIT are ignored.
 * Foreground jobs live in their own process group which owns the terminal,
 * so the kernel delivers Ctrl+C / Ctrl+Z to the job, not to the shell.
 */
static void init_interactive(void)
{
    /* A private copy: `while ...; done < file` replaces fd 0 for a while. */
    g_terminal_fd = fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, 10);

    /* If we were started in the background, wait until we are foreground. */
    while (tcgetpgrp(g_terminal_fd) != (g_shell_pgid = getpgrp()))
        kill(-g_shell_pgid, SIGTTIN);

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_sigint;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; /* no SA_RESTART on purpose */
    sigaction(SIGINT, &sa, NULL);

    signal(SIGQUIT, SIG_IGN);
    signal(SIGTSTP, SIG_IGN);
    signal(SIGTTIN, SIG_IGN);
    signal(SIGTTOU, SIG_IGN);

    /* Become the leader of our own process group and take the terminal. */
    g_shell_pgid = getpid();
    if (setpgid(g_shell_pgid, g_shell_pgid) < 0 && errno != EPERM) {
        perror("cshell: setpgid");
        exit(1);
    }
    g_shell_pgid = getpgrp();
    tcsetpgrp(g_terminal_fd, g_shell_pgid);
    tcgetattr(g_terminal_fd, &g_shell_tmodes);
}

static void print_prompt(void)
{
    char cwd[PATH_MAX];
    const char *user = getenv("USER");
    const char *home = getenv("HOME");

    if (!getcwd(cwd, sizeof cwd))
        strcpy(cwd, "?");

    const char *shown = cwd;
    char buf[PATH_MAX + 2];
    size_t hl = home ? strlen(home) : 0;
    if (hl > 1 && strncmp(cwd, home, hl) == 0 && (cwd[hl] == '/' || cwd[hl] == '\0')) {
        snprintf(buf, sizeof buf, "~%s", cwd + hl);
        shown = buf;
    }

    if (g_last_status == 0)
        printf("\033[1;32m%s\033[0m:\033[1;34m%s\033[0m$ ", user ? user : "cshell", shown);
    else
        printf("\033[1;32m%s\033[0m:\033[1;34m%s\033[0m \033[31m[%d]\033[0m$ ",
               user ? user : "cshell", shown, g_last_status);
    fflush(stdout);
}

static int run_stream(FILE *in)
{
    char *line = NULL;
    size_t cap = 0;
    sbuf src = {0}; /* the lines of a command that is not complete yet */

    for (;;) {
        if (g_interactive && src.len == 0) {
            jobs_reap();
            jobs_report_done();
            print_prompt();
        } else if (g_interactive) {
            fputs("> ", stdout);
            fflush(stdout);
        }

        errno = 0;
        g_interrupted = 0;
        ssize_t n = getline(&line, &cap, in);
        if (n < 0) {
            if (g_interactive && (errno == EINTR || g_interrupted)) {
                /* Ctrl+C at the prompt: drop the input, show a new prompt. */
                clearerr(in);
                putchar('\n');
                g_last_status = 130;
                src.len = 0;
                if (src.buf)
                    src.buf[0] = '\0';
                continue;
            }
            if (src.len > 0) {
                report_incomplete();
                g_last_status = 2;
            }
            break; /* EOF (Ctrl+D) */
        }
        if (n > 0 && line[n - 1] == '\n')
            line[n - 1] = '\0';

        if (src.len > 0)
            sb_putc(&src, '\n');
        sb_puts(&src, line);

        cmd_list cl;
        src_status st = parse_source(src.buf, &cl);
        if (st == SRC_INCOMPLETE)
            continue;
        src.len = 0;
        src.buf[0] = '\0';
        if (st == SRC_ERROR) {
            g_last_status = 2;
            /* Going on in a script could run the body of a broken `if`. */
            if (!g_interactive)
                break;
            continue;
        }

        g_drop_line = false;
        g_last_status = run_list(&cl);
        cmd_list_free(&cl);
        if (g_interactive && g_interrupted) {
            putchar('\n'); /* the terminal echoed ^C; move past it */
            g_last_status = 128 + SIGINT;
        }
        if (g_should_exit)
            break;
    }

    free(line);
    free(src.buf);
    if (g_interactive && !g_should_exit)
        puts("exit");
    return g_should_exit ? g_exit_code : g_last_status;
}

int main(int argc, char **argv)
{
    if (argc >= 3 && strcmp(argv[1], "-c") == 0) {
        g_last_status = run_source(argv[2]);
        jobs_reap();
        return g_should_exit ? g_exit_code : g_last_status;
    }

    if (argc >= 2) {
        FILE *f = fopen(argv[1], "r");
        if (!f) {
            fprintf(stderr, "cshell: %s: %s\n", argv[1], strerror(errno));
            return 127;
        }
        int rc = run_stream(f);
        fclose(f);
        return rc;
    }

    g_interactive = isatty(STDIN_FILENO);
    if (g_interactive)
        init_interactive();

    return run_stream(stdin);
}

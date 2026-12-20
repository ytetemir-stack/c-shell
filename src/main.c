/*
 * Entry point: REPL, script mode and `-c` mode, plus shell signal setup.
 *
 *   cshell                interactive if stdin is a terminal, otherwise reads commands from stdin
 *   cshell -c 'cmd'       runs one command line
 *   cshell script.sh      runs a file line by line
 */
#include "shell.h"

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

static volatile sig_atomic_t got_sigint = 0;

static void on_sigint(int sig)
{
    (void)sig;
    got_sigint = 1;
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
    g_terminal_fd = STDIN_FILENO;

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

/* Lexes, parses and runs one line. */
static void execute_line(const char *line)
{
    token_list tl = {0};
    if (lex(line, &tl) < 0) {
        g_last_status = 2;
        token_list_free(&tl);
        return;
    }
    if (tl.len == 0) {
        token_list_free(&tl);
        return;
    }

    cmd_list cl;
    if (parse(&tl, &cl) < 0) {
        g_last_status = 2;
        token_list_free(&tl);
        return;
    }
    token_list_free(&tl);

    run_list(&cl);
    cmd_list_free(&cl);
}

static int run_stream(FILE *in)
{
    char *line = NULL;
    size_t cap = 0;

    for (;;) {
        if (g_interactive) {
            jobs_reap();
            jobs_report_done();
            print_prompt();
        }

        errno = 0;
        got_sigint = 0;
        ssize_t n = getline(&line, &cap, in);
        if (n < 0) {
            if (g_interactive && (errno == EINTR || got_sigint)) {
                /* Ctrl+C at the prompt: drop the line, show a new prompt. */
                clearerr(in);
                putchar('\n');
                g_last_status = 130;
                continue;
            }
            break; /* EOF (Ctrl+D) */
        }
        if (n > 0 && line[n - 1] == '\n')
            line[n - 1] = '\0';

        execute_line(line);
        if (g_should_exit)
            break;
    }

    free(line);
    if (g_interactive && !g_should_exit)
        puts("exit");
    return g_should_exit ? g_exit_code : g_last_status;
}

int main(int argc, char **argv)
{
    jobs_init();

    if (argc >= 3 && strcmp(argv[1], "-c") == 0) {
        execute_line(argv[2]);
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

/*
 * Builtins: commands that must run inside the shell process itself
 * (cd changes the shell's cwd, exit ends the shell, fg/bg manage jobs).
 */
#include "shell.h"

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

bool g_should_exit = false;
int  g_exit_code   = 0;

static int b_cd(char **argv);
static int b_pwd(char **argv);
static int b_exit(char **argv);
static int b_export(char **argv);
static int b_unset(char **argv);
static int b_jobs(char **argv);
static int b_fg(char **argv);
static int b_bg(char **argv);
static int b_break(char **argv);
static int b_continue(char **argv);
static int b_help(char **argv);

typedef struct {
    const char *name;
    int (*fn)(char **argv);
    const char *usage;
} builtin;

static const builtin BUILTINS[] = {
    { "cd",     b_cd,     "cd [dir | -]        change directory (default: $HOME)" },
    { "pwd",    b_pwd,    "pwd                 print working directory" },
    { "exit",   b_exit,   "exit [code]         leave the shell" },
    { "export", b_export, "export NAME[=VALUE] pass a variable on to commands" },
    { "unset",  b_unset,  "unset NAME          remove a variable" },
    { "jobs",   b_jobs,   "jobs                list background and stopped jobs" },
    { "fg",     b_fg,     "fg [%n]             bring a job to the foreground" },
    { "bg",     b_bg,     "bg [%n]             resume a stopped job in the background" },
    { "break",  b_break,  "break [n]           leave n loops (default: 1)" },
    { "continue", b_continue, "continue [n]        start the next iteration of the n-th loop" },
    { "help",   b_help,   "help                show this list" },
};

#define NBUILTINS (sizeof BUILTINS / sizeof BUILTINS[0])

bool is_builtin(const char *name)
{
    for (size_t i = 0; i < NBUILTINS; i++)
        if (strcmp(name, BUILTINS[i].name) == 0)
            return true;
    return false;
}

int run_builtin(char **argv)
{
    for (size_t i = 0; i < NBUILTINS; i++)
        if (strcmp(argv[0], BUILTINS[i].name) == 0)
            return BUILTINS[i].fn(argv);
    return 127;
}

static int b_cd(char **argv)
{
    const char *dir = argv[1];
    bool print = false;

    if (argv[1] && argv[2]) {
        fputs("cshell: cd: too many arguments\n", stderr);
        return 1;
    }
    if (!dir) {
        dir = var_get("HOME");
        if (!dir) {
            fputs("cshell: cd: HOME not set\n", stderr);
            return 1;
        }
    } else if (strcmp(dir, "-") == 0) {
        dir = var_get("OLDPWD");
        if (!dir) {
            fputs("cshell: cd: OLDPWD not set\n", stderr);
            return 1;
        }
        print = true;
    }

    char old[PATH_MAX];
    if (!getcwd(old, sizeof old))
        old[0] = '\0';

    if (chdir(dir) < 0) {
        fprintf(stderr, "cshell: cd: %s: %s\n", dir, strerror(errno));
        return 1;
    }

    char now[PATH_MAX];
    if (getcwd(now, sizeof now)) {
        var_export("PWD", now);
        if (print)
            printf("%s\n", now);
    }
    if (old[0])
        var_export("OLDPWD", old);
    return 0;
}

static int b_pwd(char **argv)
{
    (void)argv;
    char buf[PATH_MAX];
    if (!getcwd(buf, sizeof buf)) {
        perror("cshell: pwd");
        return 1;
    }
    printf("%s\n", buf);
    return 0;
}

static int b_exit(char **argv)
{
    int code = g_last_status;
    if (argv[1]) {
        char *end;
        long v = strtol(argv[1], &end, 10);
        if (*end != '\0') {
            fprintf(stderr, "cshell: exit: %s: numeric argument required\n", argv[1]);
            code = 2;
        } else {
            code = (int)(v & 0xff);
        }
    }
    g_should_exit = true;
    g_exit_code = code;
    return code;
}

static int b_export(char **argv)
{
    if (!argv[1]) {
        extern char **environ;
        for (char **e = environ; *e; e++)
            printf("export %s\n", *e);
        return 0;
    }
    int rc = 0;
    for (int i = 1; argv[i]; i++) {
        size_t n = var_name_len(argv[i]);
        char *eq = argv[i] + n;
        if (n == 0 || (*eq != '=' && *eq != '\0')) {
            fprintf(stderr, "cshell: export: `%s': not a valid name\n", argv[i]);
            rc = 1;
        } else if (*eq == '=') {
            *eq = '\0';
            var_export(argv[i], eq + 1);
            *eq = '=';
        } else {
            var_export(argv[i], NULL);
        }
    }
    return rc;
}

static int b_unset(char **argv)
{
    for (int i = 1; argv[i]; i++)
        var_unset(argv[i]);
    return 0;
}

static int b_jobs(char **argv)
{
    (void)argv;
    jobs_print();
    return 0;
}

/* Parses "%n" or "n"; with no argument picks the most recent job. */
static job *pick_job(const char *cmd, const char *arg)
{
    job *j;
    if (!arg) {
        j = jobs_last();
        if (!j)
            fprintf(stderr, "cshell: %s: no current job\n", cmd);
        return j;
    }
    if (*arg == '%')
        arg++;
    char *end;
    long id = strtol(arg, &end, 10);
    j = (*end == '\0') ? jobs_find((int)id) : NULL;
    if (!j || j->state == JOB_DONE) {
        fprintf(stderr, "cshell: %s: %s: no such job\n", cmd, arg);
        return NULL;
    }
    return j;
}

static int b_fg(char **argv)
{
    if (!g_interactive) {
        fputs("cshell: fg: no job control\n", stderr);
        return 1;
    }
    job *j = pick_job("fg", argv[1]);
    if (!j)
        return 1;
    printf("%s\n", j->text);
    fflush(stdout);
    tcsetpgrp(g_terminal_fd, j->pgid);
    if (j->state == JOB_STOPPED)
        kill(-j->pgid, SIGCONT);
    j->state = JOB_RUNNING;
    return jobs_wait_foreground(j);
}

static int b_bg(char **argv)
{
    if (!g_interactive) {
        fputs("cshell: bg: no job control\n", stderr);
        return 1;
    }
    job *j = pick_job("bg", argv[1]);
    if (!j)
        return 1;
    if (j->state == JOB_STOPPED) {
        kill(-j->pgid, SIGCONT);
        j->state = JOB_RUNNING;
    }
    printf("[%d]  %s &\n", j->id, j->text);
    return 0;
}

/* break and continue only record what to do; run_while() in exec.c does it. */
static int leave_loops(char **argv, bool is_continue)
{
    long n = 1;

    if (argv[1]) {
        char *end;
        n = strtol(argv[1], &end, 10);
        if (*end != '\0' || n < 1) {
            fprintf(stderr, "cshell: %s: %s: positive number required\n", argv[0], argv[1]);
            return 1;
        }
    }
    if (g_loop_depth == 0) {
        fprintf(stderr, "cshell: %s: only meaningful in a loop\n", argv[0]);
        return 0;
    }
    g_unwind = n > g_loop_depth ? g_loop_depth : (int)n;
    g_continue = is_continue;
    return 0;
}

static int b_break(char **argv)
{
    return leave_loops(argv, false);
}

static int b_continue(char **argv)
{
    return leave_loops(argv, true);
}

static int b_help(char **argv)
{
    (void)argv;
    puts("cshell: a small Unix shell\n");
    puts("Builtins:");
    for (size_t i = 0; i < NBUILTINS; i++)
        printf("  %s\n", BUILTINS[i].usage);
    puts("\nSyntax: NAME=value  |  cmd args  |  < > >> 2>  &  ;  &&  ||  ( )  'quotes' \"$VAR\"  $?  $(cmd)  $((1+2))  ~  * ? [a-z]");
    puts("        if ...; then ...; elif ...; else ...; fi  |  while ...; do ...; done\n"
         "        for NAME in words; do ...; done");
    return 0;
}

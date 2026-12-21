/*
 * Job table.
 *
 * Every pipeline the shell launches becomes a job: one process group
 * (in interactive mode) holding one process per pipeline stage.
 * Foreground jobs are waited for right away; background jobs are reaped
 * with WNOHANG before each prompt and reported as "Done".
 */
#include "shell.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#define MAX_JOBS 64

static job *table[MAX_JOBS];

void jobs_init(void)
{
    memset(table, 0, sizeof table);
}

static int free_id(void)
{
    for (int i = 0; i < MAX_JOBS; i++)
        if (!table[i])
            return i;
    return -1;
}

job *jobs_add(pid_t pgid, const pid_t *pids, size_t npids, const char *text)
{
    int slot = free_id();
    if (slot < 0) {
        fputs("cshell: too many jobs\n", stderr);
        return NULL;
    }
    job *j = xmalloc(sizeof *j);
    j->id = slot + 1;
    j->pgid = pgid;
    j->pids = xmalloc(npids * sizeof(pid_t));
    memcpy(j->pids, pids, npids * sizeof(pid_t));
    j->npids = npids;
    j->nalive = npids;
    j->state = JOB_RUNNING;
    j->status = 0;
    j->sigint = false;
    j->text = xstrdup(text ? text : "");
    table[slot] = j;
    return j;
}

job *jobs_find(int id)
{
    if (id < 1 || id > MAX_JOBS)
        return NULL;
    return table[id - 1];
}

job *jobs_last(void)
{
    for (int i = MAX_JOBS - 1; i >= 0; i--)
        if (table[i] && table[i]->state != JOB_DONE)
            return table[i];
    return NULL;
}

void jobs_remove(job *j)
{
    if (!j)
        return;
    table[j->id - 1] = NULL;
    free(j->pids);
    free(j->text);
    free(j);
}

static int status_to_code(int st)
{
    if (WIFEXITED(st))
        return WEXITSTATUS(st);
    if (WIFSIGNALED(st))
        return 128 + WTERMSIG(st);
    return 0;
}

/* Records a wait() result for pid in whatever job owns it. */
static job *mark_status(pid_t pid, int st)
{
    for (int i = 0; i < MAX_JOBS; i++) {
        job *j = table[i];
        if (!j)
            continue;
        for (size_t k = 0; k < j->npids; k++) {
            if (j->pids[k] != pid)
                continue;
            if (WIFSTOPPED(st)) {
                j->state = JOB_STOPPED;
            } else if (WIFCONTINUED(st)) {
                j->state = JOB_RUNNING;
            } else {
                j->pids[k] = 0;
                j->nalive--;
                if (k == j->npids - 1) {
                    j->status = status_to_code(st);
                    j->sigint = WIFSIGNALED(st) && WTERMSIG(st) == SIGINT;
                }
                if (WIFSIGNALED(st) && WTERMSIG(st) != SIGINT &&
                    WTERMSIG(st) != SIGPIPE)
                    fprintf(stderr, "cshell: %s (signal %d)\n",
                            strsignal(WTERMSIG(st)), WTERMSIG(st));
                if (j->nalive == 0)
                    j->state = JOB_DONE;
            }
            return j;
        }
    }
    return NULL;
}

void jobs_reap(void)
{
    int st;
    pid_t pid;
    while ((pid = waitpid(-1, &st, WNOHANG | WUNTRACED | WCONTINUED)) > 0)
        mark_status(pid, st);
}

void jobs_report_done(void)
{
    for (int i = 0; i < MAX_JOBS; i++) {
        job *j = table[i];
        if (j && j->state == JOB_DONE) {
            if (j->status == 0)
                printf("[%d]  Done                    %s\n", j->id, j->text);
            else
                printf("[%d]  Exit %-3d                %s\n", j->id, j->status, j->text);
            jobs_remove(j);
        }
    }
    fflush(stdout);
}

void jobs_print(void)
{
    jobs_reap();
    for (int i = 0; i < MAX_JOBS; i++) {
        job *j = table[i];
        if (!j)
            continue;
        const char *s = j->state == JOB_RUNNING ? "Running" :
                        j->state == JOB_STOPPED ? "Stopped" : "Done";
        printf("[%d]  %-22s  %s\n", j->id, s, j->text);
    }
    fflush(stdout);
    /* Finished jobs are reported once, by `jobs` itself. */
    for (int i = 0; i < MAX_JOBS; i++)
        if (table[i] && table[i]->state == JOB_DONE)
            jobs_remove(table[i]);
}

int jobs_wait_foreground(job *j)
{
    int id = j->id;
    /* Without job control a stopped child is simply waited for: whoever
     * stopped it (our parent shell) will also continue it. */
    int flags = g_interactive ? WUNTRACED : 0;

    while (j->state == JOB_RUNNING) {
        int st;
        pid_t pid = waitpid(-1, &st, flags);
        if (pid < 0) {
            if (errno == EINTR)
                continue;
            /* ECHILD: nothing left to wait for. */
            j->state = JOB_DONE;
            break;
        }
        mark_status(pid, st);
    }

    int code = j->status;

    if (g_interactive) {
        /* Take the terminal back and restore our own terminal modes. */
        tcsetpgrp(g_terminal_fd, g_shell_pgid);
        tcsetattr(g_terminal_fd, TCSADRAIN, &g_shell_tmodes);
        if (j->sigint) {
            putchar('\n');     /* the terminal echoed ^C; move past it */
            g_interrupted = 1; /* do not run the rest of the line */
        }
    }

    if (j->state == JOB_STOPPED) {
        printf("\n[%d]  Stopped                 %s\n", id, j->text);
        fflush(stdout);
        return 128 + SIGTSTP;
    }

    jobs_remove(j);
    return code;
}

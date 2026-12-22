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
#include <time.h>
#include <unistd.h>

static job **table;       /* slot i holds job i+1, or NULL */
static int table_size;

static void jobs_drop_done(void);

static int free_slot(void)
{
    for (int i = 0; i < table_size; i++)
        if (!table[i])
            return i;
    return -1;
}

/* Guarantees a free slot. This is separate from jobs_add because it reaps
 * children: after the fork it could swallow the new job's own exit status. */
void jobs_make_room(void)
{
    if (free_slot() >= 0)
        return;
    jobs_reap();
    if (g_interactive)
        jobs_report_done();
    else
        jobs_drop_done();
    if (free_slot() >= 0)
        return;

    int old = table_size;
    table_size = old ? old * 2 : 16;
    table = xrealloc(table, (size_t)table_size * sizeof *table);
    for (int i = old; i < table_size; i++)
        table[i] = NULL;
}

job *jobs_add(pid_t pgid, const pid_t *pids, size_t npids, const char *text)
{
    int slot = free_slot(); /* jobs_make_room was called */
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
    if (id < 1 || id > table_size)
        return NULL;
    return table[id - 1];
}

job *jobs_last(void)
{
    for (int i = table_size - 1; i >= 0; i--)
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

static void jobs_drop_done(void)
{
    for (int i = 0; i < table_size; i++)
        if (table[i] && table[i]->state == JOB_DONE)
            jobs_remove(table[i]);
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
    for (int i = 0; i < table_size; i++) {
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
    for (int i = 0; i < table_size; i++) {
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
    for (int i = 0; i < table_size; i++) {
        job *j = table[i];
        if (!j)
            continue;
        const char *s = j->state == JOB_RUNNING ? "Running" :
                        j->state == JOB_STOPPED ? "Stopped" : "Done";
        printf("[%d]  %-22s  %s\n", j->id, s, j->text);
    }
    fflush(stdout);
    jobs_drop_done(); /* finished jobs are reported once, by `jobs` itself */
}

#define SIGINT_GRACE_MS 200

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int jobs_wait_foreground(job *j)
{
    int id = j->id;
    /* Without job control a stopped child is simply waited for: whoever
     * stopped it (our parent shell) will also continue it. */
    int flags = g_interactive ? WUNTRACED : 0;
    long long sigint_at = -1;

    while (j->state == JOB_RUNNING) {
        int st;
        pid_t pid = waitpid(-1, &st, flags);
        if (pid < 0 && errno == EINTR) {
            if (g_interrupted) { /* SIGINT from the sentinel */
                g_interrupted = 0;
                sigint_at = now_ms();
            }
            continue;
        }
        if (pid < 0) {
            /* ECHILD: nothing left to wait for. */
            j->state = JOB_DONE;
            break;
        }
        mark_status(pid, st);
    }

    /* The job got the same Ctrl+C. If it goes on (an editor, a REPL), the
     * signal was its own business. If it ends at once, either it quit because
     * of the signal or it was already exiting: both mean "stop the loop". */
    if (sigint_at >= 0 && now_ms() - sigint_at < SIGINT_GRACE_MS)
        g_interrupted = 1;

    int code = j->status;

    if (g_interactive) {
        /* Take the terminal back and restore our own terminal modes. */
        tcsetpgrp(g_terminal_fd, g_shell_pgid);
        tcsetattr(g_terminal_fd, TCSADRAIN, &g_shell_tmodes);
        if (j->sigint)
            g_interrupted = 1; /* do not run the rest of the line */
    }

    if (j->state == JOB_STOPPED) {
        printf("\n[%d]  Stopped                 %s\n", id, j->text);
        fflush(stdout);
        /* A loop would start the next iteration at once: leave all loops. */
        g_unwind = g_loop_depth;
        g_continue = false;
        return 128 + SIGTSTP;
    }

    jobs_remove(j);
    return code;
}

#ifndef SHELL_H
#define SHELL_H

#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>
#include <termios.h>

/* ---------- utils ---------- */

void *xmalloc(size_t n);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);

/* Growing string, always NUL-terminated once something was added. */
typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} sbuf;

void sb_putc(sbuf *b, char c);
void sb_puts(sbuf *b, const char *s);

/* Growing NULL-terminated array of malloc'd strings. */
typedef struct {
    char **items;
    size_t len;
    size_t cap;
} strvec;

void sv_push(strvec *v, char *s); /* takes ownership of s */
void sv_free(strvec *v);

/* ---------- lexer ---------- */

typedef enum {
    TOK_WORD,
    TOK_PIPE,      /* |  */
    TOK_AND,       /* && */
    TOK_OR,        /* || */
    TOK_SEMI,      /* ;  */
    TOK_AMP,       /* &  */
    TOK_LT,        /* <  */
    TOK_GT,        /* >  */
    TOK_GTGT,      /* >> */
    TOK_ERR_GT,    /* 2> */
    TOK_LPAREN,    /* (  */
    TOK_RPAREN,    /* )  */
} token_type;

typedef struct {
    token_type type;
    char *text; /* only for TOK_WORD: the source text, quotes included */
    size_t start, end; /* position in the source line */
} token;

typedef struct {
    token *items;
    size_t len;
    size_t cap;
} token_list;

/* Returns 0 on success, -1 on a syntax error (message already printed). */
int lex(const char *line, token_list *out);
void token_list_free(token_list *tl);
/* p points just after "$("; returns the text after the matching ')', or NULL
 * if there is none (message already printed). */
const char *skip_substitution(const char *p);

/* ---------- parser ---------- */

typedef struct pipeline pipeline;

typedef struct {
    pipeline *items;
    size_t len;
} cmd_list;

typedef enum {
    CMD_SIMPLE,    /* argv */
    CMD_SUBSHELL,  /* ( body ) */
} command_kind;

typedef struct {
    command_kind kind;
    char **argv;      /* NULL-terminated, unexpanded (see expand.c) */
    size_t argc;
    cmd_list body;
    char *in_file;    /* <  */
    char *out_file;   /* > or >> */
    bool append;      /* true for >> */
    char *err_file;   /* 2> */
} command;

typedef enum {
    NEXT_END,  /* last pipeline in the list */
    NEXT_SEQ,  /* ;  run the next one unconditionally */
    NEXT_AND,  /* && run the next one if this one succeeded */
    NEXT_OR,   /* || run the next one if this one failed */
} next_op;

struct pipeline {
    command *cmds;
    size_t ncmds;
    bool background; /* ended with & */
    next_op next;
    char *text;      /* the source text, for the jobs table */
};

/* src is the text the tokens came from. Returns 0 on success, -1 on a syntax
 * error (message already printed). */
int parse(const char *src, const token_list *tl, cmd_list *out);
void cmd_list_free(cmd_list *cl);

/* ---------- expansion ---------- */

/* Expands the words of a command. One word can give zero, one or many
 * arguments. The command is not changed, so it can run again. Returns the
 * exit status of the last $(...), 0 if there was none. */
int expand_argv(const command *c, strvec *out);
/* Expands a word to exactly one string (redirect targets); malloc'd. */
char *expand_string(const char *word);

/* ---------- globbing ---------- */

bool glob_has_magic(const char *pat);           /* has an unescaped * ? or [ */
bool glob_match(const char *pat, const char *s);
char *glob_unescape(const char *pat);           /* removes backslashes; malloc'd */
/* Appends the sorted matches to out; returns how many there were. */
size_t glob_expand(const char *pat, strvec *out);

/* ---------- jobs ---------- */

typedef enum { JOB_RUNNING, JOB_STOPPED, JOB_DONE } job_state;

typedef struct {
    int id;
    pid_t pgid;
    pid_t *pids;
    size_t npids;
    size_t nalive;
    job_state state;
    int status;     /* exit status of the last process in the pipeline */
    bool sigint;    /* that process was killed by SIGINT */
    char *text;
} job;

void jobs_init(void);
job *jobs_add(pid_t pgid, const pid_t *pids, size_t npids, const char *text);
job *jobs_find(int id);
job *jobs_last(void);
void jobs_remove(job *j);
void jobs_reap(void);           /* non-blocking: collect finished background jobs */
void jobs_report_done(void);    /* print "[n] Done ..." and drop finished jobs */
void jobs_print(void);
int  jobs_wait_foreground(job *j); /* blocks; returns exit status */

/* ---------- executor ---------- */

extern int  g_last_status;   /* $? */
extern bool g_interactive;
extern int  g_terminal_fd;
extern pid_t g_shell_pgid;
extern struct termios g_shell_tmodes;

/* Ctrl+C: drop the rest of the current command line. Set by the SIGINT handler
 * when the shell owns the terminal, and when a foreground job dies of SIGINT. */
extern volatile sig_atomic_t g_interrupted;

int run_list(cmd_list *cl);
int run_source(const char *src); /* lex + parse + run; returns the exit status */
/* Runs src in a child process and appends its stdout to out, without trailing
 * newlines. Returns the exit status of the child. */
int capture_output(const char *src, sbuf *out);

/* ---------- builtins ---------- */

/* Returns true if argv[0] is a builtin. */
bool is_builtin(const char *name);
/* Runs the builtin in the current process; returns its exit status. */
int run_builtin(char **argv);
/* Set by the exit builtin. */
extern bool g_should_exit;
extern int  g_exit_code;

#endif

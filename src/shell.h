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

/* Result of lexing and parsing. */
typedef enum {
    SRC_OK,
    SRC_ERROR,       /* syntax error, message already printed */
    SRC_INCOMPLETE,  /* fine so far, but more lines are needed (open quote,
                        `if` without `fi`, ...); g_missing says what */
} src_status;

extern const char *g_missing;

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
    TOK_NEWLINE,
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

src_status lex(const char *line, token_list *out);
void token_list_free(token_list *tl);
/* p points just after "$("; returns the text after the matching ')', or NULL
 * if there is none. */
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
    CMD_IF,        /* if cond; then body; else else_body; fi */
    CMD_WHILE,     /* while cond; do body; done */
    CMD_FOR,       /* for var in argv; do body; done */
} command_kind;

typedef struct {
    command_kind kind;
    char **argv;      /* NULL-terminated, unexpanded (see expand.c) */
    size_t argc;
    char *var;        /* the variable of `for` */
    size_t nassign;   /* how many words at the start are NAME=value */
    cmd_list cond;
    cmd_list body;
    cmd_list else_body; /* `elif` is an else with another `if` in it */
    char *in_file;    /* <  */
    char *out_file;   /* > or >> */
    bool append;      /* true for >> */
    char *err_file;   /* 2> */
} command;

typedef enum {
    NEXT_END,  /* last pipeline in the list */
    NEXT_SEQ,  /* ; or newline: run the next one unconditionally */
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

/* Lexes and parses src. The list is empty unless the result is SRC_OK. */
src_status parse_source(const char *src, cmd_list *out);
/* Prints the error for source that ends too early. */
void report_incomplete(void);
void cmd_list_free(cmd_list *cl);

/* ---------- variables ---------- */

size_t var_name_len(const char *s); /* length of the NAME at the start of s, 0 if none */
const char *var_get(const char *name);               /* NULL if not set */
void var_set(const char *name, const char *value);   /* NAME=value */
void var_export(const char *name, const char *value); /* NULL keeps the value */
void var_unset(const char *name);

/* ---------- expansion ---------- */

/* Expands the words of a command after its assignments. One word can give zero, one or many
 * arguments. The command is not changed, so it can run again. Returns the
 * exit status of the last $(...), 0 if there was none. */
int expand_argv(const command *c, strvec *out);
/* Expands a word to exactly one string (redirect targets, assigned values);
 * malloc'd. If status is not NULL, a $(...) stores its exit status there. */
char *expand_string(const char *word, int *status);

/* True if an expansion failed since the last call (bad $(( )), message already
 * printed). The command must not run then, and neither must the commands after
 * it, which may rely on it: a script ends, the prompt drops the line. */
bool expansion_failed(void);

/* ---------- arithmetic ---------- */

/* Evaluates the text of $((expr)). Returns false on an error (printed). */
bool arith_eval(const char *expr, long long *result);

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

void jobs_make_room(void);      /* call before forking for a new job */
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

extern bool g_drop_line;     /* an error: skip the rest of the interactive line */
extern int  g_loop_depth;    /* how many loops are running in this process */
extern int  g_unwind;        /* how many of them must end now (break, continue) */
extern bool g_continue;      /* the last of those goes on with its next iteration */

int run_list(cmd_list *cl);
/* fork() with SIGINT blocked in the child, see exec.c. */
pid_t fork_child(void);
void unblock_sigint(void);
int run_source(const char *src); /* parse_source + run_list; 2 on a syntax error */
/* Runs src in a child process and appends its stdout to out, without trailing
 * newlines. Returns the exit status of the child. */
int capture_output(const char *src, sbuf *out);

/* ---------- sentinel ---------- */

/* Keeps a process in the group of the loop's current job, so that a Ctrl+C
 * cannot hit an empty group. */
void sentinel_join(pid_t pgid);
void sentinel_stop(void);

/* ---------- builtins ---------- */

/* Returns true if argv[0] is a builtin. */
bool is_builtin(const char *name);
/* Runs the builtin in the current process; returns its exit status. */
int run_builtin(char **argv);
/* Set by the exit builtin. */
extern bool g_should_exit;
extern int  g_exit_code;

#endif

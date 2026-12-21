/*
 * Parser: token list -> tree of commands (recursive descent).
 *
 * Grammar (informal):
 *   list      := pipeline ( (';' | '&' | NEWLINE | '&&' | '||') pipeline )*
 *                [ ';' | '&' | NEWLINE ]
 *   pipeline  := command ( '|' command )*
 *   command   := simple | ( subshell | if | while | for ) redirect*
 *   simple    := ( WORD | redirect )+
 *   subshell  := '(' list ')'
 *   if        := 'if' list 'then' list ( 'elif' list 'then' list )*
 *                [ 'else' list ] 'fi'
 *   while     := 'while' list 'do' list 'done'
 *   for       := 'for' NAME 'in' WORD* ( ';' | NEWLINE ) 'do' list 'done'
 *   redirect  := ( '<' | '>' | '>>' | '2>' ) WORD
 *
 * `if`, `then`, `done` etc. are ordinary words for the lexer. They are special
 * only where a command starts, so `echo if` still works.
 *
 * When the tokens end inside a construct the result is SRC_INCOMPLETE, and
 * main.c reads one more line and tries again. If a parse_* function fails, the
 * partly built node is still valid, so the caller can free it.
 */
#include "shell.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *src;
    const token_list *tl;
    size_t i;            /* the next token */
} parser;

static src_status parse_list(parser *ps, cmd_list *out);

/* ---------- tokens ---------- */

static bool at_end(const parser *ps)
{
    return ps->i >= ps->tl->len;
}

static bool at(const parser *ps, token_type type)
{
    return !at_end(ps) && ps->tl->items[ps->i].type == type;
}

/* The current token is the unquoted word `w`. */
static bool at_word(const parser *ps, const char *w)
{
    return at(ps, TOK_WORD) && strcmp(ps->tl->items[ps->i].text, w) == 0;
}

/* The current token ends a list that is inside another construct. */
static bool at_list_end(const parser *ps)
{
    static const char *const WORDS[] = { "then", "elif", "else", "fi", "do", "done" };

    if (at(ps, TOK_RPAREN))
        return true;
    for (size_t i = 0; i < sizeof WORDS / sizeof WORDS[0]; i++)
        if (at_word(ps, WORDS[i]))
            return true;
    return false;
}

static void skip_newlines(parser *ps)
{
    while (at(ps, TOK_NEWLINE))
        ps->i++;
}

static src_status incomplete(const char *missing)
{
    g_missing = missing;
    return SRC_INCOMPLETE;
}

static src_status syntax_error(const parser *ps)
{
    if (at_end(ps)) {
        fputs("cshell: syntax error near unexpected end of line\n", stderr);
    } else if (at(ps, TOK_NEWLINE)) {
        fputs("cshell: syntax error near unexpected newline\n", stderr);
    } else {
        const token *t = &ps->tl->items[ps->i];
        fprintf(stderr, "cshell: syntax error near unexpected token `%.*s'\n",
                (int)(t->end - t->start), ps->src + t->start);
    }
    return SRC_ERROR;
}

/* ---------- freeing ---------- */

static void command_free(command *c)
{
    for (size_t i = 0; i < c->argc; i++)
        free(c->argv[i]);
    free(c->argv);
    free(c->var);
    free(c->in_file);
    free(c->out_file);
    free(c->err_file);
    cmd_list_free(&c->cond);
    cmd_list_free(&c->body);
    cmd_list_free(&c->else_body);
}

static void pipeline_free(pipeline *p)
{
    for (size_t i = 0; i < p->ncmds; i++)
        command_free(&p->cmds[i]);
    free(p->cmds);
    free(p->text);
}

void cmd_list_free(cmd_list *cl)
{
    for (size_t i = 0; i < cl->len; i++)
        pipeline_free(&cl->items[i]);
    free(cl->items);
    cl->items = NULL;
    cl->len = 0;
}

/* ---------- grammar ---------- */

static void argv_push(command *c, const char *word)
{
    c->argv = xrealloc(c->argv, (c->argc + 2) * sizeof(char *));
    c->argv[c->argc++] = xstrdup(word);
    c->argv[c->argc] = NULL;
}

static bool at_redirect(const parser *ps)
{
    return at(ps, TOK_LT) || at(ps, TOK_GT) || at(ps, TOK_GTGT) || at(ps, TOK_ERR_GT);
}

static src_status parse_redirect(parser *ps, command *c)
{
    token_type op = ps->tl->items[ps->i++].type;
    if (!at(ps, TOK_WORD))
        return syntax_error(ps);

    char **slot = op == TOK_LT ? &c->in_file : op == TOK_ERR_GT ? &c->err_file : &c->out_file;
    free(*slot);
    *slot = xstrdup(ps->tl->items[ps->i++].text);
    if (slot == &c->out_file)
        c->append = op == TOK_GTGT;
    return SRC_OK;
}

static src_status parse_simple(parser *ps, command *c)
{
    while (at(ps, TOK_WORD) || at_redirect(ps)) {
        if (at(ps, TOK_WORD)) {
            const char *word = ps->tl->items[ps->i++].text;
            size_t n = var_name_len(word);
            if (n && word[n] == '=' && c->nassign == c->argc)
                c->nassign++;
            argv_push(c, word);
        } else {
            src_status st = parse_redirect(ps, c);
            if (st != SRC_OK)
                return st;
        }
    }
    if (c->argc)
        return SRC_OK;
    if (at_end(ps) && !c->in_file && !c->out_file && !c->err_file)
        return incomplete("a command"); /* "ls |" */
    return syntax_error(ps);            /* "| ls" or "ls | | wc" */
}

/* Parses a non-empty list that must be followed by the word `end` (the word
 * is consumed). With end == NULL the caller checks what follows. */
static src_status parse_block(parser *ps, cmd_list *out, const char *end)
{
    src_status st = parse_list(ps, out);
    if (st != SRC_OK)
        return st;
    if (at_end(ps))
        return incomplete(end ? end : "fi");
    if (out->len == 0 || (end && !at_word(ps, end)))
        return syntax_error(ps);
    if (end)
        ps->i++;
    return SRC_OK;
}

/* The current token is `if` or `elif`. */
static src_status parse_if(parser *ps, command *c)
{
    src_status st;

    c->kind = CMD_IF;
    ps->i++;
    if ((st = parse_block(ps, &c->cond, "then")) != SRC_OK ||
        (st = parse_block(ps, &c->body, NULL)) != SRC_OK)
        return st;

    if (at_word(ps, "elif")) {
        /* An else branch with one `if` command; it also consumes our `fi`. */
        pipeline *pl = c->else_body.items = xmalloc(sizeof *pl);
        c->else_body.len = 1;
        memset(pl, 0, sizeof *pl);
        pl->text = xstrdup("");
        pl->cmds = xmalloc(sizeof(command));
        pl->ncmds = 1;
        memset(pl->cmds, 0, sizeof(command));
        return parse_if(ps, pl->cmds);
    }
    if (at_word(ps, "else")) {
        ps->i++;
        return parse_block(ps, &c->else_body, "fi");
    }
    if (!at_word(ps, "fi"))
        return syntax_error(ps);
    ps->i++;
    return SRC_OK;
}

static src_status parse_while(parser *ps, command *c)
{
    c->kind = CMD_WHILE;
    ps->i++;
    src_status st = parse_block(ps, &c->cond, "do");
    return st != SRC_OK ? st : parse_block(ps, &c->body, "done");
}

/* Consumes the word w, which can be on a later line. */
static src_status expect_word(parser *ps, const char *w)
{
    skip_newlines(ps);
    if (at_end(ps))
        return incomplete(w);
    if (!at_word(ps, w))
        return syntax_error(ps);
    ps->i++;
    return SRC_OK;
}

static src_status parse_for(parser *ps, command *c)
{
    src_status st;

    c->kind = CMD_FOR;
    ps->i++;
    if (!at(ps, TOK_WORD))
        return syntax_error(ps);
    const char *name = ps->tl->items[ps->i].text;
    size_t n = var_name_len(name);
    if (n == 0 || name[n] != '\0')
        return syntax_error(ps);
    c->var = xstrdup(name);
    ps->i++;

    if ((st = expect_word(ps, "in")) != SRC_OK)
        return st;
    while (at(ps, TOK_WORD))
        argv_push(c, ps->tl->items[ps->i++].text);
    if (at_end(ps))
        return incomplete("do");
    if (!at(ps, TOK_SEMI) && !at(ps, TOK_NEWLINE))
        return syntax_error(ps);
    ps->i++;

    if ((st = expect_word(ps, "do")) != SRC_OK)
        return st;
    return parse_block(ps, &c->body, "done");
}

static src_status parse_subshell(parser *ps, command *c)
{
    c->kind = CMD_SUBSHELL;
    ps->i++;
    src_status st = parse_list(ps, &c->body);
    if (st != SRC_OK)
        return st;
    if (at_end(ps))
        return incomplete(")");
    if (c->body.len == 0 || !at(ps, TOK_RPAREN))
        return syntax_error(ps);
    ps->i++;
    return SRC_OK;
}

static src_status parse_command(parser *ps, command *c)
{
    src_status st;

    if (at(ps, TOK_LPAREN))
        st = parse_subshell(ps, c);
    else if (at_word(ps, "if"))
        st = parse_if(ps, c);
    else if (at_word(ps, "while"))
        st = parse_while(ps, c);
    else if (at_word(ps, "for"))
        st = parse_for(ps, c);
    else if (at_list_end(ps))
        return syntax_error(ps); /* "ls | done" */
    else
        return parse_simple(ps, c);

    while (st == SRC_OK && at_redirect(ps))
        st = parse_redirect(ps, c);
    return st;
}

static src_status parse_pipeline(parser *ps, pipeline *pl)
{
    size_t first = ps->i;

    for (;;) {
        pl->cmds = xrealloc(pl->cmds, (pl->ncmds + 1) * sizeof(command));
        command *c = &pl->cmds[pl->ncmds++];
        memset(c, 0, sizeof *c);
        src_status st = parse_command(ps, c);
        if (st != SRC_OK)
            return st;
        if (!at(ps, TOK_PIPE))
            break;
        ps->i++;
        skip_newlines(ps);
    }

    /* The source text of the pipeline, for the jobs table. */
    size_t from = ps->tl->items[first].start;
    size_t n = ps->tl->items[ps->i - 1].end - from;
    pl->text = xmalloc(n + 1);
    memcpy(pl->text, ps->src + from, n);
    pl->text[n] = '\0';
    for (char *nl = pl->text; (nl = strchr(nl, '\n')); )
        *nl = ' ';
    return SRC_OK;
}

/* Parses pipelines up to the end of input, a ')' or a word such as `then` or
 * `done`, which is left for the caller to check. The list can be empty. */
static src_status parse_list(parser *ps, cmd_list *out)
{
    for (;;) {
        skip_newlines(ps);
        if (at_end(ps) || at_list_end(ps))
            return SRC_OK;

        out->items = xrealloc(out->items, (out->len + 1) * sizeof(pipeline));
        pipeline *pl = &out->items[out->len++];
        memset(pl, 0, sizeof *pl);
        src_status st = parse_pipeline(ps, pl);
        if (st != SRC_OK)
            return st;

        if (at(ps, TOK_SEMI) || at(ps, TOK_NEWLINE)) {
            pl->next = NEXT_SEQ;
        } else if (at(ps, TOK_AMP)) {
            pl->next = NEXT_SEQ;
            pl->background = true;
        } else if (at(ps, TOK_AND)) {
            pl->next = NEXT_AND;
        } else if (at(ps, TOK_OR)) {
            pl->next = NEXT_OR;
        } else {
            pl->next = NEXT_END;
            return SRC_OK;
        }
        ps->i++;

        /* "a &&" needs another command, on this line or a later one. */
        if (pl->next == NEXT_AND || pl->next == NEXT_OR) {
            skip_newlines(ps);
            if (at_end(ps))
                return incomplete("a command");
            if (at_list_end(ps))
                return syntax_error(ps);
        }
    }
}

src_status parse_source(const char *src, cmd_list *out)
{
    token_list tl = {0};

    out->items = NULL;
    out->len = 0;

    src_status st = lex(src, &tl);
    if (st == SRC_OK) {
        parser ps = { .src = src, .tl = &tl, .i = 0 };
        st = parse_list(&ps, out);
        if (st == SRC_OK && !at_end(&ps))
            st = syntax_error(&ps); /* e.g. an extra ')' or `fi` */
        if (st != SRC_OK)
            cmd_list_free(out);
    }
    token_list_free(&tl);
    return st;
}

void report_incomplete(void)
{
    fprintf(stderr, "cshell: syntax error: unexpected end of input, expected %s\n",
            g_missing);
}

/*
 * Parser: token list -> tree of commands (recursive descent).
 *
 * Grammar (informal):
 *   list      := pipeline ( (';' | '&' | '&&' | '||') pipeline )* [ ';' | '&' ]
 *   pipeline  := command ( '|' command )*
 *   command   := simple | subshell redirect*
 *   simple    := ( WORD | redirect )+
 *   subshell  := '(' list ')'
 *   redirect  := ( '<' | '>' | '>>' | '2>' ) WORD
 *
 * Every parse_* function returns 0 on success and -1 on a syntax error. On an
 * error the partly built node is still valid, so the caller can free it.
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

static int parse_list(parser *ps, cmd_list *out);

/* ---------- tokens ---------- */

static bool at_end(const parser *ps)
{
    return ps->i >= ps->tl->len;
}

static bool at(const parser *ps, token_type type)
{
    return !at_end(ps) && ps->tl->items[ps->i].type == type;
}

static int syntax_error(const parser *ps)
{
    if (at_end(ps)) {
        fputs("cshell: syntax error near unexpected end of line\n", stderr);
    } else {
        const token *t = &ps->tl->items[ps->i];
        fprintf(stderr, "cshell: syntax error near unexpected token `%.*s'\n",
                (int)(t->end - t->start), ps->src + t->start);
    }
    return -1;
}

/* ---------- freeing ---------- */

static void command_free(command *c)
{
    for (size_t i = 0; i < c->argc; i++)
        free(c->argv[i]);
    free(c->argv);
    free(c->in_file);
    free(c->out_file);
    free(c->err_file);
    cmd_list_free(&c->body);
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

static int parse_redirect(parser *ps, command *c)
{
    token_type op = ps->tl->items[ps->i++].type;
    if (!at(ps, TOK_WORD))
        return syntax_error(ps);

    char **slot = op == TOK_LT ? &c->in_file : op == TOK_ERR_GT ? &c->err_file : &c->out_file;
    free(*slot);
    *slot = xstrdup(ps->tl->items[ps->i++].text);
    if (slot == &c->out_file)
        c->append = op == TOK_GTGT;
    return 0;
}

static int parse_simple(parser *ps, command *c)
{
    while (at(ps, TOK_WORD) || at_redirect(ps)) {
        if (at(ps, TOK_WORD))
            argv_push(c, ps->tl->items[ps->i++].text);
        else if (parse_redirect(ps, c) < 0)
            return -1;
    }
    /* Empty command, e.g. "| ls" or "ls | | wc". */
    return c->argc ? 0 : syntax_error(ps);
}

static int parse_command(parser *ps, command *c)
{
    if (!at(ps, TOK_LPAREN))
        return parse_simple(ps, c);

    c->kind = CMD_SUBSHELL;
    ps->i++;
    if (parse_list(ps, &c->body) < 0)
        return -1;
    if (c->body.len == 0 || !at(ps, TOK_RPAREN))
        return syntax_error(ps);
    ps->i++;

    while (at_redirect(ps))
        if (parse_redirect(ps, c) < 0)
            return -1;
    return 0;
}

static int parse_pipeline(parser *ps, pipeline *pl)
{
    size_t first = ps->i;

    for (;;) {
        pl->cmds = xrealloc(pl->cmds, (pl->ncmds + 1) * sizeof(command));
        command *c = &pl->cmds[pl->ncmds++];
        memset(c, 0, sizeof *c);
        if (parse_command(ps, c) < 0)
            return -1;
        if (!at(ps, TOK_PIPE))
            break;
        ps->i++;
    }

    /* The source text of the pipeline, for the jobs table. */
    size_t from = ps->tl->items[first].start;
    size_t n = ps->tl->items[ps->i - 1].end - from;
    pl->text = xmalloc(n + 1);
    memcpy(pl->text, ps->src + from, n);
    pl->text[n] = '\0';
    return 0;
}

/* Parses pipelines up to the end of input or a ')', which is left for the
 * caller to check. The list can be empty. */
static int parse_list(parser *ps, cmd_list *out)
{
    while (!at_end(ps) && !at(ps, TOK_RPAREN)) {
        out->items = xrealloc(out->items, (out->len + 1) * sizeof(pipeline));
        pipeline *pl = &out->items[out->len++];
        memset(pl, 0, sizeof *pl);
        if (parse_pipeline(ps, pl) < 0)
            return -1;

        if (at(ps, TOK_SEMI)) {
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
            break;
        }
        ps->i++;

        /* "a &&" with nothing after is an error; "a ;" and "a &" are fine. */
        if ((pl->next == NEXT_AND || pl->next == NEXT_OR) &&
            (at_end(ps) || at(ps, TOK_RPAREN)))
            return syntax_error(ps);
    }
    return 0;
}

int parse(const char *src, const token_list *tl, cmd_list *out)
{
    parser ps = { .src = src, .tl = tl, .i = 0 };

    out->items = NULL;
    out->len = 0;
    int rc = parse_list(&ps, out);
    if (rc == 0 && !at_end(&ps))
        rc = syntax_error(&ps); /* e.g. an extra ')' */
    if (rc < 0)
        cmd_list_free(out);
    return rc;
}

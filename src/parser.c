/*
 * Parser: token list -> list of pipelines.
 *
 * Grammar (informal):
 *   list      := pipeline ( (';' | '&' | '&&' | '||') pipeline )* [ ';' | '&' ]
 *   pipeline  := command ( '|' command )*
 *   command   := ( WORD | redirect )+
 *   redirect  := ( '<' | '>' | '>>' | '2>' ) WORD
 */
#include "shell.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *tok_name(token_type t)
{
    switch (t) {
    case TOK_PIPE:   return "|";
    case TOK_AND:    return "&&";
    case TOK_OR:     return "||";
    case TOK_SEMI:   return ";";
    case TOK_AMP:    return "&";
    case TOK_LT:     return "<";
    case TOK_GT:     return ">";
    case TOK_GTGT:   return ">>";
    case TOK_ERR_GT: return "2>";
    default:         return "word";
    }
}

static void syntax_error(const token_list *tl, size_t i)
{
    if (i >= tl->len)
        fputs("cshell: syntax error near unexpected end of line\n", stderr);
    else
        fprintf(stderr, "cshell: syntax error near unexpected token `%s'\n",
                tok_name(tl->items[i].type));
}

static void command_free(command *c)
{
    for (size_t i = 0; i < c->argc; i++)
        free(c->argv[i]);
    free(c->argv);
    free(c->in_file);
    free(c->out_file);
    free(c->err_file);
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

static void argv_push(command *c, char *word)
{
    c->argv = xrealloc(c->argv, (c->argc + 2) * sizeof(char *));
    c->argv[c->argc++] = word;
    c->argv[c->argc] = NULL;
}

/* Builds a printable version of the pipeline for `jobs`. */
static char *pipeline_text(const pipeline *p)
{
    size_t cap = 64, len = 0;
    char *s = xmalloc(cap);
    s[0] = '\0';

#define APPEND(str) do {                                  \
        const char *a_ = (str);                           \
        size_t n_ = strlen(a_);                           \
        while (len + n_ + 1 > cap) {                      \
            cap *= 2;                                     \
            s = xrealloc(s, cap);                         \
        }                                                 \
        memcpy(s + len, a_, n_ + 1);                      \
        len += n_;                                        \
    } while (0)

    for (size_t i = 0; i < p->ncmds; i++) {
        const command *c = &p->cmds[i];
        if (i)
            APPEND(" | ");
        for (size_t j = 0; j < c->argc; j++) {
            if (j)
                APPEND(" ");
            APPEND(c->argv[j]);
        }
        if (c->in_file)  { APPEND(" < ");  APPEND(c->in_file); }
        if (c->out_file) { APPEND(c->append ? " >> " : " > "); APPEND(c->out_file); }
        if (c->err_file) { APPEND(" 2> "); APPEND(c->err_file); }
    }
#undef APPEND
    return s;
}

int parse(const token_list *tl, cmd_list *out)
{
    size_t i = 0;
    size_t cap = 0;

    out->items = NULL;
    out->len = 0;

    while (i < tl->len) {
        pipeline pl = {0};
        size_t cmd_cap = 0;

        for (;;) {
            command cmd = {0};

            while (i < tl->len) {
                token *t = &tl->items[i];
                if (t->type == TOK_WORD) {
                    argv_push(&cmd, xstrdup(t->text));
                    i++;
                } else if (t->type == TOK_LT || t->type == TOK_GT ||
                           t->type == TOK_GTGT || t->type == TOK_ERR_GT) {
                    if (i + 1 >= tl->len || tl->items[i + 1].type != TOK_WORD) {
                        syntax_error(tl, i + 1);
                        command_free(&cmd);
                        pipeline_free(&pl);
                        goto fail;
                    }
                    char *target = xstrdup(tl->items[i + 1].text);
                    if (t->type == TOK_LT) {
                        free(cmd.in_file);
                        cmd.in_file = target;
                    } else if (t->type == TOK_ERR_GT) {
                        free(cmd.err_file);
                        cmd.err_file = target;
                    } else {
                        free(cmd.out_file);
                        cmd.out_file = target;
                        cmd.append = (t->type == TOK_GTGT);
                    }
                    i += 2;
                } else {
                    break;
                }
            }

            if (cmd.argc == 0) {
                /* Empty command, e.g. "| ls" or "ls | | wc". */
                syntax_error(tl, i);
                command_free(&cmd);
                pipeline_free(&pl);
                goto fail;
            }

            if (pl.ncmds == cmd_cap) {
                cmd_cap = cmd_cap ? cmd_cap * 2 : 4;
                pl.cmds = xrealloc(pl.cmds, cmd_cap * sizeof(command));
            }
            pl.cmds[pl.ncmds++] = cmd;

            if (i < tl->len && tl->items[i].type == TOK_PIPE) {
                i++;
                continue;
            }
            break;
        }

        pl.next = NEXT_END;
        if (i < tl->len) {
            switch (tl->items[i].type) {
            case TOK_SEMI: pl.next = NEXT_SEQ; break;
            case TOK_AMP:  pl.next = NEXT_SEQ; pl.background = true; break;
            case TOK_AND:  pl.next = NEXT_AND; break;
            case TOK_OR:   pl.next = NEXT_OR;  break;
            default:
                syntax_error(tl, i);
                pipeline_free(&pl);
                goto fail;
            }
            i++;
            /* "a && " or "a ||" with nothing after is an error; "a ;" / "a &" is fine. */
            if (i >= tl->len && (pl.next == NEXT_AND || pl.next == NEXT_OR)) {
                syntax_error(tl, i);
                pipeline_free(&pl);
                goto fail;
            }
            if (i >= tl->len)
                pl.next = NEXT_END;
        }

        pl.text = pipeline_text(&pl);

        if (out->len == cap) {
            cap = cap ? cap * 2 : 4;
            out->items = xrealloc(out->items, cap * sizeof(pipeline));
        }
        out->items[out->len++] = pl;
    }
    return 0;

fail:
    cmd_list_free(out);
    return -1;
}

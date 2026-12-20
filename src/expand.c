/*
 * Variable expansion, done at execution time (not at lex time) so that
 *   export X=1; echo $X      and      false; echo $?
 * see the values set by earlier commands on the same line.
 *
 * Supports $NAME, ${NAME} and $?. A '$' the lexer marked as literal
 * (LITERAL_DOLLAR) is turned back into a plain '$'.
 */
#include "shell.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} sbuf;

static void sb_putc(sbuf *b, char c)
{
    if (b->len + 2 > b->cap) {
        b->cap = b->cap ? b->cap * 2 : 32;
        b->buf = xrealloc(b->buf, b->cap);
    }
    b->buf[b->len++] = c;
    b->buf[b->len] = '\0';
}

static void sb_puts(sbuf *b, const char *s)
{
    while (*s)
        sb_putc(b, *s++);
}

/* Expands a $... reference starting at *pp (pointing at '$'). */
static void expand_var(const char **pp, sbuf *word)
{
    const char *p = *pp + 1;

    if (*p == '?') {
        char num[16];
        snprintf(num, sizeof num, "%d", g_last_status);
        sb_puts(word, num);
        *pp = p + 1;
        return;
    }

    bool braces = false;
    if (*p == '{') {
        braces = true;
        p++;
    }

    const char *start = p;
    while (isalnum((unsigned char)*p) || *p == '_')
        p++;
    size_t n = (size_t)(p - start);

    if (n == 0) {
        /* Lone '$' is literal. */
        sb_putc(word, '$');
        *pp = *pp + 1;
        return;
    }
    if (braces) {
        if (*p != '}') {
            sb_putc(word, '$');
            *pp = *pp + 1;
            return;
        }
        p++;
    }

    char name[256];
    if (n >= sizeof name)
        n = sizeof name - 1;
    memcpy(name, start, n);
    name[n] = '\0';

    const char *val = getenv(name);
    if (val)
        sb_puts(word, val);
    *pp = p;
}

char *expand_word(const char *s)
{
    sbuf out = {0};
    sb_putc(&out, '\0');
    out.len = 0;

    const char *p = s;
    while (*p) {
        if (*p == LITERAL_DOLLAR) {
            sb_putc(&out, '$');
            p++;
        } else if (*p == '$') {
            expand_var(&p, &out);
        } else {
            sb_putc(&out, *p++);
        }
    }
    return out.buf;
}

static void expand_in_place(char **slot)
{
    if (!*slot)
        return;
    char *e = expand_word(*slot);
    free(*slot);
    *slot = e;
}

void expand_command(command *c)
{
    for (size_t i = 0; i < c->argc; i++)
        expand_in_place(&c->argv[i]);
    expand_in_place(&c->in_file);
    expand_in_place(&c->out_file);
    expand_in_place(&c->err_file);
}

/*
 * Lexer: turns a raw input line into a list of tokens.
 *
 * Handles:
 *   - whitespace separation
 *   - operators: | || & && ; < > >> 2>
 *   - single quotes  '...'  (everything literal)
 *   - double quotes  "..."  ($VAR expands, \" \\ \$ escape)
 *   - backslash escapes outside quotes
 *   - '$' that must stay literal (inside '...' or escaped) is stored as
 *     LITERAL_DOLLAR; real $VAR expansion happens later, in expand.c,
 *     right before the command runs (so `export X=1; echo $X` works)
 *   - ~ at the start of a word -> $HOME
 *   - # comments at the start of a word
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

static void push(token_list *tl, token_type type, char *text)
{
    if (tl->len == tl->cap) {
        tl->cap = tl->cap ? tl->cap * 2 : 16;
        tl->items = xrealloc(tl->items, tl->cap * sizeof(token));
    }
    tl->items[tl->len].type = type;
    tl->items[tl->len].text = text;
    tl->len++;
}

void token_list_free(token_list *tl)
{
    for (size_t i = 0; i < tl->len; i++)
        free(tl->items[i].text);
    free(tl->items);
    tl->items = NULL;
    tl->len = tl->cap = 0;
}

static bool is_op_char(char c)
{
    return c == '|' || c == '&' || c == ';' || c == '<' || c == '>';
}

int lex(const char *line, token_list *out)
{
    const char *p = line;

    for (;;) {
        while (*p == ' ' || *p == '\t' || *p == '\n')
            p++;
        if (*p == '\0' || *p == '#')
            break;

        /* 2> : only when "2" stands alone right before '>' */
        if (p[0] == '2' && p[1] == '>') {
            push(out, TOK_ERR_GT, NULL);
            p += 2;
            continue;
        }

        if (is_op_char(*p)) {
            if (p[0] == '|' && p[1] == '|') { push(out, TOK_OR, NULL);   p += 2; }
            else if (p[0] == '&' && p[1] == '&') { push(out, TOK_AND, NULL);  p += 2; }
            else if (p[0] == '>' && p[1] == '>') { push(out, TOK_GTGT, NULL); p += 2; }
            else if (*p == '|') { push(out, TOK_PIPE, NULL); p++; }
            else if (*p == '&') { push(out, TOK_AMP, NULL);  p++; }
            else if (*p == ';') { push(out, TOK_SEMI, NULL); p++; }
            else if (*p == '<') { push(out, TOK_LT, NULL);   p++; }
            else                { push(out, TOK_GT, NULL);   p++; }
            continue;
        }

        /* A word: read until whitespace or an operator outside quotes. */
        sbuf word = {0};
        sb_putc(&word, '\0');
        word.len = 0;

        if (*p == '~' && (p[1] == '/' || p[1] == '\0' || p[1] == ' ' || p[1] == '\t')) {
            const char *home = getenv("HOME");
            sb_puts(&word, home ? home : "~");
            p++;
        }

        while (*p && *p != ' ' && *p != '\t' && *p != '\n' && !is_op_char(*p)) {
            if (*p == '\'') {
                p++;
                while (*p && *p != '\'') {
                    sb_putc(&word, *p == '$' ? LITERAL_DOLLAR : *p);
                    p++;
                }
                if (*p != '\'') {
                    fputs("cshell: syntax error: unterminated '\n", stderr);
                    free(word.buf);
                    return -1;
                }
                p++;
            } else if (*p == '"') {
                p++;
                while (*p && *p != '"') {
                    if (*p == '\\' && (p[1] == '"' || p[1] == '\\' || p[1] == '$')) {
                        sb_putc(&word, p[1] == '$' ? LITERAL_DOLLAR : p[1]);
                        p += 2;
                    } else {
                        sb_putc(&word, *p++);
                    }
                }
                if (*p != '"') {
                    fputs("cshell: syntax error: unterminated \"\n", stderr);
                    free(word.buf);
                    return -1;
                }
                p++;
            } else if (*p == '\\') {
                p++;
                if (*p) {
                    sb_putc(&word, *p == '$' ? LITERAL_DOLLAR : *p);
                    p++;
                }
            } else {
                sb_putc(&word, *p++);
            }
        }

        push(out, TOK_WORD, word.buf);
    }
    return 0;
}

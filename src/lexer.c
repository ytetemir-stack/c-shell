/*
 * Lexer: turns a raw input line into a list of tokens.
 *
 * Handles:
 *   - whitespace separation
 *   - operators: | || & && ; < > >> 2>
 *   - finding where a word ends: quotes '...' "..." and backslashes can hide
 *     spaces and operators
 *   - # comments at the start of a word
 *
 * Words are stored as typed. Quotes, variables and wildcards are processed in
 * expand.c right before the command runs.
 */
#include "shell.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static int unterminated(char quote)
{
    fprintf(stderr, "cshell: syntax error: unterminated %c\n", quote);
    return -1;
}

/* Moves *pp past the word that starts there; -1 if a quote is not closed. */
static int skip_word(const char **pp)
{
    const char *p = *pp;

    while (*p && *p != ' ' && *p != '\t' && *p != '\n' && !is_op_char(*p)) {
        if (*p == '\'') {
            p = strchr(p + 1, '\'');
            if (!p)
                return unterminated('\'');
        } else if (*p == '"') {
            for (p++; *p && *p != '"'; p++)
                if (*p == '\\' && p[1])
                    p++;
            if (!*p)
                return unterminated('"');
        } else if (*p == '\\' && p[1]) {
            p++;
        }
        p++;
    }
    *pp = p;
    return 0;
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

        const char *start = p;
        if (skip_word(&p) < 0)
            return -1;
        size_t n = (size_t)(p - start);
        char *word = xmalloc(n + 1);
        memcpy(word, start, n);
        word[n] = '\0';
        push(out, TOK_WORD, word);
    }
    return 0;
}

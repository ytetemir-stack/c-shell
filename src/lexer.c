/*
 * Lexer: turns a raw input line into a list of tokens.
 *
 * Handles:
 *   - whitespace separation
 *   - operators: | || & && ; < > >> 2>
 *   - finding where a word ends: quotes '...' "...", backslashes and $(...)
 *     can hide spaces and operators, and they nest: "$(echo "a b")"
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

static const char *skip_double_quotes(const char *p);

static const char *skip_single_quotes(const char *p)
{
    p = strchr(p, '\'');
    if (!p) {
        fputs("cshell: syntax error: unterminated '\n", stderr);
        return NULL;
    }
    return p + 1;
}

/* Skips one quoted, escaped, substituted or ordinary character. */
static const char *skip_unit(const char *p)
{
    if (*p == '\'')
        return skip_single_quotes(p + 1);
    if (*p == '"')
        return skip_double_quotes(p + 1);
    if (p[0] == '$' && p[1] == '(')
        return skip_substitution(p + 2);
    if (*p == '\\' && p[1])
        return p + 2;
    return p + 1;
}

static const char *skip_double_quotes(const char *p)
{
    while (p && *p && *p != '"')
        p = *p == '\'' ? p + 1 : skip_unit(p); /* ' is ordinary here */
    if (p && !*p) {
        fputs("cshell: syntax error: unterminated \"\n", stderr);
        return NULL;
    }
    return p ? p + 1 : NULL;
}

const char *skip_substitution(const char *p)
{
    int depth = 1;
    bool word_start = true;

    while (p && *p) {
        if (*p == '#' && word_start) {
            p += strcspn(p, "\n");
            continue;
        }
        if (*p == ')' && --depth == 0)
            return p + 1;
        if (*p == '(')
            depth++;
        word_start = strchr(" \t\n;|&()", *p) != NULL;
        p = skip_unit(p);
    }
    if (p)
        fputs("cshell: syntax error: unterminated $(\n", stderr);
    return NULL;
}

/* Returns the end of the word that starts at p, NULL if something is not closed. */
static const char *skip_word(const char *p)
{
    while (p && *p && *p != ' ' && *p != '\t' && *p != '\n' && !is_op_char(*p))
        p = skip_unit(p);
    return p;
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
        p = skip_word(p);
        if (!p)
            return -1;
        size_t n = (size_t)(p - start);
        char *word = xmalloc(n + 1);
        memcpy(word, start, n);
        word[n] = '\0';
        push(out, TOK_WORD, word);
    }
    return 0;
}

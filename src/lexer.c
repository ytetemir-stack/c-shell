/*
 * Lexer: turns a raw input line into a list of tokens.
 *
 * Handles:
 *   - whitespace separation
 *   - operators: | || & && ; < > >> 2> ( )
 *   - finding where a word ends: quotes '...' "...", backslashes and $(...)
 *     can hide spaces and operators, and they nest: "$(echo "a b")"
 *   - # comments at the start of a word
 *   - a backslash at the end of a line joins it with the next one
 *
 * Words are stored as typed. Quotes, variables and wildcards are processed in
 * expand.c right before the command runs.
 */
#include "shell.h"

#include <stdlib.h>
#include <string.h>

const char *g_missing = "";

static void push(token_list *tl, token_type type, size_t start, size_t end)
{
    if (tl->len == tl->cap) {
        tl->cap = tl->cap ? tl->cap * 2 : 16;
        tl->items = xrealloc(tl->items, tl->cap * sizeof(token));
    }
    tl->items[tl->len++] = (token){ .type = type, .start = start, .end = end };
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
    return c == '|' || c == '&' || c == ';' || c == '<' || c == '>' ||
           c == '(' || c == ')';
}

static const char *skip_double_quotes(const char *p);

static const char *skip_single_quotes(const char *p)
{
    p = strchr(p, '\'');
    if (!p) {
        g_missing = "'";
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
    if (*p == '\\') {
        if (p[1])
            return p + 2;
        g_missing = "another line";
        return NULL;
    }
    return p + 1;
}

static const char *skip_double_quotes(const char *p)
{
    while (p && *p && *p != '"')
        p = *p == '\'' ? p + 1 : skip_unit(p); /* ' is ordinary here */
    if (p && !*p) {
        g_missing = "\"";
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
        g_missing = ")";
    return NULL;
}

/* Returns the end of the word that starts at p, NULL if something is not closed. */
static const char *skip_word(const char *p)
{
    while (p && *p && *p != ' ' && *p != '\t' && *p != '\n' && !is_op_char(*p))
        p = skip_unit(p);
    return p;
}

/* Longer operators first, so that && is not read as two &. */
static const struct {
    const char *text;
    token_type type;
} OPERATORS[] = {
    { "2>", TOK_ERR_GT }, /* only reached when the 2 starts a word */
    { "||", TOK_OR },  { "&&", TOK_AND }, { ">>", TOK_GTGT },
    { "|",  TOK_PIPE },   { "&",  TOK_AMP },    { ";",  TOK_SEMI },
    { "<",  TOK_LT },     { ">",  TOK_GT },
    { "(",  TOK_LPAREN }, { ")",  TOK_RPAREN }, { "\n", TOK_NEWLINE },
};

#define NOPERATORS (sizeof OPERATORS / sizeof OPERATORS[0])

src_status lex(const char *line, token_list *out)
{
    const char *p = line;

    for (;;) {
        while (*p == ' ' || *p == '\t' || (p[0] == '\\' && p[1] == '\n'))
            p += *p == '\\' ? 2 : 1;
        if (*p == '#')
            p += strcspn(p, "\n");
        if (*p == '\0')
            break;

        size_t start = (size_t)(p - line);
        size_t op = 0;
        while (op < NOPERATORS &&
               strncmp(p, OPERATORS[op].text, strlen(OPERATORS[op].text)) != 0)
            op++;
        if (op < NOPERATORS) {
            p += strlen(OPERATORS[op].text);
            push(out, OPERATORS[op].type, start, (size_t)(p - line));
            continue;
        }

        p = skip_word(p);
        if (!p)
            return SRC_INCOMPLETE;
        size_t end = (size_t)(p - line);
        push(out, TOK_WORD, start, end);
        char *word = xmalloc(end - start + 1);
        memcpy(word, line + start, end - start);
        word[end - start] = '\0';
        out->items[out->len - 1].text = word;
    }
    return SRC_OK;
}

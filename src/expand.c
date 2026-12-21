/*
 * Word expansion, done at execution time (not at lex time) so that
 *   export X=1; echo $X      and      false; echo $?
 * see the values set by earlier commands on the same line.
 *
 * The lexer keeps words exactly as they were typed. Here each word goes
 * through, in one pass over the source text:
 *   1. ~ at the start             -> $HOME
 *   2. $NAME, ${NAME}, $?         -> value
 *      $(command)                 -> its output
 *      $((expression))            -> its value (arith.c)
 *   3. field splitting            unquoted values are split at whitespace
 *   4. quote removal              '...', "...", \x
 *   5. pathname expansion         unquoted * ? [...] (glob.c)
 *
 * Between steps 4 and 5 a field is kept as a glob pattern, in which quoted
 * special characters carry a backslash. So "*" stays a star, while a bare *
 * or the value of $PATTERN can still match files.
 */
#include "shell.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    strvec *out;
    sbuf field;      /* the current field, as a glob pattern */
    bool in_field;   /* true once the field exists, even if it is empty ("") */
    bool split;      /* do field splitting and globbing */
    int status;      /* exit status of the last $(...) */
} expander;

static bool failed = false;

bool expansion_failed(void)
{
    bool was = failed;
    failed = false;
    if (was && g_interactive) {
        g_drop_line = true;
    } else if (was) {
        g_should_exit = true;
        g_exit_code = 1;
    }
    return was;
}

static void put_quoted(expander *x, char c)
{
    if (strchr("*?[]\\-!^", c))
        sb_putc(&x->field, '\\');
    sb_putc(&x->field, c);
    x->in_field = true;
}

static void put_unquoted(expander *x, char c)
{
    sb_putc(&x->field, c);
    x->in_field = true;
}

static void end_field(expander *x)
{
    if (!x->in_field)
        return;
    sb_puts(&x->field, ""); /* makes sure buf is allocated */
    if (!x->split || !glob_has_magic(x->field.buf) ||
        glob_expand(x->field.buf, x->out) == 0)
        sv_push(x->out, glob_unescape(x->field.buf));
    x->field.len = 0;
    x->field.buf[0] = '\0';
    x->in_field = false;
}

/* Adds the result of a $ expansion. */
static void put_value(expander *x, const char *val, bool quoted)
{
    for (; *val; val++) {
        if (quoted || !x->split || *val == '\\')
            put_quoted(x, *val);
        else if (*val == ' ' || *val == '\t' || *val == '\n')
            end_field(x);
        else
            put_unquoted(x, *val);
    }
}

static const char *expand_dollar(expander *x, const char *p, bool quoted);

/* $((text)): expands $ in the text, then evaluates it. */
static void expand_arith(expander *x, const char *text, size_t n, bool quoted)
{
    char *src = xmalloc(n + 1);
    memcpy(src, text, n);
    src[n] = '\0';

    expander inner = { .out = NULL, .split = false, .status = x->status };
    for (const char *p = src; *p; ) {
        if (*p == '$')
            p = expand_dollar(&inner, p, true);
        else if (*p == '"')
            p++; /* quotes mean nothing here */
        else
            put_quoted(&inner, *p++);
    }
    x->status = inner.status;
    sb_puts(&inner.field, "");
    char *expr = glob_unescape(inner.field.buf);

    long long value;
    if (arith_eval(expr, &value)) {
        char num[32];
        snprintf(num, sizeof num, "%lld", value);
        put_value(x, num, quoted);
    } else {
        failed = true;
    }
    free(expr);
    free(inner.field.buf);
    free(src);
}

/* Expands the $... reference at p (pointing at '$'); returns the text after it. */
static const char *expand_dollar(expander *x, const char *p, bool quoted)
{
    if (p[1] == '(') {
        const char *end = skip_substitution(p + 2);
        if (!end) /* cannot happen: the lexer has checked it */
            return p + strlen(p);

        /* $((...)) if the second '(' is closed right before the last ')'.
         * Otherwise it is a substitution: $((a); (b)). */
        if (p[2] == '(' && skip_substitution(p + 3) == end - 1) {
            expand_arith(x, p + 3, (size_t)(end - 2 - (p + 3)), quoted);
            return end;
        }

        size_t n = (size_t)(end - 1 - (p + 2));
        char *src = xmalloc(n + 1);
        memcpy(src, p + 2, n);
        src[n] = '\0';

        sbuf text = {0};
        x->status = capture_output(src, &text);
        if (text.buf)
            put_value(x, text.buf, quoted);
        free(text.buf);
        free(src);
        return end;
    }

    if (p[1] == '?') {
        char num[16];
        snprintf(num, sizeof num, "%d", g_last_status);
        put_value(x, num, quoted);
        return p + 2;
    }

    bool braces = p[1] == '{';
    const char *start = p + 1 + braces;
    const char *end = start;
    while (isalnum((unsigned char)*end) || *end == '_')
        end++;

    if (end == start || (braces && *end != '}')) {
        put_quoted(x, '$'); /* lone '$' is literal */
        return p + 1;
    }

    size_t n = (size_t)(end - start);
    char *name = xmalloc(n + 1);
    memcpy(name, start, n);
    name[n] = '\0';
    const char *val = var_get(name);
    if (val)
        put_value(x, val, quoted);
    free(name);
    return end + braces;
}

static const char *expand_double_quotes(expander *x, const char *p)
{
    x->in_field = true;
    while (*p && *p != '"') {
        if (*p == '\\' && (p[1] == '"' || p[1] == '\\' || p[1] == '$')) {
            put_quoted(x, p[1]);
            p += 2;
        } else if (p[0] == '\\' && p[1] == '\n') {
            p += 2; /* joined lines */
        } else if (*p == '$') {
            p = expand_dollar(x, p, true);
        } else {
            put_quoted(x, *p++);
        }
    }
    return *p ? p + 1 : p;
}

static void expand_word(expander *x, const char *p)
{
    if (*p == '~' && (p[1] == '/' || p[1] == '\0')) {
        const char *home = var_get("HOME");
        put_value(x, home ? home : "~", true);
        p++;
    }
    while (*p) {
        if (*p == '\'') {
            x->in_field = true;
            for (p++; *p && *p != '\''; p++)
                put_quoted(x, *p);
            if (*p)
                p++;
        } else if (*p == '"') {
            p = expand_double_quotes(x, p + 1);
        } else if (*p == '\\') {
            p++;
            if (*p && *p != '\n')
                put_quoted(x, *p);
            if (*p)
                p++;
        } else if (*p == '$') {
            p = expand_dollar(x, p, false);
        } else {
            put_unquoted(x, *p++);
        }
    }
    end_field(x);
}

int expand_argv(const command *c, strvec *out)
{
    int status = 0;
    bool is_export = c->kind == CMD_SIMPLE && c->nassign < c->argc && strcmp(c->argv[c->nassign], "export") == 0;

    for (size_t i = c->nassign; i < c->argc; i++) {
        expander x = { .out = out, .status = status };
        const char *word = c->argv[i];
        size_t name = var_name_len(word);

        x.split = !(is_export && name && word[name] == '=');
        if (!x.split) /* `export NAME=value` works like NAME=value */
            for (const char *value = word + name + 1; word < value; word++)
                put_quoted(&x, *word);
        expand_word(&x, word);
        free(x.field.buf);
        status = x.status;
    }
    return status;
}

char *expand_string(const char *word, int *status)
{
    strvec v = {0};
    expander x = { .out = &v, .split = false, .status = status ? *status : 0 };

    expand_word(&x, word);
    free(x.field.buf);
    if (status)
        *status = x.status;
    char *s = v.len ? v.items[0] : xstrdup("");
    free(v.items); /* without splitting there is at most one field */
    return s;
}

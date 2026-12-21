/*
 * Arithmetic for $(( )): 64-bit signed integers with the operators and the
 * precedence of C, evaluated while parsing (precedence climbing).
 *
 *   primary : number (10, 0x1f, 017), NAME, ( expression )
 *   unary   : + - ! ~
 *   binary  : * / %  + -  << >>  < <= > >=  == !=  &  ^  |  &&  ||
 *   ternary : a ? b : c
 *   assign  : NAME = += -= *= /= %= <<= >>= &= ^= |=
 *
 * Overflow wraps around: the arithmetic is done on unsigned numbers, because
 * signed overflow is undefined behaviour in C.
 */
#include "shell.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *p;
    const char *error;  /* the first error; parsing stops being useful then */
    int skip;           /* > 0 in a branch that is parsed but not evaluated */
} arith;

typedef enum {
    OP_NONE, OP_OR, OP_AND, OP_BOR, OP_XOR, OP_BAND, OP_EQ, OP_NE,
    OP_LE, OP_GE, OP_LT, OP_GT, OP_SHL, OP_SHR, OP_ADD, OP_SUB,
    OP_MUL, OP_DIV, OP_MOD,
} arith_op;

/* Longer operators first. */
static const struct {
    const char *text;
    arith_op op;
    int prec;
} BINARY[] = {
    { "||", OP_OR,  1 }, { "&&", OP_AND, 2 }, { "==", OP_EQ,  6 },
    { "!=", OP_NE,  6 }, { "<<", OP_SHL, 8 }, { ">>", OP_SHR, 8 },
    { "<=", OP_LE,  7 }, { ">=", OP_GE,  7 }, { "|",  OP_BOR, 3 },
    { "^",  OP_XOR, 4 }, { "&",  OP_BAND, 5 }, { "<", OP_LT,  7 },
    { ">",  OP_GT,  7 }, { "+",  OP_ADD, 9 }, { "-",  OP_SUB, 9 },
    { "*",  OP_MUL, 10 }, { "/", OP_DIV, 10 }, { "%", OP_MOD, 10 },
};

#define NBINARY (sizeof BINARY / sizeof BINARY[0])

static long long expression(arith *a);

static long long fail(arith *a, const char *msg)
{
    if (!a->error)
        a->error = msg;
    return 0;
}

static void skip_space(arith *a)
{
    while (isspace((unsigned char)*a->p))
        a->p++;
}

static bool eat(arith *a, char c)
{
    skip_space(a);
    if (*a->p != c)
        return false;
    a->p++;
    return true;
}

/* Finds the binary operator at the current position; NBINARY if none. */
static size_t find_binary(arith *a)
{
    size_t i = 0;
    skip_space(a);
    while (i < NBINARY && strncmp(a->p, BINARY[i].text, strlen(BINARY[i].text)) != 0)
        i++;
    return i;
}

static long long apply(arith *a, arith_op op, long long l, long long r)
{
    unsigned long long ul = (unsigned long long)l, ur = (unsigned long long)r;

    switch (op) {
    case OP_OR:   return l || r;
    case OP_AND:  return l && r;
    case OP_BOR:  return l | r;
    case OP_XOR:  return l ^ r;
    case OP_BAND: return l & r;
    case OP_EQ:   return l == r;
    case OP_NE:   return l != r;
    case OP_LE:   return l <= r;
    case OP_GE:   return l >= r;
    case OP_LT:   return l < r;
    case OP_GT:   return l > r;
    case OP_SHL:  return (long long)(ul << (ur & 63));
    case OP_SHR:  return l >> (ur & 63);
    case OP_ADD:  return (long long)(ul + ur);
    case OP_SUB:  return (long long)(ul - ur);
    case OP_MUL:  return (long long)(ul * ur);
    case OP_DIV:
    case OP_MOD:
        if (r == 0)
            return a->skip ? 0 : fail(a, "division by zero");
        if (r == -1) /* LLONG_MIN / -1 overflows */
            return op == OP_DIV ? (long long)(0 - ul) : 0;
        return op == OP_DIV ? l / r : l % r;
    default:
        return r;
    }
}

static long long number(arith *a, const char *s, const char **end)
{
    errno = 0;
    char *e;
    long long v = strtoll(s, &e, 0);
    if (errno == ERANGE)
        return fail(a, "number too large");
    *end = e;
    return v;
}

/* The value of a variable; it must be a number, unset or empty is 0. */
static long long variable(arith *a, const char *name)
{
    const char *s = var_get(name);
    if (a->skip || !s)
        return 0;
    while (isspace((unsigned char)*s))
        s++;
    if (*s == '\0')
        return 0;
    const char *end = s;
    long long v = number(a, s, &end);
    if (end == s)
        return fail(a, "variable is not a number");
    while (isspace((unsigned char)*end))
        end++;
    return *end ? fail(a, "variable is not a number") : v;
}

/* NAME, or NAME op= expression. */
static long long name_or_assignment(arith *a, size_t len)
{
    char *name = xmalloc(len + 1);
    memcpy(name, a->p, len);
    name[len] = '\0';
    a->p += len;

    bool is_assignment = false;
    arith_op op = OP_NONE;
    size_t i = find_binary(a);
    if (a->p[0] == '=' && a->p[1] != '=') {
        is_assignment = true;
        a->p++;
    } else if (i < NBINARY) {
        op = BINARY[i].op;
        size_t n = strlen(BINARY[i].text);
        bool has_assign_form = (op >= OP_SHL || op == OP_BOR || op == OP_XOR || op == OP_BAND);
        if (has_assign_form && a->p[n] == '=' && a->p[n + 1] != '=') {
            is_assignment = true;
            a->p += n + 1;
        }
    }

    long long v;
    if (is_assignment) {
        v = expression(a);
        if (op != OP_NONE && !a->error)
            v = apply(a, op, variable(a, name), v);
        if (!a->skip && !a->error) {
            char buf[32];
            snprintf(buf, sizeof buf, "%lld", v);
            var_set(name, buf);
        }
    } else {
        v = variable(a, name);
    }
    free(name);
    return v;
}

static long long unary(arith *a)
{
    skip_space(a);
    char c = *a->p;

    if (c == '+' || c == '-' || c == '!' || c == '~') {
        a->p++;
        long long v = unary(a);
        return c == '-' ? (long long)(0 - (unsigned long long)v) :
               c == '!' ? !v : c == '~' ? ~v : v;
    }
    if (c == '(') {
        a->p++;
        long long v = expression(a);
        return eat(a, ')') ? v : fail(a, "expected )");
    }
    if (isdigit((unsigned char)c)) {
        const char *end = a->p;
        long long v = number(a, a->p, &end);
        a->p = end;
        if (isalnum((unsigned char)*end) || *end == '_')
            return fail(a, "bad number");
        return v;
    }
    size_t len = var_name_len(a->p);
    return len ? name_or_assignment(a, len) : fail(a, "expected a number or a name");
}

/* Parses operators that bind at least as tightly as min_prec. */
static long long binary(arith *a, int min_prec)
{
    long long l = unary(a);

    for (;;) {
        size_t i = find_binary(a);
        if (a->error || i == NBINARY || BINARY[i].prec < min_prec)
            return l;
        arith_op op = BINARY[i].op;
        a->p += strlen(BINARY[i].text);

        /* && and || do not evaluate the right side when the left decides. */
        bool decided = (op == OP_AND && !l) || (op == OP_OR && l);
        a->skip += decided;
        long long r = binary(a, BINARY[i].prec + 1);
        a->skip -= decided;
        if (!a->error)
            l = apply(a, op, l, r);
    }
}

static long long expression(arith *a)
{
    long long cond = binary(a, 1);
    if (a->error || !eat(a, '?'))
        return cond;

    a->skip += !cond;
    long long yes = expression(a);
    a->skip -= !cond;
    if (!eat(a, ':'))
        return fail(a, "expected :");
    a->skip += !!cond;
    long long no = expression(a);
    a->skip -= !!cond;
    return cond ? yes : no;
}

bool arith_eval(const char *expr, long long *result)
{
    arith a = { .p = expr };

    skip_space(&a);
    *result = *a.p ? expression(&a) : 0; /* $(( )) is 0 */
    skip_space(&a);
    if (!a.error && *a.p)
        fail(&a, "unexpected text after the expression");
    if (a.error)
        fprintf(stderr, "cshell: %s: %s\n", expr, a.error);
    return !a.error;
}

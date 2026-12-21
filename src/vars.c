/*
 * Shell variables.
 *
 * Exported variables live in the process environment, so children get them
 * for free. Variables that are not exported live in a list here. A name is
 * never in both places.
 */
#include "shell.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

typedef struct var {
    char *name;
    char *value;
    struct var *next;
} var;

static var *locals = NULL;

/* Returns the link that points to the variable, or to NULL at the end. */
static var **find(const char *name)
{
    var **v = &locals;
    while (*v && strcmp((*v)->name, name) != 0)
        v = &(*v)->next;
    return v;
}

static void remove_local(const char *name)
{
    var **link = find(name);
    var *v = *link;
    if (!v)
        return;
    *link = v->next;
    free(v->name);
    free(v->value);
    free(v);
}

size_t var_name_len(const char *s)
{
    size_t n = 0;
    if (isdigit((unsigned char)*s))
        return 0;
    while (isalnum((unsigned char)s[n]) || s[n] == '_')
        n++;
    return n;
}

const char *var_get(const char *name)
{
    var *v = *find(name);
    return v ? v->value : getenv(name);
}

void var_set(const char *name, const char *value)
{
    if (getenv(name)) {
        setenv(name, value, 1); /* an exported variable stays exported */
        return;
    }
    var **link = find(name);
    char *copy = xstrdup(value); /* before free: value may be the old one */
    if (*link) {
        free((*link)->value);
        (*link)->value = copy;
        return;
    }
    var *v = xmalloc(sizeof *v);
    v->name = xstrdup(name);
    v->value = copy;
    v->next = NULL;
    *link = v;
}

void var_export(const char *name, const char *value)
{
    if (!value)
        value = var_get(name);
    if (value)
        setenv(name, value, 1);
    remove_local(name);
}

void var_unset(const char *name)
{
    unsetenv(name);
    remove_local(name);
}

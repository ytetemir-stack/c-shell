/*
 * Pathname expansion (globbing): *, ?, [abc], [a-z], [!abc].
 *
 * The pattern is split at '/', and each component that contains a wildcard
 * is matched against the entries of the directories found so far. Components
 * without wildcards are appended as they are.
 *
 * In a pattern a backslash makes the next character literal: this is how
 * expand.c passes on characters that were quoted in the source.
 */
#include "shell.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

bool glob_has_magic(const char *pat)
{
    for (; *pat; pat++) {
        if (*pat == '\\' && pat[1])
            pat++;
        else if (*pat == '*' || *pat == '?' || *pat == '[')
            return true;
    }
    return false;
}

char *glob_unescape(const char *pat)
{
    char *out = xmalloc(strlen(pat) + 1);
    char *w = out;

    for (; *pat; pat++) {
        if (*pat == '\\' && pat[1])
            pat++;
        *w++ = *pat;
    }
    *w = '\0';
    return out;
}

/*
 * Matches c against the bracket expression that starts at *pp ('[').
 * Returns 1 / 0 for match / no match and moves *pp past the closing ']'.
 * Returns -1 when there is no closing ']', so '[' is an ordinary character.
 */
static int match_bracket(const char **pp, unsigned char c)
{
    const char *p = *pp + 1;
    bool negate = false, matched = false;

    if (*p == '!' || *p == '^') {
        negate = true;
        p++;
    }
    /* A ']' in the first position is an ordinary member of the set. */
    for (bool first = true; first || *p != ']'; first = false) {
        if (*p == '\\' && p[1])
            p++;
        if (*p == '\0')
            return -1;
        unsigned char lo = (unsigned char)*p++, hi = lo;
        if (*p == '-' && p[1] != ']' && p[1] != '\0') {
            p++;
            if (*p == '\\' && p[1])
                p++;
            hi = (unsigned char)*p++;
        }
        if (lo <= c && c <= hi)
            matched = true;
    }
    *pp = p + 1;
    return matched != negate;
}

/*
 * Matches one path component. Iterative: on a mismatch it goes back to the
 * most recent '*' and lets it take one more character, so patterns such as
 * a*a*a*b need polynomial and not exponential time.
 */
bool glob_match(const char *pat, const char *s)
{
    const char *star_pat = NULL, *star_s = NULL;

    while (*s) {
        if (*pat == '*') {
            star_pat = ++pat;
            star_s = s;
            continue;
        }

        const char *next = pat;
        bool ok;
        int in_set;
        if (*pat == '?') {
            ok = true;
            next++;
        } else if (*pat == '[' &&
                   (in_set = match_bracket(&next, (unsigned char)*s)) >= 0) {
            ok = in_set;
        } else {
            if (*next == '\\' && next[1])
                next++;
            ok = *next == *s;
            if (*next)
                next++;
        }

        if (ok) {
            pat = next;
            s++;
        } else if (star_pat) {
            pat = star_pat;
            s = ++star_s;
        } else {
            return false;
        }
    }
    while (*pat == '*')
        pat++;
    return *pat == '\0';
}

static int by_name(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* Extends `prefix` with everything that matches `pat` (the rest of the path). */
static void walk(const char *prefix, const char *pat, strvec *out)
{
    sbuf path = {0};
    sb_puts(&path, prefix);
    while (*pat == '/')
        sb_putc(&path, *pat++);

    size_t n = strcspn(pat, "/");
    if (n == 0) {
        /* The whole pattern is used up: keep the path if it exists. */
        struct stat st;
        if (lstat(path.buf, &st) == 0)
            sv_push(out, xstrdup(path.buf));
        free(path.buf);
        return;
    }

    char *comp = xmalloc(n + 1);
    memcpy(comp, pat, n);
    comp[n] = '\0';
    const char *rest = pat + n;

    if (!glob_has_magic(comp)) {
        char *literal = glob_unescape(comp);
        sb_puts(&path, literal);
        free(literal);
        walk(path.buf, rest, out);
    } else {
        DIR *d = opendir(path.len ? path.buf : ".");
        struct dirent *e;
        size_t base = path.len;
        /* Hidden files only match a pattern that starts with a dot itself. */
        bool dot = comp[0] == '.' || (comp[0] == '\\' && comp[1] == '.');

        while (d && (e = readdir(d))) {
            if ((e->d_name[0] == '.' && !dot) || !glob_match(comp, e->d_name))
                continue;
            path.len = base;
            sb_puts(&path, e->d_name);
            walk(path.buf, rest, out);
        }
        if (d)
            closedir(d);
    }
    free(comp);
    free(path.buf);
}

size_t glob_expand(const char *pat, strvec *out)
{
    size_t before = out->len;

    walk("", pat, out);
    size_t found = out->len - before;
    if (found > 1)
        qsort(out->items + before, found, sizeof(char *), by_name);
    return found;
}

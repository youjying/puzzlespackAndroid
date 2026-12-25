/*
 * sudokupad-data.c: decode the puzzle data used by https://sudokupad.app
 * and by f-puzzles.
 *
 * A payload is a prefix ("scl", or "fpuz"/"fpuzzles" for f-puzzles data)
 * and then base64 of an LZ-String bit stream, which unpacks to JSON.
 * SudokuPad usually shortens the JSON first: single quotes, no quotes on
 * keys, short names for common keys and values, and nothing at all for
 * empty objects. The parser below reads both kinds.
 *
 * Payloads come from outside, so nothing here may trust them: every
 * failure must turn into an error message, and sizes are limited.
 */

#include <assert.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef NO_TGMATH_H
#  include <math.h>
#else
#  include <tgmath.h>
#endif

#include "puzzles.h"
#include "sudokupad-internal.h"

#define MAXUNITS 6000000               /* longest unpacked text */
#define MAXDEPTH 40
#define MAXSHAPES 6000
#define MAXPOINTS 200000

#define PXPERCELL 64.0F                /* SudokuPad's units for thickness */

/* ----------------------------------------------------------------------
 * Base64 and LZ-String.
 */

static int b64val(int c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-' || c == ' ') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
}

static const char *skip_prefix(const char *s, bool *fpuz)
{
    static const struct { const char *p; bool f; } prefixes[] = {
        { "scl", false }, { "ctc", false },
        { "fpuzzles", true }, { "fpuz", true },
    };
    int i;
    for (i = 0; i < lenof(prefixes); i++) {
        size_t n = strlen(prefixes[i].p);
        if (!strncmp(s, prefixes[i].p, n)) {
            *fpuz = prefixes[i].f;
            return s + n;
        }
    }
    return NULL;
}

bool spad_is_payload(const char *s)
{
    bool fpuz;
    s = skip_prefix(s, &fpuz);
    return s && strlen(s) > 12;
}

typedef struct bitsrc {
    const char *p;                     /* percent-encoding is allowed */
    int val, left;
    bool over;
} bitsrc;

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int getbits(bitsrc *b, int n)
{
    int i, ret = 0;
    for (i = 0; i < n; i++) {
        if (!b->left) {
            int c = (unsigned char)*b->p, v;
            if (!c || c == '=') {
                b->over = true;
                return 0;
            }
            b->p++;
            if (c == '%' && hexval(b->p[0]) >= 0 && hexval(b->p[1]) >= 0) {
                c = hexval(b->p[0]) * 16 + hexval(b->p[1]);
                b->p += 2;
                if (c == '=') {
                    b->over = true;
                    return 0;
                }
            }
            v = b64val(c);
            if (v < 0) {
                b->over = true;
                return 0;
            }
            b->val = v;
            b->left = 6;
        }
        b->left--;
        ret |= ((b->val >> b->left) & 1) << i;
    }
    return ret;
}

typedef struct outbuf {
    char *s;
    size_t len, size;
} outbuf;

static void outbyte(outbuf *o, int c)
{
    if (o->len + 1 >= o->size) {
        o->size = o->size * 3 / 2 + 256;
        o->s = sresize(o->s, o->size, char);
    }
    o->s[o->len++] = (char)c;
    o->s[o->len] = '\0';
}

static void oututf8(outbuf *o, unsigned long c)
{
    if (c < 0x80) {
        outbyte(o, (int)c);
    } else if (c < 0x800) {
        outbyte(o, 0xC0 | (int)(c >> 6));
        outbyte(o, 0x80 | (int)(c & 0x3F));
    } else if (c < 0x10000) {
        outbyte(o, 0xE0 | (int)(c >> 12));
        outbyte(o, 0x80 | (int)((c >> 6) & 0x3F));
        outbyte(o, 0x80 | (int)(c & 0x3F));
    } else {
        outbyte(o, 0xF0 | (int)(c >> 18));
        outbyte(o, 0x80 | (int)((c >> 12) & 0x3F));
        outbyte(o, 0x80 | (int)((c >> 6) & 0x3F));
        outbyte(o, 0x80 | (int)(c & 0x3F));
    }
}

static void outunit(outbuf *o, unsigned *high, unsigned u)
{
    if (u >= 0xD800 && u < 0xDC00) {
        *high = u;
        return;
    }
    if (u >= 0xDC00 && u < 0xE000) {
        if (*high)
            oututf8(o, 0x10000UL + ((unsigned long)(*high - 0xD800) << 10) +
                    (u - 0xDC00));
        *high = 0;
        return;
    }
    *high = 0;
    if (u)                             /* never let a NUL through */
        oututf8(o, u);
}

/*
 * Each dictionary entry is an earlier entry plus one character, so they
 * are stored as such links.
 */
typedef struct lzent {
    int prev, len;
    unsigned short first, last;
} lzent;

static char *lz_unpack(const char *in, const char **error)
{
    bitsrc b;
    lzent *dict = NULL;
    int ndict = 3, dictsize = 0, nbits = 3, enlarge = 4;
    int w, total = 0, bufsize = 0;
    unsigned short *buf = NULL;
    unsigned high = 0;
    outbuf o = { NULL, 0, 0 };
    bool ok = false, first = true;

    b.p = in;
    b.left = b.val = 0;
    b.over = false;
    w = -1;

    while (true) {
        int k = getbits(&b, first ? 2 : nbits), e, i;
        if (b.over || k == 2) {
            ok = !b.over;
            break;
        }
        if (ndict + 2 >= dictsize) {
            dictsize = dictsize * 3 / 2 + 64;
            dict = sresize(dict, dictsize, lzent);
        }
        if (k < 2) {
            unsigned u = getbits(&b, k ? 16 : 8);
            if (b.over)
                break;
            dict[ndict].prev = -1;
            dict[ndict].len = 1;
            dict[ndict].first = dict[ndict].last = (unsigned short)u;
            k = ndict++;
            if (!first && --enlarge == 0) {
                enlarge = 1 << nbits;
                nbits++;
            }
        } else if (k == ndict && w >= 0) {
            /* The entry about to be made: w plus its own first char */
            dict[ndict].prev = w;
            dict[ndict].len = dict[w].len + 1;
            dict[ndict].first = dict[w].first;
            dict[ndict].last = dict[w].first;
        } else if (k > ndict) {
            break;
        }
        if (nbits > 24)
            break;

        /* Output entry k */
        if (total > MAXUNITS - dict[k].len)
            break;
        total += dict[k].len;
        if (bufsize < dict[k].len) {
            bufsize = dict[k].len * 2 + 64;
            buf = sresize(buf, bufsize, unsigned short);
        }
        for (e = k, i = dict[k].len; i-- > 0; e = dict[e].prev)
            buf[i] = dict[e].last;
        for (i = 0; i < dict[k].len; i++)
            outunit(&o, &high, buf[i]);

        if (!first) {
            dict[ndict].prev = w;
            dict[ndict].len = dict[w].len + 1;
            dict[ndict].first = dict[w].first;
            dict[ndict].last = dict[k].first;
            ndict++;
            if (--enlarge == 0) {
                enlarge = 1 << nbits;
                nbits++;
            }
        }
        first = false;
        w = k;
    }

    sfree(dict);
    sfree(buf);
    if (!ok || !o.s) {
        sfree(o.s);
        *error = "Puzzle data is damaged or incomplete";
        return NULL;
    }
    return o.s;
}

char *spad_unpack(const char *payload, const char **error)
{
    bool fpuz;
    const char *s = skip_prefix(payload, &fpuz);
    if (!s) {
        *error = "Not SudokuPad puzzle data";
        return NULL;
    }
    return lz_unpack(s, error);
}

/* Compression, for generated puzzles. The input is plain ASCII. */

typedef struct bitdst {
    outbuf o;
    int val, n;
} bitdst;

static void putbits(bitdst *b, int v, int n)
{
    static const char b64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    while (n-- > 0) {
        b->val = b->val << 1 | (v & 1);
        v >>= 1;
        if (++b->n == 6) {
            outbyte(&b->o, b64[b->val]);
            b->val = b->n = 0;
        }
    }
}

typedef struct lzcent {
    int parent, c, next;               /* hash chain */
    bool fresh;                        /* single char not yet sent */
} lzcent;

#define LZHASH 1024

static int lz_find(const lzcent *d, const int *hash, int parent, int c)
{
    int i = hash[(unsigned)(parent * 31 + c + 31) % LZHASH];
    while (i >= 0 && !(d[i].parent == parent && d[i].c == c))
        i = d[i].next;
    return i;
}

static int lz_add(lzcent **d, int *n, int *size, int *hash,
                  int parent, int c, bool fresh)
{
    unsigned h = (unsigned)(parent * 31 + c + 31) % LZHASH;
    if (*n >= *size) {
        *size = *size * 3 / 2 + 64;
        *d = sresize(*d, *size, lzcent);
    }
    (*d)[*n].parent = parent;
    (*d)[*n].c = c;
    (*d)[*n].fresh = fresh;
    (*d)[*n].next = hash[h];
    hash[h] = *n;
    return (*n)++;
}

static void lz_emit(bitdst *b, lzcent *d, int w, int *nbits, int *enlarge)
{
    if (d[w].fresh) {
        putbits(b, 0, *nbits);
        putbits(b, d[w].c, 8);
        d[w].fresh = false;
        if (--*enlarge == 0) {
            *enlarge = 1 << *nbits;
            ++*nbits;
        }
    } else {
        putbits(b, w, *nbits);
    }
    if (--*enlarge == 0) {
        *enlarge = 1 << *nbits;
        ++*nbits;
    }
}

char *spad_encode(const char *json)
{
    bitdst b = { { NULL, 0, 0 }, 0, 0 };
    lzcent *d = NULL;
    int *hash = snewn(LZHASH, int);
    int n = 0, size = 0, nbits = 2, enlarge = 2, w = -1, i;

    for (i = 0; i < LZHASH; i++)
        hash[i] = -1;
    outbyte(&b.o, 's');
    outbyte(&b.o, 'c');
    outbyte(&b.o, 'l');
    for (i = 0; i < 3; i++)            /* codes 0-2 are special */
        lz_add(&d, &n, &size, hash, -2, i, false);

    for (; *json; json++) {
        int c = (unsigned char)*json, wc;
        assert(c < 0x80);
        if (lz_find(d, hash, -1, c) < 0)
            lz_add(&d, &n, &size, hash, -1, c, true);
        wc = lz_find(d, hash, w, c);
        if (wc < 0) {
            lz_emit(&b, d, w, &nbits, &enlarge);
            lz_add(&d, &n, &size, hash, w, c, false);
            wc = lz_find(d, hash, -1, c);
        }
        w = wc;
    }
    if (w >= 0)
        lz_emit(&b, d, w, &nbits, &enlarge);
    putbits(&b, 2, nbits);
    putbits(&b, 0, 6 - b.n);
    while ((b.o.len - 3) % 4)
        outbyte(&b.o, '=');
    sfree(d);
    sfree(hash);
    return b.o.s;
}

/* ----------------------------------------------------------------------
 * JSON, in both dialects.
 */

enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ };

typedef struct jval {
    int type;
    double num;                        /* also J_BOOL */
    char *str;
    int n, size;
    struct jval **v;
    char **keys;                       /* J_OBJ */
} jval;

typedef struct jparse {
    const char *p;
    bool shortened;
    bool fail;
    int depth, count;
} jparse;

static jval *jnew(int type)
{
    jval *j = snew(jval);
    memset(j, 0, sizeof(*j));
    j->type = type;
    return j;
}

static void jfree(jval *j)
{
    int i;
    if (!j)
        return;
    for (i = 0; i < j->n; i++) {
        jfree(j->v[i]);
        if (j->keys)
            sfree(j->keys[i]);
    }
    sfree(j->v);
    sfree(j->keys);
    sfree(j->str);
    sfree(j);
}

static void jspace(jparse *s)
{
    while (*s->p == ' ' || *s->p == '\n' || *s->p == '\r' || *s->p == '\t')
        s->p++;
}

static char *jstring(jparse *s)
{
    char q = *s->p++;
    outbuf o = { NULL, 0, 0 };
    unsigned high = 0;

    while (*s->p && *s->p != q) {
        if (*s->p == '\\') {
            char c = *++s->p;
            if (!c)
                break;
            s->p++;
            switch (c) {
              case 'n': outbyte(&o, '\n'); break;
              case 't': outbyte(&o, '\t'); break;
              case 'r': case 'b': case 'f': break;
              case 'u': {
                int i, v = 0;
                for (i = 0; i < 4; i++) {
                    int h = hexval(s->p[i]);
                    if (h < 0)
                        break;
                    v = v * 16 + h;
                }
                if (i == 4) {
                    outunit(&o, &high, v);
                    s->p += 4;
                }
                break;
              }
              default: outbyte(&o, c); break;
            }
        } else {
            outbyte(&o, *s->p++);
        }
    }
    if (*s->p)
        s->p++;
    else
        s->fail = true;
    if (!o.s)
        return dupstr("");
    return o.s;
}

static jval *jvalue(jparse *s, bool afterkey);

static void jappend(jval *j, char *key, jval *v)
{
    if (j->n >= j->size) {
        j->size = j->size * 3 / 2 + 4;
        j->v = sresize(j->v, j->size, jval *);
        if (j->type == J_OBJ)
            j->keys = sresize(j->keys, j->size, char *);
    }
    if (j->type == J_OBJ)
        j->keys[j->n] = key;
    j->v[j->n++] = v;
}

static jval *jbare(jparse *s, bool afterkey)
{
    const char *start = s->p;
    size_t n;
    char *t;
    jval *j;
    size_t i;

    while (*s->p && !strchr(",]}", *s->p))
        s->p++;
    n = s->p - start;
    while (n > 0 && isspace((unsigned char)start[n-1]))
        n--;
    if (n == 0)
        return jnew(J_OBJ);            /* shortened data omits "{}" */
    t = snewn(n + 2, char);
    memcpy(t, start, n);
    t[n] = '\0';

    if (s->shortened && afterkey) {
        if (!strcmp(t, "t") || !strcmp(t, "f")) {
            j = jnew(J_BOOL);
            j->num = *t == 't';
            sfree(t);
            return j;
        }
        if (!strcmp(t, "#0") || !strcmp(t, "#F")) {
            j = jnew(J_STR);
            j->str = dupstr(t[1] == '0' ? "#000000" : "#FFFFFF");
            sfree(t);
            return j;
        }
        for (i = 0; i < n && hexval(t[i]) >= 0; i++);
        if (i == n && n == 6) {
            j = jnew(J_STR);
            memmove(t + 1, t, n + 1);
            *t = '#';
            /* one byte longer: t was allocated with room for it */
            j->str = t;
            return j;
        }
    }
    if (!strcmp(t, "true") || !strcmp(t, "false")) {
        j = jnew(J_BOOL);
        j->num = *t == 't';
        sfree(t);
    } else if (!strcmp(t, "null")) {
        j = jnew(J_NULL);
        sfree(t);
    } else if (strspn(t, "0123456789+-.eE") == n) {
        j = jnew(J_NUM);
        j->num = atof(t);
        if (!(j->num > -1e9 && j->num < 1e9))
            j->num = 0;                /* includes NaN */
        sfree(t);
    } else {
        j = jnew(J_STR);
        j->str = t;
    }
    return j;
}

static jval *jvalue(jparse *s, bool afterkey)
{
    jval *j;

    jspace(s);
    if (s->fail || ++s->count > 2000000) {
        s->fail = true;
        return jnew(J_NULL);
    }
    if (*s->p == '"' || *s->p == '\'') {
        j = jnew(J_STR);
        j->str = jstring(s);
        return j;
    }
    if (*s->p == '[' || *s->p == '{') {
        bool obj = *s->p == '{';
        char end = obj ? '}' : ']';
        j = jnew(obj ? J_OBJ : J_ARR);
        s->p++;
        if (++s->depth > MAXDEPTH) {
            s->fail = true;
            return j;
        }
        jspace(s);
        if (*s->p == end) {
            s->p++;
            s->depth--;
            return j;
        }
        while (!s->fail) {
            char *key = NULL;
            jspace(s);
            if (obj) {
                if (*s->p == '"' || *s->p == '\'') {
                    key = jstring(s);
                } else {
                    const char *start = s->p;
                    while (*s->p && !strchr(":,}]", *s->p))
                        s->p++;
                    key = snewn(s->p - start + 1, char);
                    memcpy(key, start, s->p - start);
                    key[s->p - start] = '\0';
                }
                jspace(s);
                if (*s->p != ':') {
                    sfree(key);
                    s->fail = true;
                    break;
                }
                s->p++;
            }
            jappend(j, key, jvalue(s, obj));
            jspace(s);
            if (*s->p == ',') {
                s->p++;
                continue;
            }
            if (*s->p == end)
                s->p++;
            else
                s->fail = true;
            break;
        }
        s->depth--;
        return j;
    }
    return jbare(s, afterkey);
}

static jval *jread(const char *text)
{
    jparse s;
    jval *j;
    s.p = text;
    s.shortened = !strchr(text, '"');
    s.fail = false;
    s.depth = s.count = 0;
    j = jvalue(&s, false);
    if (s.fail || j->type != J_OBJ) {
        jfree(j);
        return NULL;
    }
    return j;
}

/* Look up a key, or its short form. */
static const jval *jget(const jval *j, const char *key, const char *brief)
{
    int i;
    if (!j || j->type != J_OBJ)
        return NULL;
    for (i = 0; i < j->n; i++)
        if (!strcmp(j->keys[i], key) || (brief && !strcmp(j->keys[i], brief)))
            return j->v[i]->type == J_NULL ? NULL : j->v[i];
    return NULL;
}

static int jcount(const jval *j)
{
    return j && j->type == J_ARR ? j->n : 0;
}

static float jnum(const jval *j, float dflt)
{
    if (!j)
        return dflt;
    if (j->type == J_NUM || j->type == J_BOOL)
        return (float)j->num;
    if (j->type == J_STR && *j->str) {
        double d = atof(j->str);
        return d > -1e9 && d < 1e9 ? (float)d : dflt;
    }
    return dflt;
}

static bool jtrue(const jval *j)
{
    return j && ((j->type == J_BOOL && j->num) ||
                 (j->type == J_NUM && j->num) ||
                 (j->type == J_STR && !strcmp(j->str, "true")));
}

/* A string or number as text; NULL if neither, or empty. */
static char *jtext(const jval *j)
{
    char buf[40];
    if (!j)
        return NULL;
    if (j->type == J_STR)
        return *j->str ? dupstr(j->str) : NULL;
    if (j->type == J_NUM) {
        sprintf(buf, "%.10g", j->num);
        return dupstr(buf);
    }
    return NULL;
}

/* ----------------------------------------------------------------------
 * Colours.
 */

static spad_colour rgba(int r, int g, int b, int a)
{
    spad_colour c;
    c.r = r; c.g = g; c.b = b; c.a = a;
    return c;
}

static spad_colour parse_colour(const jval *j, spad_colour dflt)
{
    static const struct { const char *name; unsigned long v; } names[] = {
        { "black", 0x000000 }, { "white", 0xffffff }, { "red", 0xff0000 },
        { "green", 0x008000 }, { "blue", 0x0000ff }, { "gray", 0x808080 },
        { "grey", 0x808080 }, { "yellow", 0xffff00 }, { "orange", 0xffa500 },
        { "purple", 0x800080 }, { "pink", 0xffc0cb }, { "cyan", 0x00ffff },
        { "magenta", 0xff00ff }, { "lime", 0x00ff00 }, { "brown", 0xa52a2a },
        { "gold", 0xffd700 }, { "silver", 0xc0c0c0 }, { "teal", 0x008080 },
        { "navy", 0x000080 }, { "maroon", 0x800000 }, { "violet", 0xee82ee },
        { "lightgray", 0xd3d3d3 }, { "lightgrey", 0xd3d3d3 },
        { "darkgray", 0xa9a9a9 }, { "darkgrey", 0xa9a9a9 },
        { "lightblue", 0xadd8e6 }, { "lightgreen", 0x90ee90 },
        { "darkgreen", 0x006400 }, { "darkblue", 0x00008b },
        { "skyblue", 0x87ceeb }, { "indigo", 0x4b0082 },
    };
    const char *s;
    size_t n;
    int i, h[8];

    if (!j || j->type != J_STR)
        return dflt;
    s = j->str;
    while (*s == ' ')
        s++;
    if (!strcmp(s, "transparent") || !strcmp(s, "none"))
        return rgba(0, 0, 0, 0);
    if (*s == '#') {
        s++;
        n = strlen(s);
        if (n > 8)
            n = 8;
        for (i = 0; i < (int)n; i++)
            if ((h[i] = hexval(s[i])) < 0)
                return dflt;
        if (n == 3 || n == 4)
            return rgba(h[0]*17, h[1]*17, h[2]*17, n == 4 ? h[3]*17 : 255);
        if (n == 6 || n == 8)
            return rgba(h[0]*16+h[1], h[2]*16+h[3], h[4]*16+h[5],
                        n == 8 ? h[6]*16+h[7] : 255);
        return dflt;
    }
    if (!strncmp(s, "rgb", 3)) {
        double v[4] = { 0, 0, 0, 1 };
        const char *q = strchr(s, '(');
        for (i = 0; q && i < 4; i++) {
            v[i] = atof(q + 1);
            q = strchr(q + 1, ',');
        }
        for (i = 0; i < 3; i++)
            v[i] = v[i] >= 0 && v[i] <= 255 ? v[i] : 0;
        v[3] = v[3] >= 0 && v[3] <= 1 ? v[3] : 1;
        return rgba((int)v[0], (int)v[1], (int)v[2], (int)(v[3] * 255));
    }
    for (i = 0; i < lenof(names); i++)
        if (!strcmp(s, names[i].name))
            return rgba((names[i].v >> 16) & 255, (names[i].v >> 8) & 255,
                        names[i].v & 255, 255);
    return dflt;
}

/* ----------------------------------------------------------------------
 * Building the puzzle.
 */

static spad_shape *new_shape(spad_puzzle *p, int kind)
{
    spad_shape *s;
    if (p->nshapes >= MAXSHAPES)
        return NULL;
    if (p->nshapes >= p->shapesize) {
        p->shapesize = p->shapesize * 3 / 2 + 32;
        p->shapes = sresize(p->shapes, p->shapesize, spad_shape);
    }
    s = &p->shapes[p->nshapes++];
    memset(s, 0, sizeof(*s));
    s->kind = kind;
    return s;
}

static void add_cell(int **cells, int *n, int c)
{
    int i;
    for (i = 0; i < *n; i++)
        if ((*cells)[i] == c)
            return;
    if (!(*n & (*n + 1)) || !*cells)   /* grow at 0, 1, 3, 7, 15... */
        *cells = sresize(*cells, 2 * *n + 2, int);
    (*cells)[(*n)++] = c;
}

/* "r1c2", "r1c1-r3c3", any number of them; R and C may be upper case. */
static void parse_cellstring(const spad_puzzle *p, const char *s,
                             int **cells, int *n)
{
    int r0 = -1, c0 = -1;
    bool range = false;
    while (*s) {
        if ((*s == 'r' || *s == 'R') && isdigit((unsigned char)s[1])) {
            int r = 0, c = 0;
            const char *q = s + 1;
            while (isdigit((unsigned char)*q) && r < 1000)
                r = r * 10 + *q++ - '0';
            if ((*q == 'c' || *q == 'C') && isdigit((unsigned char)q[1])) {
                q++;
                while (isdigit((unsigned char)*q) && c < 1000)
                    c = c * 10 + *q++ - '0';
                r--;
                c--;
                if (range && r0 >= 0) {
                    int y, x;
                    for (y = max(0, min(r0, r));
                         y <= max(r0, r) && y < p->h; y++)
                        for (x = max(0, min(c0, c));
                             x <= max(c0, c) && x < p->w; x++)
                            add_cell(cells, n, y * p->w + x);
                } else if (r >= 0 && r < p->h && c >= 0 && c < p->w) {
                    add_cell(cells, n, r * p->w + c);
                }
                r0 = r;
                c0 = c;
                range = false;
                s = q;
                continue;
            }
        }
        if (*s == '-')
            range = true;
        else if (*s != ' ')
            range = false;
        s++;
    }
}

/* An array of [row, col], or of strings, or one string. */
static void parse_cells(const spad_puzzle *p, const jval *j,
                        int **cells, int *n)
{
    int i;
    *cells = NULL;
    *n = 0;
    if (!j)
        return;
    if (j->type == J_STR) {
        parse_cellstring(p, j->str, cells, n);
        return;
    }
    for (i = 0; i < jcount(j); i++) {
        const jval *e = j->v[i];
        if (e->type == J_STR) {
            parse_cellstring(p, e->str, cells, n);
        } else if (jcount(e) >= 2) {
            float r = floor(jnum(e->v[0], -1)), c = floor(jnum(e->v[1], -1));
            if (r >= 0 && r < p->h && c >= 0 && c < p->w)
                add_cell(cells, n, (int)r * p->w + (int)c);
        }
    }
}

static void add_point(spad_shape *s, float x, float y)
{
    if (s->npts >= MAXPOINTS || !(fabs(x) < 1000) || !(fabs(y) < 1000))
        return;
    if (!(s->npts & (s->npts + 1)) || !s->pts)
        s->pts = sresize(s->pts, 2 * (2 * s->npts + 2), float);
    s->pts[2 * s->npts] = x;
    s->pts[2 * s->npts + 1] = y;
    s->npts++;
}

static void begin_sub(spad_shape *s)
{
    if (s->nsub && s->sub[s->nsub-1] == s->npts)
        return;                        /* the last one is still empty */
    s->sub = sresize(s->sub, s->nsub + 1, int);
    s->sub[s->nsub++] = s->npts;
}

static bool svg_num(const char **p, float *v)
{
    char *end;
    double d;
    while (**p == ' ' || **p == ',' || **p == '\n' || **p == '\t')
        (*p)++;
    if (!isdigit((unsigned char)**p) && !strchr("+-.", **p))
        return false;
    if (!**p)
        return false;
    d = strtod(*p, &end);
    if (end == *p)
        return false;
    *p = end;
    *v = d > -1e6 && d < 1e6 ? (float)d : 0;
    return true;
}

/* An SVG path, in units of 1/64 cell. */
static void parse_path(spad_shape *s, const char *d)
{
    const float u = PXPERCELL;
    float x = 0, y = 0, sx = 0, sy = 0, kx = 0, ky = 0;
    char cmd = 0, prev = 0;

    while (*d) {
        float a[7];
        int need, i;
        bool rel;
        while (*d == ' ' || *d == ',' || *d == '\n' || *d == '\t')
            d++;
        if (!*d)
            break;
        if (isalpha((unsigned char)*d))
            cmd = *d++;
        else if (cmd == 'M')
            cmd = 'L';
        else if (cmd == 'm')
            cmd = 'l';
        else if (cmd == 'z' || cmd == 'Z')
            return;
        switch (toupper((unsigned char)cmd)) {
          case 'M': case 'L': case 'T': need = 2; break;
          case 'H': case 'V': need = 1; break;
          case 'C': need = 6; break;
          case 'S': case 'Q': need = 4; break;
          case 'A': need = 7; break;
          case 'Z': need = 0; break;
          default: return;
        }
        rel = islower((unsigned char)cmd);
        for (i = 0; i < need; i++)
            if (!svg_num(&d, &a[i]))
                return;
        switch (toupper((unsigned char)cmd)) {
          case 'M':
            x = a[0] + (rel ? x : 0);
            y = a[1] + (rel ? y : 0);
            sx = x;
            sy = y;
            begin_sub(s);
            add_point(s, x/u, y/u);
            break;
          case 'L': case 'T':
            x = a[0] + (rel ? x : 0);
            y = a[1] + (rel ? y : 0);
            add_point(s, x/u, y/u);
            break;
          case 'H':
            x = a[0] + (rel ? x : 0);
            add_point(s, x/u, y/u);
            break;
          case 'V':
            y = a[0] + (rel ? y : 0);
            add_point(s, x/u, y/u);
            break;
          case 'Z':
            x = sx;
            y = sy;
            add_point(s, x/u, y/u);
            s->closed = true;
            break;
          case 'A':
            /* Rare, and only decoration: a straight line will do. */
            x = a[5] + (rel ? x : 0);
            y = a[6] + (rel ? y : 0);
            add_point(s, x/u, y/u);
            break;
          default: {
            float x1, y1, x2, y2, x3, y3;
            int k;
            for (i = 0; rel && i < need; i += 2) {
                a[i] += x;
                a[i+1] += y;
            }
            if (need == 6) {
                x1 = a[0]; y1 = a[1]; x2 = a[2]; y2 = a[3]; x3 = a[4]; y3 = a[5];
            } else if (toupper((unsigned char)cmd) == 'S') {
                bool smooth = strchr("CcSs", prev) != NULL && prev;
                x1 = smooth ? 2*x - kx : x;
                y1 = smooth ? 2*y - ky : y;
                x2 = a[0]; y2 = a[1]; x3 = a[2]; y3 = a[3];
            } else {
                x3 = a[2]; y3 = a[3];
                x1 = x + 2*(a[0]-x)/3; y1 = y + 2*(a[1]-y)/3;
                x2 = x3 + 2*(a[0]-x3)/3; y2 = y3 + 2*(a[1]-y3)/3;
            }
            for (k = 1; k <= 8; k++) {
                float t = k / 8.0F, m = 1 - t;
                add_point(s, (m*m*m*x + 3*m*m*t*x1 + 3*m*t*t*x2 + t*t*t*x3)/u,
                          (m*m*m*y + 3*m*m*t*y1 + 3*m*t*t*y2 + t*t*t*y3)/u);
            }
            kx = x2;
            ky = y2;
            x = x3;
            y = y3;
            break;
          }
        }
        prev = cmd;
    }
}

static void line_bounds(spad_shape *s)
{
    int i;
    float m = s->thickness / 2 + (s->kind == SPAD_ARROW ? s->headlen : 0);
    s->x0 = s->y0 = 1000;
    s->x1 = s->y1 = -1000;
    for (i = 0; i < s->npts; i++) {
        s->x0 = min(s->x0, s->pts[2*i] - m);
        s->x1 = max(s->x1, s->pts[2*i] + m);
        s->y0 = min(s->y0, s->pts[2*i+1] - m);
        s->y1 = max(s->y1, s->pts[2*i+1] + m);
    }
}

static void apply_opacity(spad_colour *c, const jval *j)
{
    float o = jnum(jget(j, "opacity", NULL), 1);
    if (o >= 0 && o < 1)
        c->a = (unsigned char)(c->a * o);
}

static void load_line(spad_puzzle *p, const jval *j, int kind)
{
    const jval *wp = jget(j, "wayPoints", "wp"), *d = jget(j, "d", "d2");
    const jval *target = jget(j, "target", NULL);
    spad_shape *s;
    int i;

    if (!j || j->type != J_OBJ || (!jcount(wp) && !(d && d->type == J_STR)))
        return;
    if (!(s = new_shape(p, kind)))
        return;
    s->colour = parse_colour(jget(j, "color", "c"), rgba(0, 0, 0, 255));
    s->fill = parse_colour(jget(j, "fill", NULL), rgba(0, 0, 0, 0));
    apply_opacity(&s->colour, j);
    apply_opacity(&s->fill, j);
    s->thickness = jnum(jget(j, "thickness", "th"), 1) / PXPERCELL;
    s->thickness = max(0.0F, min(s->thickness, 20.0F));
    s->headlen = jnum(jget(j, "headLength", "hl"), 0.3F);
    s->headlen = max(0.0F, min(s->headlen, 1.0F));
    if (target && target->type == J_STR)
        s->over = !strcmp(target->str, "overlay");
    if (d && d->type == J_STR) {
        parse_path(s, d->str);
    } else {
        begin_sub(s);
        for (i = 0; i < jcount(wp); i++)
            if (jcount(wp->v[i]) >= 2)
                add_point(s, jnum(wp->v[i]->v[1], 0), jnum(wp->v[i]->v[0], 0));
        if (s->npts > 3 && s->pts[0] == s->pts[2*s->npts-2] &&
            s->pts[1] == s->pts[2*s->npts-1])
            s->closed = true;
    }
    if (!s->nsub && s->npts)
        begin_sub(s);
    line_bounds(s);
}

static void box_bounds(spad_shape *s)
{
    float hw = s->w / 2 + s->thickness, hh = s->h / 2 + s->thickness;
    if (s->angle) {
        float m = max(hw, hh) * 1.5F;
        hw = hh = m;
    }
    if (s->text) {
        /* Allow for every character being about 0.6 of the size */
        float tw = 0.1F;
        const char *t;
        for (t = s->text; *t; t++)
            if ((*t & 0xC0) != 0x80)   /* once per UTF-8 character */
                tw += 0.35F * s->fontsize;
        hw = max(hw, s->angle ? max(tw, s->fontsize) : tw);
        hh = max(hh, s->angle ? max(tw, s->fontsize) : s->fontsize * 0.7F);
    }
    s->x0 = s->cx - hw;
    s->x1 = s->cx + hw;
    s->y0 = s->cy - hh;
    s->y1 = s->cy + hh;
}

static spad_shape *add_box(spad_puzzle *p, int kind, float cx, float cy,
                           float w, float h, bool rounded,
                           spad_colour fill, spad_colour border,
                           const char *text, float fontsize)
{
    spad_shape *s = new_shape(p, kind);
    if (!s)
        return NULL;
    s->cx = cx;
    s->cy = cy;
    s->w = w;
    s->h = h;
    s->rounded = rounded;
    s->fill = fill;
    s->border = border;
    s->thickness = 2 / PXPERCELL;
    s->text = text && *text ? dupstr(text) : NULL;
    s->fontsize = fontsize;
    s->textcolour = rgba(0, 0, 0, 255);
    box_bounds(s);
    return s;
}

static float clampf(float v, float lo, float hi)
{
    return v > lo ? (v < hi ? v : hi) : lo;   /* NaN gives lo */
}

static void load_box(spad_puzzle *p, const jval *j, int kind)
{
    const jval *ct = jget(j, "center", "ct");
    const jval *f;
    spad_shape *s;
    char *text;
    const spad_colour none = rgba(0, 0, 0, 0);

    if (jcount(ct) < 2)
        return;
    text = jtext(jget(j, "text", "te"));
    f = jget(j, "fontSize", "fs");
    s = add_box(p, kind, clampf(jnum(ct->v[1], 0), -100, 100),
                clampf(jnum(ct->v[0], 0), -100, 100),
                clampf(jnum(jget(j, "width", "w"), 0), 0, 100),
                clampf(jnum(jget(j, "height", "h"), 0), 0, 100),
                jtrue(jget(j, "rounded", "r")),
                parse_colour(jget(j, "backgroundColor", "c2"), none),
                parse_colour(jget(j, "borderColor", "c1"), none),
                text, clampf(jnum(f, 18), 1, 400) / PXPERCELL);
    sfree(text);
    if (!s)
        return;
    f = jget(j, "thickness", "th");
    if (!f)
        f = jget(j, "borderSize", NULL);
    s->thickness = clampf(jnum(f, 2), 0, 64) / PXPERCELL;
    s->angle = clampf(jnum(jget(j, "angle", NULL), 0), -720, 720);
    f = jget(j, "color", "c");
    if (!f)
        f = jget(j, "textColor", NULL);
    s->textcolour = parse_colour(f, rgba(0, 0, 0, 255));
    apply_opacity(&s->fill, j);
    apply_opacity(&s->border, j);
    apply_opacity(&s->textcolour, j);
    box_bounds(s);
}

static void set_meta(char **field, const char *s)
{
    if (!*field && s && *s)
        *field = dupstr(s);
}

static void set_solution(spad_puzzle *p, const char *s)
{
    int n = 0, known = 0, i;
    signed char *sol;
    if (p->solution)
        return;
    sol = snewn(p->w * p->h, signed char);
    for (; *s && n < p->w * p->h; s++) {
        int c = (unsigned char)*s;
        if (isspace(c) || c == ',')
            continue;
        if (c >= '0' && c <= '9')
            sol[n] = c - '0';
        else if (toupper(c) >= 'A' && toupper(c) <= 'F')
            sol[n] = toupper(c) - 'A' + 10;
        else
            sol[n] = -1;
        if (sol[n] >= 0)
            known++;
        n++;
    }
    while (*s && (isspace((unsigned char)*s) || *s == ','))
        s++;
    for (i = 0; i < n && sol[i] == 0; i++);
    if (n != p->w * p->h || *s || known == 0 || i == n) {
        sfree(sol);                    /* wrong length, or all blank */
        return;
    }
    p->solution = sol;
}

/* "title: Something" and so on. Returns true if it was one. */
static bool parse_meta(spad_puzzle *p, const char *s)
{
    static const char *const keys[] = {
        "title:", "author:", "rules:", "solution:", "msgcorrect:",
        "source:", "norowcol:", "antiknight:", "antiking:", "video:",
        "foglight:", "msgincorrect:", "description:"
    };
    int i;
    for (i = 0; i < lenof(keys); i++) {
        size_t n = strlen(keys[i]);
        if (!strncmp(s, keys[i], n)) {
            s += n;
            while (*s == ' ')
                s++;
            switch (i) {
              case 0: set_meta(&p->title, s); break;
              case 1: set_meta(&p->author, s); break;
              case 2: set_meta(&p->rules, s); break;
              case 3: set_solution(p, s); break;
              case 4: set_meta(&p->msgcorrect, s); break;
              case 6: p->norowcol = !strncmp(s, "true", 4); break;
              case 7: p->antiknight = !strncmp(s, "true", 4); break;
              case 8: p->antiking = !strncmp(s, "true", 4); break;
              case 10: {
                int *cells = NULL, n2 = 0;
                parse_cellstring(p, s, &cells, &n2);
                p->fog = true;
                while (n2-- > 0)
                    p->foglight[cells[n2]] = true;
                sfree(cells);
                break;
              }
            }
            return true;
        }
    }
    return false;
}

static void cage_bounds(const spad_puzzle *p, spad_shape *s)
{
    int i;
    s->x0 = s->y0 = 1000;
    s->x1 = s->y1 = -1000;
    for (i = 0; i < s->ncells; i++) {
        int x = s->cells[i] % p->w, y = s->cells[i] / p->w;
        s->x0 = min(s->x0, (float)x);
        s->y0 = min(s->y0, (float)y);
        s->x1 = max(s->x1, x + 1.0F);
        s->y1 = max(s->y1, y + 1.0F);
    }
}

static void add_cage(spad_puzzle *p, int ncells, int *cells, char *value,
                     bool unique, bool hidden, int style, spad_colour colour)
{
    spad_shape *s = ncells ? new_shape(p, SPAD_CAGE) : NULL;
    if (!s) {
        sfree(cells);
        sfree(value);
        return;
    }
    s->ncells = ncells;
    s->cells = cells;
    s->text = value;
    s->unique = unique;
    s->hidden = hidden;
    s->cagestyle = style;
    s->colour = colour;
    s->textcolour = rgba(0, 0, 0, 255);
    s->fontsize = 0.25F;
    cage_bounds(p, s);
}

static void load_cage(spad_puzzle *p, const jval *j)
{
    int *cells, n, i, style = SPAD_CAGE_KILLER;
    char *value = jtext(jget(j, "value", "v"));
    const jval *st = jget(j, "style", NULL), *ty = jget(j, "type", NULL);
    const jval *u = jget(j, "unique", NULL);
    bool unique = jtrue(u), hidden = jtrue(jget(j, "hidden", NULL));

    parse_cells(p, jget(j, "cells", "ce"), &cells, &n);
    if (value) {
        char *q = value;
        if (!strncmp(q, "FOGLIGHT", 8)) {
            p->fog = true;
            for (i = 0; i < n; i++)
                p->foglight[cells[i]] = true;
            sfree(value);
            sfree(cells);
            return;
        }
        if (parse_meta(p, q)) {
            sfree(value);
            value = NULL;
            hidden = true;
        }
    }
    if (st && st->type == J_STR) {
        if (!strcmp(st->str, "killer"))
            style = SPAD_CAGE_KILLER;
        else if (!strcmp(st->str, "box") || !strcmp(st->str, "extraregion"))
            style = SPAD_CAGE_REGION;
        else
            style = SPAD_CAGE_BOX;
    }
    if (ty && ty->type == J_STR &&
        (!strcmp(ty->str, "rowcol") || !strcmp(ty->str, "region") ||
         !strcmp(ty->str, "disjoint")))
        hidden = true;
    if (!u && style == SPAD_CAGE_KILLER && !hidden)
        unique = true;
    add_cage(p, n, cells, value, unique, hidden, style,
             parse_colour(jget(j, "borderColor", "c1"),
                          parse_colour(jget(j, "outlineC", NULL),
                                       rgba(0, 0, 0, 255))));
}

static int digit_of(const char *s)
{
    int v = 0;
    if (!s || !*s)
        return -1;
    if (s[1] == '\0' && toupper((unsigned char)*s) >= 'A' &&
        toupper((unsigned char)*s) <= 'F')
        return toupper((unsigned char)*s) - 'A' + 10;
    while (isdigit((unsigned char)*s) && v < 100)
        v = v * 10 + *s++ - '0';
    return !*s && v <= SPAD_MAXDIGIT ? v : -1;
}

static bool set_size(spad_puzzle *p, const jval *grid, const char **error)
{
    int r, w = 0, n;
    p->h = jcount(grid);
    for (r = 0; r < p->h; r++)
        w = max(w, jcount(grid->v[r]));
    p->w = w;
    if (p->w < 1 || p->h < 1) {
        *error = "Puzzle has no grid";
        return false;
    }
    if (p->w > SPAD_MAXSIZE || p->h > SPAD_MAXSIZE) {
        *error = "Puzzle grid is too large";
        return false;
    }
    n = p->w * p->h;
    p->region = snewn(n, int);
    p->given = snewn(n, signed char);
    p->giventext = snewn(n, char *);
    p->foglight = snewn(n, bool);
    for (r = 0; r < n; r++) {
        p->region[r] = -1;
        p->given[r] = -1;
        p->giventext[r] = NULL;
        p->foglight[r] = false;
    }
    return true;
}

static void set_given(spad_puzzle *p, int i, const jval *v)
{
    char *t = jtext(v);
    int d = digit_of(t);
    if (d >= 0)
        p->given[i] = d;
    else if (t && !p->giventext[i]) {
        p->giventext[i] = t;
        return;
    }
    sfree(t);
}

static bool load_scl(spad_puzzle *p, const jval *root, const char **error)
{
    const jval *cells = jget(root, "cells", "ce"), *j, *m;
    int r, c, i, k;
    static const struct { const char *name, *brief; int kind; } layers[] = {
        { "underlays", "u", SPAD_UNDERLAY }, { "lines", "l", SPAD_LINE },
        { "arrows", "a", SPAD_ARROW }, { "cages", "ca", SPAD_CAGE },
        { "overlays", "o", SPAD_OVERLAY },
    };

    if (!set_size(p, cells, error))
        return false;
    for (r = 0; r < p->h; r++)
        for (c = 0; c < jcount(cells->v[r]); c++)
            set_given(p, r * p->w + c,
                      jget(cells->v[r]->v[c], "value", "v"));

    j = jget(root, "regions", "re");
    for (i = 0; i < jcount(j); i++) {
        int *list, n;
        parse_cells(p, j->v[i], &list, &n);
        for (k = 0; k < n; k++)
            p->region[list[k]] = p->nregions;
        if (n)
            p->nregions++;
        sfree(list);
    }

    m = jget(root, "metadata", NULL);
    if (m && m->type == J_OBJ) {
        char *s;
#define META(field, name, brief) do {                                   \
            s = jtext(jget(m, name, brief));                            \
            set_meta(&p->field, s);                                     \
            sfree(s);                                                   \
        } while (0)
        META(title, "title", "t");
        META(author, "author", NULL);
        META(rules, "rules", NULL);
        META(msgcorrect, "msgcorrect", NULL);
#undef META
        j = jget(m, "solution", NULL);
        if (j && j->type == J_STR)
            set_solution(p, j->str);
        p->norowcol = jtrue(jget(m, "norowcol", NULL));
        p->antiknight = jtrue(jget(m, "antiknight", NULL));
        p->antiking = jtrue(jget(m, "antiking", NULL));
    }
    j = jget(root, "solution", NULL);
    if (j && j->type == J_STR)
        set_solution(p, j->str);
    j = jget(root, "global", NULL);
    for (i = 0; i < jcount(j); i++) {
        const char *g = j->v[i]->type == J_STR ? j->v[i]->str : "";
        if (!strcmp(g, "antiknight")) p->antiknight = true;
        if (!strcmp(g, "antiking")) p->antiking = true;
        if (!strcmp(g, "nonconsecutive")) p->nonconsecutive = true;
        if (!strcmp(g, "antixv")) p->negative_xv = true;
        if (!strcmp(g, "antiratio")) p->negative_ratio = true;
        if (!strcmp(g, "antidifference")) p->negative_diff = true;
    }

    j = jget(root, "foglight", NULL);
    if (j) {
        int *list, n;
        p->fog = true;
        parse_cells(p, j, &list, &n);
        for (k = 0; k < n; k++)
            p->foglight[list[k]] = true;
        sfree(list);
    }
    j = jget(root, "triggereffect", NULL);
    if (j && j->type == J_ARR) {
        p->nfoglinks = 0;
        for (i = 0; i < j->n; i++) {
            const jval *t = jget(j->v[i], "trigger", NULL);
            const jval *e = jget(j->v[i], "effect", NULL);
            const jval *et = jget(e, "type", NULL);
            spad_foglink *l;
            if (!et || et->type != J_STR || strcmp(et->str, "foglight"))
                continue;
            p->fog = true;
            p->foglinks = sresize(p->foglinks, p->nfoglinks + 1, spad_foglink);
            l = &p->foglinks[p->nfoglinks++];
            parse_cells(p, jget(t, "cell", NULL), &l->trig, &l->ntrig);
            parse_cells(p, jget(e, "cells", "ce"), &l->effect, &l->neffect);
        }
        if (!p->nfoglinks)
            p->nfoglinks = -1;
    }

    for (k = 0; k < lenof(layers); k++) {
        j = jget(root, layers[k].name, layers[k].brief);
        for (i = 0; i < jcount(j); i++) {
            switch (layers[k].kind) {
              case SPAD_LINE: case SPAD_ARROW:
                load_line(p, j->v[i], layers[k].kind);
                break;
              case SPAD_CAGE:
                load_cage(p, j->v[i]);
                break;
              default:
                load_box(p, j->v[i], layers[k].kind);
                break;
            }
        }
    }
    return true;
}

/* ----------------------------------------------------------------------
 * f-puzzles data says what each thing means, so record that as well as
 * how SudokuPad would draw it.
 */

static void rc_of(const jval *j, float *x, float *y)
{
    float r = 1, c = 1;
    if (j && j->type == J_STR && toupper((unsigned char)j->str[0]) == 'R') {
        const char *q = strchr(j->str, 'C');
        r = (float)atof(j->str + 1);
        if (q)
            c = (float)atof(q + 1);
    }
    *x = clampf(c - 0.5F, -100, 100);
    *y = clampf(r - 0.5F, -100, 100);
}

static void part_centre(const jval *part, float *x, float *y)
{
    const jval *cell = jget(part, "cell", NULL), *cs = jget(part, "cells", NULL);
    int i;
    *x = *y = -50;
    if (cell) {
        rc_of(cell, x, y);
    } else if (jcount(cs)) {
        *x = *y = 0;
        for (i = 0; i < cs->n; i++) {
            float a, b;
            rc_of(cs->v[i], &a, &b);
            *x += a / cs->n;
            *y += b / cs->n;
        }
    }
}

static spad_shape *fp_line(spad_puzzle *p, int kind, const jval *line,
                           spad_colour colour, float thickness)
{
    spad_shape *s;
    int i;
    if (!jcount(line) || !(s = new_shape(p, kind)))
        return NULL;
    s->colour = colour;
    s->thickness = thickness / PXPERCELL;
    s->headlen = 0.3F;
    begin_sub(s);
    for (i = 0; i < line->n; i++) {
        float x, y;
        rc_of(line->v[i], &x, &y);
        add_point(s, x, y);
    }
    line_bounds(s);
    return s;
}

static spad_stated *new_stated(spad_puzzle *p, const char *rule)
{
    spad_stated *t;
    if (p->nstated >= p->statedsize) {
        p->statedsize = p->statedsize * 3 / 2 + 16;
        p->stated = sresize(p->stated, p->statedsize, spad_stated);
    }
    t = &p->stated[p->nstated++];
    memset(t, 0, sizeof(*t));
    sprintf(t->rule, "%.23s", rule);
    return t;
}

static bool load_fpuz(spad_puzzle *p, const jval *root, const char **error)
{
    static const char *const hl[] = {
        "#a8a8a8a8", "#000", "#ffa0a0", "#ffdf61", "#feffaf", "#b0ffb0",
        "#61d060", "#d0d0ff", "#8180f0", "#ff08ff", "#ffd0d0"
    };
    const jval *grid = jget(root, "grid", NULL), *j;
    const spad_colour none = rgba(0,0,0,0), black = rgba(0,0,0,255);
    const spad_colour white = rgba(255,255,255,255);
    const spad_colour grey = rgba(0xCF,0xCF,0xCF,255);
    int size, bw, bh, r, c, i, k;
    char *s;

    if (!set_size(p, grid, error))
        return false;
    size = p->h;
    for (bh = (int)sqrt((double)size); bh > 1 && size % bh; bh--);
    bw = size / bh;
    p->nregions = 0;
    for (r = 0; r < p->h; r++)
        for (c = 0; c < jcount(grid->v[r]); c++) {
            const jval *cell = grid->v[r]->v[c], *reg, *col;
            int at = r * p->w + c, id = r / bh * bh + c / bw;
            bool isnull = false;
            if (cell->type == J_OBJ)
                for (i = 0; i < cell->n; i++)
                    if (!strcmp(cell->keys[i], "region") &&
                        cell->v[i]->type == J_NULL)
                        isnull = true;
            reg = jget(cell, "region", NULL);
            if (reg)
                id = (int)clampf(jnum(reg, 0), 0, SPAD_MAXSIZE);
            p->region[at] = isnull ? -1 : id;
            p->nregions = max(p->nregions, id + 1);
            if (jtrue(jget(cell, "given", NULL)))
                set_given(p, at, jget(cell, "value", NULL));
            col = jget(cell, "c", NULL);
            if (!col)
                col = jcount(jget(cell, "cArray", NULL)) ?
                    jget(cell, "cArray", NULL)->v[0] : NULL;
            if (col) {
                spad_colour cc = parse_colour(col, none);
                int n = (int)jnum(col, -1);
                if (!cc.a && n >= 0 && n < lenof(hl)) {
                    jval tmp;
                    memset(&tmp, 0, sizeof(tmp));
                    tmp.type = J_STR;
                    tmp.str = (char *)hl[n];
                    cc = parse_colour(&tmp, none);
                }
                if (cc.a)
                    add_box(p, SPAD_UNDERLAY, c + 0.5F, r + 0.5F, 1, 1, false,
                            cc, none, NULL, 0);
            }
        }

    s = jtext(jget(root, "title", NULL)); set_meta(&p->title, s); sfree(s);
    s = jtext(jget(root, "author", NULL)); set_meta(&p->author, s); sfree(s);
    s = jtext(jget(root, "ruleset", NULL)); set_meta(&p->rules, s); sfree(s);
    j = jget(root, "solution", NULL);
    if (jcount(j) == p->w * p->h) {
        char *buf = snewn(j->n + 1, char);
        for (i = 0; i < j->n; i++) {
            char *t = jtext(j->v[i]);
            int d = digit_of(t);
            buf[i] = d < 0 ? '.' : d < 10 ? '0' + d : 'A' + d - 10;
            sfree(t);
        }
        buf[j->n] = '\0';
        set_solution(p, buf);
        sfree(buf);
    } else if (j && j->type == J_STR) {
        set_solution(p, j->str);
    }
    if (!p->solution) {
        /* Setters often leave the finished grid in the cells. */
        char *buf = snewn(p->w * p->h + 1, char);
        for (i = 0; i < p->w * p->h; i++) {
            const jval *row = grid->v[i / p->w];
            char *t = i % p->w < jcount(row) ?
                jtext(jget(row->v[i % p->w], "value", NULL)) : NULL;
            int d = digit_of(t);
            sfree(t);
            if (d < 0 || d > 9)
                break;
            buf[i] = '0' + d;
        }
        buf[i] = '\0';
        if (i == p->w * p->h)
            set_solution(p, buf);
        sfree(buf);
    }

    p->antiknight = jtrue(jget(root, "antiknight", NULL));
    p->antiking = jtrue(jget(root, "antiking", NULL));
    p->nonconsecutive = jtrue(jget(root, "nonconsecutive", NULL));
    p->disjoint = jtrue(jget(root, "disjointgroups", NULL));
    j = jget(root, "negative", NULL);
    for (i = 0; i < jcount(j); i++)
        if (j->v[i]->type == J_STR) {
            if (!strcmp(j->v[i]->str, "xv")) p->negative_xv = true;
            if (!strcmp(j->v[i]->str, "ratio")) p->negative_ratio = true;
            if (!strcmp(j->v[i]->str, "difference")) p->negative_diff = true;
        }
    for (k = 0; k < 2; k++)
        if (jtrue(jget(root, k ? "diagonal-" : "diagonal+", NULL))) {
            spad_shape *l = new_shape(p, SPAD_LINE);
            if (k) p->diag_down = true; else p->diag_up = true;
            if (l) {
                l->colour = rgba(0x34, 0xBB, 0xE6, 255);
                l->thickness = 2 / PXPERCELL;
                begin_sub(l);
                add_point(l, k ? 0 : (float)p->w, 0);
                add_point(l, k ? (float)p->w : 0, (float)p->h);
                line_bounds(l);
            }
        }

    /* Everything else is an array of things under the rule's name. */
    for (i = 0; i < root->n; i++) {
        const char *name = root->keys[i];
        const jval *list = root->v[i];
        if (!jcount(list) || !strcmp(name, "grid") ||
            !strcmp(name, "solution") || !strcmp(name, "negative"))
            continue;
        if (!strcmp(name, "fogofwar") || !strcmp(name, "foglight")) {
            int *cells, n;
            parse_cells(p, list, &cells, &n);
            p->fog = true;
            for (k = 0; k < n; k++) {
                int x = cells[k] % p->w, y = cells[k] / p->w, dx, dy;
                int rad = name[3] == 'o' ? 1 : 0;
                for (dy = -rad; dy <= rad; dy++)
                    for (dx = -rad; dx <= rad; dx++)
                        if (x+dx >= 0 && x+dx < p->w &&
                            y+dy >= 0 && y+dy < p->h)
                            p->foglight[(y+dy) * p->w + x+dx] = true;
            }
            sfree(cells);
            continue;
        }
        for (k = 0; k < list->n; k++) {
            const jval *part = list->v[k];
            const jval *lines = jget(part, "lines", NULL);
            const jval *cells = jget(part, "cells", NULL);
            char *value = jtext(jget(part, "value", NULL));
            spad_colour base = parse_colour(jget(part, "baseC", NULL), none);
            spad_colour outl = parse_colour(jget(part, "outlineC", NULL), none);
            float cx, cy;
            int l, m;
            spad_shape *sh;
            spad_stated *t;

            if (part->type != J_OBJ) {
                sfree(value);
                continue;
            }
            part_centre(part, &cx, &cy);

            /* What it means */
            if (jcount(lines) &&
                strcmp(name, "line") && strcmp(name, "arrow")) {
                for (l = 0; l < lines->n; l++) {
                    t = new_stated(p, name);
                    parse_cells(p, lines->v[l], &t->cells, &t->ncells);
                    if (value)
                        t->value = dupstr(value);
                }
            } else if (!strcmp(name, "arrow")) {
                for (l = 0; l < jcount(lines); l++) {
                    t = new_stated(p, name);
                    parse_cells(p, lines->v[l], &t->cells, &t->ncells);
                    parse_cells(p, cells, &t->end, &t->nend);
                }
            } else if (strcmp(name, "text") && strcmp(name, "circle") &&
                       strcmp(name, "rectangle") && strcmp(name, "cage") &&
                       strcmp(name, "line")) {
                const jval *vals = jget(part, "values", NULL);
                const jval *dir = jget(part, "direction", NULL);
                t = new_stated(p, name);
                if (jcount(cells)) {
                    parse_cells(p, cells, &t->cells, &t->ncells);
                } else {
                    /* Outside clues have coordinates off the grid. */
                    t->dx = (int)floor(cx);
                    t->dy = (int)floor(cy);
                    parse_cells(p, jget(part, "cell", NULL),
                                &t->cells, &t->ncells);
                    if (!t->ncells && jget(part, "cell", NULL) &&
                        jget(part, "cell", NULL)->type == J_STR)
                        parse_cellstring(p, jget(part, "cell", NULL)->str,
                                         &t->cells, &t->ncells);
                }
                parse_cells(p, jget(part, "cloneCells", NULL),
                            &t->end, &t->nend);
                if (dir && dir->type == J_STR && strlen(dir->str) == 2) {
                    char *v = snewn(8 + (value ? strlen(value) : 0), char);
                    sprintf(v, "%.2s %s", dir->str, value ? value : "");
                    t->value = v;
                } else if (jcount(vals)) {
                    char *v = snewn(vals->n * 2 + 1, char);
                    int n = 0;
                    for (m = 0; m < vals->n; m++) {
                        int d = (int)jnum(vals->v[m], -1);
                        if (d >= 0 && d <= 9)
                            v[n++] = '0' + d;
                    }
                    v[n] = '\0';
                    t->value = v;
                } else if (value) {
                    t->value = dupstr(value);
                }
            }

            /* How it looks */
            if (!strcmp(name, "killercage") || !strcmp(name, "cage") ||
                !strcmp(name, "extraregion")) {
                int *cl, n;
                parse_cells(p, cells, &cl, &n);
                if (value && !strcmp(name, "cage") &&
                    (parse_meta(p, value) || !strcmp(value, "FOGLIGHT") ||
                     !strcmp(value, "FOW"))) {
                    if (value[0] == 'F') {
                        p->fog = true;
                        for (m = 0; m < n; m++)
                            p->foglight[cl[m]] = true;
                    }
                    sfree(cl);
                } else {
                    add_cage(p, n, cl, value ? dupstr(value) : NULL,
                             strcmp(name, "cage") != 0, false,
                             name[0] == 'e' ? SPAD_CAGE_REGION :
                             SPAD_CAGE_KILLER, outl.a ? outl : black);
                }
            } else if (!strcmp(name, "arrow")) {
                int x0, x1, y0, y1;
                int *cl, n;
                for (l = 0; l < jcount(lines); l++)
                    fp_line(p, SPAD_ARROW, lines->v[l],
                            rgba(0xA1, 0xA1, 0xA1, 255), 5);
                parse_cells(p, cells, &cl, &n);
                x0 = y0 = SPAD_MAXSIZE;
                x1 = y1 = -1;
                for (m = 0; m < n; m++) {
                    x0 = min(x0, cl[m] % p->w);
                    x1 = max(x1, cl[m] % p->w);
                    y0 = min(y0, cl[m] / p->w);
                    y1 = max(y1, cl[m] / p->w);
                }
                sfree(cl);
                if (n && (sh = add_box(p, SPAD_UNDERLAY, cx, cy,
                                       0.83F + x1 - x0, 0.83F + y1 - y0, true,
                                       white, rgba(0xA1, 0xA1, 0xA1, 255),
                                       NULL, 0)) != NULL) {
                    sh->thickness = 5 / PXPERCELL;
                    box_bounds(sh);
                }
            } else if (jcount(lines)) {
                spad_colour lc = !strcmp(name, "whispers") ?
                    rgba(0x67, 0xF0, 0x67, 255) :
                    !strcmp(name, "renban") ? rgba(0xF0, 0x67, 0xF0, 255) :
                    !strcmp(name, "regionsumline") ?
                    rgba(0x2E, 0xCB, 0xFF, 255) : grey;
                float th = !strcmp(name, "thermometer") ? 21.0F :
                    !strcmp(name, "betweenline") ||
                    !strcmp(name, "lockout") ? 2.0F : 16.0F;
                if (!strcmp(name, "line")) {
                    lc = outl.a ? outl : grey;
                    th = 32 * clampf(jnum(jget(part, "width", NULL), 0.5F),
                                     0.02F, 3);
                }
                for (l = 0; l < lines->n; l++) {
                    const jval *ln = lines->v[l];
                    float x, y;
                    if (!jcount(ln))
                        continue;
                    fp_line(p, SPAD_LINE, ln, lc, th);
                    rc_of(ln->v[0], &x, &y);
                    if (!strcmp(name, "thermometer"))
                        add_box(p, SPAD_UNDERLAY, x, y, 0.85F, 0.85F, true,
                                grey, none, NULL, 0);
                    for (m = 0; th == 2.0F && m < 2; m++) {
                        rc_of(ln->v[m ? ln->n - 1 : 0], &x, &y);
                        add_box(p, SPAD_UNDERLAY, x, y, 0.8F, 0.8F,
                                strcmp(name, "lockout") != 0, white, grey,
                                NULL, 0);
                    }
                }
            } else if (!strcmp(name, "ratio") || !strcmp(name, "difference")) {
                bool dark = *name == 'r';
                sh = add_box(p, SPAD_OVERLAY, cx, cy, 0.3F, 0.3F, true,
                             dark ? black : white, black, value, 0.25F);
                if (sh && dark)
                    sh->textcolour = white;
            } else if (!strcmp(name, "xv")) {
                add_box(p, SPAD_OVERLAY, cx, cy, 0.25F, 0.25F, false,
                        white, none, value, 0.33F);
            } else if (!strcmp(name, "quadruple")) {
                char *v = p->nstated ? p->stated[p->nstated-1].value : NULL;
                add_box(p, SPAD_OVERLAY, cx, cy, 0.7F, 0.7F, true, white,
                        black, v, 0.22F);
            } else if (!strcmp(name, "odd") || !strcmp(name, "even")) {
                add_box(p, SPAD_UNDERLAY, cx, cy, 0.7F, 0.7F, *name == 'o',
                        grey, none, NULL, 0);
            } else if (!strcmp(name, "minimum") || !strcmp(name, "maximum")) {
                add_box(p, SPAD_UNDERLAY, cx, cy, 1, 1, false, grey, none,
                        NULL, 0);
                for (m = 0; m < 4; m++) {
                    int dx = m == 0 ? -1 : m == 1 ? 1 : 0;
                    int dy = m == 2 ? -1 : m == 3 ? 1 : 0;
                    float a = *(name + 1) == 'i' ? 0.44F : 0.36F;
                    float b = *(name + 1) == 'i' ? 0.36F : 0.44F;
                    if ((sh = new_shape(p, SPAD_LINE)) == NULL)
                        break;
                    sh->colour = black;
                    sh->thickness = 1.5F / PXPERCELL;
                    begin_sub(sh);
                    add_point(sh, cx + dx*a + 0.1F*dy, cy + dy*a + 0.1F*dx);
                    add_point(sh, cx + dx*b, cy + dy*b);
                    add_point(sh, cx + dx*a - 0.1F*dy, cy + dy*a - 0.1F*dx);
                    line_bounds(sh);
                }
            } else if (!strcmp(name, "clone")) {
                const jval *cc = jget(part, "cloneCells", NULL);
                for (m = 0; m < jcount(cells) + jcount(cc); m++) {
                    float x, y;
                    rc_of(m < jcount(cells) ? cells->v[m] :
                          cc->v[m - jcount(cells)], &x, &y);
                    add_box(p, SPAD_UNDERLAY, x, y, 1, 1, false, grey, none,
                            NULL, 0);
                }
            } else if (!strcmp(name, "littlekillersum")) {
                const jval *dir = jget(part, "direction", NULL);
                add_box(p, SPAD_OVERLAY, cx, cy, 0.25F, 0.25F, false, none,
                        none, value, 0.44F);
                if (dir && dir->type == J_STR && strlen(dir->str) == 2 &&
                    (sh = new_shape(p, SPAD_ARROW)) != NULL) {
                    float dx = dir->str[1] == 'L' ? -1.0F : 1.0F;
                    float dy = dir->str[0] == 'U' ? -1.0F : 1.0F;
                    sh->colour = black;
                    sh->thickness = 2 / PXPERCELL;
                    sh->headlen = 0.12F;
                    begin_sub(sh);
                    add_point(sh, cx + 0.3F*dx, cy + 0.3F*dy);
                    add_point(sh, cx + 0.48F*dx, cy + 0.48F*dy);
                    line_bounds(sh);
                }
            } else if (!strcmp(name, "rectangle") || !strcmp(name, "circle") ||
                       !strcmp(name, "text")) {
                bool istext = *name == 't';
                sh = add_box(p, SPAD_OVERLAY, cx, cy,
                             istext ? 0.25F :
                             clampf(jnum(jget(part, "width", NULL), 1), 0, 50),
                             istext ? 0.25F :
                             clampf(jnum(jget(part, "height", NULL), 1), 0, 50),
                             *name == 'c', istext ? none : base,
                             istext ? none : outl, value, istext ?
                             0.5F * clampf(jnum(jget(part, "size", NULL), 1),
                                           0.1F, 20) : 0.3F);
                if (sh) {
                    sh->textcolour = parse_colour(jget(part, "fontC", NULL),
                                                  black);
                    sh->angle = clampf(jnum(jget(part, "angle", NULL), 0),
                                       -720, 720);
                    box_bounds(sh);
                }
            } else if (value && jget(part, "cell", NULL)) {
                /* sandwichsum, xsum, skyscraper and their relatives */
                add_box(p, SPAD_OVERLAY, cx, cy, 0.25F, 0.25F, false, none,
                        none, value, 0.45F);
            }
            sfree(value);
        }
    }

    /* Boxes that go under lines were added after them: put layers in order */
    {
        spad_shape *sorted = snewn(p->shapesize, spad_shape);
        int n = 0;
        static const int order[] = {
            SPAD_UNDERLAY, SPAD_LINE, SPAD_ARROW, SPAD_CAGE, SPAD_OVERLAY
        };
        for (k = 0; k < lenof(order); k++)
            for (i = 0; i < p->nshapes; i++)
                if (p->shapes[i].kind == order[k])
                    sorted[n++] = p->shapes[i];
        assert(n == p->nshapes);
        sfree(p->shapes);
        p->shapes = sorted;
    }
    return true;
}

/* ---------------------------------------------------------------------- */

static bool visible(const spad_shape *s)
{
    if (s->kind == SPAD_CAGE)
        return false;
    if (s->kind == SPAD_LINE || s->kind == SPAD_ARROW)
        return s->colour.a > 8 || s->fill.a > 8;
    return s->text || s->fill.a > 8 || s->border.a > 8;
}

spad_puzzle *spad_decode(const char *payload, const char **error)
{
    bool fpuz, ok;
    const char *body = skip_prefix(payload, &fpuz);
    char *text;
    jval *root;
    spad_puzzle *p;
    int i;

    if (!body) {
        *error = "Not SudokuPad puzzle data";
        return NULL;
    }
    text = lz_unpack(body, error);
    if (!text)
        return NULL;
    root = jread(text);
    sfree(text);
    if (!root) {
        *error = "Puzzle data is not readable";
        return NULL;
    }

    p = snew(spad_puzzle);
    memset(p, 0, sizeof(*p));
    p->nfoglinks = -1;
    /* Some "scl" links hold f-puzzles data and the other way round. */
    if (jget(root, "grid", NULL) && !jget(root, "cells", "ce"))
        ok = load_fpuz(p, root, error);
    else
        ok = load_scl(p, root, error);
    jfree(root);
    if (!ok) {
        spad_free(p);
        return NULL;
    }

    for (i = 0; i < p->nshapes; i++) {
        const spad_shape *s = &p->shapes[i];
        const float slack = 0.2F;
        if (!visible(s) || s->x0 >= s->x1)
            continue;
        while (p->ml < SPAD_MAXMARGIN && s->x0 < -p->ml - slack)
            p->ml++;
        while (p->mt < SPAD_MAXMARGIN && s->y0 < -p->mt - slack)
            p->mt++;
        while (p->mr < SPAD_MAXMARGIN && s->x1 > p->w + p->mr + slack)
            p->mr++;
        while (p->mb < SPAD_MAXMARGIN && s->y1 > p->h + p->mb + slack)
            p->mb++;
    }
    return p;
}

void spad_free(spad_puzzle *p)
{
    int i;
    if (!p)
        return;
    for (i = 0; i < p->nshapes; i++) {
        spad_shape *s = &p->shapes[i];
        sfree(s->pts);
        sfree(s->sub);
        sfree(s->text);
        sfree(s->cells);
    }
    sfree(p->shapes);
    for (i = 0; i < p->nfoglinks; i++) {
        sfree(p->foglinks[i].trig);
        sfree(p->foglinks[i].effect);
    }
    sfree(p->foglinks);
    for (i = 0; i < p->nstated; i++) {
        sfree(p->stated[i].cells);
        sfree(p->stated[i].end);
        sfree(p->stated[i].value);
    }
    sfree(p->stated);
    for (i = 0; p->giventext && i < p->w * p->h; i++)
        sfree(p->giventext[i]);
    sfree(p->giventext);
    sfree(p->region);
    sfree(p->given);
    sfree(p->foglight);
    sfree(p->title);
    sfree(p->author);
    sfree(p->rules);
    sfree(p->msgcorrect);
    sfree(p->solution);
    sfree(p);
}

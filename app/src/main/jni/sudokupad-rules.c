/*
 * sudokupad-rules.c: work out what the clues in a SudokuPad puzzle mean.
 *
 * SudokuPad data is only a drawing plus the rules in English, so this is
 * guesswork, but it can be checked: most puzzles include their solution.
 * Things drawn alike are put in a group (lines of one colour, say). For
 * each group we look for a rule that the text mentions, preferring
 * sentences that name the group's colour, and accept it only if the
 * solution obeys it throughout. A wrong guess therefore costs us a clue
 * but never tells the player that a right digit is wrong.
 *
 * If there is no solution, we have to rely on the text alone.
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

#define BIT(v) (1UL << (v))

/* Names follow the usual ones among setters. New ones go at the end. */
#define RULELIST(X) \
    X(SUDOKU, "Sudoku") \
    X(IRREGULAR, "Irregular regions") \
    X(KILLER, "Killer cages") \
    X(CAGE, "Cages without repeats") \
    X(PRODUCTCAGE, "Product cages") \
    X(THERMO, "Thermometers") \
    X(SLOWTHERMO, "Slow thermometers") \
    X(COLDTHERMO, "Cold thermometers") \
    X(ARROW, "Arrows") \
    X(PILLARROW, "Pill arrows") \
    X(AVERAGEARROW, "Average arrows") \
    X(WHISPERS, "Whispers") \
    X(DUTCH, "Dutch whispers") \
    X(GERMAN, "German whispers") \
    X(RENBAN, "Renban lines") \
    X(DOUBLERENBAN, "Double renban lines") \
    X(NABNER, "Nabner lines") \
    X(PALINDROME, "Palindromes") \
    X(REGIONSUM, "Region sum lines") \
    X(PARITYLINE, "Parity lines") \
    X(ENTROPIC, "Entropic lines") \
    X(TENTROPIC, "Tentropic lines") \
    X(MODULAR, "Modular lines") \
    X(BETWEEN, "Between lines") \
    X(LOCKOUT, "Lockout lines") \
    X(ZIPPER, "Zipper lines") \
    X(NLINE, "N-sum lines") \
    X(SPLITPEA, "Split pea lines") \
    X(INDEXLINE, "Index lines") \
    X(SEQUENCE, "Sequence lines") \
    X(ADJACENT, "Adjacent pairs on lines") \
    X(UNIQUELINE, "Lines without repeats") \
    X(DIAGONAL, "Diagonals") \
    X(CONSECUTIVE, "Kropki: consecutive (white dots)") \
    X(RATIO, "Kropki: ratio (black dots)") \
    X(XV, "XV pairs") \
    X(INEQUALITY, "Inequality signs") \
    X(PAIRMARK, "Other marked pairs") \
    X(NEGATIVE, "Unmarked pairs count (negative constraint)") \
    X(QUADRUPLE, "Quadruples") \
    X(EVEN, "Even cells") \
    X(ODD, "Odd cells") \
    X(FORTRESS, "Fortress or maximum cells") \
    X(MINIMUM, "Minimum cells") \
    X(COUNTING, "Counting circles") \
    X(DIFFERENTMARKS, "Marked cells all differ") \
    X(EQUALMARKS, "Marked cells all equal") \
    X(CLONE, "Clones") \
    X(EXTRAREGION, "Extra regions") \
    X(WINDOKU, "Windoku") \
    X(MAGIC, "Magic square") \
    X(LITTLEKILLER, "Little killer") \
    X(SANDWICH, "Sandwich sums") \
    X(XSUM, "X-sums") \
    X(SKYSCRAPER, "Skyscrapers") \
    X(NUMBEREDROOM, "Numbered rooms") \
    X(FRAME, "Frame sums") \
    X(ROWSUM, "Row and column sums") \
    X(ANTIKNIGHT, "Anti-knight") \
    X(ANTIKING, "Anti-king") \
    X(ANTIQUEEN, "Anti-queen") \
    X(NONCONSECUTIVE, "Non-consecutive neighbours") \
    X(DISJOINT, "Disjoint groups") \
    X(ENTROPY, "Entropy") \
    X(DOMINO, "Rule for all neighbours") \
    X(FOG, "Fog") \
    X(DOUBLEARROW, "Double arrows") \
    X(FACTORLINE, "Factor lines") \
    X(SAMEDIFF, "Same difference lines") \
    X(FLATMATES, "Flat mates") \
    X(INDEXING, "Indexing cells") \
    X(UNMARKEDSUM, "Neighbours never sum to 5 or 10") \
    X(MATHRAX, "Mathrax (diagonal pairs)") \
    X(BATTENBURG, "Battenburg marks") \
    X(CORNERPARITY, "Corners with four odd or four even cells") \
    X(CORNERPAIR, "Diagonal pairs at marked corners")

#define ENUM(id, name) R_##id,
enum { RULELIST(ENUM) NRULES };
#define NAME(id, name) name,
static const char *const rulenames[] = { RULELIST(NAME) };

const char *spad_rule_name(int rule)
{
    return rule >= 0 && rule < NRULES ? rulenames[rule] : "?";
}

int spad_rule_count(void)
{
    return NRULES;
}

/* ----------------------------------------------------------------------
 * Text.
 */

enum {
    C_RED = 1, C_ORANGE = 2, C_YELLOW = 4, C_GREEN = 8, C_CYAN = 16,
    C_BLUE = 32, C_PURPLE = 64, C_PINK = 128, C_GREY = 256, C_BLACK = 512,
    C_WHITE = 1024, C_BROWN = 2048
};

typedef struct path {
    int shape;
    int n, *cells;                     /* in order; no immediate repeats */
    bool loop;
} path;

typedef struct ctx {
    const spad_puzzle *p;
    spad_model *m;
    spad_analysis *a;
    int nclauses;
    char **clauses;                    /* lower case, one per sentence */
    char *all;                         /* the whole text likewise */
    const signed char *sol;            /* one per variable, or NULL */
    signed char *solbuf;
    int digits;                        /* how many there are */
    bool *used;                        /* per shape: accounted for */
    path *paths;
    int npaths;
} ctx;

/*
 * Match "a&b|c": alternatives of substrings that must all be present.
 * Punctuation in the text has been turned into spaces.
 */
static bool has(const char *s, const char *pattern)
{
    while (true) {
        size_t n = strcspn(pattern, "|");
        const char *q = pattern, *end = pattern + n;
        bool all = true;
        while (q < end && all) {
            char word[64];
            size_t w = strcspn(q, "&|");
            assert(w < sizeof(word));
            memcpy(word, q, w);
            word[w] = '\0';
            if (!strstr(s, word))
                all = false;
            q += w;
            if (*q == '&')
                q++;
        }
        if (all)
            return true;
        if (!*end)
            return false;
        pattern = end + 1;
    }
}

static int number_word(const char *s)
{
    static const char *const words[] = {
        "zero", "one", "two", "three", "four", "five", "six", "seven",
        "eight", "nine", "ten", "eleven", "twelve"
    };
    int i;
    while (*s == ' ')
        s++;
    if (isdigit((unsigned char)*s))
        return atoi(s) > 1000 ? -1 : atoi(s);
    for (i = 0; i < lenof(words); i++) {
        size_t n = strlen(words[i]);
        if (!strncmp(s, words[i], n) && s[n] == ' ')
            return i;
    }
    return -1;
}

/* The number that follows one of the phrases (separated by '|'), or -1. */
static int number_after(const char *s, const char *phrases)
{
    while (*phrases) {
        size_t n = strcspn(phrases, "|");
        char word[64];
        const char *q;
        assert(n < sizeof(word));
        memcpy(word, phrases, n);
        word[n] = '\0';
        for (q = strstr(s, word); q; q = strstr(q + 1, word)) {
            int v = number_word(q + n);
            if (v >= 0)
                return v;
        }
        phrases += n;
        if (*phrases)
            phrases++;
    }
    return -1;
}

static char *normalise(const char *s, size_t n)
{
    char *ret = snewn(n + 3, char), *q = ret;
    size_t i;
    *q++ = ' ';
    for (i = 0; i < n; i++) {
        int c = (unsigned char)s[i];
        if (isupper(c))
            c = tolower(c);
        else if (c == '\'' || c == 0xE2 || c == 0x80 || c == 0x99)
            continue;                  /* knight's -> knights */
        else if (c == ':' && i > 0 && i + 1 < n &&
                 isdigit((unsigned char)s[i-1]) &&
                 isdigit((unsigned char)s[i+1]))
            /* keep ratios */;
        else if (c >= 0x80 || !isalnum(c))
            c = ' ';
        if (c == ' ' && q[-1] == ' ')
            continue;
        *q++ = c;
    }
    if (q[-1] != ' ')
        *q++ = ' ';
    *q = '\0';
    return ret;
}

static void split_text(ctx *x)
{
    const char *s = x->p->rules ? x->p->rules : "", *start;
    x->all = normalise(s, strlen(s));
    x->clauses = NULL;
    x->nclauses = 0;
    while (*s && x->nclauses < 200) {
        start = s;
        while (*s && *s != '\n' &&
               !((*s == '.' || *s == ';' || *s == '!') &&
                 (s[1] == ' ' || s[1] == '\n' || !s[1])))
            s++;
        if (s - start > 2) {
            x->clauses = sresize(x->clauses, x->nclauses + 1, char *);
            x->clauses[x->nclauses++] = normalise(start, s - start);
        }
        if (*s)
            s++;
    }
}

static int text_colours(const char *s);

/*
 * "Blue dots link two even digits, red dots ...": make a clause of each
 * part that begins with a colour, after the whole sentences.
 */
static void split_by_colour(ctx *x)
{
    int i, n = x->nclauses;
    for (i = 0; i < n && x->nclauses < 300; i++) {
        const char *s = x->clauses[i], *q = s, *start = NULL;
        int parts = 0, pass;
        for (pass = 0; pass < 2; pass++) {
            if (pass && parts < 2)
                break;
            start = NULL;
            for (q = s; *q; q++) {
                char word[16];
                size_t w = strcspn(q + 1, " ");
                if (*q != ' ' || !w || w > 12)
                    continue;
                word[0] = ' ';
                memcpy(word + 1, q + 1, w);
                word[w+1] = ' ';
                word[w+2] = '\0';
                if (!text_colours(word))
                    continue;
                if (!pass) {
                    parts++;
                } else if (start) {
                    x->clauses = sresize(x->clauses, x->nclauses + 1, char *);
                    x->clauses[x->nclauses++] = normalise(start, q - start);
                }
                start = q;
            }
        }
        if (parts >= 2 && start) {
            x->clauses = sresize(x->clauses, x->nclauses + 1, char *);
            x->clauses[x->nclauses++] = normalise(start, strlen(start));
        }
    }
}

static int text_colours(const char *s)
{
    static const struct { const char *w; int c; } words[] = {
        { " red", C_RED }, { "crimson", C_RED }, { "maroon", C_RED|C_BROWN },
        { "orange", C_ORANGE }, { "peach", C_ORANGE },
        { "salmon", C_ORANGE|C_RED|C_PINK },
        { "beige", C_ORANGE|C_YELLOW|C_BROWN|C_GREY },
        { " tan ", C_ORANGE|C_BROWN },
        { "brown", C_BROWN|C_ORANGE }, { "gold", C_YELLOW|C_ORANGE },
        { "yellow", C_YELLOW }, { "green", C_GREEN },
        { "lime", C_GREEN|C_YELLOW },
        { "teal", C_CYAN|C_GREEN }, { "turquoise", C_CYAN },
        { "cyan", C_CYAN },
        { "aqua", C_CYAN }, { "blue", C_BLUE|C_CYAN }, { "navy", C_BLUE },
        { "purple", C_PURPLE|C_PINK }, { "violet", C_PURPLE|C_PINK },
        { "lavender", C_PURPLE }, { "lilac", C_PURPLE|C_PINK },
        { "indigo", C_PURPLE|C_BLUE }, { "pink", C_PINK },
        { "magenta", C_PINK|C_PURPLE }, { "gray", C_GREY }, { "grey", C_GREY },
        { "silver", C_GREY }, { "black", C_BLACK }, { "white", C_WHITE },
    };
    int i, ret = 0;
    for (i = 0; i < lenof(words); i++)
        if (strstr(s, words[i].w))
            ret |= words[i].c;
    if (strstr(s, " shaded ") || strstr(s, " coloured ") ||
        strstr(s, " colored "))
        ret = ret == C_WHITE ? 0xFFF : ret;
    return ret;
}

static spad_colour on_white(spad_colour c)
{
    c.r = (unsigned char)(255 + (c.r - 255) * c.a / 255);
    c.g = (unsigned char)(255 + (c.g - 255) * c.a / 255);
    c.b = (unsigned char)(255 + (c.b - 255) * c.a / 255);
    c.a = 255;
    return c;
}

/* What someone might call this colour. */
static int colour_names(spad_colour c)
{
    int mx, mn, h, d;
    c = on_white(c);
    mx = max(c.r, max(c.g, c.b));
    mn = min(c.r, min(c.g, c.b));
    d = mx - mn;
    if (d < 24)
        return mx > 240 ? C_WHITE : mx < 60 ? C_BLACK : C_GREY;
    if (mx == c.r)
        h = (60 * (c.g - c.b) / d + 360) % 360;
    else if (mx == c.g)
        h = 120 + 60 * (c.b - c.r) / d;
    else
        h = 240 + 60 * (c.r - c.g) / d;
    d = 0;
    if (h < 18 || h >= 340) d |= C_RED;
    if (h >= 8 && h < 48) d |= C_ORANGE;
    if (h >= 8 && h < 48 && mx < 200) d |= C_BROWN;
    if (h >= 40 && h < 72) d |= C_YELLOW;
    if (h >= 65 && h < 172) d |= C_GREEN;
    if (h >= 155 && h < 205) d |= C_CYAN;
    if (h >= 185 && h < 262) d |= C_BLUE;
    if (h >= 245 && h < 325) d |= C_PURPLE;
    if (h >= 285 || h < 12) if (mn > 90 || h < 345) d |= C_PINK;
    if (h >= 285 && h < 12) d |= C_PINK;
    if (mx - mn < 40) d |= C_GREY;
    return d;
}

/* ----------------------------------------------------------------------
 * Trying constraints out.
 */

static bool settle(ctx *x, int from, int rule, bool sure)
{
    int i, j, n;
    /* Leave out anything on cells that aren't part of the puzzle. */
    for (i = n = from; i < x->m->ncons; i++) {
        spad_con *c = &x->m->cons[i], tmp;
        for (j = 0; j < c->n && x->m->domain[c->cells[j]]; j++);
        if (j < c->n)
            continue;
        tmp = x->m->cons[n];
        x->m->cons[n++] = *c;
        x->m->cons[i] = tmp;
    }
    spad_truncate(x->m, n);
    if (x->m->ncons == from)
        return false;
    if (x->sol) {
        for (i = from; i < x->m->ncons; i++)
            if (!spad_con_ok(x->m, &x->m->cons[i], x->sol)) {
                spad_truncate(x->m, from);
                return false;
            }
    } else if (!sure) {
        spad_truncate(x->m, from);
        return false;
    }
    for (i = 0; i < x->a->nrules; i++)
        if (x->a->rules[i] == rule)
            return true;
    x->a->rules = sresize(x->a->rules, x->a->nrules + 1, int);
    x->a->rules[x->a->nrules++] = rule;
    return true;
}

typedef enum {
    P_DIFFGE, P_DIFFEQ, P_DIFFLE, P_RATIO, P_SUM, P_DIFFPARITY, P_SAMEPARITY,
    P_BOTHEVEN, P_BOTHODD, P_LESS, P_LESSEQ, P_EQUAL, P_DIFFER, P_KROPKI,
    P_SQUARES, P_PRODUCT, P_CLASSES3, P_CLASSESMOD, P_CLASSESTEN, P_FACTOR,
    P_NOT = 64
} pairkind;

static bool pair_holds(int kind, int a, int b, int k, int k2)
{
    int d = abs(a - b);
    if (kind & P_NOT)
        return !pair_holds(kind & ~P_NOT, a, b, k, k2);
    switch (kind) {
      case P_DIFFGE: return d >= k;
      case P_DIFFEQ: return d == k;
      case P_DIFFLE: return d <= k;
      case P_RATIO: return a * k == b * k2 || b * k == a * k2;
      case P_SUM: return a + b == k;
      case P_DIFFPARITY: return d % 2 == 1;
      case P_SAMEPARITY: return d % 2 == 0;
      case P_BOTHEVEN: return a % 2 == 0 && b % 2 == 0;
      case P_BOTHODD: return a % 2 == 1 && b % 2 == 1;
      case P_LESS: return a < b;
      case P_LESSEQ: return a <= b;
      case P_FACTOR:
        return a && b && (a % b == 0 || b % a == 0);
      case P_EQUAL: return a == b;
      case P_DIFFER: return a != b;
      case P_PRODUCT: return a * b == k;
      case P_KROPKI: return d == 1 || a == 2 * b || b == 2 * a;
      case P_SQUARES: {
        int s = (int)(sqrt((double)(a + b)) + 0.5);
        int t = (int)(sqrt((double)d) + 0.5);
        return s * s == a + b || (d && t * t == d);
      }
      /* The rest: digits must come from different classes. k is the
       * number of digits in the set, k2 the lowest. */
      case P_CLASSES3: return (a - k2) * 3 / k != (b - k2) * 3 / k;
      case P_CLASSESMOD: return a % 3 != b % 3;
      case P_CLASSESTEN: return a != b && a + b != 10 && a != 5 && b != 5;
    }
    return true;
}

static void add_pair(ctx *x, int a, int b, int kind, int k, int k2, int rule)
{
    spad_mask t[SPAD_MAXDIGIT + 1];
    int i, j, cells[2];
    if (a == b)
        return;
    for (i = 0; i <= SPAD_MAXDIGIT; i++) {
        t[i] = 0;
        for (j = 0; j <= SPAD_MAXDIGIT; j++)
            if (pair_holds(kind, i, j, k, k2))
                t[i] |= BIT(j);
    }
    cells[0] = a;
    cells[1] = b;
    spad_set_table(spad_add(x->m, SPC_PAIR, 2, cells, 0, rule), lenof(t), t);
}

/* Work out from a sentence how two digits are related. */
static bool parse_relation(const char *s, int *kind, int *k, int *k2)
{
    int v;
    *k = 1;
    *k2 = 2;
    if (has(s, "square number&sum&difference")) {
        *kind = P_SQUARES;
        return true;
    }
    if (has(s, "nonconsecutive|non consecutive|not consecutive|"
            "not be consecutive|cannot be consecutive|"
            "not contain consecutive|cannot contain consecutive")) {
        *kind = P_DIFFGE;
        *k = 2;
        return true;
    }
    if (has(s, "consecutive&ratio|consecutive&double")) {
        *kind = P_KROPKI;
        return true;
    }
    if (has(s, "differ")) {
        if ((v = number_after(s, "at least|minimum of|no less than")) > 0) {
            *kind = P_DIFFGE;
            *k = v;
            return true;
        }
        if ((v = number_after(s, "more than|greater than")) > 0) {
            *kind = P_DIFFGE;
            *k = v + 1;
            return true;
        }
        if ((v = number_after(s, "at most|no more than")) > 0) {
            *kind = P_DIFFLE;
            *k = v;
            return true;
        }
        v = number_after(s, "by exactly|differ by|difference of|difference is|"
                         "difference of exactly");
        if (v > 0) {
            *kind = has(s, "or more|or greater") ? P_DIFFGE : P_DIFFEQ;
            *k = v;
            return true;
        }
    }
    if (has(s, "consecutive|one less or more")) {
        *kind = P_DIFFEQ;
        *k = 1;
        return true;
    }
    if (has(s, "ratio|double|twice")) {
        const char *q = strchr(s, ':');
        *kind = P_RATIO;
        if (q && q > s) {
            *k = q[-1] - '0';
            *k2 = q[1] - '0';
        }
        return *k > 0 && *k2 > 0;
    }
    if ((v = number_after(s, "sum to|sums to|add to|add up to|adds up to|"
                          "sum of|sum is|adding up to|total|with the sum|"
                          "summing to|sum up to")) > 0) {
        *kind = P_SUM;
        *k = v;
        return true;
    }
    if (has(s, "opposite parity|different parity|one even and one odd|"
            "one odd and one even|an odd digit and an even|"
            "an even digit and an odd|different parities|alternat&parity|"
            "alternat&odd")) {
        *kind = P_DIFFPARITY;
        return true;
    }
    if (has(s, "same parity")) {
        *kind = P_SAMEPARITY;
        return true;
    }
    if (has(s, "two even|both even")) {
        *kind = P_BOTHEVEN;
        return true;
    }
    if (has(s, "two odd|both odd")) {
        *kind = P_BOTHODD;
        return true;
    }
    if (has(s, "same digit|identical|equal digits|equal to each other") &&
        !has(s, " not |cannot|cant ")) {
        *kind = P_EQUAL;
        return true;
    }
    return false;
}

/* How well does a sentence suit something of these colours? 0: not. */
static int suits(const char *clause, int colours)
{
    int t = text_colours(clause);
    if (!t)
        return 1;
    return t & colours ? 2 : 0;
}

/* ----------------------------------------------------------------------
 * Geometry.
 */

static int cell_at(const spad_puzzle *p, float x, float y)
{
    int cx = (int)floor(x), cy = (int)floor(y);
    if (cx < 0 || cy < 0 || cx >= p->w || cy >= p->h)
        return -1;
    return cy * p->w + cx;
}

static void path_add(path *t, int c)
{
    if (c < 0 || (t->n && t->cells[t->n-1] == c) || t->n > 400)
        return;
    if (!(t->n & 15))
        t->cells = sresize(t->cells, t->n + 16, int);
    t->cells[t->n++] = c;
}

/* The cells a line visits: those whose middle it goes near, and its ends */
static void trace(const spad_puzzle *p, const spad_shape *s, int from, int to,
                  path *t)
{
    int i, j;
    t->n = 0;
    t->cells = NULL;
    t->loop = false;
    for (i = from; i < to; i++) {
        float x0 = s->pts[2*i], y0 = s->pts[2*i+1], x1, y1, len;
        int steps;
        /* Lines may start at a circle's edge, but not at a cell's */
        if ((i == from || i == to - 1) &&
            fabs(x0 - (float)floor(x0) - 0.5F) < 0.46F &&
            fabs(y0 - (float)floor(y0) - 0.5F) < 0.46F)
            path_add(t, cell_at(p, x0, y0));
        if (i == to - 1)
            break;
        x1 = s->pts[2*i+2];
        y1 = s->pts[2*i+3];
        len = (float)sqrt((x1-x0)*(x1-x0) + (y1-y0)*(y1-y0));
        if (len > 100)
            break;
        steps = (int)(len * 12) + 1;
        for (j = 0; j <= steps; j++) {
            float x = x0 + (x1-x0) * j / steps, y = y0 + (y1-y0) * j / steps;
            float fx = x - (float)floor(x) - 0.5F;
            float fy = y - (float)floor(y) - 0.5F;
            if (fx*fx + fy*fy < 0.32F*0.32F)
                path_add(t, cell_at(p, x, y));
        }
        /* A long line that turns inside a cell visits that cell */
        if (i + 2 < to && len > 0.7F &&
            fabs(x1 - (float)floor(x1) - 0.5F) < 0.42F &&
            fabs(y1 - (float)floor(y1) - 0.5F) < 0.42F &&
            fabs(s->pts[2*i+4] - x1) + fabs(s->pts[2*i+5] - y1) > 0.7F)
            path_add(t, cell_at(p, x1, y1));
    }
    if (t->n > 3 && t->cells[0] == t->cells[t->n-1]) {
        t->n--;
        t->loop = true;
    }
}

/*
 * Cells of a path without repeats. Returns the count; 'out' must have
 * room for all.
 */
static int distinct(const path *t, int *out)
{
    int i, j, n = 0;
    for (i = 0; i < t->n; i++) {
        for (j = 0; j < n && out[j] != t->cells[i]; j++);
        if (j == n)
            out[n++] = t->cells[i];
    }
    return n;
}

static bool boxlike(const spad_shape *s)
{
    return s->kind == SPAD_UNDERLAY || s->kind == SPAD_OVERLAY;
}

static bool shows_box(const spad_shape *s)
{
    return boxlike(s) && (s->fill.a > 8 || (s->border.a > 8 && s->thickness));
}

static bool near(float a, float b, float tol)
{
    return a - b < tol && b - a < tol;
}

/* Is this a shape in the middle of one cell? */
static int middle_cell(const spad_puzzle *p, const spad_shape *s)
{
    int c;
    if (!boxlike(s))
        return -1;
    c = cell_at(p, s->cx, s->cy);
    if (c < 0 || !near(s->cx, c % p->w + 0.5F, 0.08F) ||
        !near(s->cy, c / p->w + 0.5F, 0.08F))
        return -1;
    return c;
}

/* The round thing that contains a cell, for bulbs and arrow circles. */
static int circle_on(const ctx *x, int cell)
{
    const spad_puzzle *p = x->p;
    int i, cx = cell % p->w, cy = cell / p->w;
    for (i = 0; i < p->nshapes; i++) {
        const spad_shape *s = &p->shapes[i];
        if (!shows_box(s) || !s->rounded || s->w < 0.45F || s->h < 0.45F ||
            (s->w > 1.3F && s->h > 1.3F))
            continue;
        if (fabs(s->cx - (cx + 0.5F)) < s->w / 2 &&
            fabs(s->cy - (cy + 0.5F)) < s->h / 2 &&
            (middle_cell(p, s) == cell || s->w > 1.4F || s->h > 1.4F))
            return i;
    }
    return -1;
}

static bool any_box_on(const ctx *x, int cell)
{
    int i;
    for (i = 0; i < x->p->nshapes; i++) {
        const spad_shape *s = &x->p->shapes[i];
        if (shows_box(s) && s->w > 0.45F && s->w < 1.3F &&
            middle_cell(x->p, s) == cell)
            return true;
    }
    return false;
}

static bool same_colour(spad_colour a, spad_colour b)
{
    a = on_white(a);
    b = on_white(b);
    return abs(a.r - b.r) < 6 && abs(a.g - b.g) < 6 && abs(a.b - b.b) < 6;
}

/* ----------------------------------------------------------------------
 * The grid itself, and rules for all of it.
 */

static bool used_cell(const ctx *x, int c)
{
    return x->m->domain[c] != 0;
}

static void add_units(ctx *x)
{
    const spad_puzzle *p = x->p;
    int size = max(p->w, p->h), *list = snewn(p->w * p->h, int);
    int i, j, n, from, k;
    bool square = true;

    /* Rows and columns */
    if (!p->norowcol) {
        for (k = 0; k < 2; k++) {
            int lines = k ? p->w : p->h, len = k ? p->h : p->w;
            for (i = 0; i < lines; i++) {
                /* There may be cells beside the real grid, for notes */
                for (j = n = 0; j < len; j++) {
                    int c = k ? j * p->w + i : i * p->w + j;
                    if (used_cell(x, c) &&
                        (p->region[c] >= 0 || len <= x->digits))
                        list[n++] = c;
                }
                from = x->m->ncons;
                if (n > 1 && n <= x->digits)
                    spad_add(x->m, SPC_ALLDIFF, n, list, n == x->digits,
                             R_SUDOKU);
                settle(x, from, R_SUDOKU, true);
            }
        }
    }
    /* Regions */
    from = x->m->ncons;
    for (i = 0; i < p->nregions; i++) {
        int x0 = size, x1 = 0, y0 = size, y1 = 0;
        for (j = n = 0; j < p->w * p->h; j++)
            if (p->region[j] == i && used_cell(x, j)) {
                list[n++] = j;
                x0 = min(x0, j % p->w);
                x1 = max(x1, j % p->w);
                y0 = min(y0, j / p->w);
                y1 = max(y1, j / p->w);
            }
        if (n && (x1 - x0 + 1) * (y1 - y0 + 1) != n)
            square = false;
        if (n > 1 && n <= x->digits)
            spad_add(x->m, SPC_ALLDIFF, n, list, n == x->digits, R_SUDOKU);
    }
    settle(x, from, square ? R_SUDOKU : R_IRREGULAR, true);
    sfree(list);
}

static void add_steps(ctx *x, int dx, int dy, int kind, int k, int rule)
{
    /* Every pair of cells (dx,dy) apart, in all mirror images */
    const spad_puzzle *p = x->p;
    int c, i;
    for (c = 0; c < p->w * p->h; c++)
        for (i = 0; i < 4; i++) {
            int ax = i & 1 ? dy : dx, ay = i & 1 ? dx : dy;
            int x1 = c % p->w + (i & 2 ? -ax : ax), y1 = c / p->w + ay;
            if ((dx == dy && (i & 1)) || (!ax && (i & 2)) ||
                (!ay && (i & 2)))
                continue;
            if (x1 >= 0 && x1 < p->w && y1 < p->h &&
                used_cell(x, c) && used_cell(x, y1 * p->w + x1))
                add_pair(x, c, y1 * p->w + x1, kind, k, 0, rule);
        }
}

static bool wants(const ctx *x, bool stated, const char *pattern)
{
    int i;
    if (stated)
        return true;
    for (i = 0; i < x->nclauses; i++)
        if (has(x->clauses[i], pattern))
            return true;
    return false;
}

static void add_globals(ctx *x)
{
    const spad_puzzle *p = x->p;
    int from, i, j;

    from = x->m->ncons;
    if (wants(x, p->antiknight, "knight&move|knight&step|"
              "anti knight|antiknight"))
        add_steps(x, 1, 2, P_DIFFER, 0, R_ANTIKNIGHT);
    settle(x, from, R_ANTIKNIGHT, true);

    from = x->m->ncons;
    if (wants(x, p->antiking, " kings move| king move|anti king|antiking|"
              "touch diagonally&same|diagonally adjacent&same|"
              "diagonally&not&same digit"))
        add_steps(x, 1, 1, P_DIFFER, 0, R_ANTIKING);
    settle(x, from, R_ANTIKING, true);

    from = x->m->ncons;
    if (wants(x, false, "queens move|anti queen"))
        for (i = 1; i < p->w; i++)
            add_steps(x, i, i, P_DIFFER, 0, R_ANTIQUEEN);
    settle(x, from, R_ANTIQUEEN, true);

    from = x->m->ncons;
    if (wants(x, p->nonconsecutive,
              "adjacent&not&consecutive|adjacent&cannot&consecutive|"
              "neighbo&not&consecutive|nonconsecutive&adjacent|"
              "non consecutive&adjacent|share an edge&consecutive&not"))
        add_steps(x, 1, 0, P_DIFFGE, 2, R_NONCONSECUTIVE);
    settle(x, from, R_NONCONSECUTIVE, p->nonconsecutive ||
           wants(x, false, "non consecutive&digits|orthogonally adjacent&"
                 "consecutive"));

    from = x->m->ncons;
    if (p->nregions > 1 &&
        wants(x, p->disjoint, "disjoint|same relative position|"
              "same position&box|same position&region|"
              "corresponding position")) {
        int *list = snewn(p->nregions, int), k;
        for (k = 0; k < x->digits; k++) {
            int n = 0;
            for (i = 0; i < p->nregions; i++) {
                int seen = 0;
                for (j = 0; j < p->w * p->h; j++)
                    if (p->region[j] == i && seen++ == k)
                        list[n++] = j;
            }
            if (n > 1 && n <= x->digits)
                spad_add(x->m, SPC_ALLDIFF, n, list, n == x->digits,
                         R_DISJOINT);
        }
        sfree(list);
    }
    settle(x, from, R_DISJOINT, true);

    /* Entropy: every 2x2 has a low, a middle and a high digit */
    from = x->m->ncons;
    if (x->digits == 9 && wants(x, false, "2x2&entrop|2x2&low&high")) {
        spad_mask t[3];
        int lo = x->m->mindigit;
        for (i = 0; i < 3; i++)
            t[i] = 7UL << (lo + 3 * i);
        for (i = 0; i < (p->h - 1) * p->w; i++)
            if (i % p->w < p->w - 1) {
                int cells[4];
                cells[0] = i; cells[1] = i + 1;
                cells[2] = i + p->w; cells[3] = i + p->w + 1;
                spad_set_table(spad_add(x->m, SPC_CLASSES, 4, cells, 3,
                                        R_ENTROPY), 3, t);
            }
    }
    settle(x, from, R_ENTROPY, true);

    /* "Adjacent digits can never sum to 5 or 10" */
    from = x->m->ncons;
    for (i = 0; i < x->nclauses; i++) {
        const char *s = x->clauses[i];
        if (!has(s, "adjacent&sum|neighbo&sum") ||
            !has(s, "never|cannot|may not|must not|dont|do not|no two|"
                 "no adjacent|no orthogonal|no neighbo") ||
            has(s, "line|cage|arrow"))
            continue;
        if (has(s, " 5 | five "))
            add_steps(x, 1, 0, P_NOT | P_SUM, 5, R_UNMARKEDSUM);
        if (has(s, " 10 | ten "))
            add_steps(x, 1, 0, P_NOT | P_SUM, 10, R_UNMARKEDSUM);
        break;
    }
    settle(x, from, R_UNMARKEDSUM, true);

    /* "Every 5 has a 1 directly above it or a 9 directly below it" */
    from = x->m->ncons;
    for (i = 0; i < x->nclauses; i++) {
        const char *s = x->clauses[i], *up, *down, *q;
        int d[3];
        if (!has(s, "every 5&above&below|each 5&above&below|"
                 "all 5&above&below|a 5&above&below"))
            continue;
        up = strstr(s, "above");
        down = strstr(s, "below");
        for (j = 0; j < 2; j++) {
            /* The last number before the word */
            d[j] = -1;
            for (q = s; q < (j ? down : up); q++)
                if (q[0] == ' ' && isdigit((unsigned char)q[1]) &&
                    q[2] == ' ')
                    d[j] = q[1] - '0';
        }
        if (d[0] < 0 || d[1] < 0 || d[0] == d[1])
            continue;
        for (j = 0; j < p->w * p->h; j++) {
            int cells[3], seg[2], n = 1;
            cells[0] = j;
            if (j >= p->w) {
                seg[n-1] = d[0];
                cells[n++] = j - p->w;
            }
            if (j + p->w < p->w * p->h) {
                seg[n-1] = d[1];
                cells[n++] = j + p->w;
            }
            if (n > 1)
                spad_set_seg(spad_add(x->m, SPC_IMPLIES, n, cells, 5,
                                      R_FLATMATES), n - 1, seg);
        }
        break;
    }
    settle(x, from, R_FLATMATES, true);

    /* "Box 9 is a magic square" */
    from = x->m->ncons;
    for (i = 0; i < x->nclauses; i++) {
        int b = number_after(x->clauses[i], " box");
        if (!has(x->clauses[i], "magic") || b < 1 || b > 9 || p->w != 9 ||
            p->h != 9)
            continue;
        b = (b - 1) / 3 * 27 + (b - 1) % 3 * 3;
        for (j = 0; j < 8; j++) {
            static const int lines[8][3] = {
                {0,1,2}, {9,10,11}, {18,19,20}, {0,9,18}, {1,10,19},
                {2,11,20}, {0,10,20}, {2,10,18}
            };
            int t[3], q;
            for (q = 0; q < 3; q++)
                t[q] = b + lines[j][q];
            spad_add(x->m, SPC_SUM, 3, t, 15, R_MAGIC);
        }
    }
    settle(x, from, R_MAGIC, true);

    /* "In every horizontal domino ..." */
    for (i = 0; i < x->nclauses; i++) {
        const char *s = x->clauses[i];
        int kind, k, k2;
        bool horiz = has(s, "horizontal"), vert = has(s, "vertical");
        if (!has(s, "every&domino|each&domino|every&adjacent&pair|"
                 "any two&adjacent|all&adjacent&digits") ||
            text_colours(s) || has(s, "line|dot|arrow|circle|marked|cage") ||
            !parse_relation(s, &kind, &k, &k2))
            continue;
        if (horiz == vert)
            horiz = vert = true;
        from = x->m->ncons;
        for (j = 0; j < p->w * p->h; j++) {
            if (horiz && j % p->w < p->w - 1)
                add_pair(x, j, j + 1, kind, k, k2, R_DOMINO);
            if (vert && j / p->w < p->h - 1)
                add_pair(x, j, j + p->w, kind, k, k2, R_DOMINO);
        }
        settle(x, from, R_DOMINO, true);
    }
}

/* ----------------------------------------------------------------------
 * Lines.
 */

static void line_pairs(ctx *x, const path *t, int kind, int k, int k2,
                       int rule)
{
    int i;
    for (i = 0; i + 1 < t->n; i++)
        add_pair(x, t->cells[i], t->cells[i+1], kind, k, k2, rule);
    if (t->loop)
        add_pair(x, t->cells[t->n-1], t->cells[0], kind, k, k2, rule);
}

/* Pairs up to 'window'-1 apart along the line */
static void line_window(ctx *x, const path *t, int window, int kind, int rule)
{
    int i, j;
    for (i = 0; i < t->n; i++)
        for (j = i + 1; j < i + window && j < t->n + (t->loop ? window : 0);
             j++)
            if (j % t->n != i)
                add_pair(x, t->cells[i], t->cells[j % t->n], kind,
                         x->digits, x->m->mindigit, rule);
}

/* Where along a line do bulbs lie? 1: start, 2: end */
static int bulbs(const ctx *x, const path *t)
{
    int ret = 0;
    if (t->loop || t->n < 2)
        return 0;
    if (circle_on(x, t->cells[0]) >= 0) ret |= 1;
    if (circle_on(x, t->cells[t->n-1]) >= 0) ret |= 2;
    return ret;
}

static int digit_guess(const char *s)
{
    int v = number_after(s, "sum to|sums to|sum up to|add to|add up to|"
                         "sum of|total of|totalling|totaling|summing to|"
                         "that sum to|each sum to|adding to|adding up to");
    if (v <= 0) {
        /* "10 lines", "ten line" */
        const char *q;
        for (q = s; (q = strstr(q, " line")) != NULL; q++) {
            const char *w = q;
            while (w > s && w[-1] != ' ')
                w--;
            v = number_word(w);
            if (v > 0)
                return v;
        }
    }
    return v;
}

/*
 * Cold thermometers: each cell has a hidden value, which is its digit or
 * minus its digit. Stored as 16 + the value.
 */
static int signed_value(ctx *x, int cell)
{
    spad_mask dv[SPAD_MAXDIGIT + 1];
    int j, pair[2];
    for (j = 0; j < x->m->ncons; j++)
        if (x->m->cons[j].rule == R_COLDTHERMO &&
            x->m->cons[j].cells[0] == cell &&
            x->m->cons[j].cells[1] >= x->p->w * x->p->h)
            return x->m->cons[j].cells[1];
    pair[0] = cell;
    pair[1] = spad_model_var(x->m, 0xFFFFFFFFUL);
    for (j = 0; j <= SPAD_MAXDIGIT; j++)
        dv[j] = BIT(16 + j) | BIT(16 - j);
    spad_set_table(spad_add(x->m, SPC_PAIR, 2, pair, 0, R_COLDTHERMO),
                   lenof(dv), dv);
    return pair[1];
}

/* Add one line's constraints for a rule. False if it can't have it. */
static bool add_line(ctx *x, const path *t, int rule, const char *clause)
{
    const spad_puzzle *p = x->p;
    int *u = snewn(t->n + 1, int), n = distinct(t, u);
    int i, j, k, k2, kind, b = bulbs(x, t);
    bool ok = true;

    switch (rule) {
      case R_THERMO: case R_SLOWTHERMO: case R_COLDTHERMO: {
        int step = b == 2 ? -1 : 1, at = b == 2 ? t->n - 1 : 0;
        if (b != 1 && b != 2) {
            ok = false;
            break;
        }
        if (rule == R_COLDTHERMO) {
            int prev = -1;
            for (i = 0; i < t->n; i++, at += step) {
                spad_mask lt[SPAD_MAXVALUE + 1];
                int pair[2], v = signed_value(x, t->cells[at]);
                if (prev >= 0) {
                    for (j = 0; j <= SPAD_MAXVALUE; j++)
                        lt[j] = (0xFFFFFFFFUL << j << 1) & 0xFFFFFFFFUL;
                    pair[0] = prev;
                    pair[1] = v;
                    spad_set_table(spad_add(x->m, SPC_PAIR, 2, pair, 0, rule),
                                   lenof(lt), lt);
                }
                prev = v;
            }
            break;
        }
        for (i = 0; i + 1 < t->n; i++, at += step)
            add_pair(x, t->cells[at], t->cells[at+step],
                     rule == R_THERMO ? P_LESS : P_LESSEQ, 0, 0, rule);
        break;
      }
      case R_GERMAN: line_pairs(x, t, P_DIFFGE, 5, 0, rule); break;
      case R_DUTCH: line_pairs(x, t, P_DIFFGE, 4, 0, rule); break;
      case R_WHISPERS: case R_ADJACENT:
        if (!parse_relation(clause, &kind, &k, &k2) || kind == P_EQUAL)
            ok = false;
        else
            line_pairs(x, t, kind, k, k2, rule);
        break;
      case R_RENBAN:
        if (n < 2 || n > x->digits)
            ok = false;
        else
            spad_add(x->m, SPC_RENBAN, n, u, 0, rule);
        break;
      case R_DOUBLERENBAN:
        if (n < 4 || n % 2 || n > 2 * x->digits)
            ok = false;
        else
            spad_add(x->m, SPC_DOUBLERENBAN, n, u, 0, rule);
        break;
      case R_NABNER:
        for (i = 0; i < n; i++)
            for (j = 0; j < i; j++)
                add_pair(x, u[i], u[j], P_DIFFGE, 2, 0, rule);
        break;
      case R_UNIQUELINE:
        if (n < 2 || n > x->digits)
            ok = false;
        else
            spad_add(x->m, SPC_ALLDIFF, n, u, 0, rule);
        break;
      case R_PALINDROME:
        for (i = 0; i < t->n / 2; i++)
            add_pair(x, t->cells[i], t->cells[t->n-1-i], P_EQUAL, 0, 0, rule);
        break;
      case R_REGIONSUM: {
        int *seg = snewn(t->n, int), nseg = 0;
        const int *c = t->cells;
        int *turned = NULL, first = 0;
        if (t->loop) {
            /* Begin where the loop enters a box */
            while (first < t->n && p->region[c[first]] ==
                   p->region[c[(first + t->n - 1) % t->n]])
                first++;
            turned = snewn(t->n, int);
            for (i = 0; i < t->n; i++)
                turned[i] = c[(first + i) % t->n];
            c = turned;
        }
        for (i = 0; i < t->n; i++) {
            int r = p->region[c[i]];
            if (!i || r != p->region[c[i-1]])
                seg[nseg++] = 0;
            seg[nseg-1]++;
        }
        if (nseg < 2)
            ok = false;
        else
            spad_set_seg(spad_add(x->m, SPC_EQUALSUMS, t->n, c, 0,
                                  rule), nseg, seg);
        sfree(turned);
        sfree(seg);
        break;
      }
      case R_PARITYLINE: line_pairs(x, t, P_DIFFPARITY, 0, 0, rule); break;
      case R_ENTROPIC: line_window(x, t, 3, P_CLASSES3, rule); break;
      case R_MODULAR: line_window(x, t, 3, P_CLASSESMOD, rule); break;
      case R_TENTROPIC: line_window(x, t, 4, P_CLASSESTEN, rule); break;
      case R_DOUBLEARROW:
        /* The two ends add up to the same as everything between them */
        if (t->loop || t->n < 4 || !any_box_on(x, t->cells[0]) ||
            !any_box_on(x, t->cells[t->n-1])) {
            ok = false;
        } else {
            int *coef = snewn(t->n, int);
            for (i = 0; i < t->n; i++)
                coef[i] = i && i < t->n - 1 ? 1 : -1;
            spad_set_coef(spad_add(x->m, SPC_SUM, t->n, t->cells, 0, rule),
                          coef);
            sfree(coef);
        }
        break;
      case R_FACTORLINE: line_pairs(x, t, P_FACTOR, 0, 0, rule); break;
      case R_BETWEEN: case R_LOCKOUT:
        if (t->loop || n != t->n || n < 3 || !any_box_on(x, u[0]) ||
            !any_box_on(x, u[n-1])) {
            ok = false;
        } else {
            i = u[1]; u[1] = u[n-1]; u[n-1] = i;
            spad_add(x->m, rule == R_BETWEEN ? SPC_BETWEEN : SPC_LOCKOUT,
                     n, u, 4, rule);
        }
        break;
      case R_ZIPPER:
        if (t->loop || t->n < 3) {
            ok = false;
            break;
        }
        for (i = t->n % 2 ? 0 : 1; i < t->n / 2; i++) {
            int c[4], f[4];
            c[0] = t->cells[i];
            c[1] = t->cells[t->n-1-i];
            f[0] = f[1] = 1;
            f[2] = f[3] = -1;
            c[2] = t->cells[t->n % 2 ? t->n / 2 : 0];
            c[3] = t->cells[t->n-1];
            spad_set_coef(spad_add(x->m, SPC_SUM, t->n % 2 ? 3 : 4, c, 0,
                                   rule), f);
        }
        break;
      case R_NLINE:
        k = digit_guess(clause);
        if (k <= 1 || k > 45 || t->loop)
            ok = false;
        else
            spad_add(x->m, SPC_NLINE, t->n, t->cells, k, rule);
        break;
      case R_SPLITPEA:
        if (t->loop || n != t->n || n < 3) {
            ok = false;
        } else {
            i = u[1]; u[1] = u[n-1]; u[n-1] = i;
            spad_add(x->m, SPC_SPLITPEA, n, u, 0, rule);
        }
        break;
      case R_INDEXLINE:
        /* Digit j in place i means digit i in place j */
        if (t->n > SPAD_MAXDIGIT) {
            ok = false;
            break;
        }
        for (i = 1; i <= t->n; i++) {
            for (j = 1; j < i; j++) {
                spad_mask tb[SPAD_MAXDIGIT + 1];
                int pair[2];
                for (k = 0; k <= SPAD_MAXDIGIT; k++)
                    tb[k] = k == j ? BIT(i) : 0xFFFFUL & ~BIT(i);
                pair[0] = t->cells[i-1];
                pair[1] = t->cells[j-1];
                spad_set_table(spad_add(x->m, SPC_PAIR, 2, pair, 0, rule),
                               lenof(tb), tb);
            }
        }
        break;
      case R_SAMEDIFF:
        spad_add(x->m, SPC_SAMEDIFF, t->n, t->cells, 0, rule);
        break;
      case R_SEQUENCE:
        if (t->n < 3)
            ok = false;
        for (i = 0; i + 2 < t->n; i++) {
            int f[3] = { 1, -2, 1 };
            spad_set_coef(spad_add(x->m, SPC_SUM, 3, t->cells + i, 0, rule),
                          f);
        }
        break;
      case R_ARROW: case R_AVERAGEARROW: {
        int *f = snewn(n, int);
        if (b != 1 && b != 2) {
            ok = false;
        } else {
            for (i = 0; i < n; i++)
                f[i] = -1;
            f[b == 1 ? 0 : n-1] = rule == R_ARROW ? 1 : n - 1;
            spad_set_coef(spad_add(x->m, SPC_SUM, n, u, 0, rule), f);
        }
        sfree(f);
        break;
      }
      default: ok = false; break;
    }
    sfree(u);
    return ok;
}

/* In order of preference where a sentence might mean several. */
static const struct {
    int rule;
    const char *words;
} linerules[] = {
    { R_COLDTHERMO, "cold thermo|cold therm" },
    { R_SLOWTHERMO, "slow thermo|slow&thermo|thermo&not decrease|"
      "bulb&not decrease|increase or stay|increase or remain|"
      "stay the same&bulb|equal&bulb&increase" },
    { R_THERMO, "thermo|bulb|increas&circle|increas" },
    { R_DOUBLERENBAN, "double renban|double ren ban|two renban" },
    { R_NABNER, "nabner|line&no two&consecutive|"
      "line&repeat&not&consecutive&nor" },
    { R_RENBAN, "renban|consecutive&any order|consecutive&some order|"
      "consecutive&random order|consecutive&line&set|line&consecutive&"
      "sequence|consecutive&non repeating|line&consecutive digits" },
    { R_PALINDROME, "palindrom|same forward|both directions|"
      "same in either direction|same backward" },
    { R_REGIONSUM, "region sum|same sum&box|same sum&region|sum&same&box|"
      "sum&same&region|equal sum&box|sum&equal&box|sum&equal&region|"
      "box borders divide" },
    { R_ZIPPER, "zipper|equidistant|equal distance|same distance" },
    { R_TENTROPIC, "tentrop" },
    { R_ENTROPIC, "entrop|low&high&line|1 2 3&4 5 6&7 8 9" },
    { R_MODULAR, "modular|modulo|remainder|1 4 7&2 5 8&3 6 9" },
    { R_LOCKOUT, "lockout|diamond" },
    { R_SPLITPEA, "split pea|concatenat&line&between|2 digit number&between&"
      "circle&sum" },
    { R_DOUBLEARROW, "double arrow|double headed|double ended&arrow|"
      "sum&line&equal&circles|sum&line&two circles|sum&line&both circles" },
    { R_FACTORLINE, "factor line|line&factor|line&divisib|line&multiple of" },
    { R_BETWEEN, "between line|between&circle|between&ends|between&endpoint|"
      "in between&line" },
    { R_NLINE, "sum to&line&group|sum to&line&segment|lines&sum to&divided|"
      "contiguous&sum|10 line|ten line|20 line|15 line|12 line|9 line|"
      "8 line|11 line|line&non overlapping&sum|line&one or more&sum" },
    { R_GERMAN, "german|differ&line&at least 5|differ&line&at least five|"
      "differ&line&5 or more|whisper&at least 5|difference&line&5" },
    { R_DUTCH, "dutch|differ&line&at least 4|differ&line&at least four" },
    { R_WHISPERS, "whisper" },
    { R_PARITYLINE, "parity line|line&alternat|line&odd&even" },
    { R_INDEXLINE, "index line|line&index|line&position&digit" },
    { R_SAMEDIFF, "same difference" },
    { R_SEQUENCE, "sequence line|arithmetic|constant difference|"
      "same difference&sequence" },
    { R_AVERAGEARROW, "average|mean" },
    { R_ARROW, "arrow" },
    { R_ADJACENT, "adjacent&line|neighbo&line|consecutive cells&line|"
      "successive&line|along&line" },
    { R_UNIQUELINE, "line&not repeat|line&cannot repeat|line&no repeat|"
      "line&different digits|line&unique|line&all different" },
};

static bool try_lines(ctx *x, const int *members, int nm, int rule,
                      const char *clause, bool sure)
{
    int i, j, from = x->m->ncons, vars = x->m->ncells;
    bool ok = true;

    for (i = 0; ok && i < nm; i++)
        ok = add_line(x, &x->paths[members[i]], rule, clause);
    if (!ok) {
        spad_truncate(x->m, from);
        x->m->ncells = vars;
        return false;
    }
    if (x->m->ncells > vars && x->sol) {
        /* The solution says nothing about hidden variables: solve them */
        signed char *g = snewn(x->m->ncells, signed char);
        spad_model *part = spad_model_new(x->m->ncells, 0, SPAD_MAXVALUE);
        for (i = 0; i < x->m->ncells; i++) {
            g[i] = i < x->p->w * x->p->h ? x->sol[i] : -1;
            part->domain[i] = x->m->domain[i];
        }
        for (i = from; i < x->m->ncons; i++) {
            const spad_con *c = &x->m->cons[i];
            spad_set_table(spad_add(part, c->type, c->n, c->cells, c->k,
                                    c->rule), c->ntable, c->table);
        }
        ok = spad_solve(part, g, 20000, NULL) != SPAD_SOLVE_NONE;
        spad_model_free(part);
        sfree(g);
        if (!ok) {
            spad_truncate(x->m, from);
            x->m->ncells = vars;
            return false;
        }
        /* Unknown hidden values count as empty when checking */
        x->solbuf = sresize(x->solbuf, x->m->ncells, signed char);
        for (j = vars; j < x->m->ncells; j++)
            x->solbuf[j] = -1;
        x->sol = x->solbuf;
    }
    if (settle(x, from, rule, sure))
        return true;
    x->m->ncells = vars;
    return false;
}

/*
 * Lines that branch or meet, taken as one. For region sum lines, in each
 * box, every connected piece of the network has the same sum.
 */
static bool try_network(ctx *x, const int *members, int nm, int rule)
{
    const spad_puzzle *p = x->p;
    int n = p->w * p->h, i, j, k, from = x->m->ncons;
    DSF *net = dsf_new_min(n), *piece = dsf_new_min(n);
    bool *on = snewn(n, bool);
    int *cells = snewn(n, int), *seg = snewn(n, int);

    memset(on, 0, n * sizeof(bool));
    for (i = 0; i < nm; i++) {
        const path *t = &x->paths[members[i]];
        for (j = 0; j < t->n; j++) {
            int a = t->cells[j], b = t->cells[j ? j - 1 : t->n - 1];
            on[a] = true;
            if (!j && !t->loop)
                continue;
            dsf_merge(net, a, b);
            if (p->region[a] == p->region[b])
                dsf_merge(piece, a, b);
        }
    }
    for (i = 0; i < n; i++) {
        int nc = 0, nseg = 0;
        if (!on[i] || dsf_minimal(net, i) != i)
            continue;
        for (j = i; j < n; j++) {
            int old = nc;
            if (!on[j] || dsf_minimal(net, j) != i ||
                dsf_minimal(piece, j) != j)
                continue;
            for (k = j; k < n; k++)
                if (on[k] && dsf_minimal(piece, k) == j)
                    cells[nc++] = k;
            seg[nseg++] = nc - old;
        }
        if (rule == R_RENBAN && nc > 1 && nc <= x->digits)
            spad_add(x->m, SPC_RENBAN, nc, cells, 0, rule);
        else if (rule == R_REGIONSUM && nseg > 1)
            spad_set_seg(spad_add(x->m, SPC_EQUALSUMS, nc, cells, 0,
                                  R_REGIONSUM), nseg, seg);
    }
    dsf_free(net);
    dsf_free(piece);
    sfree(on);
    sfree(cells);
    sfree(seg);
    return settle(x, from, rule, true);
}

static void add_shaded(ctx *x, const int *cells, int n, const char *clause,
                       int *rule);

/* Lines as wide as a cell are really shaded cells. */
static bool solve_shading(ctx *x, const int *members, int nm)
{
    const spad_puzzle *p = x->p;
    const spad_shape *s = &p->shapes[x->paths[members[0]].shape];
    int cols = colour_names(s->colour), *cells, n = 0, i, j, score;
    bool done = false;

    if (s->thickness < 0.6F || s->thickness > 1.1F)
        return false;
    cells = snewn(p->w * p->h, int);
    for (i = 0; i < p->w * p->h; i++) {
        bool found = false;
        for (j = 0; j < nm && !found; j++) {
            const path *t = &x->paths[members[j]];
            int k;
            for (k = 0; k < t->n; k++)
                if (t->cells[k] == i)
                    found = true;
        }
        if (found)
            cells[n++] = i;
    }
    /* Regions may touch each other, so go by which lines share cells */
    if (has(x->all, "region")) {
        int *piece = snewn(p->w * p->h, int), from = x->m->ncons, np = 0;
        bool *took = snewn(nm, bool), ok = true, again;
        memset(took, 0, nm * sizeof(bool));
        for (i = 0; i < nm && ok; i++) {
            if (took[i])
                continue;
            np = distinct(&x->paths[members[i]], piece);
            took[i] = true;
            do {
                again = false;
                for (j = 0; j < nm; j++) {
                    const path *t = &x->paths[members[j]];
                    int a, b;
                    bool share = false;
                    if (took[j])
                        continue;
                    for (a = 0; a < t->n; a++)
                        for (b = 0; b < np; b++)
                            if (piece[b] == t->cells[a])
                                share = true;
                    if (!share)
                        continue;
                    took[j] = again = true;
                    for (a = 0; a < t->n; a++) {
                        for (b = 0; b < np && piece[b] != t->cells[a]; b++);
                        if (b == np)
                            piece[np++] = t->cells[a];
                    }
                }
            } while (again);
            if (np != x->digits)
                ok = false;
            else
                spad_add(x->m, SPC_ALLDIFF, np, piece, 1, R_EXTRAREGION);
        }
        sfree(piece);
        sfree(took);
        if (!ok)
            spad_truncate(x->m, from);
        done = settle(x, from, R_EXTRAREGION, true);
    }
    for (score = 2; score >= 1 && !done; score--)
        for (i = 0; i < x->nclauses && !done; i++) {
            int from = x->m->ncons, rule;
            if (suits(x->clauses[i], cols) != score ||
                !has(x->clauses[i], "region|clone|identical|magic|shaded|"
                     "same position"))
                continue;
            add_shaded(x, cells, n, x->clauses[i], &rule);
            done = settle(x, from, rule, true);
        }
    sfree(cells);
    return done;
}

/* Find the rule for lines drawn alike. */
static bool solve_group(ctx *x, const int *members, int nm)
{
    const spad_shape *s = &x->p->shapes[x->paths[members[0]].shape];
    int cols = colour_names(s->colour), score, r, i, nb = 0, two = 0;

    for (i = 0; i < nm; i++) {
        int b = bulbs(x, &x->paths[members[i]]);
        nb += b == 1 || b == 2;
        two += b == 3;
    }

    if (solve_shading(x, members, nm))
        return true;

    /* Lines with a bulb each are thermometers if anything says so */
    for (score = 2; score >= 1; score--) {
        for (r = 0; r < lenof(linerules); r++) {
            int rule = linerules[r].rule;
            bool bulbrule = rule == R_THERMO || rule == R_SLOWTHERMO ||
                rule == R_COLDTHERMO;
            if ((bulbrule || rule == R_ARROW || rule == R_AVERAGEARROW) &&
                nb < nm)
                continue;
            if (rule == R_BETWEEN && two < nm)
                continue;
            for (i = 0; i < x->nclauses; i++) {
                const char *c = x->clauses[i];
                if (suits(c, cols) != score || !has(c, linerules[r].words))
                    continue;
                /* Sentences about dots and cages aren't about lines */
                if (!has(c, "line|thermo|bulb|whisper|renban|palindrom|"
                         "arrow|between|tube|path|loop|shape") &&
                    has(c, "dot|cage|separated by|circle|square|quadr"))
                    continue;
                if (rule == R_ADJACENT && !has(c, "line"))
                    continue;
                if (try_lines(x, members, nm, rule, c, true))
                    return true;
                if ((rule == R_REGIONSUM || rule == R_RENBAN) &&
                    try_network(x, members, nm, rule))
                    return true;
            }
        }
    }
    /* A few that colour alone suggests, if the text names the rule at
     * all or there is no text. */
    if (x->sol || !x->nclauses) {
        if (nb == nm && (has(x->all, "thermo") || !x->nclauses) &&
            try_lines(x, members, nm, R_THERMO, "", !x->nclauses))
            return true;
        if ((cols & C_GREEN) && (has(x->all, "whisper") || !x->nclauses) &&
            try_lines(x, members, nm, R_GERMAN, "", !x->nclauses))
            return true;
        if ((cols & C_PINK) && (has(x->all, "renban") || !x->nclauses) &&
            try_lines(x, members, nm, R_RENBAN, "", !x->nclauses))
            return true;
    }
    return false;
}

/* Join lines that are drawn alike and meet end to end. */
static int join_paths(ctx *x, int *members, int nm)
{
    bool again = true;
    while (again) {
        int i, j, e;
        again = false;
        for (i = 0; i < nm && !again; i++)
            for (j = 0; j < nm && !again; j++) {
                path *a = &x->paths[members[i]], *b = &x->paths[members[j]];
                if (i == j || a->loop || b->loop || !a->n || !b->n)
                    continue;
                for (e = 0; e < 2; e++) {
                    int k;
                    if (a->cells[a->n-1] != b->cells[e ? b->n-1 : 0])
                        continue;
                    for (k = 1; k < b->n; k++)
                        path_add(a, b->cells[e ? b->n-1-k : k]);
                    if (a->n > 3 && a->cells[0] == a->cells[a->n-1]) {
                        a->n--;
                        a->loop = true;
                    }
                    members[j] = members[--nm];
                    again = true;
                    break;
                }
            }
    }
    return nm;
}

static bool corner_to_corner(const ctx *x, const path *t)
{
    const spad_puzzle *p = x->p;
    int i;
    if (p->w != p->h || t->n != p->w)
        return false;
    for (i = 1; i < t->n; i++) {
        int d = abs(t->cells[i] - t->cells[i-1]);
        if (d != p->w + 1 && d != p->w - 1)
            return false;
        if (i > 1 && d != abs(t->cells[1] - t->cells[0]))
            return false;
    }
    return true;
}

static void add_lines(ctx *x)
{
    const spad_puzzle *p = x->p;
    int i, j, k, pass;

    /* Trace them all */
    for (i = 0; i < p->nshapes; i++) {
        const spad_shape *s = &p->shapes[i];
        if (s->kind != SPAD_LINE || s->colour.a <= 8 || !s->thickness ||
            x->npaths > 1500)
            continue;
        for (j = 0; j < s->nsub; j++) {
            path t;
            trace(p, s, s->sub[j], j + 1 < s->nsub ? s->sub[j+1] : s->npts,
                  &t);
            t.shape = i;
            if (t.n < 2) {
                sfree(t.cells);
                continue;
            }
            x->paths = sresize(x->paths, x->npaths + 1, path);
            x->paths[x->npaths++] = t;
        }
    }

    for (i = 0; i < x->npaths; i++) {
        const spad_shape *s = &p->shapes[x->paths[i].shape];
        int *members, nm = 0, cols;
        if (x->used[x->paths[i].shape])
            continue;
        cols = colour_names(s->colour);
        /* Diagonals of the grid */
        if (corner_to_corner(x, &x->paths[i]) &&
            has(x->all, "diagonal")) {
            int from = x->m->ncons;
            spad_add(x->m, SPC_ALLDIFF, p->w, x->paths[i].cells,
                     p->w == x->digits, R_DIAGONAL);
            if (settle(x, from, R_DIAGONAL, true)) {
                x->used[x->paths[i].shape] = true;
                continue;
            }
        }
        if (cols == C_WHITE)
            continue;                  /* the inside of an outline */
        members = snewn(x->npaths, int);
        for (pass = 0; pass < 4; pass++) {
            /*
             * First everything of this colour and thickness; then the
             * same but with pieces joined up; then only lines with the
             * same sort of ends; then this line on its own.
             */
            nm = 0;
            for (j = i; j < x->npaths; j++) {
                const spad_shape *q = &p->shapes[x->paths[j].shape];
                if (x->used[x->paths[j].shape] ||
                    !same_colour(s->colour, q->colour) ||
                    !near(s->thickness, q->thickness, 0.02F))
                    continue;
                if (pass == 2 && bulbs(x, &x->paths[j]) % 3 !=
                    bulbs(x, &x->paths[i]) % 3 &&
                    !(bulbs(x, &x->paths[j]) % 3 &&
                      bulbs(x, &x->paths[i]) % 3))
                    continue;
                if (pass == 3 && j != i)
                    continue;
                members[nm++] = j;
            }
            if (pass == 1) {
                k = join_paths(x, members, nm);
                if (k == nm)
                    continue;
                nm = k;
            }
            if (solve_group(x, members, nm)) {
                /* Joined-up pieces are used too */
                for (j = i; j < x->npaths; j++) {
                    const spad_shape *q = &p->shapes[x->paths[j].shape];
                    for (k = 0; k < nm && members[k] != j; k++);
                    if (k < nm || (pass == 1 &&
                                   same_colour(s->colour, q->colour) &&
                                   near(s->thickness, q->thickness, 0.02F)))
                        x->used[x->paths[j].shape] = true;
                }
                break;
            }
        }
        sfree(members);
    }

    /* Outlines and decoration under a line we know are accounted for */
    for (i = 0; i < x->npaths; i++) {
        if (x->used[x->paths[i].shape])
            continue;
        for (j = 0; j < x->npaths; j++)
            if (x->used[x->paths[j].shape] &&
                x->paths[i].n == x->paths[j].n &&
                !memcmp(x->paths[i].cells, x->paths[j].cells,
                        x->paths[i].n * sizeof(int))) {
                x->used[x->paths[i].shape] = true;
                break;
            }
    }

    /* Diagonals that the text mentions but nobody drew */
    if (p->w == p->h && wants(x, p->diag_down && p->diag_up,
                              "both&diagonals&repeat|main diagonals&repeat|"
                              "both main diagonals|both&diagonals")) {
        for (i = 0; i < p->w * p->h &&
             !(i < x->a->nrules && x->a->rules[i] == R_DIAGONAL) &&
             i < x->a->nrules; i++);
        if (i >= x->a->nrules) {
            int *list = snewn(p->w, int), from = x->m->ncons;
            for (k = 0; k < 2; k++) {
                for (j = 0; j < p->w; j++)
                    list[j] = j * p->w + (k ? p->w - 1 - j : j);
                spad_add(x->m, SPC_ALLDIFF, p->w, list, p->w == x->digits,
                         R_DIAGONAL);
            }
            settle(x, from, R_DIAGONAL, true);
            sfree(list);
        }
    }
}

/* ----------------------------------------------------------------------
 * Arrows with circles.
 */

static bool arrow_cons(ctx *x, const path *t, int circle, bool reverse,
                       int mode)
{
    const spad_puzzle *p = x->p;
    const spad_shape *s = &p->shapes[circle];
    int *cells = snewn(t->n + 24, int), *f = snewn(t->n + 24, int);
    int n = 0, i, j, head = 0, first = t->cells[reverse ? t->n-1 : 0];
    bool pill = s->w > 1.4F || s->h > 1.4F;

    /* The circle's cells, read left to right or downwards */
    if (pill) {
        for (i = 0; i < p->w * p->h && head < 20; i++)
            if (fabs(s->cx - (i % p->w + 0.5F)) < s->w / 2 - 0.2F &&
                fabs(s->cy - (i / p->w + 0.5F)) < s->h / 2 - 0.2F)
                cells[head++] = i;
    } else {
        cells[head++] = first;
    }
    for (i = 0; i < head; i++) {
        f[i] = 1;
        for (j = i + 1; j < head && mode == 0 && j < i + 4; j++)
            f[i] *= 10;
    }
    n = head;
    for (i = 0; i < t->n; i++) {
        int c = t->cells[i];
        for (j = 0; j < n && cells[j] != c; j++);
        if (j == n) {
            cells[n] = c;
            f[n++] = -1;
        } else if (j >= head) {
            f[j]--;                    /* visited twice */
        }
    }
    if (n > head) {
        if (mode == 2)
            f[0] = n - head;
        spad_set_coef(spad_add(x->m, SPC_SUM, n, cells, 0,
                               mode == 2 ? R_AVERAGEARROW :
                               pill ? R_PILLARROW : R_ARROW), f);
    }
    sfree(cells);
    sfree(f);
    return n > head;
}

static void add_arrows(ctx *x)
{
    const spad_puzzle *p = x->p;
    int i, mode, from = x->m->ncons;
    bool done = false, any = false, average = has(x->all, "average");

    for (mode = average ? 2 : 0; mode < (average ? 3 : 2) && !done; mode++) {
        any = false;
        for (i = 0; i < p->nshapes; i++) {
            const spad_shape *s = &p->shapes[i];
            path t;
            int c;
            if (s->kind != SPAD_ARROW || s->npts < 2)
                continue;
            trace(p, s, 0, s->npts, &t);
            if (t.n >= 2 && (c = circle_on(x, t.cells[0])) >= 0)
                any |= arrow_cons(x, &t, c, false, mode);
            else if (t.n >= 2 && (c = circle_on(x, t.cells[t.n-1])) >= 0)
                any |= arrow_cons(x, &t, c, true, mode);
            sfree(t.cells);
        }
        if (!any)
            return;
        done = settle(x, from, x->m->cons[from].rule,
                      !x->nclauses || has(x->all, "arrow"));
    }
    if (done)
        for (i = 0; i < p->nshapes; i++)
            if (p->shapes[i].kind == SPAD_ARROW)
                x->used[i] = true;
}

/* ----------------------------------------------------------------------
 * Cages.
 */

static int plain_number(const char *s)
{
    int v = 0;
    if (!s || !*s)
        return -1;
    while (*s == ' ')
        s++;
    if (!isdigit((unsigned char)*s))
        return -1;
    while (isdigit((unsigned char)*s) && v < 1000000)
        v = v * 10 + *s++ - '0';
    while (*s == ' ')
        s++;
    return *s ? -1 : v;
}

static void add_cages(ctx *x)
{
    const spad_puzzle *p = x->p;
    int i, from, pass;
    bool sums, product = false;
    bool repeats = has(x->all, "cage&can repeat|cage&may repeat|"
                             "cages&repeat if");

    /* Sums, as a whole: if any is wrong they mean something else */
    from = x->m->ncons;
    for (i = 0; i < p->nshapes; i++) {
        const spad_shape *s = &p->shapes[i];
        int v = s->kind == SPAD_CAGE ? plain_number(s->text) : -1;
        if (v >= 0 && s->ncells)
            spad_add(x->m, SPC_SUM, s->ncells, s->cells, v, R_KILLER);
    }
    sums = settle(x, from, R_KILLER, !has(x->all, "product"));
    if (!sums && has(x->all, "product")) {
        for (i = 0; i < p->nshapes; i++) {
            const spad_shape *s = &p->shapes[i];
            int v = s->kind == SPAD_CAGE ? plain_number(s->text) : -1;
            if (v >= 0 && s->ncells)
                spad_add(x->m, SPC_PRODUCT, s->ncells, s->cells, v,
                         R_PRODUCTCAGE);
        }
        product = settle(x, from, R_PRODUCTCAGE, true);
    }
    /* No repeats, likewise, but hidden cages only if they say so */
    for (pass = 0; pass < 2; pass++) {
        from = x->m->ncons;
        for (i = 0; i < p->nshapes; i++) {
            const spad_shape *s = &p->shapes[i];
            if (s->kind != SPAD_CAGE || s->ncells < 2 ||
                s->ncells > x->digits || !s->unique ||
                (pass == 0) != (s->hidden || s->cagestyle ==
                                SPAD_CAGE_REGION))
                continue;
            spad_add(x->m, SPC_ALLDIFF, s->ncells, s->cells,
                     s->ncells == x->digits,
                     pass == 0 ? R_EXTRAREGION : sums ? R_KILLER : R_CAGE);
        }
        if (settle(x, from, pass == 0 ? R_EXTRAREGION :
                   sums ? R_KILLER : R_CAGE,
                   pass == 0 || (!repeats && has(x->all, "cage"))) && pass)
            sums = true;
    }
    sums |= product;
    for (i = 0; i < p->nshapes; i++) {
        const spad_shape *s = &p->shapes[i];
        if (s->kind == SPAD_CAGE &&
            (s->hidden || (sums && (!s->text || plain_number(s->text) >= 0))))
            x->used[i] = true;
    }
}

/* ----------------------------------------------------------------------
 * Marks between two cells, and on corners.
 */

/* Which two cells is it between? */
static bool between_cells(const spad_puzzle *p, const spad_shape *s,
                          int *a, int *b)
{
    float fx = s->cx - (float)floor(s->cx + 0.5F);
    float fy = s->cy - (float)floor(s->cy + 0.5F);
    if (!boxlike(s) || s->w > 0.8F || s->h > 0.8F)
        return false;
    if (fabs(fx) < 0.13F && fabs(fy) > 0.35F) {
        *a = cell_at(p, s->cx - 0.5F, s->cy);
        *b = cell_at(p, s->cx + 0.5F, s->cy);
    } else if (fabs(fy) < 0.13F && fabs(fx) > 0.35F) {
        *a = cell_at(p, s->cx, s->cy - 0.5F);
        *b = cell_at(p, s->cx, s->cy + 0.5F);
    } else {
        return false;
    }
    return *a >= 0 && *b >= 0;
}

enum { M_NONE, M_WHITE, M_BLACK, M_X, M_V, M_LESS, M_OTHER };

static bool mark_xv(const spad_shape *s)
{
    return s->text && !strcmp(s->text, "XV");
}

static int mark_type(const spad_shape *s, bool vertical, int *value,
                     bool *flip)
{
    int cols = s->fill.a > 8 ? colour_names(s->fill) : C_WHITE;
    const char *t = s->text;
    *value = -1;
    *flip = false;
    while (t && *t == ' ')
        t++;
    if (t && *t) {
        *value = plain_number(t);
        if (*value < 0) {
            if ((*t == 'X' || *t == 'x') && !t[1])
                return M_X;
            if (*t == 'V' && !t[1])
                return M_V;
            if (!strcmp(t, "\xCE\x9B") || !strcmp(t, "\xE2\x88\xA7") ||
                !strcmp(t, "\xCB\x84") || !strcmp(t, "\xE2\x8C\x83"))
                return vertical ? M_LESS : M_NONE;   /* pointing up */
            if (!strcmp(t, "\xE2\x88\xA8") || !strcmp(t, "\xCB\x85") ||
                !strcmp(t, "\xE2\x8C\x84")) {
                *flip = true;
                return vertical ? M_LESS : M_NONE;
            }
            if (*t == 'v' && !t[1]) {
                *flip = true;
                return vertical && s->fill.a <= 8 ? M_LESS : M_V;
            }
            if ((*t == '<' || *t == '>') && !t[1]) {
                /* When turned by a right angle, '<' points up */
                float an = (float)fmod(s->angle + 720, 360);
                *flip = *t == '>';
                if (an > 135 && an < 315)
                    *flip = !*flip;
                return M_LESS;
            }
            if (*t == '^' && !t[1])
                return M_LESS;
            return M_NONE;
        }
    }
    if (!shows_box(s) || !s->rounded)
        return M_NONE;
    if (cols & C_WHITE)
        return M_WHITE;
    if (cols & C_BLACK)
        return M_BLACK;
    return M_OTHER;
}

static void add_marks(ctx *x)
{
    const spad_puzzle *p = x->p;
    int n = p->w * p->h, i, j, a, b, type;
    /* What marks each pair of neighbours has: bit per M_*, right & down */
    unsigned *marks = snewn(2 * n, unsigned);
    unsigned known = 0;
    bool ambiguous = has(x->all, "either consecutive or|"
                         "consecutive or are in|consecutive or have a");

    memset(marks, 0, 2 * n * sizeof(*marks));

    /* Hidden overlaps: a label drawn over a dot counts as one mark. */
    for (type = M_WHITE; type <= M_LESS; type++) {
        int from = x->m->ncons, rule = R_CONSECUTIVE;
        for (i = 0; i < p->nshapes; i++) {
            const spad_shape *s = &p->shapes[i];
            int v;
            bool flip;
            if (!between_cells(p, s, &a, &b) ||
                mark_type(s, b != a + 1, &v, &flip) != type)
                continue;
            marks[2 * a + (b != a + 1)] |= 1U << type;
            switch (type) {
              case M_WHITE:
                rule = R_CONSECUTIVE;
                add_pair(x, a, b, ambiguous ? P_KROPKI : P_DIFFEQ,
                         v > 0 ? v : 1, 0, rule);
                break;
              case M_BLACK:
                rule = R_RATIO;
                add_pair(x, a, b, ambiguous ? P_KROPKI : P_RATIO, 1,
                         v > 0 ? v : 2, rule);
                break;
              case M_X: case M_V:
                rule = R_XV;
                add_pair(x, a, b, P_SUM, type == M_X ? 10 : 5, 0, rule);
                break;
              case M_LESS:
                rule = R_INEQUALITY;
                add_pair(x, flip ? b : a, flip ? a : b, P_LESS, 0, 0, rule);
                break;
            }
        }
        if (settle(x, from, rule,
                   type == M_WHITE ? has(x->all, "consecutive|difference|"
                                         "kropki") || !x->nclauses :
                   type == M_BLACK ? has(x->all, "ratio|double|kropki") ||
                   !x->nclauses : true)) {
            known |= 1U << type;
            for (i = 0; i < p->nshapes; i++) {
                int v;
                bool flip;
                if (between_cells(p, &p->shapes[i], &a, &b) &&
                    mark_type(&p->shapes[i], b != a + 1, &v, &flip) == type)
                    x->used[i] = true;
            }
        }
    }

    /* XV together, if the text says so */
    if (has(x->all, "sum up to 15|sum to 15|add up to 15|sum of 15")) {
        int from = x->m->ncons;
        for (i = 0; i < p->nshapes; i++)
            if (mark_xv(&p->shapes[i]) &&
                between_cells(p, &p->shapes[i], &a, &b)) {
                add_pair(x, a, b, P_SUM, 15, 0, R_XV);
                x->used[i] = true;
            }
        settle(x, from, R_XV, true);
    }

    /* Dots of other colours, or meanings: look in the text */
    for (i = 0; i < p->nshapes; i++) {
        const spad_shape *s = &p->shapes[i];
        int v, t, cols, score;
        bool flip, done = false;
        if (x->used[i] || !between_cells(p, s, &a, &b) || !shows_box(s))
            continue;
        t = mark_type(s, b != a + 1, &v, &flip);
        if (t != M_OTHER && t != M_WHITE && t != M_BLACK)
            continue;
        cols = colour_names(s->fill);
        for (score = 2; score >= 1 && !done; score--)
            for (j = 0; j < x->nclauses && !done; j++) {
                int kind, k, k2, from = x->m->ncons, q;
                if (suits(x->clauses[j], cols) != score ||
                    !has(x->clauses[j], "separated|between|connected|dot|"
                         "marked|joined|ornament|link|circle") ||
                    !parse_relation(x->clauses[j], &kind, &k, &k2))
                    continue;
                for (q = i; q < p->nshapes; q++)
                    if (!x->used[q] && shows_box(&p->shapes[q]) &&
                        same_colour(p->shapes[q].fill, s->fill) &&
                        between_cells(p, &p->shapes[q], &a, &b))
                        add_pair(x, a, b, kind, k, k2, R_PAIRMARK);
                done = settle(x, from, R_PAIRMARK, true);
            }
        if (done)
            for (j = p->nshapes; j-- > i;)
                if (shows_box(&p->shapes[j]) &&
                    same_colour(p->shapes[j].fill, s->fill) &&
                    between_cells(p, &p->shapes[j], &a, &b))
                    x->used[j] = true;
    }

    /*
     * Pairs without a mark. "All dots are given" is about every kind of
     * mark, or whichever kinds its sentence names.
     */
    for (type = M_WHITE; type <= M_V; type++) {
        static const char *const names[] = {
            "", "white|consecutive|difference of 1", "black|ratio|double",
            " x | xs |sum&10", " v | vs |sum&5"
        };
        bool want = false;
        int from = x->m->ncons;
        for (i = 0; i < x->nclauses; i++) {
            const char *s = x->clauses[i];
            if (has(s, "not all|no negative|not every|not necessarily|"
                    "are not&given"))
                continue;
            if (!has(s, "all possible|all dots|all&given|all&shown|all&marked|"
                     "negative constraint|every&marked|no&missing|"
                     "without&not&consecutive|no dot&not|all&dots|all&indicated|"
                     "if there is no|absence"))
                continue;
            if (has(s, names[type]) ||
                (!has(s, "white|black| x | v | xs | vs ") &&
                 (has(s, "dot|kropki|marking") ==
                  (type == M_WHITE || type == M_BLACK) ||
                  !has(s, "dot|kropki|marking"))))
                want = true;
        }
        if ((type == M_X || type == M_V) && p->negative_xv) want = true;
        if (type == M_BLACK && p->negative_ratio) want = true;
        if (type == M_WHITE && p->negative_diff) want = true;
        /* Kinds that don't appear at all: only if the others do */
        if (!want || (!(known & (1U << type)) &&
                      !(known && (type == M_X || type == M_V) &&
                        (known & (1U << M_X | 1U << M_V)))))
            continue;
        for (i = 0; i < 2 * n; i++) {
            int c = i / 2, d = i & 1 ? c + p->w : c + 1;
            /* 1-2 is both consecutive and doubled, so either dot will do */
            unsigned ok = 1U << type;
            if (i & 1 ? d >= n : d % p->w == 0)
                continue;
            if (ambiguous || type == M_WHITE || type == M_BLACK)
                ok |= 1U << M_WHITE | 1U << M_BLACK;
            if ((marks[i] & ok) || !used_cell(x, c) || !used_cell(x, d))
                continue;
            add_pair(x, c, d, P_NOT |
                     (ambiguous ? P_KROPKI : type == M_WHITE ? P_DIFFEQ :
                      type == M_BLACK ? P_RATIO : P_SUM),
                     type == M_X ? 10 : type == M_V ? 5 : 1, 2, R_NEGATIVE);
        }
        settle(x, from, R_NEGATIVE, true);
    }
    sfree(marks);
}

/*
 * After the lines: marks about hidden values rather than digits, and
 * whispers where "all such lines are marked".
 */
static void add_late_marks(ctx *x)
{
    const spad_puzzle *p = x->p;
    int i, j, a, b, vars = x->m->ncells, from = x->m->ncons, kind, k, k2;

    for (i = 0; i < x->a->nrules && x->a->rules[i] != R_COLDTHERMO; i++);
    if (i < x->a->nrules) {
        for (i = 0; i < p->nshapes; i++) {
            const spad_shape *s = &p->shapes[i];
            if (x->used[i] || !shows_box(s) || !between_cells(p, s, &a, &b))
                continue;
            for (j = 0; j < x->nclauses; j++) {
                spad_mask t[SPAD_MAXVALUE + 1];
                int pair[2], u, v;
                if (suits(x->clauses[j], colour_names(s->fill)) != 2 ||
                    !has(x->clauses[j], " values ") ||
                    !parse_relation(x->clauses[j], &kind, &k, &k2) ||
                    (kind != P_DIFFGE && kind != P_DIFFEQ &&
                     kind != P_DIFFLE))
                    continue;
                pair[0] = signed_value(x, a);
                pair[1] = signed_value(x, b);
                for (u = 0; u <= SPAD_MAXVALUE; u++) {
                    t[u] = 0;
                    for (v = 0; v <= SPAD_MAXVALUE; v++)
                        if (pair_holds(kind, u, v, k, k2))
                            t[u] |= BIT(v);
                }
                spad_set_table(spad_add(x->m, SPC_PAIR, 2, pair, 0,
                                        R_PAIRMARK), lenof(t), t);
                x->used[i] = true;
                break;
            }
        }
        if (x->sol) {
            x->solbuf = sresize(x->solbuf, x->m->ncells, signed char);
            for (i = vars; i < x->m->ncells; i++)
                x->solbuf[i] = -1;
            x->sol = x->solbuf;
        }
        if (x->m->ncons > from)
            settle(x, from, R_PAIRMARK, true);
    }

    from = x->m->ncons;
    if (has(x->all, "all such&line&marked|all such&line&given|"
            "all such&line&shown|all possible&whisper")) {
        bool *joined = snewn(2 * p->w * p->h, bool), any = false;
        memset(joined, 0, 2 * p->w * p->h * sizeof(bool));
        for (i = 0; i < x->m->ncons; i++) {
            const spad_con *c = &x->m->cons[i];
            if (c->rule != R_GERMAN || c->n != 2)
                continue;
            a = min(c->cells[0], c->cells[1]);
            b = max(c->cells[0], c->cells[1]);
            if (b == a + 1 || b == a + p->w)
                joined[2 * a + (b != a + 1)] = any = true;
        }
        for (i = 0; any && i < 2 * p->w * p->h; i++) {
            a = i / 2;
            b = i & 1 ? a + p->w : a + 1;
            if ((i & 1 ? b < p->w * p->h : b % p->w != 0) && !joined[i])
                add_pair(x, a, b, P_NOT | P_DIFFGE, 5, 0, R_NEGATIVE);
        }
        sfree(joined);
        settle(x, from, R_NEGATIVE, true);
    }
}

/* Small chevrons near the middle of an edge point to the smaller digit. */
static void add_chevrons(ctx *x)
{
    const spad_puzzle *p = x->p;
    int i, from = x->m->ncons, pass;
    if (!has(x->all, "inequalit|smaller|larger|greater|lower|less than|"
             "higher|chevron|maximum|minimum|fortress"))
        return;
    for (pass = 0; pass < 2; pass++) {
        for (i = 0; i < p->nshapes; i++) {
            const spad_shape *s = &p->shapes[i];
            float ex, ey, tx, ty, mx, my, fx, fy;
            int a, b;
            if (s->kind != SPAD_LINE || s->npts != 3 ||
                s->x1 - s->x0 > 0.6F || s->y1 - s->y0 > 0.6F)
                continue;
            ex = (s->pts[0] + s->pts[4]) / 2;
            ey = (s->pts[1] + s->pts[5]) / 2;
            tx = s->pts[2] - ex;
            ty = s->pts[3] - ey;
            mx = s->pts[2] - tx / 2;
            my = s->pts[3] - ty / 2;
            fx = mx - (float)floor(mx + 0.5F);
            fy = my - (float)floor(my + 0.5F);
            if (fabs(tx) > 2 * fabs(ty) && fabs(fx) < 0.22F &&
                fabs(fy) > 0.25F) {
                a = cell_at(p, mx - fx - 0.5F, my);
                b = cell_at(p, mx - fx + 0.5F, my);
            } else if (fabs(ty) > 2 * fabs(tx) && fabs(fy) < 0.22F &&
                       fabs(fx) > 0.25F) {
                a = cell_at(p, mx, my - fy - 0.5F);
                b = cell_at(p, mx, my - fy + 0.5F);
            } else {
                continue;
            }
            if (a < 0 || b < 0)
                continue;
            if (pass) {
                x->used[i] = true;
                continue;
            }
            if (tx + ty > 0)
                add_pair(x, b, a, P_LESS, 0, 0, R_INEQUALITY);
            else
                add_pair(x, a, b, P_LESS, 0, 0, R_INEQUALITY);
        }
        if (!pass && !settle(x, from, R_INEQUALITY, true))
            return;
    }
}

static void add_quads(ctx *x)
{
    const spad_puzzle *p = x->p;
    int i, j, cx, cy, from = x->m->ncons;

    for (cy = 1; cy < p->h; cy++)
        for (cx = 1; cx < p->w; cx++) {
            int digits[8], nd = 0, cells[4];
            bool circle = false;
            for (i = 0; i < p->nshapes; i++) {
                const spad_shape *s = &p->shapes[i];
                const char *t;
                if (!boxlike(s) || fabs(s->cx - cx) > 0.3F ||
                    fabs(s->cy - cy) > 0.3F)
                    continue;
                if (shows_box(s) && s->w < 1)
                    circle = true;
                for (t = s->text; t && *t && nd < 8; t++)
                    if (isdigit((unsigned char)*t))
                        digits[nd++] = *t - '0';
                    else if (*t != ' ' && *t != '\n' && *t != ',')
                        nd = 8;
            }
            if (!circle || nd < 1 || nd > 4)
                continue;
            cells[0] = (cy-1) * p->w + cx-1;
            cells[1] = cells[0] + 1;
            cells[2] = cells[0] + p->w;
            cells[3] = cells[2] + 1;
            spad_set_seg(spad_add(x->m, SPC_CONTAINS, 4, cells, 0,
                                  R_QUADRUPLE), nd, digits);
        }
    if (settle(x, from, R_QUADRUPLE,
               has(x->all, "circle|quad") || !x->nclauses))
        for (i = 0; i < p->nshapes; i++)
            for (j = from; j < x->m->ncons; j++) {
                const spad_shape *s = &p->shapes[i];
                int c = x->m->cons[j].cells[3];
                if (boxlike(s) && fabs(s->cx - c % p->w) < 0.31F &&
                    fabs(s->cy - c / p->w) < 0.31F)
                    x->used[i] = true;
            }
}

/*
 * Battenburg marks: small squares of two colours at a corner, where the
 * four cells are a chequerboard of odd and even. Also corners with a mark
 * whose four cells are all odd or all even.
 */
static void add_corner_parity(ctx *x)
{
    const spad_puzzle *p = x->p;
    const bool battenburg = has(x->all, "battenb&odd&even|"
                                "chequer&odd&even|checker&odd&even");
    bool atoms = false, all;
    int i, pass, cx, cy, from = x->m->ncons;

    for (i = 0; i < x->nclauses; i++)
        if (has(x->clauses[i], "surround&all even&all odd|"
                "four&all even&all odd|surround&same parity|"
                "four&same parity"))
            atoms = true;
    if (!battenburg && !atoms)
        return;
    all = battenburg && has(x->all, "is not allowed|all possible&battenb|"
                            "no such marking|all battenb");
    for (pass = 0; pass < 2; pass++) {
        for (cy = 1; cy < p->h; cy++)
            for (cx = 1; cx < p->w; cx++) {
                int c = (cy - 1) * p->w + cx - 1, cells[4], n = 0, whole = 0;
                cells[0] = c;
                cells[1] = c + 1;
                cells[2] = c + p->w;
                cells[3] = c + p->w + 1;
                for (i = 0; i < p->nshapes; i++) {
                    const spad_shape *s = &p->shapes[i];
                    if (!shows_box(s) || s->w > 0.7F || s->text ||
                        !near(s->cx, (float)cx, 0.24F) ||
                        !near(s->cy, (float)cy, 0.24F))
                        continue;
                    if (near(s->cx, (float)cx, 0.02F) &&
                        near(s->cy, (float)cy, 0.02F))
                        whole++;
                    else
                        n++;
                    if (pass)
                        x->used[i] = true;
                }
                if (pass)
                    continue;
                if (battenburg && n >= 2) {
                    add_pair(x, c, c + 1, P_DIFFPARITY, 0, 0, R_BATTENBURG);
                    add_pair(x, c, c + p->w, P_DIFFPARITY, 0, 0, R_BATTENBURG);
                    add_pair(x, c + 1, c + p->w + 1, P_DIFFPARITY, 0, 0,
                             R_BATTENBURG);
                } else if (battenburg && all && used_cell(x, c) &&
                           used_cell(x, c + 1) && used_cell(x, c + p->w) &&
                           used_cell(x, c + p->w + 1)) {
                    spad_add(x->m, SPC_NOTCHEQUER, 4, cells, 0,
                             R_BATTENBURG);
                } else if (atoms && whole) {
                    for (i = 1; i < 4; i++)
                        add_pair(x, c, cells[i], P_SAMEPARITY, 0, 0,
                                 R_CORNERPARITY);
                }
            }
        if (!pass && !settle(x, from, battenburg ? R_BATTENBURG :
                             R_CORNERPARITY, true))
            return;
    }
}

/* Marks on corners about the two diagonal pairs of cells there. */
static void add_corners(ctx *x)
{
    const spad_puzzle *p = x->p;
    int i, j, from = x->m->ncons, kind = 0, k = 0, k2 = 0;
    const char *clause = NULL;
    bool ops = has(x->all, "mathrax|operat|arithmetic");

    for (i = 0; i < x->nclauses && !clause; i++)
        if (has(x->clauses[i], "diagonally opposi|diagonal pair|"
                "opposite corner") &&
            parse_relation(x->clauses[i], &kind, &k, &k2))
            clause = x->clauses[i];
    if (!ops && !clause)
        return;
    for (i = 0; i < p->nshapes; i++) {
        const spad_shape *s = &p->shapes[i];
        int cx = (int)floor(s->cx + 0.5F), cy = (int)floor(s->cy + 0.5F), c;
        if (x->used[i] || !boxlike(s) || !near(s->cx, (float)cx, 0.12F) ||
            !near(s->cy, (float)cy, 0.12F) || cx < 1 || cy < 1 ||
            cx >= p->w || cy >= p->h)
            continue;
        c = (cy - 1) * p->w + cx - 1;
        if (ops && s->text) {
            char *t = normalise(s->text, strlen(s->text));
            int v = number_word(t), op = s->text[strlen(s->text) - 1];
            sfree(t);
            if (v < 0 && isdigit((unsigned char)s->text[strlen(s->text)-1])) {
                v = atoi(s->text + 1);
                op = s->text[0];
            }
            if (!strcmp(s->text, "E") || !strcmp(s->text, "O")) {
                spad_mask m = *s->text == 'E' ? 0x5555UL : 0xAAAAUL;
                int cells[4];
                cells[0] = c; cells[1] = c + 1;
                cells[2] = c + p->w; cells[3] = c + p->w + 1;
                spad_set_table(spad_add(x->m, SPC_DOMAIN, 4, cells, 0,
                                        R_MATHRAX), 1, &m);
                continue;
            }
            if (v < 0)
                continue;
            for (j = 0; j < 2; j++) {
                int a = c + j, b = c + p->w + 1 - j;
                if (op == '+')
                    add_pair(x, a, b, P_SUM, v, 0, R_MATHRAX);
                else if (op == '-' || (unsigned char)op >= 0x80)
                    add_pair(x, a, b, op == '-' ? P_DIFFEQ : P_PRODUCT, v, 0,
                             R_MATHRAX);
                else if (op == 'x' || op == 'X' || op == '*')
                    add_pair(x, a, b, P_PRODUCT, v, 0, R_MATHRAX);
                else if (op == '/' || op == ':')
                    add_pair(x, a, b, P_RATIO, 1, v, R_MATHRAX);
            }
        } else if (!ops && shows_box(s) && !s->text &&
                   suits(clause, colour_names(s->fill))) {
            add_pair(x, c, c + p->w + 1, kind, k, k2, R_CORNERPAIR);
            add_pair(x, c + 1, c + p->w, kind, k, k2, R_CORNERPAIR);
        }
    }
    settle(x, from, ops ? R_MATHRAX : R_CORNERPAIR, true);
}

/* ----------------------------------------------------------------------
 * Marked cells.
 */

static bool cells_connected(const spad_puzzle *p, const int *cells, int n)
{
    bool *in = snewn(p->w * p->h, bool), again = true;
    int i, j, seen = 1;
    int *order = snewn(n, int);
    memset(in, 0, p->w * p->h * sizeof(bool));
    order[0] = cells[0];
    in[cells[0]] = true;
    while (again) {
        again = false;
        for (i = 0; i < n; i++) {
            if (in[cells[i]])
                continue;
            for (j = 0; j < seen; j++) {
                int dx = abs(cells[i] % p->w - order[j] % p->w);
                int dy = abs(cells[i] / p->w - order[j] / p->w);
                if (dx + dy == 1) {
                    in[cells[i]] = true;
                    order[seen++] = cells[i];
                    again = true;
                    break;
                }
            }
        }
    }
    sfree(in);
    sfree(order);
    return seen == n;
}

/* Take one orthogonally connected piece out of a list of cells. */
static int take_piece(const spad_puzzle *p, int *cells, int *n, int *piece)
{
    int np = 1, i, j;
    piece[0] = cells[0];
    cells[0] = cells[--*n];
    for (i = 0; i < np; i++)
        for (j = 0; j < *n; j++) {
            int dx = abs(cells[j] % p->w - piece[i] % p->w);
            int dy = abs(cells[j] / p->w - piece[i] / p->w);
            if (dx + dy == 1) {
                piece[np++] = cells[j];
                cells[j--] = cells[--*n];
            }
        }
    /* In reading order */
    for (i = 1; i < np; i++)
        for (j = i; j > 0 && piece[j-1] > piece[j]; j--) {
            int t = piece[j];
            piece[j] = piece[j-1];
            piece[j-1] = t;
        }
    return np;
}

static void add_shaded(ctx *x, const int *cells, int n, const char *clause,
                       int *rule)
{
    const spad_puzzle *p = x->p;
    int *rest = snewn(n, int), nrest = n, *piece = snewn(n, int);
    int *all = snewn(n, int), *sizes = snewn(n, int), np = 0, at = 0, i, j, k;

    memcpy(rest, cells, n * sizeof(int));
    while (nrest) {
        sizes[np] = take_piece(p, rest, &nrest, piece);
        memcpy(all + at, piece, sizes[np] * sizeof(int));
        at += sizes[np++];
    }
    *rule = -1;
    if (has(clause, "magic")) {
        /* 3x3 blocks whose rows, columns and diagonals sum alike */
        for (i = at = 0; i < np; at += sizes[i++]) {
            const int *c = all + at;
            if (sizes[i] != 9 || c[8] - c[0] != 2 * p->w + 2)
                continue;
            for (j = 0; j < 8; j++) {
                static const int lines[8][3] = {
                    {0,1,2}, {3,4,5}, {6,7,8}, {0,3,6}, {1,4,7}, {2,5,8},
                    {0,4,8}, {2,4,6}
                };
                int t[3];
                for (k = 0; k < 3; k++)
                    t[k] = c[lines[j][k]];
                spad_add(x->m, SPC_SUM, 3, t, 3 * (x->m->mindigit +
                                                   x->m->maxdigit) / 2,
                         R_MAGIC);
            }
            *rule = R_MAGIC;
        }
    } else if (has(clause, "clone|identical|same digits|same position|"
                   "exact cop")) {
        /* Pieces of the same shape have the same digits */
        for (i = at = 0; i < np; at += sizes[i++]) {
            int bt = at + sizes[i];
            for (j = i + 1; j < np; bt += sizes[j++]) {
                if (sizes[j] != sizes[i])
                    continue;
                for (k = 0; k < sizes[i]; k++)
                    if (all[bt+k] - all[at+k] != all[bt] - all[at] ||
                        all[bt+k] % p->w - all[at+k] % p->w !=
                        all[bt] % p->w - all[at] % p->w)
                        break;
                if (k < sizes[i])
                    continue;
                for (k = 0; k < sizes[i]; k++)
                    add_pair(x, all[at+k], all[bt+k], P_EQUAL, 0, 0, R_CLONE);
                *rule = R_CLONE;
            }
        }
    } else {
        for (i = at = 0; i < np; at += sizes[i++]) {
            if (sizes[i] < 2 || sizes[i] > x->digits)
                continue;
            spad_add(x->m, SPC_ALLDIFF, sizes[i], all + at,
                     sizes[i] == x->digits, R_EXTRAREGION);
            *rule = np == 4 && sizes[i] == 9 ? R_WINDOKU : R_EXTRAREGION;
        }
    }
    sfree(rest);
    sfree(piece);
    sfree(all);
    sfree(sizes);
}

static void add_neighbours(ctx *x, const int *cells, int n, bool greater,
                           int rule)
{
    static const int dx[4] = { 1, -1, 0, 0 }, dy[4] = { 0, 0, 1, -1 };
    const spad_puzzle *p = x->p;
    int i, j, k;
    for (i = 0; i < n; i++)
        for (j = 0; j < 4; j++) {
            int cx = cells[i] % p->w + dx[j], cy = cells[i] / p->w + dy[j], c;
            if (cx < 0 || cy < 0 || cx >= p->w || cy >= p->h)
                continue;
            c = cy * p->w + cx;
            for (k = 0; k < n && cells[k] != c; k++);
            if (k < n)
                continue;
            if (greater)
                add_pair(x, c, cells[i], P_LESS, 0, 0, rule);
            else
                add_pair(x, cells[i], c, P_LESS, 0, 0, rule);
        }
}

static void add_parity(ctx *x, const int *cells, int n, int par, int rule)
{
    spad_mask t = (par ? 0xAAAAUL : 0x5555UL);
    int i;
    for (i = 0; i < n; i++)
        spad_set_table(spad_add(x->m, SPC_DOMAIN, 1, cells + i, 0, rule),
                       1, &t);
}

static void add_cellmarks(ctx *x)
{
    const spad_puzzle *p = x->p;
    int i, j, c, *cells = snewn(p->w * p->h, int);
    bool *in = snewn(p->w * p->h, bool), *seen = snewn(p->nshapes + 1, bool);

    memset(seen, 0, (p->nshapes + 1) * sizeof(bool));
    for (i = 0; i < p->nshapes; i++) {
        const spad_shape *s = &p->shapes[i];
        int n = 0, cols, score;
        bool shaded, done = false, symbol, big;
        if (seen[i] || !boxlike(s) || cell_at(p, s->cx, s->cy) < 0)
            continue;
        symbol = !shows_box(s) && s->text && !isdigit((unsigned char)*s->text);
        big = !s->rounded && s->w > 0.94F && s->h > 0.94F &&
            s->w * s->h < 0.5F * p->w * p->h;
        if (!symbol && ((!big && middle_cell(p, s) < 0) || !shows_box(s) ||
                        (!big && (s->w > 1.1F || s->h > 1.1F)) ||
                        s->w < 0.4F || s->text))
            continue;
        if (symbol && (between_cells(p, s, &c, &j) || s->w > 1.1F))
            continue;
        /* Everything drawn the same */
        memset(in, 0, p->w * p->h * sizeof(bool));
        for (j = i; j < p->nshapes; j++) {
            const spad_shape *q = &p->shapes[j];
            if (!boxlike(q) || q->rounded != s->rounded ||
                !near(q->w, s->w, 0.03F) || !near(q->h, s->h, 0.03F) ||
                !same_colour(q->fill, s->fill) || (q->text != NULL) != symbol)
                continue;
            if (symbol && strcmp(q->text, s->text))
                continue;
            seen[j] = true;
            if (big) {
                for (c = 0; c < p->w * p->h; c++)
                    if (fabs(c % p->w + 0.5F - q->cx) < q->w / 2 - 0.1F &&
                        fabs(c / p->w + 0.5F - q->cy) < q->h / 2 - 0.1F)
                        in[c] = true;
                continue;
            }
            c = symbol ? cell_at(p, q->cx, q->cy) : middle_cell(p, q);
            if (c >= 0)
                in[c] = true;
        }
        for (c = 0; c < p->w * p->h; c++)
            if (in[c])
                cells[n++] = c;
        if (!n)
            continue;
        cols = symbol ? 0xFFF : colour_names(s->fill.a > 8 ? s->fill :
                                             s->border);
        shaded = !symbol && s->w > 0.94F && s->h > 0.94F && !s->rounded;

        for (score = 2; score >= 1 && !done; score--)
            for (j = 0; j < x->nclauses && !done; j++) {
                const char *t = x->clauses[j];
                int from = x->m->ncons, rule;
                bool circ = has(t, "circle|round"), sq = has(t, "square|box");
                if (suits(t, cols) != score)
                    continue;
                if (symbol && !has(t, "cell|digit|snowflake|star|heart|"
                                   "symbol"))
                    continue;

                if (!symbol && s->rounded &&
                    has(t, "circle&number of circle|circle&how many&circle|"
                        "circle&times|counting circle|circle&many circle|"
                        "circle&number of times")) {
                    if (n <= 31 * 4)
                        spad_add(x->m, SPC_COUNTING, n, cells, 0, R_COUNTING);
                    if ((done = settle(x, from, R_COUNTING, true)))
                        break;
                }
                /* "square ... even" must not be read as "circle ... even" */
                if (has(t, " even") && !has(t, " odd") &&
                    !(s->rounded && sq && !circ) &&
                    !(!s->rounded && circ && !sq) &&
                    !has(t, "line|dot|not all|separated")) {
                    add_parity(x, cells, n, 0, R_EVEN);
                    if ((done = settle(x, from, R_EVEN, true)))
                        break;
                }
                if (has(t, " odd") && !has(t, " even") &&
                    !has(t, "all four") &&
                    !(s->rounded && sq && !circ) &&
                    !(!s->rounded && circ && !sq) &&
                    !has(t, "line|dot|not all|separated")) {
                    add_parity(x, cells, n, 1, R_ODD);
                    if ((done = settle(x, from, R_ODD, true)))
                        break;
                }
                if (has(t, "odd&even") && !has(t, "line|dot|separated")) {
                    /* One sentence for both: squares even, circles odd */
                    rule = s->rounded ? R_ODD : R_EVEN;
                    add_parity(x, cells, n, s->rounded, rule);
                    if ((done = settle(x, from, rule, true)))
                        break;
                }
                if (has(t, "fortress|greater than&adjacent|larger than&"
                        "adjacent|greater than&neighbo|larger than&neighbo|"
                        "higher than&neighbo|higher than&adjacent|"
                        "local max|maximum")) {
                    add_neighbours(x, cells, n, true, R_FORTRESS);
                    if ((done = settle(x, from, R_FORTRESS, true)))
                        break;
                }
                if (has(t, "smaller than&adjacent|lower than&adjacent|"
                        "less than&adjacent|smaller than&neighbo|"
                        "less than&neighbo|lower than&neighbo|local min|"
                        "minimum")) {
                    add_neighbours(x, cells, n, false, R_MINIMUM);
                    if ((done = settle(x, from, R_MINIMUM, true)))
                        break;
                }
                if (n > 1 && n <= x->digits && !shaded &&
                    has(t, "different digit|unique digit|all different|"
                        "not repeat|no repeat") &&
                    !has(t, "cage|line|arrow|row|knight|king|thermo")) {
                    spad_add(x->m, SPC_ALLDIFF, n, cells, n == x->digits,
                             R_DIFFERENTMARKS);
                    if ((done = settle(x, from, R_DIFFERENTMARKS, symbol)))
                        break;
                }
                if (has(t, "index") && !has(t, "line")) {
                    int way;
                    for (way = 0; way < 2 && !done; way++) {
                        /* Digit X in row r, column c: the Xth cell of the
                         * row holds c. Or the same with columns. */
                        int *line = snewn(p->w + p->h, int), q, k;
                        for (q = 0; q < n; q++) {
                            int cx = cells[q] % p->w, cy = cells[q] / p->w;
                            int len = way ? p->h : p->w, at = way ? cy : cx;
                            for (k = 0; k < len; k++)
                                line[k] = way ? k * p->w + cx : cy * p->w + k;
                            if (at + 1 <= SPAD_MAXDIGIT)
                                spad_set_seg(spad_add(x->m, SPC_INDEX, len,
                                                      line, at + 1,
                                                      R_INDEXING), 1, &at);
                        }
                        sfree(line);
                        done = settle(x, from, R_INDEXING,
                                      has(t, way ? "row" : "column"));
                    }
                    if (done)
                        break;
                }
                if (n > 1 && has(t, "same digit") &&
                    !has(t, "cannot|not contain|knight|king|not be")) {
                    int k;
                    for (k = 1; k < n; k++)
                        add_pair(x, cells[0], cells[k], P_EQUAL, 0, 0,
                                 R_EQUALMARKS);
                    if ((done = settle(x, from, R_EQUALMARKS, false)))
                        break;
                }
                if (has(t, "magic|clone|identical|exact cop|same position") ||
                    (shaded && has(t, "extra region|1 9|1 to 9|each digit|"
                                   "every digit|windoku|not repeat|shaded|"
                                   "region"))) {
                    add_shaded(x, cells, n, t, &rule);
                    if ((done = settle(x, from, rule, !has(t, "even|odd"))))
                        break;
                }
            }
        if (done)
            for (j = i; j < p->nshapes; j++) {
                const spad_shape *q = &p->shapes[j];
                if (boxlike(q) && q->rounded == s->rounded &&
                    near(q->w, s->w, 0.03F) && same_colour(q->fill, s->fill))
                    x->used[j] = true;
            }
    }
    sfree(cells);
    sfree(in);
    sfree(seen);
}

/* ----------------------------------------------------------------------
 * Clues outside the grid.
 */

typedef struct outside {
    int shape, value;
    int x, y;                          /* cell position, off the grid */
    int dx, dy;                        /* where an arrow points, or 0 */
} outside;

static void add_outside(ctx *x)
{
    const spad_puzzle *p = x->p;
    outside *o = snewn(p->nshapes + 1, outside);
    int no = 0, i, j, r;
    int *list = snewn(p->w + p->h, int);
    static const struct { int rule; const char *words; } rules[] = {
        { R_LITTLEKILLER, "diagonal|little killer" },
        { R_SANDWICH, "sandwich|between 1 and |between the 1 and |"
          "between&1&9|between&one&nine|"
          "between&lowest&highest" },
        { R_XSUM, "first x|x sum|xsum" },
        { R_SKYSCRAPER, "skyscraper|building|can be seen|are visible" },
        { R_NUMBEREDROOM, "numbered room|nth digit|nth cell|"
          "first&position&row" },
        { R_FRAME, "first three|first 3|first two|first 2|nearest three" },
        { R_ROWSUM, "sum of&row|outside&sum" },
    };

    for (i = 0; i < p->nshapes; i++) {
        const spad_shape *s = &p->shapes[i];
        int v = boxlike(s) ? plain_number(s->text) : -1;
        float cx = s->cx, cy = s->cy;
        if (v < 0 || cell_at(p, cx, cy) >= 0)
            continue;
        /* Only the nearest ring of cells */
        if (cx < -1.2F || cy < -1.2F || cx > p->w + 1.2F || cy > p->h + 1.2F)
            continue;
        o[no].shape = i;
        o[no].value = v;
        o[no].x = (int)floor(cx);
        o[no].y = (int)floor(cy);
        o[no].dx = o[no].dy = 0;
        /* A short arrow or line close by gives the direction */
        for (j = 0; j < p->nshapes; j++) {
            const spad_shape *q = &p->shapes[j];
            float ax, ay, bx, by, len;
            if ((q->kind != SPAD_ARROW && q->kind != SPAD_LINE) ||
                q->npts < 2)
                continue;
            ax = q->pts[0]; ay = q->pts[1];
            bx = q->pts[2*q->npts-2]; by = q->pts[2*q->npts-1];
            len = (float)(fabs(bx - ax) + fabs(by - ay));
            if (len > 1.6F || len < 0.05F || fabs(ax - cx) > 0.75F ||
                fabs(ay - cy) > 0.75F ||
                (float)(fabs(bx-cx) + fabs(by-cy)) <
                (float)(fabs(ax-cx) + fabs(ay-cy)))
                continue;
            if (fabs(bx - ax) > 0.04F && fabs(by - ay) > 0.04F) {
                o[no].dx = bx > ax ? 1 : -1;
                o[no].dy = by > ay ? 1 : -1;
                if (q->kind == SPAD_ARROW)
                    x->used[j] = true;
            }
        }
        no++;
    }

    for (r = 0; no && r < lenof(rules); r++) {
        int from = x->m->ncons, rule = rules[r].rule, k;
        bool ok = true;
        const char *clause = NULL;
        for (i = 0; i < x->nclauses && !clause; i++)
            if (has(x->clauses[i], rules[r].words))
                clause = x->clauses[i];
        if (!clause)
            continue;
        for (i = 0; i < no && ok; i++) {
            int cx = o[i].x, cy = o[i].y, dx, dy, n = 0, v = o[i].value;
            if (rule == R_LITTLEKILLER) {
                dx = o[i].dx;
                dy = o[i].dy;
                if (!dx) {
                    /* Only a corner needs no arrow */
                    dx = cx < 0 ? 1 : cx >= p->w ? -1 : 0;
                    dy = cy < 0 ? 1 : cy >= p->h ? -1 : 0;
                }
                if (!dx || !dy) {
                    ok = false;
                    break;
                }
                for (k = 0; k < p->w + p->h; k++) {
                    cx += dx;
                    cy += dy;
                    if (cx < 0 || cy < 0 || cx >= p->w || cy >= p->h) {
                        if (n)
                            break;
                        continue;
                    }
                    list[n++] = cy * p->w + cx;
                }
                if (n)
                    spad_add(x->m, SPC_SUM, n, list, v, rule);
                else
                    ok = false;
                continue;
            }
            /* The rest read along the row or column */
            dx = cx < 0 ? 1 : cx >= p->w ? -1 : 0;
            dy = cy < 0 ? 1 : cy >= p->h ? -1 : 0;
            if (!dx == !dy) {
                ok = false;
                break;
            }
            cx = dx > 0 ? 0 : dx < 0 ? p->w - 1 : cx;
            cy = dy > 0 ? 0 : dy < 0 ? p->h - 1 : cy;
            while (cx >= 0 && cy >= 0 && cx < p->w && cy < p->h) {
                list[n++] = cy * p->w + cx;
                cx += dx;
                cy += dy;
            }
            switch (rule) {
              case R_SANDWICH:
                spad_add(x->m, SPC_SANDWICH, n, list, v, rule);
                break;
              case R_XSUM:
                spad_add(x->m, SPC_XSUM, n, list, v, rule);
                break;
              case R_SKYSCRAPER:
                spad_add(x->m, SPC_SKYSCRAPER, n, list, v, rule);
                break;
              case R_NUMBEREDROOM: {
                static const int zero = 0;
                if (v > SPAD_MAXDIGIT)
                    ok = false;
                else
                    spad_set_seg(spad_add(x->m, SPC_INDEX, n, list, v, rule),
                                 1, &zero);
                break;
              }
              case R_FRAME: case R_ROWSUM:
                if (rule == R_FRAME)
                    n = min(n, has(clause, "three| 3 ") ? 3 : 2);
                spad_add(x->m, SPC_SUM, n, list, v, rule);
                break;
            }
        }
        if (!ok) {
            spad_truncate(x->m, from);
            continue;
        }
        if (settle(x, from, rule, true)) {
            for (i = 0; i < no; i++)
                x->used[o[i].shape] = true;
            break;
        }
    }
    sfree(o);
    sfree(list);
}

/* ---------------------------------------------------------------------- */

#ifdef SPAD_DEBUG
static void list_unused(const ctx *x)
{
    int i;
    for (i = 0; i < x->p->nshapes; i++) {
        const spad_shape *s = &x->p->shapes[i];
        spad_colour c = s->kind == SPAD_LINE || s->kind == SPAD_ARROW ?
            s->colour : s->fill;
        if (!x->used[i])
            printf("   unused %d at %.2f,%.2f size %.2f,%.2f #%02x%02x%02x%02x"
                   " '%s' n%d\n", s->kind, (s->x0+s->x1)/2, (s->y0+s->y1)/2,
                   s->w, s->h, c.r, c.g, c.b, c.a, s->text ? s->text : "",
                   s->npts);
    }
}
#endif

spad_analysis *spad_analyse(const spad_puzzle *p)
{
    ctx x;
    int n = p->w * p->h, i, lo, hi, size = 0, *count;
    spad_mask have = 0;

    memset(&x, 0, sizeof(x));
    x.p = p;
    x.a = snew(spad_analysis);
    memset(x.a, 0, sizeof(*x.a));
    split_text(&x);
    split_by_colour(&x);

    /* Which digits? As many as a region has cells, or a row. */
    count = snewn(p->nregions + 1, int);
    memset(count, 0, (p->nregions + 1) * sizeof(int));
    for (i = 0; i < n; i++)
        if (p->region[i] >= 0) {
            count[p->region[i]]++;
            size = max(size, count[p->region[i]]);
        }
    sfree(count);
    if (!size)
        size = max(p->w, p->h);
    size = min(size, SPAD_MAXDIGIT);
    lo = 1;
    hi = size;
    for (i = 0; i < n; i++) {
        int v = p->given[i];
        if (p->solution && p->solution[i] >= 0)
            v = p->solution[i];
        if (v >= 0)
            have |= BIT(v);
    }
    if ((have & 1) || has(x.all, " 0 8 | 0 to 8 | 0 through 8 | 0 5 ")) {
        lo = 0;
        hi = size - 1;
    }
    while (have >> (hi + 1))
        hi++;
    if (p->solution) {
        /* Digits outside the usual set, or not used at all */
        while (lo < hi && !((have >> lo) & 1) && hi - lo + 1 > size)
            lo++;
    }
    x.digits = hi - lo + 1;
    x.m = x.a->model = spad_model_new(n, lo, hi);
    if (p->solution) {
        x.solbuf = snewn(n, signed char);
        memcpy(x.solbuf, p->solution, n);
        x.sol = x.solbuf;
        for (i = 0; i < n; i++)
            if (p->solution[i] < 0 && p->region[i] < 0 && p->given[i] < 0)
                x.m->domain[i] = 0;    /* a hole in the grid */
    }
    x.used = snewn(p->nshapes + 1, bool);
    memset(x.used, 0, (p->nshapes + 1) * sizeof(bool));

    add_units(&x);
    add_globals(&x);
    add_cages(&x);
    add_marks(&x);
    add_chevrons(&x);
    add_quads(&x);
    add_corners(&x);
    add_corner_parity(&x);
    add_arrows(&x);
    add_outside(&x);
    add_lines(&x);
    add_late_marks(&x);
    add_cellmarks(&x);

#ifdef SPAD_DEBUG
    list_unused(&x);
#endif
    /* Bulbs, circles and so on under known lines aren't left over */
    for (i = 0; i < p->nshapes; i++) {
        const spad_shape *s = &p->shapes[i];
        if (!x.used[i] && (s->kind == SPAD_ARROW ||
                           (s->kind == SPAD_CAGE && s->text)))
            x.a->leftover++;
    }
    for (i = 0; i < x.npaths; i++) {
        if (!x.used[x.paths[i].shape])
            x.a->leftover++;
        sfree(x.paths[i].cells);
    }
    sfree(x.paths);
    sfree(x.used);
    for (i = 0; i < x.nclauses; i++)
        sfree(x.clauses[i]);
    sfree(x.clauses);
    sfree(x.all);
    sfree(x.solbuf);
    return x.a;
}

void spad_analysis_free(spad_analysis *a)
{
    if (!a)
        return;
    spad_model_free(a->model);
    sfree(a->rules);
    sfree(a);
}

int spad_verify(const spad_puzzle *p, const spad_analysis *a, long maxwork)
{
    int n = a->model->ncells, i, r;
    signed char *g = snewn(n, signed char);
    for (i = 0; i < n; i++)
        g[i] = i < p->w * p->h ? p->given[i] : -1;
    r = spad_solve(a->model, g, maxwork, NULL);
    if (r == SPAD_SOLVE_UNIQUE && p->solution)
        for (i = 0; i < p->w * p->h; i++)
            if (p->solution[i] >= 0 && g[i] >= 0 && p->solution[i] != g[i])
                r = SPAD_SOLVE_NONE;
    sfree(g);
    return r;
}

/*
 * sudokupad.c: play puzzles made for SudokuPad (https://sudokupad.app/).
 *
 * The game description is SudokuPad's own puzzle data: the "scl..."
 * text that follows the site's name in a long link, or that the site
 * returns for a short one. So any such puzzle can be pasted in as a game
 * ID. The data says what to draw, has the rules as text for a person to
 * read, and usually includes the solution.
 *
 * 'New game' makes Sudoku variants in the same format.
 *
 * The rest is in sudokupad-data.c (decoding), sudokupad-rules.c (working
 * out the rules) and sudokupad-solve.c (solving and checking).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <ctype.h>
#include <limits.h>
#ifdef NO_TGMATH_H
#  include <math.h>
#else
#  include <tgmath.h>
#endif

#include "puzzles.h"
#include "sudokupad-internal.h"

/*
 * Colours. Puzzles may use any colour they like, but a back end has a
 * fixed palette, so provide a cube of colours and a scale of greys.
 */
#define CUBE 8
#define GREYS 33
enum {
    COL_BACKGROUND,                    /* only for outside our window */
    COL_PAPER,
    COL_GRID,
    COL_GIVEN,
    COL_DIGIT,
    COL_DIGIT_ON_DARK,
    COL_GIVEN_ON_DARK,
    COL_MARK,
    COL_WRONG,
    COL_SELECT,
    COL_FOG,
    COL_FLASH,
    COL_PANEL,
    COL_PANELTEXT,
    COL_PANELNOTE,
    COL_CELL0,
    COL_CELLEND = COL_CELL0 + 10,
    COL_GREY0 = COL_CELLEND,
    COL_CUBE0 = COL_GREY0 + GREYS,
    NCOLOURS = COL_CUBE0 + CUBE * CUBE * CUBE
};

/* Variants that 'New game' can make. The letters are used in params. */
#define VARIANTS(X)                                     \
    X(DIAGONAL, 'd', "Diagonals", "Diagonal")           \
    X(KNIGHT, 'n', "Anti-knight", "Anti-Knight")        \
    X(THERMO, 't', "Thermometers", "Thermo")            \
    X(RENBAN, 'r', "Renban lines", "Renban")            \
    X(WHISPER, 'w', "German whispers", "Whispers")      \
    X(BETWEEN, 'b', "Between lines", "Between Line")    \
    X(ARROW, 'a', "Arrows", "Arrow")                    \
    X(KILLER, 'k', "Killer cages", "Killer")            \
    X(KROPKI, 'o', "Kropki dots", "Kropki")             \
    X(XV, 'x', "XV pairs", "XV")
#define ENUM(id, letter, name, brief) V_##id,
#define LETTER(id, letter, name, brief) letter,
#define NAME(id, letter, name, brief) name,
#define BRIEF(id, letter, name, brief) brief,
enum { VARIANTS(ENUM) NVARIANTS };
static const char variant_letters[] = { VARIANTS(LETTER) '\0' };
static const char *const variant_names[] = { VARIANTS(NAME) };
static const char *const variant_brief[] = { VARIANTS(BRIEF) };

/* Author name that marks a puzzle as one of ours */
#define GENERATED "Generated"

struct game_params {
    int w, h;
    int ml, mt, mr, mb;                /* cells of margin around the grid */
    int variants;                      /* bit per V_* */
    bool custom;                       /* came from the Custom dialog */
    /*
     * A game ID that is nothing but puzzle data arrives here. The rest is
     * then filled in from it, and it is what new_game_desc() returns.
     */
    char *payload;
};

enum { MODE_DIGIT, MODE_CORNER, MODE_CENTRE, MODE_COLOUR, NMODES };

typedef struct shared {
    int refcount;
    spad_puzzle *p;
    spad_analysis *a;
    signed char *answer;               /* NULL if we don't know it */
    bool *dark;                        /* per cell: has a dark background */
    int ml, mt, mr, mb;                /* margins in the window */

    /* The rules, wrapped to the width of the window */
    int nlines, linesize, perpage, npages;
    char **lines;
} shared;

struct game_state {
    shared *sh;
    int n;                             /* cells */
    signed char *grid;                 /* -1 for empty */
    unsigned short *corner, *centre, *colour;   /* bit per digit */
    bool *lit;                         /* not under fog */
    bool *bad;                         /* breaks a rule that we know */
    bool completed, cheated;
};

enum { MSG_NONE, MSG_GOOD, MSG_WRONG };

struct game_ui {
    int w, h;
    bool *sel;
    int cx, cy;
    bool cursor;                       /* cx,cy were moved by keyboard */
    int mode;
    bool dragging;
    int page;                          /* of the rules, or -1 */
    int msg;

    /* Preferences */
    bool show_conflicts, show_wrong;
};

/* What one square of the window shows */
typedef struct tile {
    signed char digit;
    unsigned short corner, centre, colour;
    unsigned flags;
} tile;

#define TF_LIT      0x0001U
#define TF_BAD      0x0002U
#define TF_FLASH    0x0004U
#define TF_DRAWN    0x0008U
#define TF_SEL      0x0010U
#define TF_SELSHIFT 8                  /* then a bit for each neighbour */

struct game_drawstate {
    int tilesize;
    int cols, rows;
    int page;                          /* what's on screen: -1 is the grid */
    tile *tiles;
};

#define MAXSEED 40

/* ----------------------------------------------------------------------
 * Parameters.
 */

static game_params *default_params(void)
{
    game_params *ret = snew(game_params);
    memset(ret, 0, sizeof(*ret));
    ret->w = ret->h = 9;
    return ret;
}

static void free_params(game_params *params)
{
    sfree(params->payload);
    sfree(params);
}

static game_params *dup_params(const game_params *params)
{
    game_params *ret = snew(game_params);
    *ret = *params;
    if (ret->payload)
        ret->payload = dupstr(ret->payload);
    return ret;
}

static void decode_params(game_params *ret, char const *string)
{
    const char *p = string;

    sfree(ret->payload);
    ret->payload = NULL;
    ret->ml = ret->mt = ret->mr = ret->mb = 0;
    ret->variants = 0;
    ret->custom = false;

    if (spad_is_payload(string)) {
        const char *error;
        spad_puzzle *sp = spad_decode(string, &error);
        ret->payload = dupstr(string);
        if (sp) {
            ret->w = sp->w;
            ret->h = sp->h;
            ret->ml = sp->ml;
            ret->mt = sp->mt;
            ret->mr = sp->mr;
            ret->mb = sp->mb;
            spad_free(sp);
        }
        return;
    }

    ret->w = ret->h = atoi(p);
    while (isdigit((unsigned char)*p)) p++;
    if (*p == 'x') {
        ret->h = atoi(++p);
        while (isdigit((unsigned char)*p)) p++;
    }
    while (*p) {
        char c = *p++;
        const char *v;
        if (c == 'v') {
            while (*p && (v = strchr(variant_letters, *p)) != NULL) {
                ret->variants |= 1 << (v - variant_letters);
                p++;
            }
        } else if (c == 'l' || c == 't' || c == 'r' || c == 'b') {
            int m = atoi(p);
            while (isdigit((unsigned char)*p)) p++;
            *(c == 'l' ? &ret->ml : c == 't' ? &ret->mt :
              c == 'r' ? &ret->mr : &ret->mb) = m;
        }
    }
}

static char *encode_params(const game_params *params, bool full)
{
    char buf[256], *p = buf;
    int i;
    p += sprintf(p, "%dx%d", params->w, params->h);
    if (params->ml) p += sprintf(p, "l%d", params->ml);
    if (params->mt) p += sprintf(p, "t%d", params->mt);
    if (params->mr) p += sprintf(p, "r%d", params->mr);
    if (params->mb) p += sprintf(p, "b%d", params->mb);
    if (full && params->variants) {
        *p++ = 'v';
        for (i = 0; i < NVARIANTS; i++)
            if (params->variants & (1 << i))
                *p++ = variant_letters[i];
    }
    *p = '\0';
    return dupstr(buf);
}

static struct preset_menu *game_preset_menu(void)
{
    static const struct { int size, variants; } presets[] = {
        { 4, 0 }, { 6, 0 }, { 6, 1 << V_THERMO }, { 9, 0 },
        { 9, 1 << V_THERMO }, { 9, 1 << V_RENBAN }, { 9, 1 << V_WHISPER },
        { 9, 1 << V_KILLER }, { 9, 1 << V_ARROW }, { 9, 1 << V_BETWEEN },
        { 9, 1 << V_KROPKI }, { 9, 1 << V_XV }, { 9, 1 << V_DIAGONAL },
        { 9, 1 << V_KNIGHT },
        { 9, 1 << V_THERMO | 1 << V_RENBAN | 1 << V_WHISPER },
        { 9, 1 << V_KILLER | 1 << V_ARROW | 1 << V_KROPKI },
    };
    struct preset_menu *menu = preset_menu_new();
    int i, j;

    for (i = 0; i < lenof(presets); i++) {
        game_params *params = default_params();
        char name[200];
        params->w = params->h = presets[i].size;
        params->variants = presets[i].variants;
        sprintf(name, "%dx%d", params->w, params->h);
        for (j = 0; j < NVARIANTS; j++)
            if (params->variants & (1 << j)) {
                strcat(name, params->variants & ((1 << j) - 1) ? ", " : " ");
                strcat(name, variant_brief[j]);
            }
        if (!params->variants)
            strcat(name, " Classic");
        preset_menu_add_preset(menu, dupstr(name), params);
    }
    return menu;
}

static config_item *game_configure(const game_params *params)
{
    config_item *ret = snewn(NVARIANTS + 2, config_item);
    char buf[80];
    int i;

    ret[0].name = "Size (4, 6, 8 or 9)";
    ret[0].type = C_STRING;
    sprintf(buf, "%d", params->w);
    ret[0].u.string.sval = dupstr(buf);
    for (i = 0; i < NVARIANTS; i++) {
        ret[i+1].name = variant_names[i];
        ret[i+1].type = C_BOOLEAN;
        ret[i+1].u.boolean.bval = (params->variants >> i) & 1;
    }
    ret[NVARIANTS + 1].name = NULL;
    ret[NVARIANTS + 1].type = C_END;
    return ret;
}

static game_params *custom_params(const config_item *cfg)
{
    game_params *ret = default_params();
    int i;
    ret->w = ret->h = atoi(cfg[0].u.string.sval);
    ret->custom = true;
    for (i = 0; i < NVARIANTS; i++)
        if (cfg[i+1].u.boolean.bval)
            ret->variants |= 1 << i;
    return ret;
}

/* Sizes that new_game_desc() can make puzzles for */
static bool can_make_size(const game_params *params)
{
    return params->w == params->h && (params->w == 4 || params->w == 6 ||
                                      params->w == 8 || params->w == 9);
}

static const char *validate_params(const game_params *params, bool full)
{
    if (params->payload) {
        const char *error = NULL;
        spad_puzzle *sp = spad_decode(params->payload, &error);
        if (!sp)
            return error;
        spad_free(sp);
        return NULL;
    }
    if (params->w < 1 || params->h < 1 ||
        params->w > SPAD_MAXSIZE || params->h > SPAD_MAXSIZE)
        return "Size is out of range";
    if (params->ml < 0 || params->mt < 0 || params->mr < 0 ||
        params->mb < 0 || params->ml > SPAD_MAXMARGIN ||
        params->mt > SPAD_MAXMARGIN || params->mr > SPAD_MAXMARGIN ||
        params->mb > SPAD_MAXMARGIN)
        return "Margin is out of range";
    if (full) {
        /*
         * Saved games of imported puzzles have parameters like any other,
         * so other sizes can't be refused in general.
         */
        if (params->custom && !can_make_size(params))
            return "New puzzles must be of size 4, 6, 8 or 9";
        if (params->w != 9 && (params->variants & (1 << V_WHISPER)))
            return "German whispers need size 9";
        if (params->w < 8 && (params->variants & (1 << V_KNIGHT)))
            return "Anti-knight needs size 8 or 9";
        if (params->w < 6 && params->variants)
            return "Extra rules need size 6 or more";
        if (params->w < 9 && (params->variants & (1 << V_KNIGHT)) &&
            (params->variants & (1 << V_DIAGONAL)))
            return "Anti-knight with diagonals needs size 9";
    }
    return NULL;
}

/* ----------------------------------------------------------------------
 * Making puzzles.
 */

typedef struct strbuf {
    char *s;
    size_t len, size;
} strbuf;

static void put(strbuf *b, const char *s)
{
    size_t n = strlen(s);
    if (b->len + n + 1 > b->size) {
        b->size = (b->len + n + 1) * 3 / 2 + 256;
        b->s = sresize(b->s, b->size, char);
    }
    memcpy(b->s + b->len, s, n + 1);
    b->len += n;
}

/* An item in a JSON list: a comma unless it is the first */
static void item(strbuf *b)
{
    if (b->len && b->s[b->len-1] != '[')
        put(b, ",");
}

/* [row,column] of the middle of a cell */
static void put_centre(strbuf *b, int w, int cell)
{
    char buf[80];
    sprintf(buf, "[%d.5,%d.5]", cell / w, cell % w);
    put(b, buf);
}

static void put_line(strbuf *b, int w, const int *cells, int n,
                     const char *colour, int thickness, bool arrow)
{
    char buf[80];
    int i;
    item(b);
    put(b, "{\"wayPoints\":[");
    for (i = 0; i < n; i++) {
        item(b);
        put_centre(b, w, cells[i]);
    }
    sprintf(buf, "],\"color\":\"%s\",\"thickness\":%d%s}", colour, thickness,
            arrow ? ",\"headLength\":0.3" : "");
    put(b, buf);
}

static void put_circle(strbuf *b, int w, int cell, const char *fill,
                       const char *border, float size)
{
    char buf[200];
    item(b);
    put(b, "{\"center\":");
    put_centre(b, w, cell);
    sprintf(buf, ",\"width\":%.2f,\"height\":%.2f,\"rounded\":true,"
            "\"backgroundColor\":\"%s\"%s%s%s}", size, size, fill,
            border ? ",\"borderColor\":\"" : "", border ? border : "",
            border ? "\"" : "");
    put(b, buf);
}

/* A dot or letter on the edge between two neighbours */
static void put_mark(strbuf *b, int w, int c, int d, const char *fill,
                     const char *border, const char *text)
{
    char buf[300];
    item(b);
    if (d == c + 1)
        sprintf(buf, "{\"center\":[%d.5,%d]", c / w, d % w);
    else
        sprintf(buf, "{\"center\":[%d,%d.5]", d / w, c % w);
    put(b, buf);
    if (text)
        sprintf(buf, ",\"width\":0.3,\"height\":0.3,\"backgroundColor\":"
                "\"%s\",\"text\":\"%s\",\"fontSize\":18}", fill, text);
    else
        sprintf(buf, ",\"width\":0.3,\"height\":0.3,\"rounded\":true,"
                "\"backgroundColor\":\"%s\",\"borderColor\":\"%s\"}",
                fill, border);
    put(b, buf);
}

/* Which corner of the grid a diagonal step goes over, or -1 if it isn't */
static int corner_crossed(int w, int a, int b)
{
    if (a % w == b % w || a / w == b / w)
        return -1;
    return max(a / w, b / w) * (w + 1) + max(a % w, b % w);
}

/*
 * Find a line for a variant by walking at random from cell to cell, only
 * going where the digits fit. Returns its length, or 0. With V_ARROW the
 * first cell is the circle. Lines don't cross at the corners in crossed[].
 */
static int random_walk(int w, const signed char *sol, const bool *used,
                       const bool *crossed, int variant, int maxlen,
                       random_state *rs, int *line)
{
    int n = 1, best = 0, i, j;
    bool *on = snewn(w * w, bool);
    bool *over = snewn((w + 1) * (w + 1), bool);

    memcpy(on, used, w * w * sizeof(bool));
    line[0] = random_upto(rs, w * w);
    memcpy(over, crossed, (w + 1) * (w + 1) * sizeof(bool));
    if (on[line[0]]) {
        sfree(on);
        sfree(over);
        return 0;
    }
    on[line[0]] = true;
    while (n < maxlen) {
        int at = line[n-1], cand[8], nc = 0, dx, dy;
        int lo = 100, hi = -1, sum = 0;
        for (i = 0; i < n; i++) {
            lo = min(lo, sol[line[i]]);
            hi = max(hi, sol[line[i]]);
            sum += i ? sol[line[i]] : 0;
        }
        for (dy = -1; dy <= 1; dy++)
            for (dx = -1; dx <= 1; dx++) {
                int x = at % w + dx, y = at / w + dy, c = y * w + x, v;
                bool ok = true;
                if (x < 0 || y < 0 || x >= w || y >= w || on[c])
                    continue;
                if (dx && dy && over[corner_crossed(w, at, c)])
                    continue;
                v = sol[c];
                switch (variant) {
                  case V_THERMO:
                    ok = v > sol[at];
                    break;
                  case V_WHISPER:
                    ok = abs(v - sol[at]) >= 5;
                    break;
                  case V_ARROW:
                    ok = sum + v <= sol[line[0]];
                    break;
                  case V_RENBAN:
                    for (j = 0; j < n; j++)
                        if (sol[line[j]] == v)
                            ok = false;
                    ok = ok && max(hi, v) - min(lo, v) < maxlen;
                    break;
                }
                if (ok)
                    cand[nc++] = c;
            }
        if (!nc)
            break;
        line[n] = cand[random_upto(rs, nc)];
        on[line[n]] = true;
        i = corner_crossed(w, at, line[n]);
        if (i >= 0)
            over[i] = true;
        lo = min(lo, sol[line[n]]);
        hi = max(hi, sol[line[n]]);
        sum += sol[line[n]];
        n++;
        switch (variant) {
          case V_ARROW:
            if (sum == sol[line[0]] && n > 2)
                best = n;
            break;
          case V_RENBAN:
            if (hi - lo == n - 1 && n > 2)
                best = n;
            break;
          case V_BETWEEN: {
            int a = min(sol[line[0]], sol[line[n-1]]);
            int z = max(sol[line[0]], sol[line[n-1]]);
            for (i = 1; i < n - 1; i++)
                if (sol[line[i]] <= a || sol[line[i]] >= z)
                    break;
            if (i == n - 1 && n > 2)
                best = n;
            break;
          }
          default:
            if (n > 2)
                best = n;
            break;
        }
        if (variant == V_ARROW && best == n)
            break;
    }
    sfree(on);
    sfree(over);
    return best;
}

static void box_size(int w, int *bw, int *bh)
{
    *bw = w == 4 ? 2 : w == 8 ? 4 : 3;
    *bh = w / *bw;
}

/* A filled grid that obeys the rules that don't depend on clues */
static signed char *random_solution(int w, int variants, random_state *rs)
{
    int bw, bh, i, j, *cells = snewn(w, int), n = w * w;
    signed char *grid = snewn(n, signed char);
    spad_model *m = spad_model_new(n, 1, w);

    box_size(w, &bw, &bh);
    for (i = 0; i < w; i++) {
        for (j = 0; j < w; j++)
            cells[j] = i * w + j;
        spad_add(m, SPC_ALLDIFF, w, cells, 1, 0);
        for (j = 0; j < w; j++)
            cells[j] = j * w + i;
        spad_add(m, SPC_ALLDIFF, w, cells, 1, 0);
        for (j = 0; j < w; j++)
            cells[j] = (i / bh * bh + j / bw) * w + i % bh * bw + j % bw;
        spad_add(m, SPC_ALLDIFF, w, cells, 1, 0);
    }
    if (variants & (1 << V_DIAGONAL))
        for (i = 0; i < 2; i++) {
            for (j = 0; j < w; j++)
                cells[j] = j * w + (i ? w - 1 - j : j);
            spad_add(m, SPC_ALLDIFF, w, cells, 1, 0);
        }
    if (variants & (1 << V_KNIGHT))
        for (i = 0; i < n; i++)
            for (j = 0; j < 4; j++) {
                static const int step[4][2] = { {1,2}, {2,1}, {-1,2}, {-2,1} };
                int x = i % w + step[j][0], y = i / w + step[j][1], pair[2];
                if (x < 0 || x >= w || y >= w)
                    continue;
                pair[0] = i;
                pair[1] = y * w + x;
                spad_add(m, SPC_ALLDIFF, 2, pair, 0, 0);
            }
    do {
        for (i = 0; i < n; i++)
            grid[i] = -1;
    } while (spad_solve(m, grid, 200000, rs) != SPAD_SOLVE_UNIQUE);
    spad_model_free(m);
    sfree(cells);
    return grid;
}

static const char *const variant_rules[] = {
    "Digits along each marked diagonal do not repeat.",
    "Cells a knight's move apart (in chess) cannot contain the same digit.",
    "Thermometers: digits along a thermometer increase from the bulb end.",
    "Renban: each purple line contains a set of consecutive digits, without "
    "repeats, in any order.",
    "German whispers: adjacent digits along a green line differ by at least "
    "5.",
    "Between lines: digits along a grey line are strictly between the digits "
    "in the circles at its ends.",
    "Arrows: digits along an arrow sum to the digit in its circle.",
    "Killer cages: digits in a cage do not repeat and sum to the number in "
    "its corner.",
    "Kropki: digits separated by a white dot are consecutive; digits "
    "separated by a black dot are in a 1:2 ratio. Not all dots are given.",
    "Digits separated by an X sum to 10; digits separated by a V sum to 5. "
    "Not all Xs and Vs are given."
};

/*
 * Write a puzzle as SudokuPad data. 'clues' are the JSON lists of things
 * drawn, and given[i] says whether cell i is shown.
 */
enum { L_UNDER, L_LINES, L_ARROWS, L_CAGES, L_OVER, NLISTS };
static char *write_puzzle(int w, int variants, const signed char *sol,
                          const bool *given, const strbuf *clues)
{
    static const char *const names[NLISTS] = {
        "underlays", "lines", "arrows", "cages", "overlays"
    };
    strbuf b = { NULL, 0, 0 };
    int bw, bh, i, j;
    char buf[80], *ret;

    box_size(w, &bw, &bh);
    put(&b, "{\"cellSize\":64,\"metadata\":{\"title\":\"");
    for (i = 0; i < NVARIANTS; i++)
        if (variants & (1 << i)) {
            put(&b, variant_brief[i]);
            put(&b, " ");
        }
    put(&b, "Sudoku\",\"author\":\"" GENERATED "\",\"rules\":\"");
    sprintf(buf, "Normal %dx%d sudoku rules apply.", w, w);
    put(&b, buf);
    for (i = 0; i < NVARIANTS; i++)
        if (variants & (1 << i)) {
            put(&b, "\\n");
            put(&b, variant_rules[i]);
        }
    put(&b, "\",\"solution\":\"");
    for (i = 0; i < w * w; i++) {
        sprintf(buf, "%d", sol[i]);
        put(&b, buf);
    }
    put(&b, "\"},\"cells\":[");
    for (i = 0; i < w; i++) {
        item(&b);
        put(&b, "[");
        for (j = 0; j < w; j++) {
            item(&b);
            put(&b, "{");
            if (given[i * w + j]) {
                sprintf(buf, "\"value\":%d", sol[i * w + j]);
                put(&b, buf);
            }
            put(&b, "}");
        }
        put(&b, "]");
    }
    put(&b, "],\"regions\":[");
    for (i = 0; i < w; i++) {
        item(&b);
        put(&b, "[");
        for (j = 0; j < w; j++) {
            item(&b);
            sprintf(buf, "[%d,%d]", i / bh * bh + j / bw,
                    i % bh * bw + j % bw);
            put(&b, buf);
        }
        put(&b, "]");
    }
    put(&b, "]");
    for (i = 0; i < NLISTS; i++) {
        sprintf(buf, ",\"%s\":[", names[i]);
        put(&b, buf);
        if (clues[i].s)
            put(&b, clues[i].s);
        put(&b, "]");
    }
    put(&b, "}");
    ret = spad_encode(b.s);
    sfree(b.s);
    return ret;
}

static void add_clues(int w, int variants, const signed char *sol,
                      strbuf *clues, random_state *rs)
{
    static const int linetypes[] = {
        V_THERMO, V_ARROW, V_BETWEEN, V_WHISPER, V_RENBAN
    };
    const int n = w * w;
    bool *used = snewn(n, bool);
    bool *crossed = snewn((w + 1) * (w + 1), bool);
    int *line = snewn(n, int), i, j, k, tries, ntypes = 0;
    char buf[80];

    memset(used, 0, n * sizeof(bool));
    memset(crossed, 0, (w + 1) * (w + 1) * sizeof(bool));
    for (i = 0; i < lenof(linetypes); i++)
        ntypes += (variants >> linetypes[i]) & 1;

    for (tries = 0; ntypes && tries < 400; tries++) {
        /* Take the kinds in turn; long lines first */
        int type, len, maxlen = tries < 200 ? min(w, 7) : 4;
        for (i = 0, k = tries % ntypes; i < lenof(linetypes); i++)
            if (((variants >> linetypes[i]) & 1) && !k--)
                break;
        type = linetypes[i];
        len = random_walk(w, sol, used, crossed, type, maxlen, rs, line);
        if (!len || (tries < 200 && len < min(w / 2, 4) &&
                     type != V_ARROW))
            continue;
        /* Leave some room for things to be seen */
        for (i = k = 0; i < n; i++)
            k += used[i];
        if (k + len > n * 6 / 10)
            continue;
        for (i = 0; i < len; i++)
            used[line[i]] = true;
        for (i = 1; i < len; i++)
            if ((k = corner_crossed(w, line[i-1], line[i])) >= 0)
                crossed[k] = true;
        switch (type) {
          case V_THERMO:
            put_circle(&clues[L_UNDER], w, line[0], "#CFCFCF", NULL, 0.8F);
            put_line(&clues[L_LINES], w, line, len, "#CFCFCF", 21, false);
            break;
          case V_ARROW:
            put_circle(&clues[L_UNDER], w, line[0], "#FFFFFF", "#A0A0A0",
                       0.8F);
            put_line(&clues[L_ARROWS], w, line, len, "#A0A0A0", 4, true);
            break;
          case V_BETWEEN:
            put_circle(&clues[L_OVER], w, line[0], "#FFFFFF", "#B0B0B0",
                       0.8F);
            put_circle(&clues[L_OVER], w, line[len-1], "#FFFFFF", "#B0B0B0",
                       0.8F);
            put_line(&clues[L_LINES], w, line, len, "#B0B0B0", 6, false);
            break;
          case V_WHISPER:
            put_line(&clues[L_LINES], w, line, len, "#67F067", 11, false);
            break;
          case V_RENBAN:
            put_line(&clues[L_LINES], w, line, len, "#F067F0", 11, false);
            break;
        }
    }

    if (variants & (1 << V_DIAGONAL))
        for (i = 0; i < 2; i++) {
            item(&clues[L_LINES]);
            sprintf(buf, "{\"wayPoints\":[[0,%d],[%d,%d]],", i ? w : 0, w,
                    i ? 0 : w);
            put(&clues[L_LINES], buf);
            put(&clues[L_LINES], "\"color\":\"#34BBE6\",\"thickness\":2}");
        }

    if (variants & (1 << V_KILLER)) {
        int *order = snewn(n, int);
        memset(used, 0, n * sizeof(bool));
        for (i = 0; i < n; i++)
            order[i] = i;
        shuffle(order, n, sizeof(int), rs);
        for (k = 0; k < n; k++) {
            int size = 2 + random_upto(rs, 3), nc = 1, sum;
            if (used[order[k]])
                continue;
            line[0] = order[k];
            used[line[0]] = true;
            sum = sol[line[0]];
            while (nc < size) {
                int cand[80], ncand = 0;
                for (i = 0; i < nc; i++)
                    for (j = 0; j < 4; j++) {
                        int x = line[i] % w + (j == 0) - (j == 1);
                        int y = line[i] / w + (j == 2) - (j == 3), q;
                        if (x < 0 || y < 0 || x >= w || y >= w ||
                            used[y * w + x])
                            continue;
                        for (q = 0; q < nc &&
                             sol[line[q]] != sol[y * w + x]; q++);
                        if (q == nc)
                            cand[ncand++] = y * w + x;
                    }
                if (!ncand)
                    break;
                line[nc] = cand[random_upto(rs, ncand)];
                used[line[nc]] = true;
                sum += sol[line[nc++]];
            }
            if (nc < 2)
                continue;
            item(&clues[L_CAGES]);
            put(&clues[L_CAGES], "{\"cells\":[");
            for (i = 0; i < nc; i++) {
                item(&clues[L_CAGES]);
                sprintf(buf, "[%d,%d]", line[i] / w, line[i] % w);
                put(&clues[L_CAGES], buf);
            }
            sprintf(buf, "],\"value\":\"%d\"}", sum);
            put(&clues[L_CAGES], buf);
        }
        sfree(order);
    }

    if (variants & (1 << V_KROPKI | 1 << V_XV))
        for (i = 0; i < 2 * n; i++) {
            int c = i / 2, d = i & 1 ? c + w : c + 1, a, b;
            if (i & 1 ? d >= n : d % w == 0)
                continue;
            a = sol[c];
            b = sol[d];
            if ((variants & (1 << V_XV)) && (a + b == 5 || a + b == 10)) {
                put_mark(&clues[L_OVER], w, c, d, "#FFFFFF", NULL,
                         a + b == 5 ? "V" : "X");
            } else if ((variants & (1 << V_KROPKI)) && random_upto(rs, 2)) {
                if (a == 2 * b || b == 2 * a)
                    put_mark(&clues[L_OVER], w, c, d, "#000000", "#000000",
                             NULL);
                else if (abs(a - b) == 1)
                    put_mark(&clues[L_OVER], w, c, d, "#FFFFFF", "#000000",
                             NULL);
            }
        }
    sfree(used);
    sfree(crossed);
    sfree(line);
}

/*
 * "New game" after importing a puzzle of an unusual size: there's nothing
 * we can make, so say so.
 */
static char *blank_puzzle(const game_params *params)
{
    strbuf b = { NULL, 0, 0 };
    char *ret;
    int x, y;
    put(&b, "{\"cellSize\":64,\"metadata\":{\"title\":\"Empty grid\","
        "\"rules\":\"New puzzles can only be made in some sizes. Choose one "
        "from the list of types.\"},\"cells\":[");
    for (y = 0; y < params->h; y++) {
        item(&b);
        put(&b, "[");
        for (x = 0; x < params->w; x++) {
            item(&b);
            put(&b, "{}");
        }
        put(&b, "]");
    }
    put(&b, "],\"regions\":[]}");
    ret = spad_encode(b.s);
    sfree(b.s);
    return ret;
}

static char *new_game_desc(const game_params *params, random_state *rs,
                           char **aux, bool interactive)
{
    const int w = params->w, n = w * w;
    signed char *sol, *grid;
    strbuf clues[NLISTS];
    bool *given;
    int *order, i, j;
    char *ret;
    const char *error;
    spad_puzzle *p;
    spad_analysis *a;

    if (params->payload)
        return dupstr(params->payload);
    if (!can_make_size(params))
        return blank_puzzle(params);

    sol = random_solution(w, params->variants, rs);
    memset(clues, 0, sizeof(clues));
    add_clues(w, params->variants, sol, clues, rs);

    /*
     * Read the puzzle back with no digits given, to get the constraints
     * that a player's copy will have. Then take away one digit after
     * another as long as it can be solved without any guessing.
     */
    given = snewn(n, bool);
    memset(given, 0, n * sizeof(bool));
    ret = write_puzzle(w, params->variants, sol, given, clues);
    p = spad_decode(ret, &error);
    assert(p);
    a = spad_analyse(p);
    sfree(ret);

    order = snewn(n, int);
    for (i = 0; i < n; i++) {
        order[i] = i;
        given[i] = true;
    }
    shuffle(order, n, sizeof(int), rs);
    grid = snewn(a->model->ncells, signed char);
    for (i = 0; i < n; i++) {
        given[order[i]] = false;
        for (j = 0; j < a->model->ncells; j++)
            grid[j] = j < n && given[j] ? sol[j] : -1;
        if (spad_solve(a->model, grid, 0, NULL) != SPAD_SOLVE_UNIQUE)
            given[order[i]] = true;
    }

    ret = write_puzzle(w, params->variants, sol, given, clues);
    for (i = 0; i < NLISTS; i++)
        sfree(clues[i].s);
    spad_analysis_free(a);
    spad_free(p);
    sfree(sol);
    sfree(grid);
    sfree(given);
    sfree(order);
    return ret;
}

static const char *validate_desc(const game_params *params, const char *desc)
{
    const char *error = NULL;
    spad_puzzle *p;

    if (!spad_is_payload(desc))
        return "Not SudokuPad puzzle data";
    p = spad_decode(desc, &error);
    if (!p)
        return error;
    if (p->w != params->w || p->h != params->h)
        error = "Puzzle is not of the expected size";
    else if (p->ml > params->ml || p->mt > params->mt ||
             p->mr > params->mr || p->mb > params->mb)
        error = "Puzzle has wider margins than expected";
    spad_free(p);
    return error;
}

/* ----------------------------------------------------------------------
 * Text. There is no way for a back end to measure text, so assume that
 * the front end's font is about as wide as Helvetica.
 */

static float char_width(unsigned char c)
{
    static const unsigned char widths[] = {   /* in 1/100 em, from ' ' */
        28,28,36,56,56,89,67,19,33,33,39,58,28,33,28,28,
        56,56,56,56,56,56,56,56,56,56,28,28,58,58,58,56,
        102,67,67,72,72,67,61,78,72,28,50,67,56,83,72,78,
        67,78,72,67,61,72,67,94,67,67,61,28,28,28,47,56,
        33,56,56,50,56,56,28,56,56,22,22,50,22,83,56,56,
        56,56,33,50,28,56,50,72,50,50,50,33,26,33,58
    };
    if (c >= ' ' && c < ' ' + lenof(widths))
        return widths[c - ' '] / 100.0F;
    /* Count the first byte of anything else, and not the rest */
    return c >= 0xC0 ? 0.65F : 0.0F;
}

static float text_width(const char *s)
{
    float w = 0;
    while (*s)
        w += char_width((unsigned char)*s++);
    return w;
}

/* Replace anything that isn't ASCII by the nearest thing that is. */
static char *asciify(const char *s)
{
    static const struct { const char *from, *to; } map[] = {
        { "\xE2\x80\x98", "'" }, { "\xE2\x80\x99", "'" },
        { "\xE2\x80\x9C", "\"" }, { "\xE2\x80\x9D", "\"" },
        { "\xE2\x80\x93", "-" }, { "\xE2\x80\x94", "-" },
        { "\xE2\x80\xA6", "..." }, { "\xE2\x80\xA2", "*" },
        { "\xE2\x89\xA4", "<=" }, { "\xE2\x89\xA5", ">=" },
        { "\xC3\x97", "x" }, { "\xC3\xB7", "/" }, { "\xC2\xA0", " " },
        { "\xE2\x86\x92", ">" }, { "\xE2\x86\x90", "<" },
        { "\xE2\x86\x91", "^" }, { "\xE2\x86\x93", "v" },
        { "\xC3\xA4", "a" }, { "\xC3\xB6", "o" }, { "\xC3\xBC", "u" },
        { "\xC3\xA9", "e" }, { "\xC3\xA8", "e" }, { "\xC3\x9F", "ss" },
    };
    char *ret = snewn(3 * strlen(s) + 1, char), *p = ret;
    int i;
    while (*s) {
        if (!(*s & 0x80)) {
            *p++ = *s++;
            continue;
        }
        for (i = 0; i < lenof(map); i++)
            if (!strncmp(s, map[i].from, strlen(map[i].from)))
                break;
        if (i < lenof(map)) {
            strcpy(p, map[i].to);
            p += strlen(p);
            s += strlen(map[i].from);
        } else {
            /* Mostly decoration, such as snowflakes */
            *p++ = (*s & 0xE0) == 0xE0 ? '*' : '?';
            s++;
            while ((*s & 0xC0) == 0x80)
                s++;
        }
    }
    *p = '\0';
    return ret;
}

static void draw_utf8(drawing *dr, int x, int y, int size, int align,
                      int colour, const char *s)
{
    const char *opts[2];
    char *plain = asciify(s), *use;
    opts[0] = s;
    opts[1] = plain;
    use = text_fallback(dr, opts, 2);
    draw_text(dr, x, y, FONT_VARIABLE, max(size, 1), align, colour, use);
    sfree(use);
    sfree(plain);
}

/* The rules are shown on a panel over the grid. Sizes are in tiles. */
#define RULES_FONT 0.30F
#define RULES_LINE 0.40F
#define RULES_EDGE 0.30F
#define RULES_HEAD 0.95F
#define RULES_FOOT 0.50F

static void rules_line(shared *sh, const char *s, size_t n)
{
    char *line = snewn(n + 1, char);
    memcpy(line, s, n);
    line[n] = '\0';
    if (sh->nlines >= sh->linesize) {
        sh->linesize = sh->nlines * 3 / 2 + 16;
        sh->lines = sresize(sh->lines, sh->linesize, char *);
    }
    sh->lines[sh->nlines++] = line;
}

static void wrap_rules(shared *sh, const char *s, float width)
{
    while (*s) {
        /* Take as many words as fit, or part of a word if none does */
        const char *p = s, *brk = NULL;
        float w = 0;
        while (*p && *p != '\n') {
            w += char_width((unsigned char)*p);
            if (w > width && p > s)
                break;
            if (*p == ' ')
                brk = p;
            p++;
        }
        if (*p && *p != '\n') {
            if (brk && brk > s) {
                p = brk;
            } else {
                while (p > s + 1 && (*p & 0xC0) == 0x80)
                    p--;
            }
        }
        rules_line(sh, s, p - s);
        if (*p == '\n') {
            s = p + 1;
        } else {
            while (*p == ' ')
                p++;
            s = p;
        }
    }
}

static void layout_rules(shared *sh, const game_params *params)
{
    float w = params->ml + params->w + params->mr;
    float h = params->mt + params->h + params->mb;
    if (sh->p->rules)
        wrap_rules(sh, sh->p->rules, (w - 2 * RULES_EDGE) / RULES_FONT);
    if (!sh->nlines)
        rules_line(sh, "This puzzle came without any rules.", 35);
    sh->perpage = (int)((h - RULES_HEAD - RULES_FOOT) / RULES_LINE);
    sh->perpage = max(sh->perpage, 1);
    sh->npages = (sh->nlines + sh->perpage - 1) / sh->perpage;
}

/* ----------------------------------------------------------------------
 * Game states.
 */

static void find_dark_cells(shared *sh)
{
    const spad_puzzle *p = sh->p;
    int i, c;
    for (i = 0; i < p->nshapes; i++) {
        const spad_shape *s = &p->shapes[i];
        if ((s->kind != SPAD_UNDERLAY && s->kind != SPAD_OVERLAY) ||
            s->fill.a < 60)
            continue;
        for (c = 0; c < p->w * p->h; c++)
            if (fabs(c % p->w + 0.5F - s->cx) < s->w / 2 - 0.25F &&
                fabs(c / p->w + 0.5F - s->cy) < s->h / 2 - 0.25F) {
                int light = (s->fill.r * 3 + s->fill.g * 6 + s->fill.b) / 10;
                light = 255 - (255 - light) * s->fill.a / 255;
                sh->dark[c] = light < 100;
            }
    }
}

static bool cell_used(const shared *sh, int c)
{
    return sh->a->model->domain[c] != 0;
}

/* Cells the player can't write in */
static bool cell_fixed(const shared *sh, int c)
{
    return sh->p->given[c] >= 0 || sh->p->giventext[c];
}

/* Work out which cells are out of the fog. */
static void update_fog(game_state *state)
{
    const spad_puzzle *p = state->sh->p;
    const signed char *ans = state->sh->answer;
    int i, j, c, dx, dy;

#define CORRECT(c) (state->grid[c] >= 0 &&                              \
                    (!ans || ans[c] < 0 || ans[c] == state->grid[c]))
    if (!p->fog) {
        for (i = 0; i < state->n; i++)
            state->lit[i] = true;
        return;
    }
    for (i = 0; i < state->n; i++)
        state->lit[i] = p->foglight[i];
    if (p->nfoglinks >= 0) {
        for (i = 0; i < p->nfoglinks; i++) {
            const spad_foglink *l = &p->foglinks[i];
            for (j = 0; j < l->ntrig && CORRECT(l->trig[j]); j++);
            if (j == l->ntrig)
                for (j = 0; j < l->neffect; j++)
                    state->lit[l->effect[j]] = true;
        }
        return;
    }
    for (c = 0; c < state->n; c++) {
        if (cell_fixed(state->sh, c)) {
            state->lit[c] = true;
        } else if (CORRECT(c)) {
            for (dy = -1; dy <= 1; dy++)
                for (dx = -1; dx <= 1; dx++) {
                    int x = c % p->w + dx, y = c / p->w + dy;
                    if (x >= 0 && y >= 0 && x < p->w && y < p->h)
                        state->lit[y * p->w + x] = true;
                }
        }
    }
#undef CORRECT
}

/* Find broken rules, and whether the puzzle is finished. */
static void update_checks(game_state *state)
{
    const shared *sh = state->sh;
    const spad_model *m = sh->a->model;
    signed char *grid = snewn(m->ncells, signed char);
    bool wrong = false, full = true, any = false;
    int i, j, k;

    for (i = 0; i < m->ncells; i++)
        grid[i] = i < state->n ? state->grid[i] : -1;
    memset(state->bad, 0, state->n * sizeof(bool));
    for (i = 0; i < m->ncons; i++) {
        const spad_con *c = &m->cons[i];
        if (c->type == SPC_ALLDIFF) {
            for (j = 0; j < c->n; j++)
                for (k = 0; k < j; k++) {
                    int a = c->cells[j], b = c->cells[k];
                    if (grid[a] < 0 || grid[a] != grid[b] ||
                        a >= state->n || b >= state->n)
                        continue;
                    wrong = true;
                    state->bad[a] = state->bad[b] = true;
                }
            continue;
        }
        if (spad_con_ok(m, c, grid))
            continue;
        wrong = true;
        /* Don't tell the player about clues they can't see yet. */
        for (j = 0; j < c->n; j++)
            if (c->cells[j] < state->n && !state->lit[c->cells[j]])
                break;
        if (j < c->n)
            continue;
        for (j = 0; j < c->n; j++)
            if (c->cells[j] < state->n && grid[c->cells[j]] >= 0)
                state->bad[c->cells[j]] = true;
    }
    sfree(grid);

    if (sh->answer) {
        wrong = false;
        for (i = 0; i < state->n; i++)
            if (sh->answer[i] >= 0 && !sh->p->giventext[i]) {
                any = true;
                if (state->grid[i] != sh->answer[i])
                    wrong = true;
            }
    } else {
        for (i = 0; i < state->n; i++)
            if (cell_used(sh, i) && !sh->p->giventext[i]) {
                any = true;
                if (state->grid[i] < 0)
                    full = false;
            }
    }
    if (any && full && !wrong)
        state->completed = true;
}

static game_state *blank_state(int n)
{
    game_state *state = snew(game_state);
    state->sh = NULL;
    state->n = n;
    state->grid = snewn(n, signed char);
    state->corner = snewn(n, unsigned short);
    state->centre = snewn(n, unsigned short);
    state->colour = snewn(n, unsigned short);
    state->lit = snewn(n, bool);
    state->bad = snewn(n, bool);
    state->completed = state->cheated = false;
    return state;
}

static game_state *new_game(midend *me, const game_params *params,
                            const char *desc)
{
    const char *error;
    spad_puzzle *p = spad_decode(desc, &error);
    int n, i;
    game_state *state;
    shared *sh;

    assert(p);                         /* validate_desc() checked it */
    n = p->w * p->h;
    sh = snew(shared);
    memset(sh, 0, sizeof(*sh));
    sh->refcount = 1;
    sh->p = p;
    sh->ml = params->ml;
    sh->mt = params->mt;
    sh->mr = params->mr;
    sh->mb = params->mb;
    sh->a = spad_analyse(p);
    sh->dark = snewn(n, bool);
    memset(sh->dark, 0, n * sizeof(bool));
    find_dark_cells(sh);
    layout_rules(sh, params);

    for (i = 0; p->solution && i < n && p->solution[i] < 0; i++);
    if (p->solution && i < n) {
        sh->answer = snewn(n, signed char);
        memcpy(sh->answer, p->solution, n);
    } else if (spad_verify(p, sh->a, 100000) == SPAD_SOLVE_NONE) {
        /* We have misread the rules. Keep to what's certain. */
        for (i = 0; i < sh->a->model->ncons &&
             !strcmp(spad_rule_name(sh->a->model->cons[i].rule), "Sudoku");
             i++);
        spad_truncate(sh->a->model, i);
    }

    state = blank_state(n);
    state->sh = sh;
    memcpy(state->grid, p->given, n);
    memset(state->corner, 0, n * sizeof(*state->corner));
    memset(state->centre, 0, n * sizeof(*state->centre));
    memset(state->colour, 0, n * sizeof(*state->colour));
    update_fog(state);
    update_checks(state);
    state->completed = false;
    return state;
}

static game_state *dup_game(const game_state *state)
{
    const int n = state->n;
    game_state *ret = blank_state(n);
    ret->sh = state->sh;
    ret->sh->refcount++;
    memcpy(ret->grid, state->grid, n);
    memcpy(ret->corner, state->corner, n * sizeof(*ret->corner));
    memcpy(ret->centre, state->centre, n * sizeof(*ret->centre));
    memcpy(ret->colour, state->colour, n * sizeof(*ret->colour));
    memcpy(ret->lit, state->lit, n * sizeof(bool));
    memcpy(ret->bad, state->bad, n * sizeof(bool));
    ret->completed = state->completed;
    ret->cheated = state->cheated;
    return ret;
}

static void free_game(game_state *state)
{
    shared *sh = state->sh;
    if (--sh->refcount == 0) {
        int i;
        for (i = 0; i < sh->nlines; i++)
            sfree(sh->lines[i]);
        sfree(sh->lines);
        spad_analysis_free(sh->a);
        spad_free(sh->p);
        sfree(sh->answer);
        sfree(sh->dark);
        sfree(sh);
    }
    sfree(state->grid);
    sfree(state->corner);
    sfree(state->centre);
    sfree(state->colour);
    sfree(state->lit);
    sfree(state->bad);
    sfree(state);
}

static char digit_char(int d)
{
    return d < 10 ? '0' + d : 'A' + d - 10;
}

static int char_digit(char c)
{
    return c >= '0' && c <= '9' ? c - '0' :
        c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static char *solve_game(const game_state *state, const game_state *currstate,
                        const char *aux, const char **error)
{
    const shared *sh = state->sh;
    const int n = state->n;
    signed char *grid = NULL;
    const signed char *ans = sh->answer;
    char *ret;
    int i;

    if (!ans) {
        grid = snewn(sh->a->model->ncells, signed char);
        for (i = 0; i < sh->a->model->ncells; i++)
            grid[i] = i < n ? state->grid[i] : -1;
        switch (spad_solve(sh->a->model, grid, 5000000, NULL)) {
          case SPAD_SOLVE_UNIQUE:
            ans = grid;
            break;
          case SPAD_SOLVE_GAVEUP:
            *error = "This puzzle is too hard for the solver";
            break;
          default:
            *error = "This puzzle came without a solution, and has rules "
                "that are not understood";
            break;
        }
        if (!ans) {
            sfree(grid);
            return NULL;
        }
    }
    ret = snewn(n + 2, char);
    ret[0] = 'S';
    for (i = 0; i < n; i++)
        ret[i+1] = ans[i] >= 0 ? digit_char(ans[i]) : '.';
    ret[n+1] = '\0';
    sfree(grid);
    return ret;
}

static bool game_can_format_as_text_now(const game_params *params)
{
    return true;
}

static char *game_text_format(const game_state *state)
{
    const int w = state->sh->p->w, h = state->sh->p->h;
    char *ret = snewn(2 * w * h + 1, char), *p = ret;
    int x, y;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            int d = state->grid[y * w + x];
            *p++ = d < 0 ? '.' : digit_char(d);
            *p++ = x == w - 1 ? '\n' : ' ';
        }
    *p = '\0';
    return ret;
}

/* ----------------------------------------------------------------------
 * User interface.
 */

static game_ui *new_ui(const game_state *state)
{
    game_ui *ui = snew(game_ui);
    memset(ui, 0, sizeof(*ui));
    ui->page = -1;
    ui->show_conflicts = true;
    if (state) {
        const spad_puzzle *p = state->sh->p;
        ui->w = p->w;
        ui->h = p->h;
        ui->sel = snewn(p->w * p->h, bool);
        memset(ui->sel, 0, p->w * p->h * sizeof(bool));
        /* Begin with the rules, unless it's one of our own */
        if (p->rules && !(p->author && !strcmp(p->author, GENERATED)))
            ui->page = 0;
    }
    return ui;
}

static void free_ui(game_ui *ui)
{
    sfree(ui->sel);
    sfree(ui);
}

static config_item *get_prefs(game_ui *ui)
{
    config_item *ret = snewn(3, config_item);
    ret[0].name = "Highlight digits that break a rule";
    ret[0].kw = "show-conflicts";
    ret[0].type = C_BOOLEAN;
    ret[0].u.boolean.bval = ui->show_conflicts;
    ret[1].name = "Highlight every wrong digit";
    ret[1].kw = "show-wrong";
    ret[1].type = C_BOOLEAN;
    ret[1].u.boolean.bval = ui->show_wrong;
    ret[2].name = NULL;
    ret[2].type = C_END;
    return ret;
}

static void set_prefs(game_ui *ui, const config_item *cfg)
{
    ui->show_conflicts = cfg[0].u.boolean.bval;
    ui->show_wrong = cfg[1].u.boolean.bval;
}

static char *encode_ui(const game_ui *ui)
{
    char buf[40];
    sprintf(buf, "m%dr%d", ui->mode, ui->page + 1);
    return dupstr(buf);
}

static void decode_ui(game_ui *ui, const char *encoding,
                      const game_state *state)
{
    int mode, page;
    if (encoding && sscanf(encoding, "m%dr%d", &mode, &page) == 2 &&
        mode >= 0 && mode < NMODES && page >= 0 &&
        page <= state->sh->npages) {
        ui->mode = mode;
        ui->page = page - 1;
    }
}

/*
 * The highest digit worth offering a key for. Sizes above 9 are usually
 * for something beside a 9x9 grid, so only these count.
 */
static int highest_digit(int w, int h)
{
    const int size = max(w, h);
    return size == 10 || size == 12 || size == 16 ?
        min(size, SPAD_MAXDIGIT) : 9;
}

/*
 * The keys for modes and so on are lower-case letters, so that those for
 * digits above 9 can be capitals. The Android app has pictures only for
 * capitals, so there we use capitals that aren't digits.
 */
#ifdef ANDROID
#define K(lower, upper) upper
#else
#define K(lower, upper) lower
#endif

static key_label *game_request_keys(const game_params *params, int *nkeys)
{
    static const struct { char button; const char *label; } extra[] = {
        { '\b', NULL }, { K('z', 'Z'), "Digit" },
        { K('x', 'X'), "Corner" }, { K('c', 'M'), "Centre" },
        { K('v', 'V'), "Colour" }, { K('k', 'K'), "Check" },
        { K('i', 'I'), "Rules" },
    };
    int i, n = 0;
    key_label *keys = snewn(16 + lenof(extra), key_label);

    for (i = 1; i <= 9; i++) {
        keys[n].button = '0' + i;
        keys[n++].label = NULL;
    }
    keys[n].button = '0';
    keys[n++].label = NULL;
    for (i = 10; i <= highest_digit(params->w, params->h); i++) {
        keys[n].button = digit_char(i);
        keys[n++].label = NULL;
    }
    for (i = 0; i < lenof(extra); i++) {
        keys[n].button = extra[i].button;
        keys[n++].label = extra[i].label ? dupstr(extra[i].label) : NULL;
    }
    *nkeys = n;
    return keys;
}

static void game_changed_state(game_ui *ui, const game_state *oldstate,
                               const game_state *newstate)
{
    ui->msg = MSG_NONE;
}

#define PREFERRED_TILE_SIZE 48
#define BORDER(ts) ((ts) / 4)

static void clear_selection(game_ui *ui)
{
    memset(ui->sel, 0, ui->w * ui->h * sizeof(bool));
}

static int count_selection(const game_ui *ui)
{
    int i, n = 0;
    for (i = 0; i < ui->w * ui->h; i++)
        n += ui->sel[i];
    return n;
}

/*
 * Make a move that applies to those of the selected cells for which
 * which[] is true: "<op>:<cell>,<cell>,...".
 */
static char *cells_move(const char *op, const bool *which, int n)
{
    strbuf b = { NULL, 0, 0 };
    char buf[40];
    int i;
    put(&b, op);
    put(&b, ":");
    for (i = 0; i < n; i++)
        if (which[i]) {
            sprintf(buf, "%s%d", b.s[b.len-1] == ':' ? "" : ",", i);
            put(&b, buf);
        }
    if (b.s[b.len-1] == ':') {
        sfree(b.s);
        return MOVE_NO_EFFECT;
    }
    return b.s;
}

static char *enter_digit(const game_state *state, const game_ui *ui, int d)
{
    const int n = state->n;
    bool *which = snewn(n, bool), all = true, any = false;
    const unsigned short *marks = ui->mode == MODE_CORNER ? state->corner :
        ui->mode == MODE_CENTRE ? state->centre : state->colour;
    char op[8], *ret;
    int i;

    for (i = 0; i < n; i++) {
        which[i] = ui->sel[i];
        if (ui->mode != MODE_COLOUR &&
            (cell_fixed(state->sh, i) ||
             (ui->mode != MODE_DIGIT && state->grid[i] >= 0)))
            which[i] = false;
        if (!which[i])
            continue;
        any = true;
        if (ui->mode == MODE_DIGIT ? state->grid[i] != d :
            !(marks[i] & (1U << d)))
            all = false;
    }
    if (!any) {
        sfree(which);
        return MOVE_NO_EFFECT;
    }
    /* If every cell has it already, take it away */
    if (ui->mode == MODE_DIGIT)
        sprintf(op, all ? "x" : "d%c", digit_char(d));
    else
        sprintf(op, "%c%c%c", "?cmk"[ui->mode], all ? '-' : '+',
                digit_char(d));
    ret = cells_move(op, which, n);
    sfree(which);
    return ret;
}

/* Digits go first, then marks, then colours. */
static char *erase(const game_state *state, const game_ui *ui)
{
    const int n = state->n;
    bool *which = snewn(n, bool);
    char *ret = MOVE_NO_EFFECT;
    int i, pass;

    for (pass = 0; pass < 3 && ret == MOVE_NO_EFFECT; pass++) {
        int what = ui->mode == MODE_COLOUR ? (pass + 2) % 3 : pass;
        for (i = 0; i < n; i++)
            which[i] = ui->sel[i] &&
                (what == 0 ? state->grid[i] >= 0 && !cell_fixed(state->sh, i) :
                 what == 1 ? state->grid[i] < 0 &&
                 (state->corner[i] || state->centre[i]) :
                 state->colour[i] != 0);
        ret = cells_move(what == 0 ? "x" : what == 1 ? "p" : "q", which, n);
    }
    sfree(which);
    return ret;
}

static int check_state(const game_state *state)
{
    const signed char *ans = state->sh->answer;
    int i;
    for (i = 0; i < state->n; i++)
        if (ans ? state->grid[i] >= 0 && ans[i] >= 0 &&
            state->grid[i] != ans[i] : state->bad[i])
            return MSG_WRONG;
    return MSG_GOOD;
}

static char *interpret_move(const game_state *state, game_ui *ui,
                            const game_drawstate *ds,
                            int x, int y, int button)
{
    const spad_puzzle *p = state->sh->p;
    const int ts = ds->tilesize;
    const int shift = button & MOD_SHFT, ctrl = button & MOD_CTRL;
    bool hadmsg = ui->msg != MSG_NONE;
    char *none;
    int d, i;

    button = STRIP_BUTTON_MODIFIERS(button);

    /* While the rules are shown, anything turns the page. */
    if (ui->page >= 0) {
        if (IS_MOUSE_DRAG(button) || IS_MOUSE_RELEASE(button))
            return MOVE_UNUSED;
        if (button == CURSOR_UP || button == CURSOR_LEFT) {
            if (!ui->page)
                return MOVE_NO_EFFECT;
            ui->page--;
            return MOVE_UI_UPDATE;
        }
        if (IS_MOUSE_DOWN(button) || IS_CURSOR_MOVE(button) ||
            IS_CURSOR_SELECT(button) || button == 'i' || button == 'I') {
            if (++ui->page >= state->sh->npages || button == 'i' ||
                button == 'I')
                ui->page = -1;
            return MOVE_UI_UPDATE;
        }
        return MOVE_UNUSED;
    }

    if (IS_MOUSE_DOWN(button) || IS_MOUSE_DRAG(button)) {
        const int px = x - BORDER(ts) - state->sh->ml * ts;
        const int py = y - BORDER(ts) - state->sh->mt * ts;
        const int cx = px / ts, cy = py / ts, c = cy * p->w + cx;
        const bool inside = px >= 0 && py >= 0 && cx < p->w && cy < p->h;

        if (IS_MOUSE_DRAG(button)) {
            /* Keep clear of corners, so as to be able to go diagonally */
            const int dx = 2 * (px % ts) - ts, dy = 2 * (py % ts) - ts;
            if (!ui->dragging || !inside || ui->sel[c] ||
                dx * dx + dy * dy > ts * ts * 4 / 5)
                return MOVE_NO_EFFECT;
            ui->sel[c] = true;
        } else {
            const bool add = button == RIGHT_BUTTON || shift || ctrl;
            const bool only = inside && ui->sel[c] &&
                count_selection(ui) == 1;
            ui->msg = MSG_NONE;
            ui->dragging = inside;
            if (add && inside && ui->sel[c]) {
                ui->sel[c] = false;
                ui->dragging = false;
                return MOVE_UI_UPDATE;
            }
            if (!add)
                clear_selection(ui);
            if (!inside || only) {
                ui->dragging = false;
                return MOVE_UI_UPDATE;
            }
            ui->sel[c] = true;
        }
        ui->cx = cx;
        ui->cy = cy;
        ui->cursor = false;
        return MOVE_UI_UPDATE;
    }
    if (IS_MOUSE_RELEASE(button)) {
        ui->dragging = false;
        return MOVE_NO_EFFECT;
    }

    /* Anything else clears the last message */
    ui->msg = MSG_NONE;
    none = hadmsg ? MOVE_UI_UPDATE : MOVE_NO_EFFECT;

    if (IS_CURSOR_MOVE(button)) {
        if (!ui->cursor && !count_selection(ui)) {
            ui->cursor = true;
        } else {
            ui->cx = (ui->cx + (button == CURSOR_RIGHT) + p->w -
                      (button == CURSOR_LEFT)) % p->w;
            ui->cy = (ui->cy + (button == CURSOR_DOWN) + p->h -
                      (button == CURSOR_UP)) % p->h;
        }
        ui->cursor = true;
        if (!shift && !ctrl)
            clear_selection(ui);
        ui->sel[ui->cy * p->w + ui->cx] = true;
        return MOVE_UI_UPDATE;
    }
    if (IS_CURSOR_SELECT(button)) {
        ui->mode = (ui->mode + 1) % NMODES;
        return MOVE_UI_UPDATE;
    }

    /* 'C' is a digit in some puzzles, so 'M' is the same as 'c' */
    for (i = 0; i < NMODES; i++)
        if (button == "zxcv"[i] || button == "ZXMV"[i] ||
            (i == MODE_CENTRE && (button == 'm' ||
             (button == 'C' && highest_digit(p->w, p->h) < 12)))) {
            ui->mode = i;
            return MOVE_UI_UPDATE;
        }
    if (button == 'k' || button == 'K') {
        ui->msg = check_state(state);
        return MOVE_UI_UPDATE;
    }
    if (button == 'i' || button == 'I') {
        ui->page = 0;
        return MOVE_UI_UPDATE;
    }

    if (button == '\b' || button == '\177') {
        char *ret = erase(state, ui);
        return ret == MOVE_NO_EFFECT ? none : ret;
    }
    d = button < 128 ? char_digit((char)button) : -1;
    if (d >= 0) {
        char *ret;
        if (ui->mode == MODE_COLOUR && d > 9)
            return none;
        ret = enter_digit(state, ui, d);
        return ret == MOVE_NO_EFFECT ? none : ret;
    }
    return hadmsg ? MOVE_UI_UPDATE : MOVE_UNUSED;
}

static game_state *execute_move(const game_state *state, const char *move)
{
    const shared *sh = state->sh;
    const int n = state->n;
    game_state *ret;
    char op = *move;
    int d = -1, i, sign = 0;
    unsigned short *marks = NULL;

    if (op == 'S') {
        if (strlen(++move) != (size_t)n)
            return NULL;
        for (i = 0; i < n; i++)
            if (move[i] != '.' && char_digit(move[i]) < 0)
                return NULL;
        ret = dup_game(state);
        for (i = 0; i < n; i++)
            if (!cell_fixed(sh, i))
                ret->grid[i] = move[i] == '.' ? -1 : char_digit(move[i]);
        ret->cheated = true;
        ret->completed = true;
        update_fog(ret);
        update_checks(ret);
        return ret;
    }

    if (!op || !strchr("dxcmkpq", op))
        return NULL;
    move++;
    if (strchr("cmk", op)) {
        if (*move != '+' && *move != '-')
            return NULL;
        sign = *move++;
    }
    if (strchr("dcmk", op)) {
        d = char_digit(*move);
        if (d < 0)
            return NULL;
        move++;
    }
    if (*move != ':')
        return NULL;

    ret = dup_game(state);
    marks = op == 'c' ? ret->corner : op == 'm' ? ret->centre : ret->colour;
    do {
        int c = 0, digits = 0;
        move++;                        /* past the colon or comma */
        while (isdigit((unsigned char)*move) && digits++ < 6)
            c = c * 10 + *move++ - '0';
        if (!digits || c >= n || (*move && *move != ',') ||
            ((op == 'd' || op == 'x') && cell_fixed(sh, c))) {
            free_game(ret);
            return NULL;
        }
        switch (op) {
          case 'd': ret->grid[c] = d; break;
          case 'x': ret->grid[c] = -1; break;
          case 'p': ret->corner[c] = ret->centre[c] = 0; break;
          case 'q': ret->colour[c] = 0; break;
          default:
            if (sign == '+')
                marks[c] |= 1U << d;
            else
                marks[c] &= ~(1U << d);
            break;
        }
    } while (*move);

    if (op == 'd' || op == 'x') {
        update_fog(ret);
        update_checks(ret);
    }
    return ret;
}

/* ----------------------------------------------------------------------
 * Drawing.
 */

static void game_compute_size(const game_params *params, int tilesize,
                              const game_ui *ui, int *x, int *y)
{
    *x = (params->ml + params->w + params->mr) * tilesize +
        2 * BORDER(tilesize);
    *y = (params->mt + params->h + params->mb) * tilesize +
        2 * BORDER(tilesize);
}

static void game_set_size(drawing *dr, game_drawstate *ds,
                          const game_params *params, int tilesize)
{
    ds->tilesize = tilesize;
}

static float *game_colours(frontend *fe, int *ncolours)
{
    static const struct { int index; float r, g, b; } fixed[] = {
        { COL_BACKGROUND, 1.0F, 1.0F, 1.0F },
        { COL_PAPER, 1.0F, 1.0F, 1.0F },
        { COL_GRID, 0.0F, 0.0F, 0.0F },
        { COL_GIVEN, 0.0F, 0.0F, 0.0F },
        { COL_DIGIT, 0.11F, 0.35F, 0.85F },
        { COL_DIGIT_ON_DARK, 0.55F, 0.78F, 1.0F },
        { COL_GIVEN_ON_DARK, 1.0F, 1.0F, 1.0F },
        { COL_MARK, 0.11F, 0.35F, 0.85F },
        { COL_WRONG, 0.85F, 0.0F, 0.0F },
        { COL_SELECT, 0.20F, 0.60F, 1.0F },
        { COL_FOG, 0.62F, 0.65F, 0.70F },
        { COL_FLASH, 0.75F, 0.95F, 0.75F },
        { COL_PANEL, 1.0F, 1.0F, 0.96F },
        { COL_PANELTEXT, 0.1F, 0.1F, 0.1F },
        { COL_PANELNOTE, 0.45F, 0.45F, 0.45F },
    };
    static const unsigned char cells[10][3] = {
        /* for keys 0 to 9 */
        { 150, 225, 220 }, { 214, 214, 214 }, { 160, 160, 160 },
        { 250, 190, 230 }, { 180, 235, 160 }, { 215, 185, 250 },
        { 255, 205, 140 }, { 255, 165, 160 }, { 255, 240, 140 },
        { 165, 205, 255 }
    };
    float *ret = snewn(3 * NCOLOURS, float);
    int i, j;

    for (i = 0; i < lenof(fixed); i++) {
        ret[3 * fixed[i].index] = fixed[i].r;
        ret[3 * fixed[i].index + 1] = fixed[i].g;
        ret[3 * fixed[i].index + 2] = fixed[i].b;
    }
    for (i = 0; i < 10; i++)
        for (j = 0; j < 3; j++)
            ret[3 * (COL_CELL0 + i) + j] = cells[i][j] / 255.0F;
    for (i = 0; i < GREYS; i++)
        for (j = 0; j < 3; j++)
            ret[3 * (COL_GREY0 + i) + j] = i / (GREYS - 1.0F);
    for (i = 0; i < CUBE * CUBE * CUBE; i++) {
        ret[3 * (COL_CUBE0 + i)] = i / (CUBE * CUBE) / (CUBE - 1.0F);
        ret[3 * (COL_CUBE0 + i) + 1] = i / CUBE % CUBE / (CUBE - 1.0F);
        ret[3 * (COL_CUBE0 + i) + 2] = i % CUBE / (CUBE - 1.0F);
    }
    *ncolours = NCOLOURS;
    return ret;
}

/* The nearest colour we have, as it looks on white */
static int find_colour(spad_colour c)
{
    int v[3], i, hi = 0, lo = 255;
    v[0] = c.r;
    v[1] = c.g;
    v[2] = c.b;
    for (i = 0; i < 3; i++) {
        v[i] = 255 - (255 - v[i]) * c.a / 255;
        hi = max(hi, v[i]);
        lo = min(lo, v[i]);
    }
    if (hi - lo < 12)
        return COL_GREY0 + ((hi + lo) / 2 * (GREYS - 1) + 127) / 255;
    for (i = 0; i < 3; i++)
        v[i] = (v[i] * (CUBE - 1) + 127) / 255;
    return COL_CUBE0 + (v[0] * CUBE + v[1]) * CUBE + v[2];
}

static game_drawstate *game_new_drawstate(drawing *dr, const game_state *state)
{
    game_drawstate *ds = snew(game_drawstate);
    const shared *sh = state->sh;
    ds->tilesize = 0;
    ds->cols = sh->ml + sh->p->w + sh->mr;
    ds->rows = sh->mt + sh->p->h + sh->mb;
    ds->page = -2;
    ds->tiles = snewn(ds->cols * ds->rows, tile);
    memset(ds->tiles, 0, ds->cols * ds->rows * sizeof(tile));
    return ds;
}

static void game_free_drawstate(drawing *dr, game_drawstate *ds)
{
    sfree(ds->tiles);
    sfree(ds);
}

/* Where the grid is, for drawing things measured in cells */
typedef struct view {
    drawing *dr;
    float ox, oy, ts;
} view;

static void thick_line(const view *v, float th, float x0, float y0,
                       float x1, float y1, int colour)
{
    draw_thick_line(v->dr, max(th * v->ts, 1.0F), v->ox + x0 * v->ts,
                    v->oy + y0 * v->ts, v->ox + x1 * v->ts,
                    v->oy + y1 * v->ts, colour);
}

static void blob(const view *v, float x, float y, float radius, int colour)
{
    int r = (int)(radius * v->ts + 0.5F);
    if (r > 0)
        draw_circle(v->dr, (int)(v->ox + x * v->ts + 0.5F),
                    (int)(v->oy + y * v->ts + 0.5F), r, colour, colour);
}

static void draw_line_shape(const view *v, const spad_shape *s)
{
    int i, j, colour = find_colour(s->colour);
    for (i = 0; i < s->nsub; i++) {
        int from = s->sub[i], to = i + 1 < s->nsub ? s->sub[i+1] : s->npts;
        const float *q = s->pts + 2 * from;
        int n = to - from;

        if (s->fill.a > 8 && n > 2) {
            int *co = snewn(2 * n, int), fill = find_colour(s->fill);
            for (j = 0; j < 2 * n; j += 2) {
                co[j] = (int)(v->ox + q[j] * v->ts + 0.5F);
                co[j+1] = (int)(v->oy + q[j+1] * v->ts + 0.5F);
            }
            draw_polygon(v->dr, co, n, fill, fill);
            sfree(co);
        }
        if (s->colour.a <= 8 || s->thickness <= 0)
            continue;
        for (j = 0; j + 1 < n; j++)
            thick_line(v, s->thickness, q[2*j], q[2*j+1], q[2*j+2], q[2*j+3],
                       colour);
        /* Round off the corners, and the ends */
        if (s->thickness * v->ts > 2.5F)
            for (j = 0; j < n; j++)
                blob(v, q[2*j], q[2*j+1], s->thickness / 2, colour);
        if (s->kind == SPAD_ARROW && n > 1) {
            float x = q[2*n-2], y = q[2*n-1];
            float dx = x - q[2*n-4], dy = y - q[2*n-3];
            float len = (float)sqrt(dx*dx + dy*dy);
            if (len > 0) {
                dx *= s->headlen * 0.75F / len;
                dy *= s->headlen * 0.75F / len;
                thick_line(v, s->thickness, x, y, x - dx - dy, y - dy + dx,
                           colour);
                thick_line(v, s->thickness, x, y, x - dx + dy, y - dy - dx,
                           colour);
            }
        }
    }
}

/* An outline of a box, rounded or not, grown by 'extra' on every side */
#define ARCPOINTS 7
static int box_outline(const view *v, const spad_shape *s, float extra,
                       int *co)
{
    float hw = s->w / 2 + extra, hh = s->h / 2 + extra;
    float r = s->rounded ? min(hw, hh) : 0;
    float an = s->angle * (float)PI / 180, ca = (float)cos(an);
    float sa = (float)sin(an);
    int i, j, n = 0, steps = r > 0 ? ARCPOINTS : 1;
    for (i = 0; i < 4; i++)
        for (j = 0; j < steps; j++) {
            float t = (i + (steps > 1 ? j / (steps - 1.0F) : 0)) *
                (float)PI / 2;
            float x = (i == 0 || i == 3 ? hw - r : r - hw) +
                r * (float)cos(t);
            float y = (i < 2 ? hh - r : r - hh) + r * (float)sin(t);
            co[n++] = (int)floor(v->ox + (s->cx + x * ca - y * sa) * v->ts +
                                 0.5F);
            co[n++] = (int)floor(v->oy + (s->cy + x * sa + y * ca) * v->ts +
                                 0.5F);
        }
    return n / 2;
}

static void draw_box_shape(const view *v, const spad_shape *s)
{
    int co[8 * ARCPOINTS], i, n;
    const bool round = s->rounded && fabs(s->w - s->h) < 0.02F;
    const bool border = s->border.a > 8 && s->thickness > 0;
    const int x = (int)(v->ox + s->cx * v->ts + 0.5F);
    const int y = (int)(v->oy + s->cy * v->ts + 0.5F);

    if (s->fill.a > 8) {
        const int fill = find_colour(s->fill);
        const int edge = border ? find_colour(s->border) : fill;
        if (round) {
            int r = (int)((s->w + (border ? s->thickness : 0)) / 2 * v->ts +
                          0.5F);
            draw_circle(v->dr, x, y, max(r, 1), edge, edge);
            r = (int)((s->w - s->thickness) / 2 * v->ts + 0.5F);
            if (border && r > 0)
                draw_circle(v->dr, x, y, r, fill, fill);
        } else {
            if (border) {
                n = box_outline(v, s, s->thickness / 2, co);
                draw_polygon(v->dr, co, n, edge, edge);
            }
            n = box_outline(v, s, border ? -s->thickness / 2 : 0, co);
            draw_polygon(v->dr, co, n, fill, fill);
        }
    } else if (border) {
        const int edge = find_colour(s->border);
        n = box_outline(v, s, 0, co);
        for (i = 0; i < n; i++) {
            int j = (i + 1) % n;
            draw_thick_line(v->dr, max(s->thickness * v->ts, 1.0F),
                            co[2*i], co[2*i+1], co[2*j], co[2*j+1], edge);
        }
    }

    if (s->text && s->textcolour.a > 8) {
        const char *t = s->text, *q;
        const float size = s->fontsize * v->ts;
        const int colour = find_colour(s->textcolour);
        float ty;
        for (n = 1, q = t; *q; q++)
            n += *q == '\n';
        ty = v->oy + s->cy * v->ts - (n - 1) * size * 0.55F;
        while (*t) {
            size_t len = strcspn(t, "\n");
            char *line = snewn(len + 1, char);
            memcpy(line, t, len);
            line[len] = '\0';
            if (len)
                draw_utf8(v->dr, x, (int)(ty + 0.5F), (int)(size + 0.5F),
                          ALIGN_HCENTRE | ALIGN_VCENTRE, colour, line);
            sfree(line);
            t += len + (t[len] != '\0');
            ty += size * 1.1F;
        }
    }
}

static void dashes(const view *v, float th, float x0, float y0, float x1,
                   float y1, bool dashed, int colour)
{
    float len = (float)(fabs(x1 - x0) + fabs(y1 - y0));
    int n = dashed ? max((int)(len / 0.17F + 0.5F), 1) : 1, i;
    for (i = 0; i < n; i++) {
        float a = dashed ? (i + 0.2F) / n : 0;
        float b = dashed ? (i + 0.8F) / n : 1;
        thick_line(v, th, x0 + (x1 - x0) * a, y0 + (y1 - y0) * a,
                   x0 + (x1 - x0) * b, y0 + (y1 - y0) * b, colour);
    }
}

/* The part of a cage's outline that is in one cell */
static void draw_cage_cell(const view *v, const spad_puzzle *p,
                           const spad_shape *s, int cell)
{
    const bool killer = s->cagestyle == SPAD_CAGE_KILLER;
    const float in = killer ? 0.07F : 0.03F, th = killer ? 0.02F : 0.05F;
    const int cx = cell % p->w, cy = cell / p->w;
    const int colour = find_colour(s->colour);
    bool has[3][3];
    int dx, dy, i, first = p->w * p->h;

    memset(has, 0, sizeof(has));
    for (i = 0; i < s->ncells; i++) {
        dx = s->cells[i] % p->w - cx + 1;
        dy = s->cells[i] / p->w - cy + 1;
        if (dx >= 0 && dx < 3 && dy >= 0 && dy < 3)
            has[dy][dx] = true;
        first = min(first, s->cells[i]);
    }
    if (!has[1][1])
        return;
    if (s->cagestyle != SPAD_CAGE_NONE && s->colour.a > 8) {
        /* Each side runs to the inset corner, or to the cell's edge if
         * the cage goes on that way */
        for (i = 0; i < 2; i++) {
            const bool side = i ? !has[2][1] : !has[0][1];
            float y = cy + (i ? 1 - in : in);
            float x0 = cx + (has[1][0] ? 0 : in);
            float x1 = cx + 1 - (has[1][2] ? 0 : in);
            if (side && !i && cell == first && s->text)
                x0 += 0.06F + 0.6F * s->fontsize * strlen(s->text);
            if (side && x1 > x0)
                dashes(v, th, x0, y, x1, y, killer, colour);
        }
        for (i = 0; i < 2; i++) {
            const bool side = i ? !has[1][2] : !has[1][0];
            float x = cx + (i ? 1 - in : in);
            float y0 = cy + (has[0][1] ? 0 : in);
            float y1 = cy + 1 - (has[2][1] ? 0 : in);
            if (side && !i && cell == first && s->text)
                y0 += s->fontsize;
            if (side && y1 > y0)
                dashes(v, th, x, y0, x, y1, killer, colour);
        }
        /* Inside corners */
        for (dy = 0; dy < 2; dy++)
            for (dx = 0; dx < 2; dx++) {
                float x = cx + (dx ? 1 - in : in), y = cy + (dy ? 1 - in : in);
                if (!has[1][2*dx] || !has[2*dy][1] || has[2*dy][2*dx])
                    continue;
                thick_line(v, th, x, y, (float)(cx + dx), y, colour);
                thick_line(v, th, x, y, x, (float)(cy + dy), colour);
            }
    }
    if (cell == first && s->text)
        draw_utf8(v->dr, (int)(v->ox + (cx + 0.06F) * v->ts),
                  (int)(v->oy + (cy + 0.04F + s->fontsize / 2) * v->ts),
                  (int)(s->fontsize * v->ts + 0.5F),
                  ALIGN_VCENTRE | ALIGN_HLEFT, find_colour(s->textcolour),
                  s->text);
}

/* Lines between cells: thick between regions and round the outside */
static void draw_grid_lines(const view *v, const spad_puzzle *p, int gx,
                            int gy)
{
    int i;
    for (i = 0; i < 4; i++) {
        /* The edges of this square: left, right, top, bottom */
        const int dx = i == 0 ? -1 : i == 1, dy = i == 2 ? -1 : i == 3;
        const int nx = gx + dx, ny = gy + dy;
        const bool in = gx >= 0 && gy >= 0 && gx < p->w && gy < p->h;
        const bool nin = nx >= 0 && ny >= 0 && nx < p->w && ny < p->h;
        int a, b, w;
        float x, y;
        if (!in && !nin)
            continue;
        a = in ? p->region[gy * p->w + gx] : -1;
        b = nin ? p->region[ny * p->w + nx] : -1;
        w = a != b || (in != nin && p->nregions == 0) ?
            max((int)(v->ts / 16), 2) : 1;
        x = v->ox + (gx + (dx > 0)) * v->ts;
        y = v->oy + (gy + (dy > 0)) * v->ts;
        if (dx)
            draw_rect(v->dr, (int)x - w / 2, (int)y - w / 2, w,
                      (int)v->ts + w, COL_GRID);
        else
            draw_rect(v->dr, (int)x - w / 2, (int)y - w / 2,
                      (int)v->ts + w, w, COL_GRID);
    }
}

static void draw_selection(drawing *dr, int x, int y, int ts, unsigned near)
{
    /* 'near' has a bit for each neighbour, in reading order */
    const int w = max(ts / 14, 2), m = max(ts / 32, 1);
    const bool l = near & 8, r = near & 16, t = near & 2, b = near & 64;
    x += m;
    y += m;
    ts -= 2 * m;
    if (!l) draw_rect(dr, x, y - (t ? m : 0), w,
                      ts + (t ? m : 0) + (b ? m : 0), COL_SELECT);
    if (!r) draw_rect(dr, x + ts - w, y - (t ? m : 0), w,
                      ts + (t ? m : 0) + (b ? m : 0), COL_SELECT);
    if (!t) draw_rect(dr, x - (l ? m : 0), y,
                      ts + (l ? m : 0) + (r ? m : 0), w, COL_SELECT);
    if (!b) draw_rect(dr, x - (l ? m : 0), y + ts - w,
                      ts + (l ? m : 0) + (r ? m : 0), w, COL_SELECT);
    /* Inside corners */
    if (l && t && !(near & 1))
        draw_rect(dr, x - m, y - m, w + m, w + m, COL_SELECT);
    if (r && t && !(near & 4))
        draw_rect(dr, x + ts - w, y - m, w + m, w + m, COL_SELECT);
    if (l && b && !(near & 32))
        draw_rect(dr, x - m, y + ts - w, w + m, w + m, COL_SELECT);
    if (r && b && !(near & 128))
        draw_rect(dr, x + ts - w, y + ts - w, w + m, w + m, COL_SELECT);
}

static void draw_marks(drawing *dr, int x, int y, int ts, const tile *t,
                       int colour)
{
    static const float where[9][2] = {
        { 0.19F, 0.20F }, { 0.81F, 0.20F }, { 0.19F, 0.80F },
        { 0.81F, 0.80F }, { 0.50F, 0.20F }, { 0.50F, 0.80F },
        { 0.19F, 0.50F }, { 0.81F, 0.50F }, { 0.50F, 0.50F }
    };
    char buf[20];
    int i, n = 0;
    for (i = 0; i <= SPAD_MAXDIGIT; i++)
        if (((t->corner >> i) & 1) && n < 9) {
            buf[0] = digit_char(i);
            buf[1] = '\0';
            draw_text(dr, x + (int)(where[n][0] * ts),
                      y + (int)(where[n][1] * ts), FONT_VARIABLE,
                      max(ts * 27 / 100, 1), ALIGN_HCENTRE | ALIGN_VCENTRE,
                      colour, buf);
            n++;
        }
    for (i = n = 0; i <= SPAD_MAXDIGIT; i++)
        if ((t->centre >> i) & 1)
            buf[n++] = digit_char(i);
    buf[n] = '\0';
    if (n)
        draw_text(dr, x + ts / 2, y + ts / 2, FONT_VARIABLE,
                  max(n > 5 ? (int)(ts * 1.5F / n) : ts * 3 / 10, 1),
                  ALIGN_HCENTRE | ALIGN_VCENTRE, colour, buf);
}

static void draw_tile(drawing *dr, const game_drawstate *ds,
                      const shared *sh, int col, int row, const tile *t)
{
    const spad_puzzle *p = sh->p;
    const int ts = ds->tilesize, gx = col - sh->ml, gy = row - sh->mt;
    const bool in = gx >= 0 && gy >= 0 && gx < p->w && gy < p->h;
    const int cell = in ? gy * p->w + gx : -1;
    const int x = BORDER(ts) + col * ts, y = BORDER(ts) + row * ts;
    /* Squares at the edge of the window include its border */
    const int x0 = col ? x : 0, y0 = row ? y : 0;
    const int x1 = x + ts + (col == ds->cols - 1 ? BORDER(ts) : 0);
    const int y1 = y + ts + (row == ds->rows - 1 ? BORDER(ts) : 0);
    const float fx0 = (float)(x0 - x) / ts + gx;
    const float fx1 = (float)(x1 - x) / ts + gx;
    const float fy0 = (float)(y0 - y) / ts + gy;
    const float fy1 = (float)(y1 - y) / ts + gy;
    const bool lit = t->flags & TF_LIT;
    view v;
    int i, pass, bg = t->flags & TF_FLASH ? COL_FLASH : COL_PAPER;

    v.dr = dr;
    v.ts = (float)ts;
    v.ox = (float)(BORDER(ts) + sh->ml * ts);
    v.oy = (float)(BORDER(ts) + sh->mt * ts);

    clip(dr, x0, y0, x1 - x0, y1 - y0);
    draw_rect(dr, x0, y0, x1 - x0, y1 - y0, bg);
    if (in && !lit)
        draw_rect(dr, x, y, ts, ts, COL_FOG);
    if (t->colour) {
        int n = 0, k = 0;
        for (i = 0; i < 10; i++)
            n += (t->colour >> i) & 1;
        for (i = 0; i < 10; i++)
            if ((t->colour >> i) & 1) {
                draw_rect(dr, x + ts * k / n, y,
                          ts * (k + 1) / n - ts * k / n, ts, COL_CELL0 + i);
                k++;
            }
    }

    for (pass = 0; pass < 2; pass++) {
        for (i = 0; lit && i < p->nshapes; i++) {
            const spad_shape *s = &p->shapes[i];
            if ((s->over || s->kind == SPAD_OVERLAY) != (pass == 1) ||
                s->x0 >= fx1 || s->x1 <= fx0 || s->y0 >= fy1 || s->y1 <= fy0)
                continue;
            if (s->kind == SPAD_CAGE) {
                if (!s->hidden && in)
                    draw_cage_cell(&v, p, s, cell);
            } else if (s->kind == SPAD_LINE || s->kind == SPAD_ARROW) {
                draw_line_shape(&v, s);
            } else {
                draw_box_shape(&v, s);
            }
        }
        if (!pass)
            draw_grid_lines(&v, p, gx, gy);
    }

    if (t->flags & TF_SEL)
        draw_selection(dr, x, y, ts, t->flags >> TF_SELSHIFT);

    if (in) {
        const bool dark = sh->dark[cell] && lit && !t->colour;
        const bool given = cell_fixed(sh, cell);
        const int colour = t->flags & TF_BAD ? COL_WRONG :
            given ? (dark ? COL_GIVEN_ON_DARK : COL_GIVEN) :
            dark ? COL_DIGIT_ON_DARK : COL_DIGIT;
        if (given && !lit) {
            /* It's hidden */
        } else if (p->giventext[cell]) {
            const char *s = p->giventext[cell];
            float w = max(text_width(s), 0.6F);
            draw_utf8(dr, x + ts / 2, y + ts / 2,
                      (int)(ts * min(0.7F, 0.9F / w)),
                      ALIGN_HCENTRE | ALIGN_VCENTRE, colour, s);
        } else if (t->digit >= 0) {
            char buf[2];
            buf[0] = digit_char(t->digit);
            buf[1] = '\0';
            draw_text(dr, x + ts / 2, y + ts / 2, FONT_VARIABLE,
                      ts * 7 / 10, ALIGN_HCENTRE | ALIGN_VCENTRE, colour,
                      buf);
        } else {
            draw_marks(dr, x, y, ts, t, dark ? COL_DIGIT_ON_DARK : COL_MARK);
        }
    }
    unclip(dr);
    draw_update(dr, x0, y0, x1 - x0, y1 - y0);
}

static void draw_rules(drawing *dr, const game_drawstate *ds,
                       const shared *sh, int page)
{
    const float ts = (float)ds->tilesize;
    const int w = ds->cols * ds->tilesize + 2 * BORDER(ds->tilesize);
    const int h = ds->rows * ds->tilesize + 2 * BORDER(ds->tilesize);
    const int left = (int)(BORDER(ds->tilesize) + RULES_EDGE * ts);
    const float top = (float)BORDER(ds->tilesize), room = ds->cols - 0.6F;
    const spad_puzzle *p = sh->p;
    const char *title = p->title ? p->title : "Sudoku";
    float size = min(0.42F, room / max(text_width(title), 1.0F));
    char buf[80];
    int i;

    clip(dr, 0, 0, w, h);
    draw_rect(dr, 0, 0, w, h, COL_PANEL);
    draw_utf8(dr, left, (int)(top + 0.3F * ts), (int)(size * ts),
              ALIGN_HLEFT | ALIGN_VCENTRE, COL_PANELTEXT, title);
    if (p->author) {
        size = min(0.27F, room / max(text_width(p->author) + 1.5F, 1.0F));
        draw_utf8(dr, left, (int)(top + 0.68F * ts), (int)(size * ts),
                  ALIGN_HLEFT | ALIGN_VCENTRE, COL_PANELNOTE, p->author);
    }
    for (i = 0; i < sh->perpage; i++) {
        int n = page * sh->perpage + i;
        if (n < sh->nlines && *sh->lines[n])
            draw_utf8(dr, left, (int)(top + (RULES_HEAD + (i + 0.5F) *
                                             RULES_LINE) * ts),
                      (int)(RULES_FONT * ts), ALIGN_HLEFT | ALIGN_VCENTRE,
                      COL_PANELTEXT, sh->lines[n]);
    }
    if (sh->npages > 1)
        sprintf(buf, "Page %d of %d. %s", page + 1, sh->npages,
                page + 1 < sh->npages ? "Tap for more." : "Tap to play.");
    else
        strcpy(buf, "Tap to play.");
    draw_text(dr, w / 2, (int)(h - top - 0.2F * ts), FONT_VARIABLE,
              max((int)(0.27F * ts), 1), ALIGN_HCENTRE | ALIGN_VCENTRE,
              COL_PANELNOTE, buf);
    unclip(dr);
    draw_update(dr, 0, 0, w, h);
}

#define FLASH_TIME 0.6F

static void show_status(drawing *dr, const game_state *state,
                        const game_ui *ui)
{
    static const char *const modes[NMODES] = {
        "Digits", "Corner marks", "Centre marks", "Colours"
    };
    const spad_puzzle *p = state->sh->p;
    strbuf b = { NULL, 0, 0 };
    char *q;

    if (state->cheated) {
        put(&b, "Auto-solved. ");
    } else if (state->completed) {
        put(&b, "COMPLETED! ");
        if (p->msgcorrect) {
            put(&b, p->msgcorrect);
            put(&b, " ");
        }
    } else {
        if (ui->msg)
            put(&b, ui->msg == MSG_GOOD ? "Good so far. " :
                "Something is wrong. ");
        put(&b, "[");
        put(&b, modes[ui->mode]);
        put(&b, "] ");
    }
    put(&b, p->title ? p->title : "Sudoku");
    if (p->author && strcmp(p->author, GENERATED)) {
        put(&b, " by ");
        put(&b, p->author);
    }
    for (q = b.s; *q; q++)
        if (*q == '\n' || *q == '\r')
            *q = ' ';
#ifdef ANDROID
    status_bar(dr, b.s);
#else
    q = asciify(b.s);
    status_bar(dr, q);
    sfree(q);
#endif
    sfree(b.s);
}

static void game_redraw(drawing *dr, game_drawstate *ds,
                        const game_state *oldstate, const game_state *state,
                        int dir, const game_ui *ui,
                        float animtime, float flashtime)
{
    const shared *sh = state->sh;
    const spad_puzzle *p = sh->p;
    const bool flash = flashtime > 0 &&
        ((int)(flashtime * 3 / FLASH_TIME) & 1) == 0;
    int col, row, dx, dy;

    show_status(dr, state, ui);

    if (ui->page >= 0) {
        if (ds->page != ui->page)
            draw_rules(dr, ds, sh, ui->page);
        ds->page = ui->page;
        return;
    }
    if (ds->page != -1) {
        for (col = 0; col < ds->cols * ds->rows; col++)
            ds->tiles[col].flags = 0;
        ds->page = -1;
    }

    for (row = 0; row < ds->rows; row++)
        for (col = 0; col < ds->cols; col++) {
            const int x = col - sh->ml, y = row - sh->mt, c = y * p->w + x;
            tile t, *old = &ds->tiles[row * ds->cols + col];
            memset(&t, 0, sizeof(t));
            t.digit = -1;
            t.flags = TF_DRAWN | TF_LIT;
            if (x >= 0 && y >= 0 && x < p->w && y < p->h) {
                t.digit = state->grid[c];
                t.colour = state->colour[c];
                if (t.digit < 0) {
                    t.corner = state->corner[c];
                    t.centre = state->centre[c];
                }
                if (!state->lit[c])
                    t.flags &= ~TF_LIT;
                if (flash && state->lit[c])
                    t.flags |= TF_FLASH;
                if (t.digit >= 0 &&
                    ((ui->show_conflicts && state->bad[c]) ||
                     (ui->show_wrong && sh->answer && sh->answer[c] >= 0 &&
                      sh->answer[c] != t.digit)))
                    t.flags |= TF_BAD;
                if (ui->sel[c]) {
                    int bit = TF_SELSHIFT;
                    t.flags |= TF_SEL;
                    for (dy = -1; dy <= 1; dy++)
                        for (dx = -1; dx <= 1; dx++) {
                            if (!dx && !dy)
                                continue;
                            if (x + dx >= 0 && y + dy >= 0 &&
                                x + dx < p->w && y + dy < p->h &&
                                ui->sel[c + dy * p->w + dx])
                                t.flags |= 1U << bit;
                            bit++;
                        }
                }
            }
            if (t.digit == old->digit && t.corner == old->corner &&
                t.centre == old->centre && t.colour == old->colour &&
                t.flags == old->flags)
                continue;
            draw_tile(dr, ds, sh, col, row, &t);
            *old = t;
        }
}

static float game_anim_length(const game_state *oldstate,
                              const game_state *newstate, int dir, game_ui *ui)
{
    return 0.0F;
}

static float game_flash_length(const game_state *oldstate,
                               const game_state *newstate, int dir,
                               game_ui *ui)
{
    if (!oldstate->completed && newstate->completed && !newstate->cheated)
        return FLASH_TIME;
    return 0.0F;
}

static void game_get_cursor_location(const game_ui *ui,
                                     const game_drawstate *ds,
                                     const game_state *state,
                                     const game_params *params,
                                     int *x, int *y, int *w, int *h)
{
    if (ui->cursor && ui->page < 0) {
        *x = BORDER(ds->tilesize) + (params->ml + ui->cx) * ds->tilesize;
        *y = BORDER(ds->tilesize) + (params->mt + ui->cy) * ds->tilesize;
        *w = *h = ds->tilesize;
    }
}

static int game_status(const game_state *state)
{
    return state->completed ? +1 : 0;
}

#ifdef COMBINED
#define thegame sudokupad
#endif

#define CONTRIB_REQUEST_KEYS
#include "contrib-android.h"

const struct game thegame = {
    .name = "SudokuPad",
    .winhelp_topic = "games.sudokupad",
    .htmlhelp_topic = "sudokupad",
    .default_params = default_params,
    .preset_menu = game_preset_menu,
    .decode_params = decode_params,
    .encode_params = encode_params,
    .free_params = free_params,
    .dup_params = dup_params,
    .can_configure = true,
    .configure = game_configure,
    .custom_params = custom_params,
    .validate_params = validate_params,
    .new_desc = new_game_desc,
    .validate_desc = validate_desc,
    .new_game = new_game,
    .dup_game = dup_game,
    .free_game = free_game,
    .can_solve = true,
    .solve = solve_game,
    .can_format_as_text_ever = true,
    .can_format_as_text_now = game_can_format_as_text_now,
    .text_format = game_text_format,
    .get_prefs = get_prefs,
    .set_prefs = set_prefs,
    .new_ui = new_ui,
    .free_ui = free_ui,
    .encode_ui = encode_ui,
    .decode_ui = decode_ui,
    .request_keys = game_request_keys,
    .changed_state = game_changed_state,
    .interpret_move = interpret_move,
    .execute_move = execute_move,
    .preferred_tilesize = PREFERRED_TILE_SIZE,
    .compute_size = game_compute_size,
    .set_size = game_set_size,
    .colours = game_colours,
    .new_drawstate = game_new_drawstate,
    .free_drawstate = game_free_drawstate,
    .redraw = game_redraw,
    .anim_length = game_anim_length,
    .flash_length = game_flash_length,
    .get_cursor_location = game_get_cursor_location,
    .status = game_status,
    .wants_statusbar = true,
    .flags = REQUIRE_RBUTTON | REQUIRE_NUMPAD,
};

#ifdef STANDALONE_SOLVER

/*
 * sudokupadsolver [-v] FILE...: say which rules each puzzle has and
 * whether they are enough to solve it. Each file holds a puzzle's data.
 * It never prints a solution.
 */
int main(int argc, char **argv)
{
    static const char *const verdicts[] = {
        "contradiction", "unique", "not understood", "too hard"
    };
    int i, j;
    bool verbose = false;

    for (i = 1; i < argc; i++) {
        FILE *fp;
        char *buf = NULL;
        size_t len = 0, size = 0, got;
        const char *error;
        spad_puzzle *p;
        spad_analysis *a;

        if (!strcmp(argv[i], "-v")) {
            verbose = true;
            continue;
        }
        fp = fopen(argv[i], "rb");
        if (!fp) {
            fprintf(stderr, "%s: unable to open\n", argv[i]);
            return 1;
        }
        do {
            size = len + 65536;
            buf = sresize(buf, size + 1, char);
            got = fread(buf + len, 1, size - len, fp);
            len += got;
        } while (got);
        fclose(fp);
        while (len && isspace((unsigned char)buf[len-1]))
            len--;
        buf[len] = '\0';

        p = spad_decode(buf, &error);
        sfree(buf);
        if (!p) {
            printf("%s: %s\n", argv[i], error);
            continue;
        }
        a = spad_analyse(p);
        printf("%s: %s: %s", argv[i], p->title ? p->title : "",
               verdicts[spad_verify(p, a, 4000000)]);
        for (j = 0; verbose && j < a->nrules; j++)
            printf("%s%s", j ? ", " : " (", spad_rule_name(a->rules[j]));
        puts(verbose && a->nrules ? ")" : "");
        spad_analysis_free(a);
        spad_free(p);
    }
    return 0;
}
#endif

/* vim: set shiftwidth=4 tabstop=8: */

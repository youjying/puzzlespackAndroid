/*
 * sudokupad-internal.h: declarations shared by the parts of the
 * SudokuPad player.
 *
 *  - sudokupad.c        the puzzle back end: play, drawing, generation
 *  - sudokupad-data.c   decodes SudokuPad and f-puzzles data
 *  - sudokupad-rules.c  works out the rules from the drawing and text
 *  - sudokupad-solve.c  constraint solver and checker
 *
 * contrib/sudokupad-rules.md lists the rules that are understood.
 */

#ifndef SUDOKUPAD_INTERNAL_H
#define SUDOKUPAD_INTERNAL_H

#include "puzzles.h"

/* Largest grid accepted, and widest margin outside it, in cells. */
#define SPAD_MAXSIZE 40
#define SPAD_MAXMARGIN 4

/* Digits run from 0 to SPAD_MAXDIGIT. */
#define SPAD_MAXDIGIT 15

/* ----------------------------------------------------------------------
 * sudokupad-data.c: the puzzle as drawn.
 */

typedef struct spad_colour {
    unsigned char r, g, b, a;          /* a==0 means don't draw */
} spad_colour;

enum { SPAD_UNDERLAY, SPAD_LINE, SPAD_ARROW, SPAD_CAGE, SPAD_OVERLAY };

/*
 * One drawn thing. All positions are in cells, x to the right and y
 * down, with (0,0) at the top left corner of the grid.
 */
typedef struct spad_shape {
    int kind;
    /* Bounding box, including line widths */
    float x0, y0, x1, y1;

    /* Lines and arrows: polylines, one after another */
    int npts, nsub;
    float *pts;                        /* x,y pairs */
    int *sub;                          /* index of each one's first point */
    bool closed;
    float thickness;                   /* also of a box's border */
    spad_colour colour;                /* of the line */
    spad_colour fill;                  /* inside of a box, or closed line */
    float headlen;                     /* arrows */
    bool over;                         /* drawn above the grid's lines */

    /* Underlays and overlays */
    float cx, cy, w, h;
    float angle;                       /* degrees */
    bool rounded;
    spad_colour border;
    char *text;                        /* UTF-8, or NULL */
    float fontsize;                    /* in cells */
    spad_colour textcolour;

    /* Cages: also use text, colour */
    int ncells, *cells;
    bool unique, hidden;
    int cagestyle;                     /* SPAD_CAGE_* */
} spad_shape;

enum { SPAD_CAGE_KILLER, SPAD_CAGE_BOX, SPAD_CAGE_REGION, SPAD_CAGE_NONE };

typedef struct spad_foglink {
    int ntrig, *trig;
    int neffect, *effect;
} spad_foglink;

/* Constraints that the data states outright (f-puzzles data does). */
typedef struct spad_stated {
    char rule[24];                     /* f-puzzles name */
    int ncells, *cells;
    int nend, *end;                    /* arrow circle, clone's twin */
    char *value;                       /* or NULL */
    int dx, dy;                        /* little killers */
} spad_stated;

typedef struct spad_puzzle {
    int w, h;
    int ml, mt, mr, mb;                /* margins, in cells */
    int *region;                       /* per cell; -1 for none */
    int nregions;
    signed char *given;                /* per cell; -1 for none */
    char **giventext;                  /* odd givens we can't treat as digits */

    int nshapes, shapesize;
    spad_shape *shapes;                /* in drawing order */

    bool fog;
    bool *foglight;                    /* per cell */
    int nfoglinks;                     /* -1 if there is no linking */
    spad_foglink *foglinks;

    char *title, *author, *rules, *msgcorrect;
    signed char *solution;             /* per cell, -1 unknown; or NULL */
    bool norowcol;
    bool antiknight, antiking, nonconsecutive, disjoint;
    bool negative_xv, negative_ratio, negative_diff;
    bool diag_down, diag_up;

    int nstated, statedsize;
    spad_stated *stated;
} spad_puzzle;

/*
 * Decode a payload ("scl...", "ctc...", "fpuz(zles)..."). On failure
 * return NULL and set *error to a static string.
 */
spad_puzzle *spad_decode(const char *payload, const char **error);
void spad_free(spad_puzzle *p);

/* Whether a string looks like a payload rather than parameters. */
bool spad_is_payload(const char *s);

/* Turn plain ASCII JSON into a payload. */
char *spad_encode(const char *json);

/* For debugging: the text inside a payload. */
char *spad_unpack(const char *payload, const char **error);

/* ----------------------------------------------------------------------
 * sudokupad-solve.c: constraints between cells.
 *
 * A model has one variable per grid cell, and may have extra ones after
 * those for hidden quantities (such as the signed value of a digit on a
 * cold thermometer). Values are 0 to SPAD_MAXVALUE, and sets of them are
 * bitmasks.
 */

#define SPAD_MAXVALUE 31
typedef unsigned long spad_mask;       /* at least 32 bits */

enum {
    /* All different. If k is nonzero the cells also hold every digit
     * the model has. */
    SPC_ALLDIFF,
    /* table[a] is the set of values cells[1] may have if cells[0] is a */
    SPC_PAIR,
    /* The sum of coef[i] * cells[i] is k */
    SPC_SUM,
    /* Consecutive digits in any order, without repeats */
    SPC_RENBAN,
    /* cells[2...] are strictly between cells[0] and cells[1] */
    SPC_BETWEEN,
    /* cells[2...] are outside the range from cells[0] to cells[1], which
     * differ by at least k */
    SPC_LOCKOUT,
    /* The digits seg[] all appear, repeated ones that often */
    SPC_CONTAINS,
    /* A digit that appears does so exactly as often as its value */
    SPC_COUNTING,
    /* Reading along a row or column: digits between the lowest and the
     * highest digit sum to k */
    SPC_SANDWICH,
    /* The first X cells sum to k, where X is the first digit */
    SPC_XSUM,
    /* k digits are higher than all before them */
    SPC_SKYSCRAPER,
    /* If cells[seg[0]] is X, the Xth cell is k */
    SPC_INDEX,
    /* Splits into runs of cells that each sum to k */
    SPC_NLINE,
    /* Splits into runs of seg[i] cells, all with the same sum */
    SPC_EQUALSUMS,
    /* The cells after the first two sum to the number that the first two
     * make, read in one order or the other */
    SPC_SPLITPEA,
    /* The cells hold two sets of n/2 consecutive digits, in any order */
    SPC_DOUBLERENBAN,
    /* At least one cell has a value in each of the sets table[0..k-1] */
    SPC_CLASSES,
    /* The first seg[0] cells hold the same digits as the rest */
    SPC_SAMESET,
    /* All values are in the set table[0] */
    SPC_DOMAIN,
    /* The product of the cells is k */
    SPC_PRODUCT,
    /* Neighbours along the line all differ by the same amount */
    SPC_SAMEDIFF,
    /* If cells[0] is k, then cells[i] is seg[i-1] for some i > 0 */
    SPC_IMPLIES,
    /* Four cells of a 2x2 square aren't a chequerboard of odd and even */
    SPC_NOTCHEQUER,
    SPC_NTYPES
};

typedef struct spad_con {
    int type;
    int n, *cells;
    int k;
    int *coef;                         /* SPC_SUM */
    int ntable;
    spad_mask *table;
    int nseg, *seg;
    int rule;                          /* what the player calls it */
    unsigned *neq;                     /* filled in by spad_solve */
} spad_con;

typedef struct spad_model {
    int ncells;
    int mindigit, maxdigit;
    spad_mask *domain;                 /* 0 for cells that aren't used */
    int ncons, consize;
    spad_con *cons;
    bool prepared;                     /* the neq fields are filled in */
} spad_model;

spad_model *spad_model_new(int ncells, int mindigit, int maxdigit);
void spad_model_free(spad_model *m);
/* Add an extra variable and return its number. */
int spad_model_var(spad_model *m, spad_mask domain);

/*
 * Add a constraint. The cells are copied. The pointer is valid until
 * the next one is added; use it to set the optional parts.
 */
spad_con *spad_add(spad_model *m, int type, int n, const int *cells, int k,
                   int rule);
void spad_set_table(spad_con *c, int n, const spad_mask *table);
void spad_set_coef(spad_con *c, const int *coef);
void spad_set_seg(spad_con *c, int n, const int *seg);
/* Remove constraints from number n on. */
void spad_truncate(spad_model *m, int n);

/*
 * Could the constraint still be satisfied, given the digits placed so
 * far (-1 for empty)? With every cell filled this is an exact check.
 */
bool spad_con_ok(const spad_model *m, const spad_con *c,
                 const signed char *grid);

enum { SPAD_SOLVE_NONE, SPAD_SOLVE_UNIQUE, SPAD_SOLVE_MANY,
       SPAD_SOLVE_GAVEUP };

/*
 * Solve. 'grid' (one entry per variable) has the digits known so far,
 * and receives a solution, or if there is none or more than one,
 * whatever can be deduced without guessing. maxwork limits the search;
 * 0 means no guessing at all, and then the answer is SPAD_SOLVE_GAVEUP
 * if deduction alone isn't enough. If rs is not NULL, guesses are made
 * at random and the first solution is reported as unique.
 */
int spad_solve(spad_model *m, signed char *grid, long maxwork,
               random_state *rs);

/* ----------------------------------------------------------------------
 * sudokupad-rules.c: from drawing to constraints.
 */

typedef struct spad_analysis {
    spad_model *model;
    int nrules;
    int *rules;                        /* rule numbers, in order found */
    int leftover;                      /* drawn things not accounted for */
} spad_analysis;

spad_analysis *spad_analyse(const spad_puzzle *p);
void spad_analysis_free(spad_analysis *a);
const char *spad_rule_name(int rule);
int spad_rule_count(void);

/*
 * Solve the puzzle from its givens with the rules we know. The answer is
 * SPAD_SOLVE_UNIQUE if they are enough: one solution, and the same as the
 * one in the data if that has one. SPAD_SOLVE_NONE means a contradiction.
 */
int spad_verify(const spad_puzzle *p, const spad_analysis *a, long maxwork);

#endif

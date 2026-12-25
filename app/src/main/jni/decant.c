/*
 * decant.c: sort coloured dots into tubes, one colour per tube.
 *
 * Each tube holds up to 'cap' dots stacked from the bottom. A move
 * pours the run of same-coloured dots on top of one tube into another
 * tube, as many as fit, provided the destination is empty or has the
 * same colour on top. The puzzle is solved when every tube is either
 * empty or full of a single colour.
 *
 * Difficulty is measured by how easy it is to go wrong: the generator
 * explores the position graph, marks every position from which the
 * puzzle can no longer be finished, and then follows random shortest
 * solutions counting 'critical decisions' - positions with a choice of
 * moves where at least one of the choices is a dead end. Long unbroken
 * runs of critical decisions make a puzzle harder. Forced moves (only
 * one sensible option) neither count nor break a run.
 *
 * The 'hidden' option conceals every dot below the top of its tube
 * until it is uncovered. That makes the puzzle a game of partial
 * information: it can require guessing, so it is off by default and
 * labelled as such.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <ctype.h>
#ifdef NO_TGMATH_H
#  include <math.h>
#else
#  include <tgmath.h>
#endif

#include "puzzles.h"

#define MAXCOLOURS 12
#define MAXCAP 8
#define MAXTUBES 20

/* Upper bound on positions the exact analysis may visit. */
#define EXACT_LIMIT 300000
/* Visited-position limits for the depth-first fallback solver. */
#define SOLVE_LIMIT 400000
#define PROBE_LIMIT 3000
#define DFS_MAXDEPTH 2000
/* Swaps tried per dot when mixing up a layout known to be solvable. */
#define MIX_SWAPS 4
/* Unsolvable random layouts to accept before using mixed_layout(). */
#define MAX_FAILURES 500
/* Random shortest solutions sampled per puzzle by the difficulty score. */
#define NWALKS 16

/*
 * Difficulty is relative to the puzzle size: how hard a layout can be
 * depends heavily on the number of spare tubes (with one spare, every
 * solvable layout is tough; with two, most are gentle). So for each
 * level the generator makes 'cands' solvable candidates, ranks them by
 * difficulty score, and keeps the one at position 'rank' (1 = hardest).
 */
#define DIFFLIST(A)                             \
    A(EASY,Easy,e,3,3)                          \
    A(NORMAL,Normal,n,3,2)                      \
    A(MEDIUM,Medium,m,2,1)                      \
    A(HARD,Hard,h,4,1)                          \
    A(EXTREME,Extreme,x,8,1)                    \
    A(IMPOSSIBLE,Impossible,i,16,1)
#define ENUM(upper,title,lower,cands,rank) DIFF_ ## upper,
#define TITLE(upper,title,lower,cands,rank) #title,
#define ENCODE(upper,title,lower,cands,rank) #lower
#define CONFIG(upper,title,lower,cands,rank) ":" #title
#define CANDS(upper,title,lower,cands,rank) cands,
#define RANK(upper,title,lower,cands,rank) rank,
enum { DIFFLIST(ENUM) DIFFCOUNT };
static char const *const decant_diffnames[] = { DIFFLIST(TITLE) };
static char const decant_diffchars[] = DIFFLIST(ENCODE);
#define DIFFCONFIG DIFFLIST(CONFIG)
static const int decant_diffcands[] = { DIFFLIST(CANDS) };
static const int decant_diffrank[] = { DIFFLIST(RANK) };
#define MAXCANDS 16

enum {
    COL_BACKGROUND,
    COL_TUBE,
    COL_OUTLINE,
    COL_SELECTED,
    COL_CURSOR,
    COL_HINT,
    COL_HIDDEN,
    COL_HIDDEN_TEXT,
    COL_DOT_OUTLINE,
    COL_FLASH,
    COL_DOT_1,
    COL_DOT_2,
    COL_DOT_3,
    COL_DOT_4,
    COL_DOT_5,
    COL_DOT_6,
    COL_DOT_7,
    COL_DOT_8,
    COL_DOT_9,
    COL_DOT_10,
    COL_DOT_11,
    COL_DOT_12,
    NCOLOURS
};

struct game_params {
    int ncolours, ntubes, cap;
    bool hidden;
    int diff;
};

/* Data fixed for the lifetime of one puzzle, shared between states. */
struct decant_shared {
    int refcount;
    unsigned char *init;              /* starting tubes, as in a state */
    int par;                          /* target moves, or -1 if none */
    bool par_exact;                   /* par is a proven minimum */
};

/*
 * A solution from Solve, shown one pour at a time as a hint. Shared
 * between the states that are following it.
 */
struct decant_soln {
    int refcount;
    int nmoves;
    int *moves;                       /* source, destination pairs */
};

struct game_state {
    int ncolours, ntubes, cap;
    bool hidden;
    /*
     * tubes[t*cap + i] is the colour (1..ncolours) of the i-th dot from
     * the bottom of tube t, or 0 above the top. nhidden[t] dots at the
     * bottom of tube t are still concealed.
     */
    unsigned char *tubes;
    unsigned char *nhidden;
    int moves;
    bool completed, cheated;
    struct decant_shared *sh;
    /* Solve's solution, if the player is still following it, and the
     * index of the next pour in it. */
    struct decant_soln *soln;
    int solnpos;
};

static game_params *default_params(void)
{
    game_params *ret = snew(game_params);

    ret->ncolours = 6;
    ret->ntubes = 8;
    ret->cap = 4;
    ret->hidden = false;
    ret->diff = DIFF_MEDIUM;

    return ret;
}

/*
 * Each preset size gets a submenu offering every difficulty level.
 * Sizes with one spare tube are the tightest; tall tubes (5 dots) give
 * longer runs to manage; hidden dots is the luck-based variant.
 */
static const struct {
    int ntubes, ncolours, cap;
    bool hidden;
} decant_presets[] = {
    { 5, 3, 4, false },
    { 6, 4, 4, false },
    { 6, 5, 4, false },
    { 8, 6, 4, false },
    { 9, 7, 4, false },
    { 11, 9, 4, false },
    { 12, 10, 4, false },
    { 12, 11, 4, false },
    { 14, 12, 4, false },
    { 7, 5, 5, false },
    { 10, 8, 5, false },
    { 8, 6, 4, true },
    { 12, 10, 4, true },
};

static struct preset_menu *game_preset_menu(void)
{
    struct preset_menu *menu = preset_menu_new();
    int i, j;

    for (i = 0; i < lenof(decant_presets); i++) {
        char buf[80];
        struct preset_menu *sub;
        int n;

        n = sprintf(buf, "%d tubes, %d colours",
                    decant_presets[i].ntubes, decant_presets[i].ncolours);
        if (decant_presets[i].cap != 4)
            n += sprintf(buf + n, ", %d dots each", decant_presets[i].cap);
        if (decant_presets[i].hidden)
            sprintf(buf + n, ", hidden dots");
        sub = preset_menu_add_submenu(menu, dupstr(buf));
        for (j = 0; j < DIFFCOUNT; j++) {
            game_params *p = default_params();
            p->ntubes = decant_presets[i].ntubes;
            p->ncolours = decant_presets[i].ncolours;
            p->cap = decant_presets[i].cap;
            p->hidden = decant_presets[i].hidden;
            p->diff = j;
            preset_menu_add_preset(sub, dupstr(decant_diffnames[j]), p);
        }
    }
    return menu;
}

static void free_params(game_params *params)
{
    sfree(params);
}

static game_params *dup_params(const game_params *params)
{
    game_params *ret = snew(game_params);
    *ret = *params;                    /* structure copy */
    return ret;
}

/*
 * Parameter string: c<colours>t<tubes>k<capacity>, then optionally 'h'
 * for hidden dots and d<difficulty letter>. Any order is accepted.
 */
static void decode_params(game_params *params, char const *string)
{
    const char *p = string;

    /* Absence of 'h' means no hidden dots, whatever *params said before. */
    params->hidden = false;

    while (*p) {
        char c = *p++;
        if (c == 'c' || c == 't' || c == 'k') {
            int n = atoi(p);
            while (isdigit((unsigned char)*p))
                p++;
            if (c == 'c')
                params->ncolours = n;
            else if (c == 't')
                params->ntubes = n;
            else
                params->cap = n;
        } else if (c == 'h') {
            params->hidden = true;
        } else if (c == 'd') {
            int i;
            params->diff = DIFFCOUNT;  /* invalid unless recognised */
            for (i = 0; i < DIFFCOUNT; i++)
                if (*p == decant_diffchars[i])
                    params->diff = i;
            if (*p)
                p++;
        }
    }
}

static char *encode_params(const game_params *params, bool full)
{
    char buf[80];
    int n = sprintf(buf, "c%dt%dk%d", params->ncolours, params->ntubes,
                    params->cap);

    if (params->hidden)
        n += sprintf(buf + n, "h");
    if (full)
        sprintf(buf + n, "d%c", decant_diffchars[params->diff]);
    return dupstr(buf);
}

static config_item *game_configure(const game_params *params)
{
    config_item *ret = snewn(6, config_item);
    char buf[80];

    ret[0].name = "Colours";
    ret[0].type = C_STRING;
    sprintf(buf, "%d", params->ncolours);
    ret[0].u.string.sval = dupstr(buf);

    ret[1].name = "Tubes";
    ret[1].type = C_STRING;
    sprintf(buf, "%d", params->ntubes);
    ret[1].u.string.sval = dupstr(buf);

    ret[2].name = "Dots per tube";
    ret[2].type = C_STRING;
    sprintf(buf, "%d", params->cap);
    ret[2].u.string.sval = dupstr(buf);

    ret[3].name = "Hidden dots (needs luck)";
    ret[3].type = C_BOOLEAN;
    ret[3].u.boolean.bval = params->hidden;

    ret[4].name = "Difficulty";
    ret[4].type = C_CHOICES;
    ret[4].u.choices.choicenames = DIFFCONFIG;
    ret[4].u.choices.selected = params->diff;

    ret[5].name = NULL;
    ret[5].type = C_END;

    return ret;
}

static game_params *custom_params(const config_item *cfg)
{
    game_params *ret = snew(game_params);

    ret->ncolours = atoi(cfg[0].u.string.sval);
    ret->ntubes = atoi(cfg[1].u.string.sval);
    ret->cap = atoi(cfg[2].u.string.sval);
    ret->hidden = cfg[3].u.boolean.bval;
    ret->diff = cfg[4].u.choices.selected;

    return ret;
}

static const char *validate_params(const game_params *params, bool full)
{
    if (params->ncolours < 2)
        return "Need at least two colours";
    if (params->ncolours > MAXCOLOURS)
        return "At most 12 colours are supported";
    if (params->cap < 2)
        return "Tubes must hold at least two dots";
    if (params->cap > MAXCAP)
        return "Tubes can hold at most 8 dots";
    if (params->ntubes < params->ncolours + 1)
        return "Need at least one more tube than colours";
    if (params->ntubes > MAXTUBES)
        return "At most 20 tubes are supported";
    if (full && (params->diff < 0 || params->diff >= DIFFCOUNT))
        return "Unknown difficulty level";
    return NULL;
}

/* ----------------------------------------------------------------------
 * Positions as byte arrays: ntubes rows of cap bytes, bottom first,
 * 0 above the top of each tube.
 */

struct decant_dims {
    int ntubes, cap, keylen;
};

static int tube_len(const unsigned char *t, int cap)
{
    int l = 0;
    while (l < cap && t[l])
        l++;
    return l;
}

/* Length of the same-coloured run on top of a tube of length len. */
static int top_run(const unsigned char *t, int len)
{
    int run = 1;
    if (len == 0)
        return 0;
    while (run < len && t[len - 1 - run] == t[len - 1])
        run++;
    return run;
}

/*
 * How many dots a pour from tube s to tube d would move: 0 if it is not
 * allowed. If skip_pointless, also refuse to pour a tube that holds a
 * single colour into an empty tube, which can never help.
 */
static int pour_amount(const struct decant_dims *dm, const unsigned char *g,
                       int s, int d, bool skip_pointless)
{
    const unsigned char *ts = g + s * dm->cap, *td = g + d * dm->cap;
    int ls, ld, run;

    if (s == d)
        return 0;
    ls = tube_len(ts, dm->cap);
    ld = tube_len(td, dm->cap);
    if (ls == 0 || ld == dm->cap)
        return 0;
    if (ld > 0 && td[ld - 1] != ts[ls - 1])
        return 0;
    run = top_run(ts, ls);
    if (skip_pointless && ld == 0 && run == ls)
        return 0;
    return min(run, dm->cap - ld);
}

static void do_pour(const struct decant_dims *dm, unsigned char *g,
                    int s, int d, int amount)
{
    unsigned char *ts = g + s * dm->cap, *td = g + d * dm->cap;
    int ls = tube_len(ts, dm->cap), ld = tube_len(td, dm->cap);
    int i;

    for (i = 0; i < amount; i++) {
        td[ld + i] = ts[ls - 1 - i];
        ts[ls - 1 - i] = 0;
    }
}

static bool is_solved(const struct decant_dims *dm, const unsigned char *g)
{
    int t;
    for (t = 0; t < dm->ntubes; t++) {
        const unsigned char *tt = g + t * dm->cap;
        int l = tube_len(tt, dm->cap);
        if (l != 0 && (l != dm->cap || top_run(tt, l) != l))
            return false;
    }
    return true;
}

/*
 * Canonical form: tubes sorted, since which tube holds what doesn't
 * matter to the solver. ntubes is small, so insertion sort.
 */
static void canonicalise(const struct decant_dims *dm, unsigned char *out,
                         const unsigned char *in)
{
    int i, j, cap = dm->cap;
    unsigned char tmp[MAXCAP];

    memcpy(out, in, dm->keylen);
    for (i = 1; i < dm->ntubes; i++) {
        memcpy(tmp, out + i * cap, cap);
        for (j = i; j > 0 && memcmp(out + (j - 1) * cap, tmp, cap) > 0; j--)
            memcpy(out + j * cap, out + (j - 1) * cap, cap);
        memcpy(out + j * cap, tmp, cap);
    }
}

/* ----------------------------------------------------------------------
 * A hash set of fixed-length keys, indexed in insertion order.
 */

struct decant_set {
    int keylen;
    unsigned char *pool;
    int n, poolsize;
    int *table, tsize;                 /* tsize is a power of 2 */
};

static void set_init(struct decant_set *s, int keylen)
{
    int i;
    s->keylen = keylen;
    s->n = 0;
    s->poolsize = 1024;
    s->pool = snewn(s->poolsize * keylen, unsigned char);
    s->tsize = 4096;
    s->table = snewn(s->tsize, int);
    for (i = 0; i < s->tsize; i++)
        s->table[i] = -1;
}

static void set_free(struct decant_set *s)
{
    sfree(s->pool);
    sfree(s->table);
}

static unsigned set_hash(const unsigned char *k, int len)
{
    unsigned h = 2166136261U;
    int i;
    for (i = 0; i < len; i++) {
        h ^= k[i];
        h *= 16777619U;
    }
    return h;
}

static const unsigned char *set_key(const struct decant_set *s, int i)
{
    return s->pool + (size_t)i * s->keylen;
}

static int set_find(const struct decant_set *s, const unsigned char *k)
{
    unsigned h = set_hash(k, s->keylen) & (s->tsize - 1);
    while (s->table[h] >= 0) {
        if (!memcmp(set_key(s, s->table[h]), k, s->keylen))
            return s->table[h];
        h = (h + 1) & (s->tsize - 1);
    }
    return -1;
}

/* Returns the key's index, adding it if new (and setting *added). */
static int set_add(struct decant_set *s, const unsigned char *k, bool *added)
{
    unsigned h;

    if (s->n * 2 >= s->tsize) {
        int i;
        sfree(s->table);
        s->tsize *= 2;
        s->table = snewn(s->tsize, int);
        for (i = 0; i < s->tsize; i++)
            s->table[i] = -1;
        for (i = 0; i < s->n; i++) {
            h = set_hash(set_key(s, i), s->keylen) & (s->tsize - 1);
            while (s->table[h] >= 0)
                h = (h + 1) & (s->tsize - 1);
            s->table[h] = i;
        }
    }

    h = set_hash(k, s->keylen) & (s->tsize - 1);
    while (s->table[h] >= 0) {
        if (!memcmp(set_key(s, s->table[h]), k, s->keylen)) {
            *added = false;
            return s->table[h];
        }
        h = (h + 1) & (s->tsize - 1);
    }

    if (s->n >= s->poolsize) {
        s->poolsize = s->poolsize * 3 / 2;
        s->pool = sresize(s->pool, (size_t)s->poolsize * s->keylen,
                          unsigned char);
    }
    memcpy(s->pool + (size_t)s->n * s->keylen, k, s->keylen);
    s->table[h] = s->n;
    *added = true;
    return s->n++;
}

/* ----------------------------------------------------------------------
 * Exact analysis: explore every position reachable from the start
 * (up to a limit), then compute each position's distance to a solved
 * position, or -1 if it can no longer be solved.
 */

struct decant_graph {
    struct decant_set set;
    int *estart, *eto;                 /* successors of i: eto[estart[i]..
                                        * estart[i+1]) */
    int *dist;
};

static void graph_free(struct decant_graph *gr)
{
    set_free(&gr->set);
    sfree(gr->estart);
    sfree(gr->eto);
    sfree(gr->dist);
}

static bool explore(const struct decant_dims *dm, const unsigned char *start,
                    int limit, struct decant_graph *gr)
{
    unsigned char cur[MAXTUBES * MAXCAP], tmp[MAXTUBES * MAXCAP];
    unsigned char key[MAXTUBES * MAXCAP];
    int i, s, d, n, ne = 0, ecap = 4096, scap = 1024;
    int *rstart, *rto, *queue, qh, qt;
    bool added;

    set_init(&gr->set, dm->keylen);
    gr->estart = snewn(scap, int);
    gr->eto = snewn(ecap, int);
    gr->dist = NULL;

    canonicalise(dm, key, start);
    set_add(&gr->set, key, &added);

    for (i = 0; i < gr->set.n; i++) {
        int first = ne;
        if (i + 2 > scap) {
            scap = scap * 3 / 2 + 2;
            gr->estart = sresize(gr->estart, scap, int);
        }
        gr->estart[i] = ne;
        memcpy(cur, set_key(&gr->set, i), dm->keylen);
        if (is_solved(dm, cur))
            continue;
        for (s = 0; s < dm->ntubes; s++) {
            for (d = 0; d < dm->ntubes; d++) {
                int amount = pour_amount(dm, cur, s, d, true), idx, e;
                if (!amount)
                    continue;
                memcpy(tmp, cur, dm->keylen);
                do_pour(dm, tmp, s, d, amount);
                canonicalise(dm, key, tmp);
                idx = set_add(&gr->set, key, &added);
                if (gr->set.n > limit) {
                    graph_free(gr);
                    return false;
                }
                for (e = first; e < ne; e++)
                    if (gr->eto[e] == idx)
                        break;
                if (e < ne || idx == i)
                    continue;          /* equivalent to a move we have */
                if (ne >= ecap) {
                    ecap = ecap * 3 / 2;
                    gr->eto = sresize(gr->eto, ecap, int);
                }
                gr->eto[ne++] = idx;
            }
        }
    }
    n = gr->set.n;
    gr->estart[n] = ne;

    /* Reverse the edges, then search backwards from the solved positions. */
    rstart = snewn(n + 1, int);
    rto = snewn(ne > 0 ? ne : 1, int);
    for (i = 0; i <= n; i++)
        rstart[i] = 0;
    for (i = 0; i < ne; i++)
        rstart[gr->eto[i] + 1]++;
    for (i = 0; i < n; i++)
        rstart[i + 1] += rstart[i];
    {
        int *fill = snewn(n, int);
        for (i = 0; i < n; i++)
            fill[i] = rstart[i];
        for (i = 0; i < n; i++) {
            int e;
            for (e = gr->estart[i]; e < gr->estart[i + 1]; e++)
                rto[fill[gr->eto[e]]++] = i;
        }
        sfree(fill);
    }

    gr->dist = snewn(n, int);
    queue = snewn(n, int);
    qh = qt = 0;
    for (i = 0; i < n; i++) {
        gr->dist[i] = -1;
        if (is_solved(dm, set_key(&gr->set, i))) {
            gr->dist[i] = 0;
            queue[qt++] = i;
        }
    }
    while (qh < qt) {
        int v = queue[qh++], e;
        for (e = rstart[v]; e < rstart[v + 1]; e++) {
            int p = rto[e];
            if (gr->dist[p] < 0) {
                gr->dist[p] = gr->dist[v] + 1;
                queue[qt++] = p;
            }
        }
    }
    sfree(queue);
    sfree(rstart);
    sfree(rto);
    return true;
}

/* ----------------------------------------------------------------------
 * Depth-first solver, for positions too big to explore exactly. Tries
 * promising pours first. Returns the number of moves found (writing
 * source/destination pairs to moves[]), DFS_DEAD if the search was
 * exhaustive and found nothing, or DFS_UNKNOWN if it hit a limit.
 */

#define DFS_DEAD (-1)
#define DFS_UNKNOWN (-2)

struct dfs_frame {
    unsigned char g[MAXTUBES * MAXCAP];
    short moves[MAXTUBES * (MAXTUBES - 1)];
    int nmoves, next;
};

static int pour_priority(const struct decant_dims *dm, const unsigned char *g,
                         int s, int d, int amount)
{
    const unsigned char *ts = g + s * dm->cap, *td = g + d * dm->cap;
    int ls = tube_len(ts, dm->cap), ld = tube_len(td, dm->cap);
    int pri = 0;

    if (ld > 0) {
        pri += 4;
        if (ld + amount == dm->cap && top_run(td, ld) == ld)
            pri += 4;                  /* completes a tube */
    }
    if (amount == top_run(ts, ls))
        pri += 2;                      /* moves the whole run */
    if (amount == ls)
        pri += 1;                      /* empties the source */
    return pri;
}

static int dfs_solve(const struct decant_dims *dm, const unsigned char *start,
                     int nodelimit, int *moves, int maxmoves)
{
    struct decant_set seen;
    struct dfs_frame *stack;
    unsigned char key[MAXTUBES * MAXCAP];
    int depth, result = DFS_DEAD, maxdepth = min(DFS_MAXDEPTH, maxmoves);
    bool added, truncated = false;

    set_init(&seen, dm->keylen);
    stack = snewn(maxdepth + 1, struct dfs_frame);

    canonicalise(dm, key, start);
    set_add(&seen, key, &added);
    memcpy(stack[0].g, start, dm->keylen);
    stack[0].nmoves = -1;              /* moves not generated yet */
    depth = 0;

    while (depth >= 0) {
        struct dfs_frame *f = &stack[depth];

        if (f->nmoves < 0) {
            int s, d, i, j, pri[MAXTUBES * (MAXTUBES - 1)];
            if (is_solved(dm, f->g)) {
                result = depth;
                for (i = 0; i < depth; i++) {
                    int m = stack[i].moves[stack[i].next - 1];
                    moves[2 * i] = m / MAXTUBES;
                    moves[2 * i + 1] = m % MAXTUBES;
                }
                break;
            }
            f->nmoves = 0;
            f->next = 0;
            for (s = 0; s < dm->ntubes; s++)
                for (d = 0; d < dm->ntubes; d++) {
                    int amount = pour_amount(dm, f->g, s, d, true), p;
                    if (!amount)
                        continue;
                    p = pour_priority(dm, f->g, s, d, amount);
                    /* insertion sort, highest priority first */
                    for (j = f->nmoves; j > 0 && pri[j - 1] < p; j--) {
                        pri[j] = pri[j - 1];
                        f->moves[j] = f->moves[j - 1];
                    }
                    pri[j] = p;
                    f->moves[j] = s * MAXTUBES + d;
                    f->nmoves++;
                }
        }

        if (f->next >= f->nmoves || depth >= maxdepth) {
            if (depth >= maxdepth)
                truncated = true;
            depth--;
            continue;
        }

        {
            int m = f->moves[f->next++], s = m / MAXTUBES, d = m % MAXTUBES;
            struct dfs_frame *nf = &stack[depth + 1];
            memcpy(nf->g, f->g, dm->keylen);
            do_pour(dm, nf->g, s, d, pour_amount(dm, f->g, s, d, true));
            canonicalise(dm, key, nf->g);
            set_add(&seen, key, &added);
            if (!added)
                continue;
            if (seen.n > nodelimit) {
                result = DFS_UNKNOWN;
                break;
            }
            nf->nmoves = -1;
            depth++;
        }
    }

    if (result == DFS_DEAD && truncated)
        result = DFS_UNKNOWN;
    set_free(&seen);
    sfree(stack);
    return result;
}

/* ----------------------------------------------------------------------
 * Difficulty analysis.
 */

struct decant_analysis {
    bool solvable, exact;
    int par;                           /* shortest (or found) solution */
    int nstates;                       /* positions explored, if exact */
    double score;                      /* difficulty score */
    double streak, crit;               /* mean longest run, mean count */
};

/*
 * Account for one position on a solution path. ntotal is the number of
 * distinct moves available, ndead how many of them lead to positions
 * that can no longer be solved.
 */
struct walk_tally {
    int streak, maxstreak, crit;
    double weight;
};

static void tally(struct walk_tally *w, int ntotal, int ndead)
{
    if (ntotal <= 1)
        return;                        /* forced: neither counts nor breaks */
    if (ndead > 0) {
        w->streak++;
        w->crit++;
        w->weight += (double)ndead / ntotal;
        if (w->streak > w->maxstreak)
            w->maxstreak = w->streak;
    } else {
        w->streak = 0;                 /* a free choice breaks the run */
    }
}

static double walk_score(const struct walk_tally *w)
{
    return 2.0 * w->maxstreak + w->weight;
}

static bool analyse_exact(const struct decant_dims *dm,
                          const unsigned char *start, random_state *rs,
                          struct decant_analysis *an)
{
    struct decant_graph gr;
    int k;

    if (!explore(dm, start, EXACT_LIMIT, &gr))
        return false;

    an->exact = true;
    an->nstates = gr.set.n;
    an->par = gr.dist[0];
    an->solvable = (gr.dist[0] >= 0);
    an->score = an->streak = an->crit = 0;

    for (k = 0; an->solvable && k < NWALKS; k++) {
        struct walk_tally w = { 0, 0, 0, 0.0 };
        int cur = 0;
        while (gr.dist[cur] > 0) {
            int e, ntotal = 0, ndead = 0, ngood = 0, pick, next = -1;
            for (e = gr.estart[cur]; e < gr.estart[cur + 1]; e++) {
                int dd = gr.dist[gr.eto[e]];
                ntotal++;
                if (dd < 0)
                    ndead++;
                else if (dd == gr.dist[cur] - 1)
                    ngood++;
            }
            tally(&w, ntotal, ndead);
            assert(ngood > 0);
            pick = random_upto(rs, ngood);
            for (e = gr.estart[cur]; e < gr.estart[cur + 1]; e++)
                if (gr.dist[gr.eto[e]] == gr.dist[cur] - 1 && pick-- == 0) {
                    next = gr.eto[e];
                    break;
                }
            cur = next;
        }
        an->score += walk_score(&w);
        an->streak += w.maxstreak;
        an->crit += w.crit;
    }
    if (an->solvable) {
        an->score /= NWALKS;
        an->streak /= NWALKS;
        an->crit /= NWALKS;
    }
    graph_free(&gr);
    return true;
}

/*
 * Approximate analysis for big puzzles: one depth-first solution, with
 * a bounded search from each alternative move along it to look for
 * dead ends. Moves the bounded search can't decide count as safe, so
 * this under-estimates difficulty rather than over-estimating it.
 */
static void analyse_approx(const struct decant_dims *dm,
                           const unsigned char *start,
                           struct decant_analysis *an)
{
    int *path = snewn(2 * DFS_MAXDEPTH, int);
    int *probe = snewn(2 * DFS_MAXDEPTH, int);
    unsigned char g[MAXTUBES * MAXCAP], tmp[MAXTUBES * MAXCAP];
    unsigned char keys[MAXTUBES * (MAXTUBES - 1)][MAXTUBES * MAXCAP];
    struct walk_tally w = { 0, 0, 0, 0.0 };
    int len, i, s, d;

    an->exact = false;
    an->nstates = 0;
    an->score = an->streak = an->crit = 0;
    len = dfs_solve(dm, start, SOLVE_LIMIT, path, DFS_MAXDEPTH);
    an->solvable = (len >= 0);
    an->par = len;
    if (len < 0)
        goto done;

    memcpy(g, start, dm->keylen);
    for (i = 0; i < len; i++) {
        int ntotal = 0, ndead = 0, k;
        for (s = 0; s < dm->ntubes; s++)
            for (d = 0; d < dm->ntubes; d++) {
                int amount = pour_amount(dm, g, s, d, true);
                if (!amount)
                    continue;
                memcpy(tmp, g, dm->keylen);
                do_pour(dm, tmp, s, d, amount);
                canonicalise(dm, keys[ntotal], tmp);
                for (k = 0; k < ntotal; k++)
                    if (!memcmp(keys[k], keys[ntotal], dm->keylen))
                        break;
                if (k < ntotal)
                    continue;          /* same as an earlier option */
                ntotal++;
                if (s == path[2 * i] && d == path[2 * i + 1])
                    continue;          /* the move we know works */
                if (dfs_solve(dm, tmp, PROBE_LIMIT, probe,
                              DFS_MAXDEPTH) == DFS_DEAD)
                    ndead++;
            }
        tally(&w, ntotal, ndead);
        do_pour(dm, g, path[2 * i], path[2 * i + 1],
                pour_amount(dm, g, path[2 * i], path[2 * i + 1], true));
    }
    an->score = walk_score(&w);
    an->streak = w.maxstreak;
    an->crit = w.crit;

  done:
    sfree(path);
    sfree(probe);
}

static void analyse(const struct decant_dims *dm, const unsigned char *start,
                    random_state *rs, struct decant_analysis *an)
{
    if (!analyse_exact(dm, start, rs, an))
        analyse_approx(dm, start, an);
}

/* ----------------------------------------------------------------------
 * Generation.
 */

static void random_layout(const game_params *params, random_state *rs,
                          unsigned char *g)
{
    int n = params->ncolours * params->cap, i, c, t;
    unsigned char dots[MAXCOLOURS * MAXCAP];
    bool trivial;

    do {
        for (i = 0; i < n; i++)
            dots[i] = 1 + i / params->cap;
        shuffle(dots, n, sizeof(*dots), rs);
        memset(g, 0, params->ntubes * params->cap);
        memcpy(g, dots, n);            /* fill the first ncolours tubes */

        /* Reject layouts with a tube that is already finished. */
        trivial = false;
        for (t = 0; t < params->ncolours; t++) {
            const unsigned char *tt = g + t * params->cap;
            for (c = 1; c < params->cap && tt[c] == tt[0]; c++);
            if (c == params->cap)
                trivial = true;
        }
    } while (trivial);
}

/*
 * Make a layout that is certain to be solvable, by starting from a
 * solved position and making random pours backwards until the spare
 * tubes are empty again.
 *
 * Undoing a pour from s to d takes j dots off d and puts them on s. For
 * the forward pour to be legal and to move exactly those j dots, s must
 * have been empty or have had a different colour on top, and d must be
 * left empty or with the same colour on top.
 */
static void reverse_layout(const game_params *params, random_state *rs,
                           unsigned char *g)
{
    struct decant_dims dm;
    int cap = params->cap, nt = params->ntubes, nc = params->ncolours;
    int maxsteps = 20 * nc * cap;
    int moves[MAXTUBES * MAXTUBES * MAXCAP], perm[MAXTUBES];
    unsigned char w[MAXTUBES * MAXCAP];
    int step, s, d, j, t, n;
    bool found = false;

    dm.ntubes = nt;
    dm.cap = cap;
    dm.keylen = nt * cap;

  restart:
    memset(w, 0, dm.keylen);
    for (t = 0; t < nc; t++)
        memset(w + t * cap, t + 1, cap);

    for (step = 1; step <= maxsteps; step++) {
        n = 0;
        for (d = 0; d < nt; d++) {
            const unsigned char *td = w + d * cap;
            int ld = tube_len(td, cap), run = top_run(td, ld);
            for (s = 0; s < nt; s++) {
                const unsigned char *ts = w + s * cap;
                int ls = tube_len(ts, cap);
                if (s == d || ld == 0 ||
                    (ls > 0 && ts[ls - 1] == td[ld - 1]))
                    continue;
                for (j = 1; j <= run && j <= cap - ls; j++) {
                    if (j == run && run < ld)
                        continue;      /* would uncover another colour */
                    if (j == ld && ls == 0)
                        continue;      /* just swaps two tubes */
                    moves[n++] = (s * MAXTUBES + d) * (MAXCAP + 1) + j;
                }
            }
        }
        if (n == 0)
            break;
        n = moves[random_upto(rs, n)];
        j = n % (MAXCAP + 1);
        n /= MAXCAP + 1;
        do_pour(&dm, w, n % MAXTUBES, n / MAXTUBES, j);

        /* If this is a complete layout, it's the best one so far. */
        n = 0;
        for (t = 0; t < nt; t++) {
            const unsigned char *tt = w + t * cap;
            int l = tube_len(tt, cap);
            if (l == cap && top_run(tt, l) < l)
                perm[n++] = t;
            else if (l > 0)
                break;                 /* part full, or already finished */
        }
        if (t == nt) {
            assert(n == nc);
            shuffle(perm, n, sizeof(*perm), rs);
            memset(g, 0, dm.keylen);
            for (t = 0; t < n; t++)
                memcpy(g + t * cap, w + perm[t] * cap, cap);
            found = true;
        }
    }
    if (!found)
        goto restart;
}

/*
 * Make a random solvable layout for sizes where nearly every random
 * layout is unsolvable. Backwards pours alone leave the dots poorly
 * mixed, which makes for easy puzzles, so use them only as a starting
 * point: then swap random pairs of dots, keeping each swap that leaves
 * the puzzle solvable. In the long run that visits all the solvable
 * layouts it can reach equally often, so the result resembles what
 * random_layout() would have found eventually.
 */
static void mixed_layout(const game_params *params, random_state *rs,
                         unsigned char *g)
{
    struct decant_dims dm;
    int cap = params->cap, n = params->ncolours * cap;
    int *moves = snewn(2 * DFS_MAXDEPTH, int);
    int i;

    dm.ntubes = params->ntubes;
    dm.cap = cap;
    dm.keylen = dm.ntubes * cap;

    reverse_layout(params, rs, g);
    for (i = 0; i < MIX_SWAPS * n; i++) {
        int a = random_upto(rs, n), b = random_upto(rs, n);
        unsigned char ca = g[a], cb = g[b];

        if (ca == cb)
            continue;
        g[a] = cb;
        g[b] = ca;
        if (top_run(g + a / cap * cap, cap) == cap ||
            top_run(g + b / cap * cap, cap) == cap ||
            dfs_solve(&dm, g, PROBE_LIMIT, moves, DFS_MAXDEPTH) < 0) {
            g[a] = ca;
            g[b] = cb;
        }
    }
    sfree(moves);
}

static char *encode_desc(const game_params *params, const unsigned char *g,
                         int par, bool par_exact)
{
    int len = params->ntubes * (params->cap + 1) + 20, t, i;
    char *desc = snewn(len, char), *p = desc;

    for (t = 0; t < params->ntubes; t++) {
        if (t > 0)
            *p++ = ',';
        for (i = 0; i < params->cap && g[t * params->cap + i]; i++)
            *p++ = 'a' + g[t * params->cap + i] - 1;
    }
    if (par >= 0)
        p += sprintf(p, ":%s%d", par_exact ? "" : "~", par);
    *p = '\0';
    return desc;
}

static char *new_game_desc(const game_params *params, random_state *rs,
                           char **aux, bool interactive)
{
    struct decant_dims dm;
    unsigned char g[MAXCANDS][MAXTUBES * MAXCAP];
    struct decant_analysis an[MAXCANDS];
    int order[MAXCANDS], found = 0, failures = 0, i, j, pick;
    int want = decant_diffcands[params->diff];

    assert(want <= MAXCANDS);
    dm.ntubes = params->ntubes;
    dm.cap = params->cap;
    dm.keylen = dm.ntubes * dm.cap;

    while (found < want) {
        if (failures < MAX_FAILURES)
            random_layout(params, rs, g[found]);
        else
            mixed_layout(params, rs, g[found]);
        analyse(&dm, g[found], rs, &an[found]);
        if (an[found].solvable)
            found++;
        else
            failures++;
    }

    /* Rank the candidates, hardest first (stable, so deterministic). */
    for (i = 0; i < found; i++) {
        for (j = i; j > 0 && an[order[j - 1]].score < an[i].score; j--)
            order[j] = order[j - 1];
        order[j] = i;
    }
    pick = order[decant_diffrank[params->diff] - 1];

    return encode_desc(params, g[pick], an[pick].par, an[pick].exact);
}

static const char *validate_desc(const game_params *params, const char *desc)
{
    int counts[MAXCOLOURS + 1], t = 0, l = 0, i;
    const char *p = desc;

    for (i = 0; i <= MAXCOLOURS; i++)
        counts[i] = 0;

    while (*p && *p != ':') {
        if (*p == ',') {
            if (++t >= params->ntubes)
                return "Too many tubes in game description";
            l = 0;
        } else if (*p >= 'a' && *p < 'a' + params->ncolours) {
            if (++l > params->cap)
                return "Too many dots in one tube";
            counts[*p - 'a' + 1]++;
        } else {
            return "Unexpected character in game description";
        }
        p++;
    }
    if (t != params->ntubes - 1)
        return "Too few tubes in game description";
    for (i = 1; i <= params->ncolours; i++)
        if (counts[i] != params->cap)
            return "Each colour must appear exactly once per dot in a tube";
    if (*p == ':') {
        int par = 0;
        p++;
        if (*p == '~')
            p++;
        if (!isdigit((unsigned char)*p))
            return "Expected a number of moves after ':'";
        while (isdigit((unsigned char)*p)) {
            par = par * 10 + (*p++ - '0');
            if (par > 100000)
                return "Number of moves out of range";
        }
        if (*p)
            return "Unexpected data after number of moves";
    }
    return NULL;
}

static game_state *new_game(midend *me, const game_params *params,
                            const char *desc)
{
    game_state *state = snew(game_state);
    int n = params->ntubes * params->cap, t = 0, l = 0;
    const char *p = desc;

    state->ncolours = params->ncolours;
    state->ntubes = params->ntubes;
    state->cap = params->cap;
    state->hidden = params->hidden;
    state->tubes = snewn(n, unsigned char);
    state->nhidden = snewn(params->ntubes, unsigned char);
    memset(state->tubes, 0, n);
    state->moves = 0;
    state->completed = state->cheated = false;
    state->soln = NULL;
    state->solnpos = 0;

    for (; *p && *p != ':'; p++) {
        if (*p == ',') {
            t++;
            l = 0;
        } else {
            state->tubes[t * params->cap + l++] = *p - 'a' + 1;
        }
    }

    state->sh = snew(struct decant_shared);
    state->sh->refcount = 1;
    state->sh->init = snewn(n, unsigned char);
    memcpy(state->sh->init, state->tubes, n);
    state->sh->par = -1;
    state->sh->par_exact = false;
    if (*p == ':') {
        p++;
        state->sh->par_exact = (*p != '~');
        if (*p == '~')
            p++;
        state->sh->par = atoi(p);
    }

    for (t = 0; t < params->ntubes; t++) {
        int len = tube_len(state->tubes + t * params->cap, params->cap);
        state->nhidden[t] = (params->hidden && len > 0) ? len - 1 : 0;
    }

    return state;
}

static game_state *dup_game(const game_state *state)
{
    game_state *ret = snew(game_state);
    int n = state->ntubes * state->cap;

    *ret = *state;                     /* structure copy */
    ret->tubes = snewn(n, unsigned char);
    memcpy(ret->tubes, state->tubes, n);
    ret->nhidden = snewn(state->ntubes, unsigned char);
    memcpy(ret->nhidden, state->nhidden, state->ntubes);
    ret->sh->refcount++;
    if (ret->soln)
        ret->soln->refcount++;

    return ret;
}

static void soln_drop(game_state *state)
{
    if (state->soln && --state->soln->refcount <= 0) {
        sfree(state->soln->moves);
        sfree(state->soln);
    }
    state->soln = NULL;
    state->solnpos = 0;
}

static void free_game(game_state *state)
{
    if (--state->sh->refcount <= 0) {
        sfree(state->sh->init);
        sfree(state->sh);
    }
    soln_drop(state);
    sfree(state->tubes);
    sfree(state->nhidden);
    sfree(state);
}

static void state_dims(const game_state *state, struct decant_dims *dm)
{
    dm->ntubes = state->ntubes;
    dm->cap = state->cap;
    dm->keylen = state->ntubes * state->cap;
}

/*
 * Find a solution from g, as a move string fragment ";s,d;s,d...".
 * Uses the exact search (shortest solution) when the position is small
 * enough, otherwise the depth-first solver. Returns NULL if there is
 * none.
 */
static char *solution_moves(const struct decant_dims *dm,
                            const unsigned char *start)
{
    struct decant_graph gr;
    int *moves = snewn(2 * DFS_MAXDEPTH, int), n = 0, i;
    unsigned char g[MAXTUBES * MAXCAP], tmp[MAXTUBES * MAXCAP];
    unsigned char key[MAXTUBES * MAXCAP];
    char *ret, *p;

    if (explore(dm, start, EXACT_LIMIT, &gr)) {
        if (gr.dist[0] < 0) {
            n = -1;
        } else {
            int cur = 0;
            memcpy(g, start, dm->keylen);
            while (gr.dist[cur] > 0 && n < DFS_MAXDEPTH) {
                int s, d, next = -1;
                for (s = 0; s < dm->ntubes && next < 0; s++)
                    for (d = 0; d < dm->ntubes && next < 0; d++) {
                        int amount = pour_amount(dm, g, s, d, true), idx;
                        if (!amount)
                            continue;
                        memcpy(tmp, g, dm->keylen);
                        do_pour(dm, tmp, s, d, amount);
                        canonicalise(dm, key, tmp);
                        idx = set_find(&gr.set, key);
                        if (idx >= 0 && gr.dist[idx] == gr.dist[cur] - 1) {
                            next = idx;
                            moves[2 * n] = s;
                            moves[2 * n + 1] = d;
                            n++;
                            memcpy(g, tmp, dm->keylen);
                        }
                    }
                assert(next >= 0);
                cur = next;
            }
        }
        graph_free(&gr);
    } else {
        n = dfs_solve(dm, start, SOLVE_LIMIT, moves, DFS_MAXDEPTH);
    }

    if (n < 0) {
        sfree(moves);
        return NULL;
    }
    ret = snewn(n * 8 + 1, char);
    p = ret;
    for (i = 0; i < n; i++)
        p += sprintf(p, ";%d,%d", moves[2 * i], moves[2 * i + 1]);
    *p = '\0';
    sfree(moves);
    return ret;
}

static char *solve_game(const game_state *state, const game_state *currstate,
                        const char *aux, const char **error)
{
    struct decant_dims dm;
    char *moves, *ret;

    state_dims(currstate, &dm);
    moves = solution_moves(&dm, currstate->tubes);
    if (moves) {
        ret = snewn(strlen(moves) + 2, char);
        sprintf(ret, "S%s", moves);
    } else {
        /* The current position is stuck; solve from the start instead. */
        moves = solution_moves(&dm, currstate->sh->init);
        if (!moves) {
            *error = "No solution found";
            return NULL;
        }
        ret = snewn(strlen(moves) + 3, char);
        sprintf(ret, "SR%s", moves);
    }
    sfree(moves);
    return ret;
}

static bool game_can_format_as_text_now(const game_params *params)
{
    return true;
}

static char *game_text_format(const game_state *state)
{
    int t, i, cap = state->cap;
    char *ret = snewn(state->ntubes * (cap + 8) + 1, char), *p = ret;

    for (t = 0; t < state->ntubes; t++) {
        p += sprintf(p, "%2d: ", t + 1);
        for (i = 0; i < cap && state->tubes[t * cap + i]; i++)
            *p++ = (i < state->nhidden[t] ? '?' :
                    'a' + state->tubes[t * cap + i] - 1);
        *p++ = '\n';
    }
    *p = '\0';
    return ret;
}

/* ----------------------------------------------------------------------
 * User interface.
 */

struct game_ui {
    int sel;                           /* selected tube, or -1 */
    int dragfrom;                      /* tube a mouse press picked up */
    int cur;                           /* keyboard cursor tube */
    bool cur_visible;
};

static game_ui *new_ui(const game_state *state)
{
    game_ui *ui = snew(game_ui);
    ui->sel = ui->dragfrom = -1;
    ui->cur = 0;
    ui->cur_visible = getenv_bool("PUZZLES_SHOW_CURSOR", false);
    return ui;
}

static void free_ui(game_ui *ui)
{
    sfree(ui);
}

#ifdef ANDROID
static void android_cursor_visibility(game_ui *ui, int visible)
{
    ui->cur_visible = visible;
}
#endif

static int state_tube_len(const game_state *state, int t)
{
    return tube_len(state->tubes + t * state->cap, state->cap);
}

/*
 * The Android port's mid-end expects changed_state to report whether
 * the puzzle has just been completed (to show its completion dialog),
 * and may pass a NULL ui.
 */
#ifdef ANDROID
static bool game_changed_state(game_ui *ui, const game_state *oldstate,
                               const game_state *newstate)
#else
static void game_changed_state(game_ui *ui, const game_state *oldstate,
                               const game_state *newstate)
#endif
{
    if (ui) {
        if (ui->sel >= 0 && (newstate->completed ||
                             state_tube_len(newstate, ui->sel) == 0))
            ui->sel = -1;
        ui->dragfrom = -1;
    }
#ifdef ANDROID
    return newstate->completed && !newstate->cheated && oldstate &&
        !oldstate->completed;
#endif
}

static const char *current_key_label(const game_ui *ui,
                                     const game_state *state, int button)
{
    if (IS_CURSOR_SELECT(button) && !state->completed) {
        if (ui->sel < 0)
            return state_tube_len(state, ui->cur) > 0 ? "Pick" : "";
        return ui->sel == ui->cur ? "Cancel" : "Pour";
    }
    return "";
}

/* Layout, in terms of the tile size (the width of one tube). */
#define TILESIZE (ds->tilesize)
#define GAP_OF(ts) ((ts) / 3)
#define BORDER_OF(ts) ((ts) / 2)
#define CELLH_OF(ts, cap) ((ts) * ((cap) + 1) + (ts) / 4)
#define NROWS(ntubes) ((ntubes) > 8 ? 2 : 1)
#define NCOLS(ntubes) (((ntubes) + NROWS(ntubes) - 1) / NROWS(ntubes))
#define PREFERRED_TILESIZE 36
#define FLASH_TIME 0.6F
#define FLASH_FRAME 0.1F

struct game_drawstate {
    int tilesize;
    bool started;
    int ntubes, cap;
    unsigned char *app;                /* per tube: APPSIZE bytes */
    char *status;
};

/* Per-tube appearance: cap dot bytes, then lift count, then flags. */
#define APPSIZE (MAXCAP + 2)
#define DOT_HIDDEN 0xFF
#define F_SELECTED 1
#define F_CURSOR 2
#define F_FLASH 4
#define F_HINT_FROM 8
#define F_HINT_TO 16

static void cell_origin(int ts, int ntubes, int cap, int t, int *x, int *y)
{
    int ncols = NCOLS(ntubes);
    *x = BORDER_OF(ts) + (t % ncols) * (ts + GAP_OF(ts));
    *y = BORDER_OF(ts) + (t / ncols) * (CELLH_OF(ts, cap) + GAP_OF(ts));
}

static int tube_at(const game_drawstate *ds, int x, int y)
{
    int t, ts = TILESIZE, gap = GAP_OF(ts);
    for (t = 0; t < ds->ntubes; t++) {
        int x0, y0;
        cell_origin(ts, ds->ntubes, ds->cap, t, &x0, &y0);
        if (x >= x0 - gap / 2 && x < x0 + ts + gap - gap / 2 &&
            y >= y0 - gap / 2 && y < y0 + CELLH_OF(ts, ds->cap) + gap - gap / 2)
            return t;
    }
    return -1;
}

static char *click_tube(const game_state *state, game_ui *ui, int t,
                        bool mouse)
{
    struct decant_dims dm;
    int s = ui->sel;

    ui->dragfrom = -1;
    if (t < 0 || state->completed) {
        if (s >= 0) {
            ui->sel = -1;
            return MOVE_UI_UPDATE;
        }
        return MOVE_NO_EFFECT;
    }
    if (s < 0) {
        if (state_tube_len(state, t) == 0)
            return MOVE_NO_EFFECT;
        ui->sel = t;
        if (mouse)
            ui->dragfrom = t;
        return MOVE_UI_UPDATE;
    }
    if (s == t) {
        ui->sel = -1;
        return MOVE_UI_UPDATE;
    }
    state_dims(state, &dm);
    if (pour_amount(&dm, state->tubes, s, t, false) > 0) {
        char buf[40];
        ui->sel = -1;
        sprintf(buf, "M%d,%d", s, t);
        return dupstr(buf);
    }
    /* Can't pour there: pick up the clicked tube instead, if possible. */
    ui->sel = (state_tube_len(state, t) > 0) ? t : -1;
    if (mouse && ui->sel >= 0)
        ui->dragfrom = t;
    return MOVE_UI_UPDATE;
}

static char *interpret_move(const game_state *state, game_ui *ui,
                            const game_drawstate *ds,
                            int x, int y, int button)
{
    int ncols = NCOLS(state->ntubes);

    button = STRIP_BUTTON_MODIFIERS(button);

    if (IS_CURSOR_MOVE(button)) {
        int c = ui->cur;
        if (button == CURSOR_LEFT && c % ncols > 0)
            c--;
        else if (button == CURSOR_RIGHT && c % ncols < ncols - 1 &&
                 c + 1 < state->ntubes)
            c++;
        else if (button == CURSOR_UP && c - ncols >= 0)
            c -= ncols;
        else if (button == CURSOR_DOWN && c + ncols < state->ntubes)
            c += ncols;
        if (c == ui->cur && ui->cur_visible)
            return MOVE_NO_EFFECT;
        ui->cur = c;
        ui->cur_visible = true;
        return MOVE_UI_UPDATE;
    }

    if (IS_CURSOR_SELECT(button)) {
        if (!ui->cur_visible) {
            ui->cur_visible = true;
            return MOVE_UI_UPDATE;
        }
        return click_tube(state, ui, ui->cur, false);
    }

    if (button == LEFT_BUTTON || button == RIGHT_BUTTON) {
        int t = tube_at(ds, x, y);
        ui->cur_visible = false;
        if (t >= 0)
            ui->cur = t;
        return click_tube(state, ui, t, true);
    }

    if (button == LEFT_RELEASE || button == RIGHT_RELEASE) {
        int t = tube_at(ds, x, y), from = ui->dragfrom;
        ui->dragfrom = -1;
        if (from >= 0 && t >= 0 && t != from && ui->sel == from)
            return click_tube(state, ui, t, false);
        return MOVE_NO_EFFECT;
    }

    if (button == LEFT_DRAG || button == RIGHT_DRAG)
        return MOVE_NO_EFFECT;

    return MOVE_UNUSED;
}

/* Apply a pour to a state being built by execute_move. */
static bool apply_pour(game_state *ret, int s, int d)
{
    struct decant_dims dm;
    int amount, len;

    if (s < 0 || s >= ret->ntubes || d < 0 || d >= ret->ntubes)
        return false;
    state_dims(ret, &dm);
    amount = pour_amount(&dm, ret->tubes, s, d, false);
    if (!amount)
        return false;
    do_pour(&dm, ret->tubes, s, d, amount);
    len = state_tube_len(ret, s);
    if (ret->nhidden[s] > 0 && ret->nhidden[s] > len - 1)
        ret->nhidden[s] = len > 0 ? len - 1 : 0;
    ret->moves++;
    return true;
}

static game_state *execute_move(const game_state *state, const char *move)
{
    game_state *ret = dup_game(state);
    struct decant_dims dm;
    int s, d, n;

    state_dims(state, &dm);

    if (move[0] == 'M') {
        if (sscanf(move + 1, "%d,%d%n", &s, &d, &n) != 2 || move[1 + n] ||
            !apply_pour(ret, s, d))
            goto bad;
        /* Following the hint advances it; any other pour abandons it. */
        if (ret->soln) {
            int *m = ret->soln->moves + 2 * ret->solnpos;
            if (ret->solnpos < ret->soln->nmoves && m[0] == s && m[1] == d) {
                if (++ret->solnpos >= ret->soln->nmoves)
                    soln_drop(ret);
            } else {
                soln_drop(ret);
            }
        }
    } else if (move[0] == 'S') {
        /*
         * "S[R];s,d;s,d...": a solution to show as hints, from the
         * current position or (with R) from the start, which it first
         * resets to. The pours are checked here but not made.
         */
        const char *p = move + 1;
        unsigned char *g = snewn(dm.keylen, unsigned char);
        struct decant_soln *sol = snew(struct decant_soln);
        int count = 0;

        for (n = 0; move[n]; n++)
            if (move[n] == ';')
                count++;
        sol->moves = snewn(2 * count + 2, int);
        sol->nmoves = 0;
        sol->refcount = 1;

        if (*p == 'R') {
            memcpy(ret->tubes, state->sh->init, dm.keylen);
            for (s = 0; s < ret->ntubes; s++) {
                int len = state_tube_len(ret, s);
                ret->nhidden[s] = (ret->hidden && len > 0) ? len - 1 : 0;
            }
            ret->completed = false;
            ret->moves = 0;
            p++;
        }
        memcpy(g, ret->tubes, dm.keylen);
        while (*p == ';') {
            int amount;
            if (sscanf(p + 1, "%d,%d%n", &s, &d, &n) != 2 ||
                s < 0 || s >= dm.ntubes || d < 0 || d >= dm.ntubes ||
                !(amount = pour_amount(&dm, g, s, d, false)))
                break;
            do_pour(&dm, g, s, d, amount);
            sol->moves[2 * sol->nmoves] = s;
            sol->moves[2 * sol->nmoves + 1] = d;
            sol->nmoves++;
            p += 1 + n;
        }
        sfree(g);
        if (*p) {
            sfree(sol->moves);
            sfree(sol);
            goto bad;
        }
        soln_drop(ret);
        if (sol->nmoves > 0) {
            ret->soln = sol;
            ret->solnpos = 0;
        } else {
            sfree(sol->moves);
            sfree(sol);
        }
        /* The hints give everything away, so stop hiding dots. */
        memset(ret->nhidden, 0, ret->ntubes);
        ret->cheated = true;
    } else {
        goto bad;
    }

    if (is_solved(&dm, ret->tubes)) {
        ret->completed = true;
        memset(ret->nhidden, 0, ret->ntubes);
    }
    return ret;

  bad:
    free_game(ret);
    return NULL;
}

/* ----------------------------------------------------------------------
 * Drawing.
 */

static void board_size(int ts, int ntubes, int cap, int *x, int *y)
{
    int ncols = NCOLS(ntubes), nrows = NROWS(ntubes);

    *x = 2 * BORDER_OF(ts) + ncols * ts + (ncols - 1) * GAP_OF(ts);
    *y = 2 * BORDER_OF(ts) + nrows * CELLH_OF(ts, cap) +
        (nrows - 1) * GAP_OF(ts);
}

static void game_compute_size(const game_params *params, int tilesize,
                              const game_ui *ui, int *x, int *y)
{
    board_size(tilesize, params->ntubes, params->cap, x, y);
}

static void game_set_size(drawing *dr, game_drawstate *ds,
                          const game_params *params, int tilesize)
{
    ds->tilesize = tilesize;
}

static float *game_colours(frontend *fe, int *ncolours)
{
    static const float dots[MAXCOLOURS][3] = {
        { 0.90F, 0.10F, 0.10F },      /* red */
        { 0.15F, 0.35F, 0.95F },      /* blue */
        { 0.10F, 0.70F, 0.15F },      /* green */
        { 1.00F, 0.90F, 0.10F },      /* yellow */
        { 1.00F, 0.55F, 0.00F },      /* orange */
        { 0.55F, 0.20F, 0.80F },      /* purple */
        { 0.25F, 0.85F, 0.90F },      /* cyan */
        { 1.00F, 0.55F, 0.80F },      /* pink */
        { 0.55F, 0.33F, 0.15F },      /* brown */
        { 0.65F, 0.95F, 0.35F },      /* lime */
        { 0.10F, 0.10F, 0.45F },      /* navy */
        { 0.15F, 0.15F, 0.15F },      /* black */
    };
    float *ret = snewn(3 * NCOLOURS, float);
    int i;

    frontend_default_colour(fe, &ret[COL_BACKGROUND * 3]);
    for (i = 0; i < 3; i++) {
        float bg = ret[COL_BACKGROUND * 3 + i];
        ret[COL_TUBE * 3 + i] = bg + (1.0F - bg) * 0.6F;
        ret[COL_OUTLINE * 3 + i] = 0.25F;
        ret[COL_HIDDEN * 3 + i] = 0.55F;
        ret[COL_HIDDEN_TEXT * 3 + i] = 1.0F;
        ret[COL_DOT_OUTLINE * 3 + i] = 0.2F;
    }
    /* The tubes are nearly white already, so flash them gold. */
    ret[COL_FLASH * 3 + 0] = 1.0F;
    ret[COL_FLASH * 3 + 1] = 0.82F;
    ret[COL_FLASH * 3 + 2] = 0.2F;
    ret[COL_HINT * 3 + 0] = 0.1F;
    ret[COL_HINT * 3 + 1] = 0.75F;
    ret[COL_HINT * 3 + 2] = 0.25F;
    ret[COL_SELECTED * 3 + 0] = 1.0F;
    ret[COL_SELECTED * 3 + 1] = 0.75F;
    ret[COL_SELECTED * 3 + 2] = 0.0F;
    ret[COL_CURSOR * 3 + 0] = 0.1F;
    ret[COL_CURSOR * 3 + 1] = 0.4F;
    ret[COL_CURSOR * 3 + 2] = 1.0F;
    for (i = 0; i < MAXCOLOURS; i++) {
        ret[(COL_DOT_1 + i) * 3 + 0] = dots[i][0];
        ret[(COL_DOT_1 + i) * 3 + 1] = dots[i][1];
        ret[(COL_DOT_1 + i) * 3 + 2] = dots[i][2];
    }

    *ncolours = NCOLOURS;
    return ret;
}

static game_drawstate *game_new_drawstate(drawing *dr, const game_state *state)
{
    struct game_drawstate *ds = snew(struct game_drawstate);

    ds->tilesize = 0;
    ds->started = false;
    ds->ntubes = state->ntubes;
    ds->cap = state->cap;
    ds->app = snewn(state->ntubes * APPSIZE, unsigned char);
    memset(ds->app, 0, state->ntubes * APPSIZE);
    ds->status = NULL;

    return ds;
}

static void game_free_drawstate(drawing *dr, game_drawstate *ds)
{
    sfree(ds->app);
    sfree(ds->status);
    sfree(ds);
}

static void draw_tube(drawing *dr, game_drawstate *ds, int t,
                      const unsigned char *app)
{
    int ts = TILESIZE, gap = GAP_OF(ts), cap = ds->cap;
    int x0, y0, cx0, cy0, cw, ch, i;
    int lx, rx, ty, by, r, coords[2 * 16], np = 0;
    int lift = app[MAXCAP], flags = app[MAXCAP + 1];

    cell_origin(ts, ds->ntubes, cap, t, &x0, &y0);
    cx0 = x0 - gap / 2;
    cy0 = y0 - gap / 2;
    cw = ts + gap;
    ch = CELLH_OF(ts, cap) + gap;

    clip(dr, cx0, cy0, cw, ch);
    draw_rect(dr, cx0, cy0, cw, ch, COL_BACKGROUND);

    if (flags & F_CURSOR) {
        draw_rect_outline(dr, cx0 + 1, cy0 + 1, cw - 2, ch - 2, COL_CURSOR);
        draw_rect_outline(dr, cx0 + 2, cy0 + 2, cw - 4, ch - 4, COL_CURSOR);
    }

    /* The tube: straight sides and a rounded bottom. */
    lx = x0 + ts / 10;
    rx = x0 + ts - ts / 10;
    ty = y0 + ts * 3 / 4;
    by = y0 + CELLH_OF(ts, cap) - ts / 8;
    r = (rx - lx) / 2;
    coords[np++] = lx;
    coords[np++] = ty;
    for (i = 0; i <= 6; i++) {
        double a = PI - PI * i / 6;
        coords[np++] = (int)((lx + rx) / 2.0 + r * cos(a));
        coords[np++] = (int)(by - r + r * sin(a));
    }
    coords[np++] = rx;
    coords[np++] = ty;
    if (flags & (F_SELECTED | F_HINT_FROM | F_HINT_TO)) {
        /* A halo: the same outline pushed outwards a few pixels. */
        int hcoords[2 * 16], k, hw = max(2, ts / 12), mid = (lx + rx) / 2;
        int hcol = (flags & F_SELECTED) ? COL_SELECTED : COL_HINT;
        for (k = 0; k < np; k += 2) {
            hcoords[k] = coords[k] + (coords[k] < mid ? -hw :
                                      coords[k] > mid ? hw : 0);
            hcoords[k + 1] = coords[k + 1] +
                (k == 0 || k == np - 2 ? -hw : hw);
        }
        draw_polygon(dr, hcoords, np / 2, hcol, hcol);
    }
    draw_polygon(dr, coords, np / 2, (flags & F_FLASH) ? COL_FLASH : COL_TUBE,
                 COL_OUTLINE);

    /*
     * Hint arrows above the tube mouth: pointing up out of the tube to
     * pour from, and down into the tube to pour into.
     */
    if (flags & (F_HINT_FROM | F_HINT_TO)) {
        int ax[6], cx = x0 + ts / 2, top = y0 + ts / 10, bot = ty - ts / 10;
        int hw2 = ts / 4;
        if (flags & F_HINT_TO) {
            ax[0] = cx - hw2; ax[1] = top;
            ax[2] = cx + hw2; ax[3] = top;
            ax[4] = cx;       ax[5] = bot;
        } else {
            ax[0] = cx - hw2; ax[1] = bot;
            ax[2] = cx + hw2; ax[3] = bot;
            ax[4] = cx;       ax[5] = top;
        }
        draw_polygon(dr, ax, 3, COL_HINT, COL_OUTLINE);
    }

    /* The dots, bottom first; the lifted run is drawn raised. */
    {
        int len = 0;
        while (len < cap && app[len])
            len++;
        for (i = 0; i < len; i++) {
            int cx = x0 + ts / 2;
            int cy = y0 + ts + (cap - 1 - i) * ts + ts / 2;
            int rad = ts * 9 / 25;
            if (i >= len - lift)
                cy -= ts * 3 / 4;
            if (app[i] == DOT_HIDDEN) {
                draw_circle(dr, cx, cy, rad, COL_HIDDEN, COL_DOT_OUTLINE);
                draw_text(dr, cx, cy, FONT_VARIABLE, ts / 2,
                          ALIGN_HCENTRE | ALIGN_VCENTRE, COL_HIDDEN_TEXT, "?");
            } else {
                draw_circle(dr, cx, cy, rad, COL_DOT_1 + app[i] - 1,
                            COL_DOT_OUTLINE);
            }
        }
    }

    unclip(dr);
    draw_update(dr, cx0, cy0, cw, ch);
}

static void game_redraw(drawing *dr, game_drawstate *ds,
                        const game_state *oldstate, const game_state *state,
                        int dir, const game_ui *ui,
                        float animtime, float flashtime)
{
    unsigned char app[APPSIZE];
    int t, i, cap = state->cap;
    bool flash = (flashtime > 0 &&
                  (int)(flashtime / FLASH_FRAME) % 2 == 0);
    char buf[100];

    if (!ds->started) {
        int w, h;
        board_size(ds->tilesize, state->ntubes, state->cap, &w, &h);
        draw_rect(dr, 0, 0, w, h, COL_BACKGROUND);
        draw_update(dr, 0, 0, w, h);
    }

    for (t = 0; t < state->ntubes; t++) {
        const unsigned char *tt = state->tubes + t * cap;
        int len = tube_len(tt, cap);

        memset(app, 0, sizeof(app));
        for (i = 0; i < len; i++)
            app[i] = (i < state->nhidden[t]) ? DOT_HIDDEN : tt[i];
        if (ui->sel == t) {
            /* Lift only dots the player can see: a concealed dot of the
             * same colour will pour too, but mustn't be given away. */
            app[MAXCAP] = min(top_run(tt, len), len - state->nhidden[t]);
            app[MAXCAP + 1] |= F_SELECTED;
        }
        if (ui->cur_visible && ui->cur == t)
            app[MAXCAP + 1] |= F_CURSOR;
        if (flash)
            app[MAXCAP + 1] |= F_FLASH;
        if (state->soln && !state->completed) {
            const int *m = state->soln->moves + 2 * state->solnpos;
            if (m[0] == t)
                app[MAXCAP + 1] |= F_HINT_FROM;
            if (m[1] == t)
                app[MAXCAP + 1] |= F_HINT_TO;
        }

        if (!ds->started || memcmp(app, ds->app + t * APPSIZE, APPSIZE)) {
            draw_tube(dr, ds, t, app);
            memcpy(ds->app + t * APPSIZE, app, APPSIZE);
        }
    }
    ds->started = true;

    if (state->completed && state->cheated)
        sprintf(buf, "Solved with help in %d moves.", state->moves);
    else if (state->soln)
        sprintf(buf, "Hint: pour tube %d into tube %d (%d to go)",
                state->soln->moves[2 * state->solnpos] + 1,
                state->soln->moves[2 * state->solnpos + 1] + 1,
                state->soln->nmoves - state->solnpos);
    else if (state->completed && state->sh->par >= 0)
        sprintf(buf, "%s in %d moves (par %d).",
                state->moves <= state->sh->par ? "PERFECT! Solved" : "Solved",
                state->moves, state->sh->par);
    else if (state->completed)
        sprintf(buf, "Solved in %d moves.", state->moves);
    else if (state->sh->par >= 0)
        sprintf(buf, "Moves: %d   %s: %d", state->moves,
                state->sh->par_exact ? "Par" : "Target", state->sh->par);
    else
        sprintf(buf, "Moves: %d", state->moves);
    if (!ds->status || strcmp(buf, ds->status)) {
        status_bar(dr, buf);
        sfree(ds->status);
        ds->status = dupstr(buf);
    }
}

static float game_anim_length(const game_state *oldstate,
                              const game_state *newstate, int dir,
                              game_ui *ui)
{
    return 0.0F;
}

static float game_flash_length(const game_state *oldstate,
                               const game_state *newstate, int dir,
                               game_ui *ui)
{
    if (!oldstate->completed && newstate->completed)
        return FLASH_TIME;
    return 0.0F;
}

static void game_get_cursor_location(const game_ui *ui,
                                     const game_drawstate *ds,
                                     const game_state *state,
                                     const game_params *params,
                                     int *x, int *y, int *w, int *h)
{
    if (ui->cur_visible) {
        int ts = TILESIZE;
        cell_origin(ts, state->ntubes, state->cap, ui->cur, x, y);
        *w = ts;
        *h = CELLH_OF(ts, state->cap);
    }
}

static int game_status(const game_state *state)
{
    return state->completed ? +1 : 0;
}

#ifdef COMBINED
#define thegame decant
#endif

const struct game thegame = {
    .name = "Decant",
    .winhelp_topic = "games.decant",
    .htmlhelp_topic = "decant",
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
    .new_ui = new_ui,
    .free_ui = free_ui,
    .changed_state = game_changed_state,
    .current_key_label = current_key_label,
    .interpret_move = interpret_move,
    .execute_move = execute_move,
    .preferred_tilesize = PREFERRED_TILESIZE,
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
#ifdef ANDROID
    .android_cursor_visibility = android_cursor_visibility,
#endif
};

#ifdef STANDALONE_SOLVER

/*
 * decantsolver <params>:<desc>   solve a puzzle and print the moves
 * decantsolver -g N <params>     analyse N random layouts and print
 *                                difficulty statistics (for tuning);
 *                                -r makes them with mixed_layout()
 * decantsolver -t <params>:<desc>
 *                                follow Solve's hints and check they win
 */

#include <time.h>

int main(int argc, char **argv)
{
    game_params *p;
    const char *err;
    char *id = NULL, *desc;
    int gen = 0;
    bool follow = false, reverse = false;

    while (--argc > 0) {
        char *arg = *++argv;
        if (!strcmp(arg, "-t")) {
            follow = true;
        } else if (!strcmp(arg, "-r")) {
            reverse = true;
        } else if (!strcmp(arg, "-g") && argc > 1) {
            gen = atoi(*++argv);
            argc--;
        } else if (*arg == '-') {
            fprintf(stderr, "unrecognised option '%s'\n", arg);
            return 1;
        } else {
            id = arg;
        }
    }
    if (!id) {
        fprintf(stderr, "usage: decantsolver [-t] <params>:<desc>\n"
                "       decantsolver [-r] -g N <params>\n");
        return 1;
    }

    desc = strchr(id, ':');
    if (desc)
        *desc++ = '\0';
    p = default_params();
    decode_params(p, id);
    err = validate_params(p, true);
    if (err) {
        fprintf(stderr, "%s\n", err);
        return 1;
    }

    if (gen > 0) {
        random_state *rs = random_new("decantsolver", 12);
        struct decant_dims dm;
        unsigned char g[MAXTUBES * MAXCAP];
        int i, nsolvable = 0;
        dm.ntubes = p->ntubes;
        dm.cap = p->cap;
        dm.keylen = dm.ntubes * dm.cap;
        printf("%-6s %-5s %8s %4s %7s %7s %7s %7s\n", "layout", "mode",
               "states", "par", "streak", "crit", "score", "secs");
        for (i = 0; i < gen; i++) {
            struct decant_analysis an;
            clock_t t0 = clock();
            if (reverse)
                mixed_layout(p, rs, g);
            else
                random_layout(p, rs, g);
            analyse(&dm, g, rs, &an);
            if (an.solvable)
                nsolvable++;
            printf("%-6d %-5s %8d %4d %7.2f %7.2f %7.2f %7.3f\n", i,
                   an.exact ? "exact" : "dfs", an.nstates, an.par,
                   an.streak, an.crit, an.score,
                   (double)(clock() - t0) / CLOCKS_PER_SEC);
        }
        printf("%d of %d layouts solvable\n", nsolvable, gen);
        random_free(rs);
    } else {
        game_state *s;
        char *move;
        if (!desc) {
            fprintf(stderr, "need a game description to solve\n");
            return 1;
        }
        err = validate_desc(p, desc);
        if (err) {
            fprintf(stderr, "%s\n", err);
            return 1;
        }
        s = new_game(NULL, p, desc);
        move = solve_game(s, s, NULL, &err);
        if (!move) {
            printf("%s\n", err);
        } else if (follow) {
            /* Play the hinted pours through execute_move, as a player
             * following them would, and check that this wins. */
            game_state *t = execute_move(s, move), *u;
            int steps = 0;
            while (t && t->soln) {
                char buf[40];
                sprintf(buf, "M%d,%d", t->soln->moves[2 * t->solnpos],
                        t->soln->moves[2 * t->solnpos + 1]);
                u = execute_move(t, buf);
                free_game(t);
                t = u;
                steps++;
            }
            printf("%s after following %d hints\n",
                   t && t->completed ? "solved" : "NOT SOLVED", steps);
            if (t)
                free_game(t);
            sfree(move);
        } else {
            printf("%s\n", move);
            sfree(move);
        }
        free_game(s);
    }
    free_params(p);
    return 0;
}

#endif

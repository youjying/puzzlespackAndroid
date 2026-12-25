/*
 * sudokupad-solve.c: solver and checker for variant Sudoku.
 *
 * Every kind of constraint is defined in one place, con_possible(),
 * which says whether it can still be met given a set of candidates for
 * each cell. Checking the player's grid, making deductions and searching
 * all use that function, so they can't disagree about a rule. The two
 * commonest kinds, SPC_ALLDIFF and SPC_PAIR, also have quicker ways of
 * making deductions, and the rest try out their cells' candidates.
 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "puzzles.h"
#include "sudokupad-internal.h"

#define MAXLOCAL 32                    /* cells in a constraint, for trying */
#define BIT(v) (1UL << (v))

static int popcount(spad_mask m)
{
    int n = 0;
    while (m) {
        m &= m - 1;
        n++;
    }
    return n;
}

static int lowest(spad_mask m)
{
    int v = 0;
    assert(m);
    while (!(m & 0xFF)) {
        m >>= 8;
        v += 8;
    }
    while (!(m & 1)) {
        m >>= 1;
        v++;
    }
    return v;
}

static int highest(spad_mask m)
{
    int v = 0;
    while (m >> 8) {
        m >>= 8;
        v += 8;
    }
    while (m >> 1) {
        m >>= 1;
        v++;
    }
    return v;
}

#define SINGLE(m) (((m) & ((m) - 1)) == 0)

/* ----------------------------------------------------------------------
 * Building models.
 */

spad_model *spad_model_new(int ncells, int mindigit, int maxdigit)
{
    spad_model *m = snew(spad_model);
    int i;
    assert(mindigit >= 0 && maxdigit <= SPAD_MAXVALUE);
    m->ncells = ncells;
    m->mindigit = mindigit;
    m->maxdigit = maxdigit;
    m->domain = snewn(ncells, spad_mask);
    for (i = 0; i < ncells; i++)
        m->domain[i] = 2 * BIT(maxdigit) - BIT(mindigit);
    m->ncons = m->consize = 0;
    m->cons = NULL;
    m->prepared = false;
    return m;
}

int spad_model_var(spad_model *m, spad_mask domain)
{
    m->domain = sresize(m->domain, m->ncells + 1, spad_mask);
    m->domain[m->ncells] = domain;
    return m->ncells++;
}

static void unprepare(spad_model *m)
{
    int i;
    if (m->prepared)
        for (i = 0; i < m->ncons; i++) {
            sfree(m->cons[i].neq);
            m->cons[i].neq = NULL;
        }
    m->prepared = false;
}

spad_con *spad_add(spad_model *m, int type, int n, const int *cells, int k,
                   int rule)
{
    spad_con *c;
    assert(n > 0);
    unprepare(m);
    if (m->ncons >= m->consize) {
        m->consize = m->consize * 3 / 2 + 32;
        m->cons = sresize(m->cons, m->consize, spad_con);
    }
    c = &m->cons[m->ncons++];
    memset(c, 0, sizeof(*c));
    c->type = type;
    c->n = n;
    c->cells = snewn(n, int);
    memcpy(c->cells, cells, n * sizeof(int));
    c->k = k;
    c->rule = rule;
    return c;
}

void spad_set_table(spad_con *c, int n, const spad_mask *table)
{
    c->ntable = n;
    c->table = snewn(n, spad_mask);
    memcpy(c->table, table, n * sizeof(*table));
}

void spad_set_coef(spad_con *c, const int *coef)
{
    c->coef = snewn(c->n, int);
    memcpy(c->coef, coef, c->n * sizeof(int));
}

void spad_set_seg(spad_con *c, int n, const int *seg)
{
    c->nseg = n;
    c->seg = snewn(n, int);
    memcpy(c->seg, seg, n * sizeof(int));
}

void spad_truncate(spad_model *m, int n)
{
    unprepare(m);
    while (m->ncons > n) {
        spad_con *c = &m->cons[--m->ncons];
        sfree(c->cells);
        sfree(c->coef);
        sfree(c->table);
        sfree(c->seg);
        sfree(c->neq);
    }
}

void spad_model_free(spad_model *m)
{
    if (!m)
        return;
    spad_truncate(m, 0);
    sfree(m->cons);
    sfree(m->domain);
    sfree(m);
}

/* ----------------------------------------------------------------------
 * What each constraint means.
 */

/* Range of values a set of cells might sum to, ignoring repeats. */
static void sum_range(const spad_mask *d, int from, int to, int *lo, int *hi)
{
    *lo = *hi = 0;
    for (; from < to; from++) {
        *lo += lowest(d[from]);
        *hi += highest(d[from]);
    }
}

static bool renban_possible(const spad_mask *d, int n)
{
    spad_mask all = 0;
    int s, i;
    for (i = 0; i < n; i++)
        all |= d[i];
    if (n > SPAD_MAXVALUE)
        return false;
    for (s = lowest(all); s + n - 1 <= highest(all); s++) {
        spad_mask win = (BIT(n) - 1) << s, fixed = 0;
        if ((all & win) != win)
            continue;
        for (i = 0; i < n; i++) {
            if (!(d[i] & win))
                break;
            if (SINGLE(d[i])) {
                if (d[i] & fixed)
                    break;
                fixed |= d[i];
            }
        }
        if (i == n)
            return true;
    }
    return false;
}

/*
 * The cells hold two runs of n/2 consecutive digits, mixed in any order.
 * The runs may overlap.
 */
static bool double_renban_possible(const spad_mask *d, int n)
{
    int fixed[SPAD_MAXVALUE + 1], open[SPAD_MAXVALUE + 1];
    int s, t, i, v;
    const int len = n / 2;

    if (n % 2 || len > SPAD_MAXVALUE)
        return false;
    for (v = 0; v <= SPAD_MAXVALUE; v++) {
        fixed[v] = open[v] = 0;
        for (i = 0; i < n; i++) {
            fixed[v] += d[i] == BIT(v);
            open[v] += (d[i] & BIT(v)) != 0;
        }
    }
    for (s = 0; s + len - 1 <= SPAD_MAXVALUE; s++) {
        for (t = s; t + len - 1 <= SPAD_MAXVALUE; t++) {
            const spad_mask a = (BIT(len) - 1) << s, b = (BIT(len) - 1) << t;
            for (v = 0; v <= SPAD_MAXVALUE; v++) {
                const int want = ((a & BIT(v)) != 0) + ((b & BIT(v)) != 0);
                if (fixed[v] > want || open[v] < want)
                    break;
            }
            for (i = 0; i < n && (d[i] & (a | b)); i++);
            if (v > SPAD_MAXVALUE && i == n)
                return true;
        }
    }
    return false;
}

/*
 * Can the constraint be met, if cell i has one of the values in d[i]?
 * No d[i] is empty. It may answer true when the truth is no, but must be
 * exact when every cell has just one value.
 */
static bool con_possible(const spad_model *m, const spad_con *c,
                         const spad_mask *d)
{
    int n = c->n, k = c->k, i, j, lo = 0, hi;
    unsigned long sums = 1;

    switch (c->type) {
      case SPC_ALLDIFF: {
        spad_mask fixed = 0, all = 0;
        for (i = 0; i < n; i++) {
            if (SINGLE(d[i])) {
                if (d[i] & fixed)
                    return false;
                fixed |= d[i];
            }
            all |= d[i];
        }
        return popcount(all) >= n &&
            (!k || popcount(all) == m->maxdigit - m->mindigit + 1);
      }

      case SPC_PAIR:
        for (i = 0; i < c->ntable; i++)
            if ((d[0] & BIT(i)) && (c->table[i] & d[1]))
                return true;
        return false;

      case SPC_SUM:
        lo = hi = 0;
        for (i = 0; i < n; i++) {
            int f = c->coef ? c->coef[i] : 1;
            lo += f * (f > 0 ? lowest(d[i]) : highest(d[i]));
            hi += f * (f > 0 ? highest(d[i]) : lowest(d[i]));
        }
        return lo <= k && k <= hi;

      case SPC_RENBAN:
        return renban_possible(d, n);

      case SPC_BETWEEN: case SPC_LOCKOUT:
        for (lo = 0; lo <= SPAD_MAXVALUE; lo++) {
            for (hi = lo; hi <= SPAD_MAXVALUE; hi++) {
                spad_mask in;
                if (!((d[0] & BIT(lo)) && (d[1] & BIT(hi))) &&
                    !((d[1] & BIT(lo)) && (d[0] & BIT(hi))))
                    continue;
                if (c->type == SPC_BETWEEN) {
                    in = hi > lo ? BIT(hi) - 2 * BIT(lo) : 0;
                    if (hi == lo && n > 2)
                        continue;
                } else {
                    if (hi - lo < k)
                        continue;
                    in = ~(2 * BIT(hi) - BIT(lo));
                }
                for (i = 2; i < n && (d[i] & in); i++);
                if (i == n)
                    return true;
            }
        }
        return false;

      case SPC_CONTAINS:
        for (i = 0; i < c->nseg; i++) {
            int need = 0, have = 0;
            for (j = 0; j < c->nseg; j++)
                need += c->seg[j] == c->seg[i];
            for (j = 0; j < n; j++)
                have += (d[j] & BIT(c->seg[i])) != 0;
            if (have < need)
                return false;
        }
        /* and the cells must have room for all of them */
        for (i = j = 0; j < n; j++) {
            spad_mask want = 0;
            int q;
            for (q = 0; q < c->nseg; q++)
                want |= BIT(c->seg[q]);
            i += (d[j] & want) != 0;
        }
        return i >= c->nseg;

      case SPC_COUNTING:
        for (i = m->mindigit; i <= m->maxdigit; i++) {
            int fixed = 0, able = 0;
            for (j = 0; j < n; j++) {
                fixed += d[j] == BIT(i);
                able += (d[j] & BIT(i)) != 0;
            }
            if (fixed > i || (fixed && able < i))
                return false;
            /* The digits present add up to the number of circles */
            if (fixed)
                lo = i ? lo + i : lo;
            else if (able >= i && i > 0 && i < 32)
                sums |= sums << i;
        }
        return lo <= n && (n - lo > 31 || ((sums >> (n - lo)) & 1));

      case SPC_SANDWICH:
        for (i = 0; i < n; i++) {
            const spad_mask a = BIT(m->mindigit), b = BIT(m->maxdigit);
            for (j = i + 1; j < n; j++) {
                if (!((d[i] & a) && (d[j] & b)) && !((d[i] & b) && (d[j] & a)))
                    continue;
                sum_range(d, i + 1, j, &lo, &hi);
                if (lo <= k && k <= hi)
                    return true;
            }
        }
        return false;

      case SPC_XSUM:
        for (i = 1; i <= n && i <= SPAD_MAXVALUE; i++) {
            if (!(d[0] & BIT(i)))
                continue;
            sum_range(d, 1, i, &lo, &hi);
            if (lo + i <= k && k <= hi + i)
                return true;
        }
        return false;

      case SPC_SKYSCRAPER: {
        int seen = 0, top = -1;
        for (i = 0; i < n && SINGLE(d[i]); i++)
            if (lowest(d[i]) > top) {
                top = lowest(d[i]);
                seen++;
            }
        lo = seen;                     /* rows may lack the top digit */
        hi = seen + min(n - i, m->maxdigit - max(top, m->mindigit - 1));
        return lo <= k && k <= hi;
      }

      case SPC_INDEX:
        for (i = 1; i <= n && i <= SPAD_MAXVALUE; i++)
            if ((d[c->seg[0]] & BIT(i)) && (d[i-1] & BIT(k)) &&
                (c->seg[0] != i-1 || k == i))
                return true;
        return false;

      case SPC_NLINE:
        for (i = j = 0; i < n && SINGLE(d[i]); i++) {
            j += lowest(d[i]);
            if (j > k)
                return false;
            if (j == k)
                j = 0;
        }
        return i < n || j == 0;

      case SPC_EQUALSUMS: {
        int at = 0, alo = 0, ahi = 100000;
        for (i = 0; i < c->nseg; i++) {
            sum_range(d, at, at + c->seg[i], &lo, &hi);
            at += c->seg[i];
            alo = max(alo, lo);
            ahi = min(ahi, hi);
        }
        return alo <= ahi;
      }

      case SPC_SPLITPEA:
        sum_range(d, 2, n, &lo, &hi);
        for (i = 0; i < 10; i++)
            for (j = 0; j < 10; j++)
                if ((d[0] & BIT(i)) && (d[1] & BIT(j)) &&
                    ((lo <= 10*i + j && 10*i + j <= hi) ||
                     (lo <= 10*j + i && 10*j + i <= hi)))
                    return true;
        return false;

      case SPC_DOUBLERENBAN:
        return double_renban_possible(d, n);

      case SPC_CLASSES:
        for (i = 0; i < k; i++) {
            for (j = 0; j < n && !(d[j] & c->table[i]); j++);
            if (j == n)
                return false;
        }
        return true;

      case SPC_SAMESET:
        for (i = 0; i <= SPAD_MAXVALUE; i++) {
            int fa = 0, pa = 0, fb = 0, pb = 0;
            for (j = 0; j < n; j++) {
                int fixed = d[j] == BIT(i), poss = (d[j] & BIT(i)) != 0;
                if (j < c->seg[0]) {
                    fa += fixed;
                    pa += poss;
                } else {
                    fb += fixed;
                    pb += poss;
                }
            }
            if (fa > pb || fb > pa)
                return false;
        }
        return true;

      case SPC_DOMAIN:
        for (i = 0; i < n; i++)
            if (!(d[i] & c->table[0]))
                return false;
        return true;

      case SPC_PRODUCT: {
        double least = 1, most = 1;
        int left = k;
        for (i = 0; i < n; i++) {
            least *= lowest(d[i]);
            most *= highest(d[i]);
            if (SINGLE(d[i])) {
                int v = lowest(d[i]);
                if (v && left % v)
                    return false;
                if (v)
                    left /= v;
            }
        }
        return least <= k && k <= most;
      }

      case SPC_SAMEDIFF:
        for (k = 0; k <= SPAD_MAXDIGIT; k++) {
            spad_mask at = d[0];
            for (i = 1; i < n && at; i++)
                at = ((at << k) | (at >> k)) & d[i];
            if (at)
                return true;
        }
        return false;

      case SPC_NOTCHEQUER: {
        const spad_mask odd = (spad_mask)0xAAAAAAAAUL;
        for (k = 0; k < 2; k++) {
            for (i = 0; i < 4; i++) {
                spad_mask want = ((i == 0 || i == 3) == k) ? odd : ~odd;
                if (d[i] & ~want)
                    break;             /* this cell can break the pattern */
            }
            if (i == 4)
                return false;
        }
        return true;
      }

      case SPC_IMPLIES:
        if (d[0] != BIT(k))
            return true;
        for (i = 1; i < n; i++)
            if (d[i] & BIT(c->seg[i-1]))
                return true;
        return false;
    }
    assert(!"Unknown constraint type");
    return true;
}

bool spad_con_ok(const spad_model *m, const spad_con *c,
                 const signed char *grid)
{
    spad_mask local[MAXLOCAL], *d = local;
    bool ret;
    int i;
    if (c->n > MAXLOCAL)
        d = snewn(c->n, spad_mask);
    for (i = 0; i < c->n; i++) {
        int v = grid[c->cells[i]];
        d[i] = v < 0 ? m->domain[c->cells[i]] : BIT(v);
        if (!d[i])
            d[i] = BIT(SPAD_MAXVALUE);
    }
    ret = con_possible(m, c, d);
    if (d != local)
        sfree(d);
    return ret;
}

/* ----------------------------------------------------------------------
 * Deductions. The state is a set of candidates per variable.
 */

typedef struct solver {
    spad_model *m;
    int *first, *touch;                /* constraints on each cell */
    bool *queued;
    int *queue, qhead, qlen;
    long work, maxwork;
    int budget;                        /* per constraint per visit */
    random_state *rs;

    int nsol;
    signed char *sol;
} solver;

static void touch_cell(solver *s, int cell)
{
    int i;
    for (i = s->first[cell]; i < s->first[cell+1]; i++) {
        int c = s->touch[i];
        if (!s->queued[c]) {
            s->queued[c] = true;
            s->queue[(s->qhead + s->qlen++) % s->m->ncons] = c;
        }
    }
}

/* Reduce a cell's candidates. Returns false if none are left. */
static bool restrict_cell(solver *s, spad_mask *dom, int cell, spad_mask to)
{
    spad_mask d = dom[cell] & to;
    if (d == dom[cell])
        return true;
    dom[cell] = d;
    if (!d)
        return false;
    touch_cell(s, cell);
    return true;
}

static bool deduce_alldiff(solver *s, spad_mask *dom, const spad_con *c)
{
    int i, j, n = c->n, nopen;
    int open[MAXLOCAL];
    spad_mask fixed, all, once, twice;
    bool again;

    do {
        again = false;
        fixed = all = once = twice = 0;
        nopen = 0;
        for (i = 0; i < n; i++) {
            spad_mask d = dom[c->cells[i]];
            all |= d;
            twice |= once & d;
            once |= d;
            if (SINGLE(d)) {
                if (d & fixed)
                    return false;
                fixed |= d;
            } else if (nopen < MAXLOCAL) {
                open[nopen++] = c->cells[i];
            }
        }
        if (popcount(all) < n)
            return false;
        for (i = 0; i < nopen; i++) {
            if (dom[open[i]] & fixed) {
                if (!restrict_cell(s, dom, open[i], ~fixed))
                    return false;
                again = true;
            }
        }
    } while (again);

    if (c->k || popcount(all) == n) {
        /* Every digit has a place; see if any has just one. */
        once &= ~twice & ~fixed;
        if (c->k && popcount(all) < s->m->maxdigit - s->m->mindigit + 1)
            return false;
        for (i = 0; once && i < nopen; i++) {
            spad_mask d = dom[open[i]] & once;
            if (d) {
                if (!SINGLE(d))
                    return false;
                if (!restrict_cell(s, dom, open[i], d))
                    return false;
            }
        }
    }

    /* Sets of cells with as many digits as cells. */
    if (nopen >= 3 && nopen <= 9) {
        int sub, lim = 1 << nopen;
        spad_mask un[512];
        un[0] = 0;
        for (sub = 1; sub < lim - 1; sub++) {
            int low = lowest(sub), size, count;
            un[sub] = un[sub & (sub - 1)] | dom[open[low]];
            size = popcount(sub);
            if (size < 2)
                continue;
            count = popcount(un[sub]);
            if (count < size)
                return false;
            if (count == size)
                for (j = 0; j < nopen; j++)
                    if (!(sub & (1 << j)) && (dom[open[j]] & un[sub]))
                        if (!restrict_cell(s, dom, open[j], ~un[sub]))
                            return false;
        }
    }
    return true;
}

static bool deduce_pair(solver *s, spad_mask *dom, const spad_con *c)
{
    spad_mask a = dom[c->cells[0]], b = dom[c->cells[1]], na = 0, nb = 0;
    int v;
    for (v = 0; v < c->ntable; v++)
        if ((a & BIT(v)) && (c->table[v] & b)) {
            na |= BIT(v);
            nb |= c->table[v];
        }
    return restrict_cell(s, dom, c->cells[0], na) &&
        restrict_cell(s, dom, c->cells[1], nb);
}

/* Do other constraints make all the cells different? */
static bool all_differ(const spad_con *c)
{
    int i;
    for (i = 0; i < c->n; i++)
        if ((c->neq[i] | 1U << i) != (1U << c->n) - 1)
            return false;
    return true;
}

/*
 * Sandwich and X-sum clues on a line with every digit once. Try every
 * choice of the set of digits that is summed.
 */
static bool deduce_sumset(solver *s, spad_mask *dom, const spad_con *c)
{
    const spad_model *m = s->m;
    const int n = c->n, lo = m->mindigit;
    const spad_mask top = BIT(m->maxdigit), bottom = BIT(lo);
    const spad_mask all = 2 * top - bottom;
    spad_mask found[MAXLOCAL];
    int i, a, b, sub;

    memset(found, 0, sizeof(found));
    for (sub = 0; sub < 1 << n; sub++) {
        spad_mask in = (spad_mask)sub << lo, out;
        int sum = 0, size = 0;
        for (i = 0; i < n; i++)
            if ((sub >> i) & 1) {
                sum += lo + i;
                size++;
            }
        if (sum != c->k || size > n - (c->type == SPC_SANDWICH ? 2 : 0))
            continue;
        if (c->type == SPC_XSUM) {
            if (!(in & BIT(size)) || !(dom[c->cells[0]] & BIT(size)))
                continue;
            in &= ~BIT(size);
            out = all & ~in & ~BIT(size);
            for (i = 1; i < n; i++)
                if (!(dom[c->cells[i]] & (i < size ? in : out)))
                    break;
            if (i < n)
                continue;
            found[0] |= BIT(size);
            for (i = 1; i < n; i++)
                found[i] |= i < size ? in : out;
            continue;
        }
        if (in & (top | bottom))
            continue;
        out = all & ~in & ~(top | bottom);
        for (a = 0, b = size + 1; b < n; a++, b++) {
            spad_mask da = dom[c->cells[a]], db = dom[c->cells[b]];
            spad_mask fa = 0, fb = 0;
            if ((da & top) && (db & bottom)) {
                fa |= top;
                fb |= bottom;
            }
            if ((da & bottom) && (db & top)) {
                fa |= bottom;
                fb |= top;
            }
            if (!fa)
                continue;
            for (i = 0; i < n; i++)
                if (i != a && i != b &&
                    !(dom[c->cells[i]] & (i > a && i < b ? in : out)))
                    break;
            if (i < n)
                continue;
            for (i = 0; i < n; i++)
                found[i] |= i == a ? fa : i == b ? fb :
                    i > a && i < b ? in : out;
        }
    }
    s->work += 50;
    for (i = 0; i < n; i++)
        if (!restrict_cell(s, dom, c->cells[i], found[i]))
            return false;
    return true;
}

typedef struct trial {
    solver *s;
    const spad_con *c;
    int order[MAXLOCAL];
    spad_mask found[MAXLOCAL], want[MAXLOCAL];
    int budget;
} trial;

/*
 * Look for assignments that meet the constraint, noting which values
 * take part in one. Returns true if it has seen everything it wants.
 */
static bool try_cells(trial *t, const spad_mask *d, int depth)
{
    const spad_con *c = t->c;
    int i, j, n = c->n, v;

    if (depth == n) {
        bool all = true;
        for (i = 0; i < n; i++) {
            t->found[i] |= d[i];
            if (t->want[i] & ~t->found[i])
                all = false;
        }
        return all;
    }
    i = t->order[depth];
    for (v = 0; v <= SPAD_MAXVALUE && d[i] >> v; v++) {
        spad_mask nd[MAXLOCAL];
        if (!(d[i] & BIT(v)))
            continue;
        if (--t->budget < 0)
            return true;
        memcpy(nd, d, n * sizeof(*nd));
        nd[i] = BIT(v);
        for (j = 0; j < n; j++)
            if ((c->neq[i] >> j) & 1) {
                nd[j] &= ~BIT(v);
                if (!nd[j])
                    break;
            }
        if (j < n || !con_possible(t->s->m, c, nd))
            continue;
        if (try_cells(t, nd, depth + 1))
            return true;
    }
    return false;
}

static bool deduce_by_trying(solver *s, spad_mask *dom, const spad_con *c)
{
    trial t;
    spad_mask d[MAXLOCAL];
    int i, j, n = c->n;
    bool ordered = c->type == SPC_NLINE || c->type == SPC_SKYSCRAPER ||
        c->type == SPC_XSUM || c->type == SPC_EQUALSUMS;

    if (n > MAXLOCAL)
        return true;
    for (i = 0; i < n; i++)
        d[i] = t.want[i] = dom[c->cells[i]];
    if (!con_possible(s->m, c, d))
        return false;

    t.s = s;
    t.c = c;
    t.budget = s->budget;
    memset(t.found, 0, sizeof(t.found));
    for (i = 0; i < n; i++) {
        /* Cells with fewest candidates first, unless order matters */
        for (j = i; j > 0 && !ordered &&
             popcount(d[t.order[j-1]]) > popcount(d[i]); j--)
            t.order[j] = t.order[j-1];
        t.order[j] = i;
    }
    try_cells(&t, d, 0);
    s->work += s->budget - t.budget;
    if (t.budget < 0)
        return true;                   /* too many ways to draw conclusions */
    for (i = 0; i < n; i++)
        if (!restrict_cell(s, dom, c->cells[i], t.found[i]))
            return false;
    return true;
}

static bool deduce_all(solver *s, spad_mask *dom)
{
    bool ok = true;
    while (s->qlen > 0) {
        int ci = s->queue[s->qhead];
        const spad_con *c = &s->m->cons[ci];
        s->qhead = (s->qhead + 1) % s->m->ncons;
        s->qlen--;
        s->queued[ci] = false;
        s->work += 5;
        if (!ok)
            continue;
        switch (c->type) {
          case SPC_ALLDIFF: ok = deduce_alldiff(s, dom, c); break;
          case SPC_PAIR: ok = deduce_pair(s, dom, c); break;
          case SPC_SANDWICH: case SPC_XSUM:
            if (c->n == s->m->maxdigit - s->m->mindigit + 1 && c->n <= 9 &&
                all_differ(c))
                ok = deduce_sumset(s, dom, c);
            else
                ok = deduce_by_trying(s, dom, c);
            break;
          default: ok = deduce_by_trying(s, dom, c); break;
        }
    }
    return ok;
}

/* Returns true to stop searching. */
static bool search(solver *s, spad_mask *dom)
{
    int i, best = -1, bestn = 999, n = s->m->ncells, v, nv = 0;
    int vals[SPAD_MAXVALUE + 1];
    spad_mask *copy;
    bool stop = false;

    if (!deduce_all(s, dom))
        return false;
    for (i = 0; i < n; i++) {
        int k;
        if (!dom[i] || SINGLE(dom[i]))
            continue;
        k = popcount(dom[i]) * 4;
        k -= min(3, (s->first[i+1] - s->first[i]) / 4);
        if (k < bestn) {
            bestn = k;
            best = i;
        }
    }
    if (best < 0) {
        for (i = 0; i < s->m->ncons; i++) {
            /* Constraints too big for MAXLOCAL were never tried. */
            const spad_con *c = &s->m->cons[i];
            if (c->n > MAXLOCAL) {
                signed char *g = snewn(n, signed char);
                int j;
                bool ok;
                for (j = 0; j < n; j++)
                    g[j] = dom[j] ? lowest(dom[j]) : -1;
                ok = spad_con_ok(s->m, c, g);
                sfree(g);
                if (!ok)
                    return false;
            }
        }
        if (s->nsol++ == 0)
            for (i = 0; i < n; i++)
                s->sol[i] = dom[i] ? lowest(dom[i]) : -1;
        return s->rs || s->nsol > 1;
    }

    for (v = 0; v <= SPAD_MAXVALUE; v++)
        if (dom[best] & BIT(v))
            vals[nv++] = v;
    if (s->rs)
        shuffle(vals, nv, sizeof(int), s->rs);
    copy = snewn(n, spad_mask);
    for (v = 0; v < nv && !stop; v++) {
        s->work += 20;
        if (s->work > s->maxwork) {
            stop = true;
            break;
        }
        memcpy(copy, dom, n * sizeof(*copy));
        copy[best] = BIT(vals[v]);
        touch_cell(s, best);
        stop = search(s, copy);
    }
    sfree(copy);
    return stop;
}

int spad_solve(spad_model *m, signed char *grid, long maxwork,
               random_state *rs)
{
    solver s;
    spad_mask *dom;
    int i, j, k, total = 0, ret, n = m->ncells;
    bool ok = true, open = false;
    unsigned char *differ = NULL;

    s.m = m;
    s.first = snewn(n + 1, int);
    memset(s.first, 0, (n + 1) * sizeof(int));
    for (i = 0; i < m->ncons; i++)
        total += m->cons[i].n;
    s.touch = snewn(total + 1, int);
    for (i = 0; i < m->ncons; i++)
        for (j = 0; j < m->cons[i].n; j++)
            s.first[m->cons[i].cells[j]]++;
    for (i = k = 0; i <= n; i++) {
        k += s.first[i];
        s.first[i] = k;
    }
    for (i = m->ncons; i-- > 0;)
        for (j = 0; j < m->cons[i].n; j++)
            s.touch[--s.first[m->cons[i].cells[j]]] = i;
    s.queued = snewn(m->ncons + 1, bool);
    s.queue = snewn(m->ncons + 1, int);
    memset(s.queued, 0, (m->ncons + 1) * sizeof(bool));
    s.qhead = s.qlen = 0;
    s.work = 0;
    s.maxwork = maxwork;
    s.rs = rs;
    s.nsol = 0;
    s.sol = snewn(n, signed char);

    /* Which cells of each constraint can't be equal? */
    for (i = 0; i < m->ncons && !m->prepared; i++) {
        spad_con *c = &m->cons[i];
        if (c->type == SPC_ALLDIFF || c->type == SPC_PAIR ||
            c->n > MAXLOCAL)
            continue;
        if (!differ) {
            int a;
            differ = snewn((size_t)n * n, unsigned char);
            memset(differ, 0, (size_t)n * n);
            for (a = 0; a < m->ncons; a++) {
                const spad_con *q = &m->cons[a];
                bool all = q->type == SPC_ALLDIFF || q->type == SPC_RENBAN;
                if (q->type == SPC_PAIR) {
                    all = true;
                    for (j = 0; j < q->ntable; j++)
                        if (q->table[j] & BIT(j))
                            all = false;
                }
                for (j = 0; all && j < q->n; j++)
                    for (k = 0; k < q->n; k++)
                        if (j != k)
                            differ[(size_t)q->cells[j] * n + q->cells[k]] = 1;
            }
        }
        c->neq = snewn(c->n, unsigned);
        for (j = 0; j < c->n; j++) {
            c->neq[j] = 0;
            for (k = 0; k < c->n; k++)
                if (differ[(size_t)c->cells[j] * n + c->cells[k]])
                    c->neq[j] |= 1U << k;
        }
    }
    sfree(differ);
    m->prepared = true;

    dom = snewn(n, spad_mask);
    for (i = 0; i < n; i++) {
        dom[i] = m->domain[i];
        if (dom[i] && grid[i] >= 0) {
            dom[i] &= BIT(grid[i]);
            if (!dom[i])
                ok = false;
        }
        if (!dom[i])
            grid[i] = -1;
    }
    for (i = 0; i < m->ncons; i++) {
        s.queue[s.qlen++] = i;
        s.queued[i] = true;
    }

    s.budget = 20000;
    if (ok && m->ncons)
        ok = deduce_all(&s, dom);
    for (i = 0; ok && i < n; i++) {
        if (dom[i] && SINGLE(dom[i]))
            grid[i] = lowest(dom[i]);
        else if (dom[i])
            open = true;
    }
    if (!ok) {
        ret = SPAD_SOLVE_NONE;
    } else if (!maxwork && open) {
        ret = SPAD_SOLVE_GAVEUP;
    } else {
        bool stopped;
        s.budget = 400;
        s.work = 0;
        stopped = search(&s, dom);
        if (s.nsol > 1)
            ret = SPAD_SOLVE_MANY;
        else if (stopped && !(rs && s.nsol))
            ret = SPAD_SOLVE_GAVEUP;
        else
            ret = s.nsol ? SPAD_SOLVE_UNIQUE : SPAD_SOLVE_NONE;
        if (ret == SPAD_SOLVE_UNIQUE)
            memcpy(grid, s.sol, n * sizeof(*grid));
    }
    sfree(dom);
    sfree(s.first);
    sfree(s.touch);
    sfree(s.queued);
    sfree(s.queue);
    sfree(s.sol);
    return ret;
}

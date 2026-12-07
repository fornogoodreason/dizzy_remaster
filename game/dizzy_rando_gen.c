/*
 * dizzy_rando_gen.c — the randomizer's seed generator: tools/rando/gen.py's generate() in C.
 *
 * The world model (regions, edges, item uses, events, spots; rules as OR-of-AND bitmasks)
 * comes from game/dizzy_rando_world.h, which tools/rando/emit_world.py writes from
 * tools/rando/world.py. The algorithm is gen.py's, step for step, with the same RNG
 * (splitmix64), so a seed gives the same placement in Python and in the game;
 * tools/rando/parity.py checks that.
 *
 *   fill      assumed fill from the start: progression items in random order (items that
 *             blocked an earlier attempt first); each goes to an empty spot the start still
 *             reaches with every unplaced item held (uniformly, or weighted by how many items
 *             the spot needs: k_rw_spot_req); junk fills the rest. RETURN HOME is in logic,
 *             so no one-way edge can trap the player: the only check is beatable.
 *   modes     random: one placement. quick / deep: RW_QUICK_K / RW_DEEP_K placements, keep
 *             the one needing the fewest / most items (then fewest / most spheres).
 */
#include "dizzy_rando_gen.h"

#include <string.h>

/* ---- 256-bit sets ---- */
typedef RwSet S;
static inline S s_or(S a, S b) { for (int i = 0; i < RW_WORDS; i++) a.w[i] |= b.w[i]; return a; }
static inline S s_and(S a, S b) { for (int i = 0; i < RW_WORDS; i++) a.w[i] &= b.w[i]; return a; }
static inline S s_andn(S a, S b) { for (int i = 0; i < RW_WORDS; i++) a.w[i] &= ~b.w[i]; return a; }
static inline int s_any(S a) { for (int i = 0; i < RW_WORDS; i++) if (a.w[i]) return 1; return 0; }
static inline int s_meets(S a, S b) { for (int i = 0; i < RW_WORDS; i++) if (a.w[i] & b.w[i]) return 1; return 0; }
static inline int s_eq(S a, S b) { return !memcmp(&a, &b, sizeof a); }
static inline int s_has(S a, int bit) { return (int)(a.w[bit >> 6] >> (bit & 63) & 1); }
static inline void s_set(S *a, int bit) { a->w[bit >> 6] |= 1ull << (bit & 63); }
static inline void s_clr(S *a, int bit) { a->w[bit >> 6] &= ~(1ull << (bit & 63)); }
static inline S s_bit(int bit) { S a; memset(&a, 0, sizeof a); s_set(&a, bit); return a; }
static const S S0;

static int rule_ok(RwRule r, const S *st)
{
    for (int k = 0; k < r.n; k++) {
        const S *m = &k_rw_mask[k_rw_rule_mask[r.first + k]];
        int all = 1;
        for (int i = 0; i < RW_WORDS; i++) if ((m->w[i] & st->w[i]) != m->w[i]) { all = 0; break; }
        if (all) return 1;
    }
    return 0;
}

/* ---- RNG: splitmix64, as gen.Rng ---- */
typedef struct { uint64_t s; } Rng;
static uint64_t rng_next(Rng *r)
{
    uint64_t z = (r->s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
static uint32_t rng_below(Rng *r, uint32_t n)
{
    uint64_t rem = (0 - (uint64_t)n) % n;          /* 2^64 % n */
    uint64_t lim = 0 - rem;                         /* 2^64 - rem; rem 0: every value is fine */
    for (;;) {
        uint64_t x = rng_next(r);
        if (!rem || x < lim) return (uint32_t)(x % n);
    }
}
static void rng_shuffle(Rng *r, uint8_t *a, int n)
{
    for (int i = n - 1; i > 0; i--) {
        int j = (int)rng_below(r, (uint32_t)i + 1);
        uint8_t t = a[i]; a[i] = a[j]; a[j] = t;
    }
}

/* ---- search (fast.Fast.search) ----
 * place[spot index] = item record or -1; held: items assumed carried; ban: items, events
 * left out. Returns the closed state. sphere_of (optional): per spot index, the round it
 * was collected in (-1 = never). Edges where the player dies are not taken. */
static S search(const int16_t *place, int start_bit, S held, S ban, int8_t *sphere_of)
{
    S st = held;
    s_set(&st, start_bit);
    uint8_t edges[RW_EDGES], uses[RW_USES], evs[RW_EVENTS], spots[RW_SPOTS];
    int ne = 0, nu = 0, nv = 0, ns = 0;
    for (int i = 0; i < RW_EDGES; i++) if (!k_rw_edge[i].die) edges[ne++] = (uint8_t)i;
    for (int i = 0; i < RW_USES; i++) if (!s_has(ban, k_rw_use[i].event)) uses[nu++] = (uint8_t)i;
    for (int i = 0; i < RW_EVENTS; i++) if (!s_has(ban, k_rw_event[i].event)) evs[nv++] = (uint8_t)i;
    for (int i = 0; i < RW_SPOTS; i++)
        if (place[i] >= 0 && !s_has(ban, k_rw_item_bit[place[i]])) spots[ns++] = (uint8_t)i;
    if (sphere_of) memset(sphere_of, -1, RW_SPOTS);
    for (int round = 0;; round++) {
        int changed = 1;
        while (changed) {
            changed = 0;
            int k = 0;
            for (int j = 0; j < ne; j++) {
                const RwEdge *e = &k_rw_edge[edges[j]];
                if (s_has(st, e->dst)) continue;
                if (s_has(st, e->src) && rule_ok(e->rule, &st)) { s_set(&st, e->dst); changed = 1; }
                else edges[k++] = edges[j];
            }
            ne = k; k = 0;
            for (int j = 0; j < nu; j++) {
                const RwUse *u = &k_rw_use[uses[j]];
                if (s_has(st, u->event)) continue;
                if (s_meets(st, k_rw_mask[u->regions]) && rule_ok(u->rule, &st)) { s_set(&st, u->event); changed = 1; }
                else uses[k++] = uses[j];
            }
            nu = k; k = 0;
            for (int j = 0; j < nv; j++) {
                const RwEvent *ev = &k_rw_event[evs[j]];
                if (s_has(st, ev->event)) continue;
                if (s_has(st, ev->region) && rule_ok(ev->rule, &st)) { s_set(&st, ev->event); changed = 1; }
                else evs[k++] = evs[j];
            }
            nv = k;
        }
        uint8_t got[RW_SPOTS];
        int ng = 0, k = 0;
        for (int j = 0; j < ns; j++) {
            const RwSpot *sp = &k_rw_spot[spots[j]];
            if (s_has(st, sp->region) && rule_ok(sp->rule, &st)) got[ng++] = spots[j];
            else spots[k++] = spots[j];
        }
        if (!ng) return st;
        ns = k;
        for (int j = 0; j < ng; j++) {
            s_set(&st, k_rw_item_bit[place[got[j]]]);
            if (sphere_of) sphere_of[got[j]] = (int8_t)round;
        }
    }
}

/* the stars the needed-items goal also asks for (see the stars section below) */
static const uint8_t *s_goal_keep;

/* ---- fill (gen.fill) ---- */
/* the fixed items (event rewards, the frog, the trampet) at their own spots, the rest empty */
static void base_place(int16_t *place)
{
    for (int i = 0; i < RW_SPOTS; i++) place[i] = -1;
    for (int i = 0; i < RW_FIXED; i++) place[k_rw_spot_of_rec[k_rw_fixed[i]]] = k_rw_fixed[i];
}


/* -> -1 on success (place filled), else the record of the item that found no spot */
static int fill(Rng *rng, const uint8_t *front, int nfront, int start_bit, const uint32_t *weight, int16_t *place)
{
    base_place(place);
    uint8_t empty[RW_POOL], items[RW_PROG], order[RW_PROG], junk[RW_JUNK];
    int nempty = RW_POOL;
    memcpy(empty, k_rw_pool, RW_POOL);
    memcpy(items, k_rw_prog, RW_PROG);
    rng_shuffle(rng, items, RW_PROG);
    int n = 0;
    for (int i = 0; i < nfront; i++) order[n++] = front[i];
    for (int i = 0; i < RW_PROG; i++) {
        int in = 0;
        for (int j = 0; j < nfront; j++) if (front[j] == items[i]) in = 1;
        if (!in) order[n++] = items[i];
    }
    S left = S0;
    for (int i = 0; i < RW_PROG; i++) s_set(&left, k_rw_item_bit[order[i]]);
    for (int i = 0; i < RW_PROG; i++) {
        int it = order[i];
        s_clr(&left, k_rw_item_bit[it]);
        S st = search(place, start_bit, left, S0, 0);
        uint8_t cand[RW_POOL];
        int nc = 0;
        uint32_t tot = 0;
        for (int j = 0; j < nempty; j++) {
            const RwSpot *sp = &k_rw_spot[k_rw_spot_of_rec[empty[j]]];
            if (s_has(st, sp->region) && rule_ok(sp->rule, &st)) {
                cand[nc++] = empty[j];
                if (weight) tot += weight[k_rw_pool_ix[empty[j]]];
            }
        }
        if (!nc) return it;
        uint8_t s = cand[nc - 1];
        if (weight) {
            int64_t x = rng_below(rng, tot);
            for (int j = 0; j < nc; j++)
                if ((x -= weight[k_rw_pool_ix[cand[j]]]) < 0) { s = cand[j]; break; }
        } else s = cand[rng_below(rng, (uint32_t)nc)];
        place[k_rw_spot_of_rec[s]] = (int16_t)it;
        int j = 0;
        while (empty[j] != s) j++;
        memmove(empty + j, empty + j + 1, (size_t)(nempty - j - 1));
        nempty--;
    }
    memcpy(junk, k_rw_junk, RW_JUNK);
    rng_shuffle(rng, junk, RW_JUNK);
    for (int i = 0; i < nempty && i < RW_JUNK; i++) place[k_rw_spot_of_rec[empty[i]]] = junk[i];
    return -1;
}

static void to_result(const int16_t *place, int start_bit, RandoResult *out)
{
    int8_t sph[RW_SPOTS];
    search(place, start_bit, S0, S0, sph);
    for (int i = 0; i < RW_POOL; i++) {
        int sp = k_rw_spot_of_rec[k_rw_pool[i]];
        out->item[i] = (uint8_t)place[sp];
        out->sphere[i] = sph[sp];
    }
}

/* gen.place_one: fill attempts until one is beatable. 1 = place filled. */
static int place_one(Rng *rng, int start_bit, const uint32_t *weight, int16_t *place, RandoResult *out)
{
    uint8_t front[RW_PROG];
    int nfront = 0;
    for (int attempt = 1; attempt <= RW_MAX_ATTEMPTS; attempt++) {
        if (attempt % RW_FRONT_RESET == 1 && attempt > 1) nfront = 0;
        out->attempts++;
        int stuck = fill(rng, front, nfront, start_bit, weight, place);
        if (stuck >= 0) {
            out->rej_fill++;
            int in = 0;
            for (int j = 0; j < nfront; j++) if (front[j] == stuck) in = 1;
            if (!in && nfront < RW_PROG) front[nfront++] = (uint8_t)stuck;
            continue;
        }
        S st = search(place, start_bit, S0, S0, 0);
        if (s_has(st, RW_GOAL)) return 1;
        out->rej_unbeatable++;
    }
    return 0;
}

int rando_generate(uint32_t seed, int random_start, int mode, RandoResult *out)
{
    memset(out, 0, sizeof *out);
    s_goal_keep = 0;                            /* the placement never depends on the stars */
    if (mode < 0 || mode >= RANDO_MODES) mode = RANDO_RANDOM;
    Rng rng = { (uint64_t)seed ^ (random_start ? 0xD1B54A32D192ED03ull : 0) };
    int si = random_start ? (int)rng_below(&rng, RW_STARTS) : RW_FIXED_START;
    out->start = (uint8_t)si;
    out->mode = (uint8_t)mode;
    int start_bit = k_rw_region_bit[k_rw_start_region[si]];
    uint32_t weight[RW_POOL];                    /* gen.spot_weights */
    int top = 0;
    for (int i = 0; i < RW_POOL; i++) if (k_rw_spot_req[si][i] > top) top = k_rw_spot_req[si][i];
    for (int i = 0; i < RW_POOL; i++) {
        uint32_t w = mode == RANDO_DEEP ? 1u + k_rw_spot_req[si][i] : 1u + (uint32_t)(top - k_rw_spot_req[si][i]);
        weight[i] = w * w;
    }
    int k = mode == RANDO_QUICK ? RW_QUICK_K : mode == RANDO_DEEP ? RW_DEEP_K : 1;
    int16_t place[RW_SPOTS];
    int found = 0, best_n = 0, best_s = 0;
    for (int c = 0; c < k; c++) {
        if (!place_one(&rng, start_bit, mode ? weight : 0, place, out)) continue;
        if (k == 1) { to_result(place, start_bit, out); return 1; }
        RandoResult cand = *out;
        to_result(place, start_bit, &cand);
        uint8_t nf[RW_POOL];
        int n = rando_needed_flags(&cand, nf), ns = 0;
        for (int i = 0; i < RW_POOL; i++) if (cand.sphere[i] + 1 > ns) ns = cand.sphere[i] + 1;
        if (mode == RANDO_QUICK) { n = -n; ns = -ns; }
        if (!found || n > best_n || (n == best_n && ns > best_s)) {
            memcpy(out->item, cand.item, sizeof out->item);
            memcpy(out->sphere, cand.sphere, sizeof out->sphere);
            best_n = n; best_s = ns; found = 1;
        }
    }
    return found;
}

/* ---- stars (the game only; gen.py has no counterpart, the placement does not depend on it) ----
 * The goal for the needed-items count can ask for stars too: every kept star collectable
 * (its region reached and its region's star rule met; for a sub-game's star, the sub-game
 * playable). */
void rando_set_star_goal(const uint8_t *keep) { s_goal_keep = keep; }
static int star_ok(int i, const S *st) { return s_has(*st, k_rw_star_region[i]) && rule_ok(k_rw_star_rule[i], st); }
static int goal_ok(const S *st)
{
    if (!s_has(*st, RW_GOAL)) return 0;
    if (s_goal_keep)
        for (int i = 0; i < RW_STAR_IDS; i++) if (s_goal_keep[i] && !star_ok(i, st)) return 0;
    return 1;
}
static void result_place(const RandoResult *r, int16_t *place)
{
    base_place(place);
    for (int i = 0; i < RW_POOL; i++) place[k_rw_spot_of_rec[k_rw_pool[i]]] = r->item[i];
}
int rando_pick_stars(const RandoResult *r, uint32_t seed, int want, uint8_t *keep)
{
    int16_t place[RW_SPOTS];
    result_place(r, place);
    S st = search(place, k_rw_region_bit[k_rw_start_region[r->start]], S0, S0, 0);
    uint8_t ok[RW_STAR_IDS];
    int n = 0;
    memset(keep, 0, RW_STAR_IDS);
    for (int i = 0; i < RW_STAR_IDS; i++) if (star_ok(i, &st)) ok[n++] = (uint8_t)i;
    Rng rng = { (uint64_t)seed ^ 0x5741525354415253ull };          /* its own stream */
    rng_shuffle(&rng, ok, n);
    int take = want < n ? want : n;
    if (take < 0) take = 0;
    for (int i = 0; i < take; i++) keep[ok[i]] = 1;
    return take;
}

int rando_needed(const RandoResult *r)
{
    uint8_t f[RW_POOL];
    return rando_needed_flags(r, f);
}

int rando_needed_flags(const RandoResult *r, uint8_t *needed)
{
    int16_t place[RW_SPOTS];
    result_place(r, place);
    int start_bit = k_rw_region_bit[k_rw_start_region[r->start]];
    int n = 0;
    for (int i = 0; i < RW_POOL; i++) {
        S st = search(place, start_bit, S0, s_bit(k_rw_item_bit[r->item[i]]), 0);
        needed[i] = !goal_ok(&st);
        n += needed[i];
    }
    return n;
}

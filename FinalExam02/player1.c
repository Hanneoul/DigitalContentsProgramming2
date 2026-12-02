
#include "player_api.h"
#include <math.h>
char player1_name[PLAYER_NAME_BYTES] = "sujo";

#ifndef P1_SLACK_DIV
#define P1_SLACK_DIV 100
#endif
#ifndef P1_CHASE
#define P1_CHASE 2
#endif
#ifndef P1_K2
#define P1_K2 35
#endif
#ifndef P1_K1
#define P1_K1 100
#endif
#ifndef P1_HIT2
#define P1_HIT2 90
#endif
#ifndef P1_HIT1
#define P1_HIT1 450
#endif

#define P1_INF 1000000
#define P1_M MAP_MAX

typedef struct P1Ctx {
    Snapshot s;
    Position p, ex;
    int me, hp, n, carrier, owner;
    int occ[P1_M][P1_M];
    int danger[P1_M][P1_M];
    int dme[P1_M][P1_M];
    int dex[P1_M][P1_M];
    int val[P1_M][P1_M];
} P1Ctx;

static const int P1DX[4] = { 0, 0, -1, 1 }, P1DY[4] = { -1, 1, 0, 0 };

static int p1_pass(const P1Ctx* c, int x, int y, int exit_ok)
{
    if (x < 0 || y < 0 || x >= c->n || y >= c->n) return 0;
    if (c->s.terrain[y][x] == '#') return 0;
    if (x == c->ex.x && y == c->ex.y && !exit_ok) return 0;
    return 1;
}

static int p1_cheb(int ax, int ay, int bx, int by)
{
    int a = abs(ax - bx), b = abs(ay - by);
    return a > b ? a : b;
}

static int p1_fan(int px, int py, int dir, int x, int y)
{
    int fx = px + P1DX[dir], fy = py + P1DY[dir];
    return dir < 2 ? (y == fy && abs(x - fx) <= 1) : (x == fx && abs(y - fy) <= 1);
}

static int p1_alive(const P1Ctx* c, int i)
{
    return i != c->me && c->s.players[i].hp > 0 && c->s.players[i].rank == 0;
}

static void p1_bfs(const P1Ctx* c, int sx, int sy, int exit_ok, int dist[P1_M][P1_M])
{
    int qx[P1_M * P1_M], qy[P1_M * P1_M], h = 0, t = 0, x, y, d;
    for (y = 0; y < P1_M; ++y) for (x = 0; x < P1_M; ++x) dist[y][x] = P1_INF;
    dist[sy][sx] = 0;
    qx[t] = sx;
    qy[t++] = sy;

    while (h < t) {
        x = qx[h];
        y = qy[h++];

        for (d = 0; d < 4; ++d) {
            int nx = x + P1DX[d], ny = y + P1DY[d];
            if (!p1_pass(c, nx, ny, exit_ok) || dist[ny][nx] != P1_INF) continue;
            dist[ny][nx] = dist[y][x] + 1;
            qx[t] = nx;
            qy[t++] = ny;
        }
    }
}

static void p1_init(P1Ctx* c)
{
    int i, x, y;
    c->n = c->s.size;
    c->me = c->s.self;
    c->p = c->s.players[c->me].pos;
    c->hp = c->s.players[c->me].hp;
    c->owner = c->s.key_owner;
    c->carrier = c->owner == c->me;
    c->ex = c->s.exit;

    memset(c->occ, 0, sizeof(c->occ));
    memset(c->danger, 0, sizeof(c->danger));

    for (i = 0; i < PLAYER_COUNT; ++i) {
        if (!p1_alive(c, i)) continue;

        c->occ[c->s.players[i].pos.y][c->s.players[i].pos.x] = 1;
        if (i == c->owner) continue;

        for (y = -1; y <= 1; ++y) {
            for (x = -1; x <= 1; ++x) {
                int cx = c->s.players[i].pos.x + x;
                int cy = c->s.players[i].pos.y + y;

                if ((x || y) && p1_pass(c, cx, cy, 1))
                    ++c->danger[cy][cx];
            }
        }
    }

    p1_bfs(c, c->p.x, c->p.y, c->carrier, c->dme);
    p1_bfs(c, c->ex.x, c->ex.y, 1, c->dex);
}

static int p1_imm(const P1Ctx* c, int x, int y)
{
    int dg = c->danger[y][x], base = c->hp == 1 ? P1_HIT1 : P1_HIT2;
    if (dg <= 0) return 0;
    return dg == 1 ? base / 2 : dg == 2 ? base * 3 / 4 : base * 7 / 8;
}

static int p1_contest(const P1Ctx* c, int x, int y)
{
    int i, cnt = 0;
    for (i = 0; i < PLAYER_COUNT; ++i)
        if (p1_alive(c, i) && abs(c->s.players[i].pos.x - x) + abs(c->s.players[i].pos.y - y) == 1)
            ++cnt;
    return cnt;
}

static void p1_field(P1Ctx* c, const unsigned char goal[P1_M][P1_M], int K)
{
    int x, y, d, changed;

    for (y = 0; y < P1_M; ++y)
        for (x = 0; x < P1_M; ++x)
            c->val[y][x] = goal[y][x] ? 0 : P1_INF;

    do {
        changed = 0;

        for (y = 0; y < c->n; ++y) {
            for (x = 0; x < c->n; ++x) {
                int cost;
                if (c->val[y][x] >= P1_INF) continue;

                cost = c->val[y][x] + 10 + K * (c->danger[y][x] > 3 ? 3 : c->danger[y][x]);

                for (d = 0; d < 4; ++d) {
                    int nx = x + P1DX[d], ny = y + P1DY[d];

                    if (!p1_pass(c, nx, ny, 0) || c->occ[ny][nx]) continue;

                    if (cost < c->val[ny][nx]) {
                        c->val[ny][nx] = cost;
                        changed = 1;
                    }
                }
            }
        }
    } while (changed);
}

static int p1_attack_value_for(const P1Ctx* c, Position attacker, int dir,
    const int target[PLAYER_COUNT])
{
    int e, total = 0, keyfloor = c->owner < 0;

    for (e = 0; e < PLAYER_COUNT; ++e) {
        Position q = c->s.players[e].pos;
        int qx[5], qy[5], w[5], cnt, wsum = 0, cov = 0, m, d;
        int best = -1, bestd = P1_INF, keyadj, base;

        if (!p1_alive(c, e) || (target && !target[e]) ||
            p1_cheb(attacker.x, attacker.y, q.x, q.y) > 2)
            continue;

        keyadj = keyfloor && abs(q.x - c->s.key.x) + abs(q.y - c->s.key.y) == 1;

        qx[0] = q.x;
        qy[0] = q.y;
        w[0] = keyadj ? 6 : 2;
        cnt = 1;

        for (d = 0; d < 4; ++d) {
            int nx = q.x + P1DX[d], ny = q.y + P1DY[d];

            if (!p1_pass(c, nx, ny, e == c->owner) ||
                (nx == attacker.x && ny == attacker.y))
                continue;

            qx[cnt] = nx;
            qy[cnt] = ny;
            w[cnt] = 1;

            if (e == c->owner && c->dex[ny][nx] < bestd) {
                bestd = c->dex[ny][nx];
                best = cnt;
            }

            ++cnt;
        }

        if (best >= 0) w[best] = 5;

        for (m = 0; m < cnt; ++m) {
            wsum += w[m];
            if (p1_fan(attacker.x, attacker.y, dir, qx[m], qy[m]))
                cov += w[m];
        }

        if (!cov) continue;

        if (e == c->owner)
            base = c->s.players[e].hp == 1 ? 900 : 450;
        else if (keyadj)
            base = c->s.players[e].hp == 1 ? 1000 : 100;
        else
            base = c->s.players[e].hp == 1 ? 160 : 70;

        total += base * cov / wsum;
    }

    return total;
}

static int p1_attack_value(const P1Ctx* c, int dir)
{
    return p1_attack_value_for(c, c->p, dir, NULL);
}

static int p1_post(const P1Ctx* c, int ox, int oy, int delay, int* gx, int* gy, int* gdir)
{
    int dO[P1_M][P1_M], ax[4], ay[4], aw[4], star[4];
    int na = 0, besta = P1_INF, d, i, x, y, tc, found = 0, best = -1000000000;

    p1_bfs(c, ox, oy, 0, dO);

    for (d = 0; d < 4; ++d) {
        int nx = c->ex.x + P1DX[d], ny = c->ex.y + P1DY[d];

        if (!p1_pass(c, nx, ny, 0) || dO[ny][nx] >= P1_INF)
            continue;

        ax[na] = nx;
        ay[na] = ny;

        if (dO[ny][nx] < besta)
            besta = dO[ny][nx];

        ++na;
    }

    if (!na) return 0;

    for (i = 0; i < na; ++i) {
        int dd = dO[ay[i]][ax[i]];
        aw[i] = dd == besta ? 6 : dd == besta + 1 ? 3 : 1;
        star[i] = dd == besta;
    }

    tc = delay + besta;

    for (y = 0; y < c->n; ++y) {
        for (x = 0; x < c->n; ++x) {
            int ta, isA, dir, mob = 0, dg;

            if (!p1_pass(c, x, y, 0) || c->occ[y][x] || c->dme[y][x] >= P1_INF)
                continue;

            ta = c->dme[y][x];
            isA = abs(x - c->ex.x) + abs(y - c->ex.y) == 1;
            dg = c->danger[y][x] > 3 ? 3 : c->danger[y][x];

            for (d = 0; d < 4; ++d) {
                if (p1_pass(c, x + P1DX[d], y + P1DY[d], 0) &&
                    !c->occ[y + P1DY[d]][x + P1DX[d]])
                    ++mob;
            }

            for (dir = 0; dir < 4; ++dir) {
                int cov = 0, hs = 0, he = 0, sc;

                for (i = 0; i < na; ++i) {
                    if (p1_fan(x, y, dir, ax[i], ay[i])) {
                        cov += aw[i];
                        if (star[i]) hs = 1;
                    }
                }

                if (p1_fan(x, y, dir, c->ex.x, c->ex.y)) {
                    cov += 5;
                    he = 1;
                }

                if (!cov) continue;
                if (hs && he) cov += 8;

                sc = 10 * cov - 5 * ta
                    - (ta > tc - 1 ? 40 * (ta - (tc - 1)) : 0)
                    - (c->hp == 1 ? 90 : 35) * dg
                    - (isA ? 15 : 0)
                    + 3 * mob
                    + (x == c->p.x && y == c->p.y ? 30 : 0);

                if (sc > best) {
                    best = sc;
                    *gx = x;
                    *gy = y;
                    *gdir = dir;
                    found = 1;
                }
            }
        }
    }

    return found;
}

static int p1_pickd(int dk)
{
    return dk >= P1_INF ? P1_INF : (dk == 0 ? 1 : dk - 1);
}


static int p1_pickup_eta(const P1Ctx* c, int sx, int sy, int kx, int ky)
{
    int dist[P1_M][P1_M], best = P1_INF, d;

    if (!p1_pass(c, sx, sy, 0) || !p1_pass(c, kx, ky, 0))
        return P1_INF;

    p1_bfs(c, sx, sy, 0, dist);
    for (d = 0; d < 4; ++d) {
        int ax = kx + P1DX[d], ay = ky + P1DY[d];
        int eta;

        if (!p1_pass(c, ax, ay, 0) || dist[ay][ax] >= P1_INF)
            continue;

        eta = dist[ay][ax] + 1;
        if (eta < best) best = eta;
    }
    return best;
}



static int p1_carrier_chase_goal(const P1Ctx* c, int owner,
    int* gx, int* gy)
{
    int dx, dy, best = P1_INF;
    Position carrier;
    if (owner < 0 || owner >= PLAYER_COUNT || !p1_active(&c->s, owner)) return 0;
    carrier = c->s.players[owner].pos;
    for (dy = -1; dy <= 1; ++dy) for (dx = -1; dx <= 1; ++dx) {
        int x = carrier.x + dx, y = carrier.y + dy;
        int path, score;
        if ((!dx && !dy) || !p1_pass(c, x, y, 0) || c->occ[y][x]) continue;
        path = c->dme[y][x];
        if (path >= P1_INF) continue;
        score = path * 100 + c->danger[y][x] * 90 +
            p1_imm(c, x, y) / 2 + p1_contest(c, x, y) * 60;
        if (score < best) { best = score; *gx = x; *gy = y; }
    }
    return best < P1_INF;
}

static int p1_intercept_range(int size)
{
    int range = size / 3;
    if (range < 3) range = 3;
    if (range > 6) range = 6;
    return range;
}

static Command p1_hunt(P1Ctx* c)
{
    unsigned char goal[P1_M][P1_M];
    int dkey[P1_M][P1_M];
    int gx = -1, gy = -1, gdir = -1, go = 0, i, d, k;
    int K = c->hp == 1 ? P1_K1 : P1_K2;
    int best = -1000000000, bestcmd = COMMAND_ATTACK_UP, contested = 0, alive = 0;
    int race_slack, late_bonus;
    int tie_dir = (c->p.x + 2 * c->p.y + c->me) & 3;

    memset(goal, 0, sizeof(goal));

    if (c->owner < 0) {
        int myd, ed = P1_INF;

        p1_bfs(c, c->s.key.x, c->s.key.y, 0, dkey);
        myd = p1_pickd(dkey[c->p.y][c->p.x]);

        for (i = 0; i < PLAYER_COUNT; ++i) {
            int de;

            if (!p1_alive(c, i)) continue;

            ++alive;
            de = p1_pickd(dkey[c->s.players[i].pos.y][c->s.players[i].pos.x]);

            if (de < ed) ed = de;

            if (abs(c->s.players[i].pos.x - c->s.key.x) +
                abs(c->s.players[i].pos.y - c->s.key.y) == 1)
                contested = 1;
        }

        race_slack = c->n / 2;
        if (race_slack < 3) race_slack = 3;
        if (race_slack > 8) race_slack = 8;

        late_bonus = c->s.turn / P1_SLACK_DIV;
        if (late_bonus > 3) late_bonus = 3;

        go = myd < P1_INF && (!alive || myd <= ed + race_slack + late_bonus);

        if (go) {
            int cnt = 0;

            for (d = 0; d < 4; ++d) {
                int nx = c->s.key.x + P1DX[d];
                int ny = c->s.key.y + P1DY[d];

                if (p1_pass(c, nx, ny, 0) && !c->occ[ny][nx]) {
                    goal[ny][nx] = 1;
                    ++cnt;
                }
            }

            if (!cnt) go = 0;
        }

        if (!go) {
            if (p1_post(c, c->s.key.x, c->s.key.y,
                (ed < P1_INF ? ed : 0) + 1, &gx, &gy, &gdir))
                goal[gy][gx] = 1;
            else
                goal[c->p.y][c->p.x] = 1;
        }
    }
    else {
        Position o = c->s.players[c->owner].pos;
        int chased = 0;
        int intercept_range = p1_intercept_range(c->n);

        if (c->dex[o.y][o.x] <= intercept_range &&
            p1_post(c, o.x, o.y, 0, &gx, &gy, &gdir)) {
            goal[gy][gx] = 1;
            chased = 1;
        }

        if (!chased && p1_carrier_chase_goal(c, c->owner, &gx, &gy)) {
            goal[gy][gx] = 1;
            chased = 1;
        }

        if (!chased && p1_cheb(c->p.x, c->p.y, o.x, o.y) <= P1_CHASE) {
            int bx = o.x, by = o.y, bd = c->dex[o.y][o.x], x, y;

            for (d = 0; d < 4; ++d) {
                int nx = o.x + P1DX[d], ny = o.y + P1DY[d];

                if (p1_pass(c, nx, ny, 1) && c->dex[ny][nx] < bd) {
                    bd = c->dex[ny][nx];
                    bx = nx;
                    by = ny;
                }
            }

            for (y = 0; y < c->n; ++y) {
                for (x = 0; x < c->n; ++x) {
                    if (p1_cheb(x, y, bx, by) == 1 &&
                        p1_pass(c, x, y, 0) && !c->occ[y][x]) {
                        goal[y][x] = 1;
                        chased = 1;
                    }
                }
            }
        }

        if (!chased) {
            if (p1_post(c, o.x, o.y, 0, &gx, &gy, &gdir))
                goal[gy][gx] = 1;
            else
                goal[c->p.y][c->p.x] = 1;
        }
    }

    p1_field(c, goal, K);

    for (k = 0; k < 12; ++k) {
        int kind = k / 4, dir = k % 4;
        int nx = c->p.x, ny = c->p.y, score, v;

        if (kind == 3) break;

        if (kind == 0) {
            nx += P1DX[dir];
            ny += P1DY[dir];

            if (!p1_pass(c, nx, ny, 0) || c->occ[ny][nx]) continue;

            v = c->val[ny][nx];
            if (v >= P1_INF) v = 200000;

            score = -(10 + K * (c->danger[ny][nx] > 3 ? 3 : c->danger[ny][nx]) + v)
                - p1_imm(c, nx, ny)
                - p1_contest(c, nx, ny) * (c->hp == 1 ? 150 : 50);
        }
        else if (kind == 1) {
            v = c->val[c->p.y][c->p.x];
            if (v >= P1_INF) v = 200000;

            score = -(10 + K * (c->danger[c->p.y][c->p.x] > 3 ? 3 : c->danger[c->p.y][c->p.x]) + v)
                - p1_imm(c, c->p.x, c->p.y)
                + p1_attack_value(c, dir)
                + (c->p.x == gx && c->p.y == gy && dir == gdir ? 25 : 0);
        }
        else {
            if (c->owner != -1 ||
                c->p.x + P1DX[dir] != c->s.key.x ||
                c->p.y + P1DY[dir] != c->s.key.y)
                continue;

            score = (contested ? 500 : 1500) - p1_imm(c, c->p.x, c->p.y);
        }

        if (dir == tie_dir) ++score;

        if (score > best) {
            best = score;
            bestcmd = k;
        }
    }

    return (Command)bestcmd;
}

static Command p1_carry(P1Ctx* c)
{
    int cv[P1_M][P1_M], x, y, d, changed, allowed;
    int best = 2000000000, bestcmd = -1, bestsafe = -1, retreat = -1;
    int tie_dir = (c->p.x + 2 * c->p.y + c->me) & 3;

    for (y = 0; y < P1_M; ++y)
        for (x = 0; x < P1_M; ++x)
            cv[y][x] = P1_INF * 100;

    cv[c->ex.y][c->ex.x] = 0;

    do {
        changed = 0;

        for (y = 0; y < c->n; ++y) {
            for (x = 0; x < c->n; ++x) {
                int cost;

                if (cv[y][x] >= P1_INF * 100) continue;

                cost = cv[y][x] + 1 + (c->danger[y][x] > 0 ? 1000 : 0);

                for (d = 0; d < 4; ++d) {
                    int nx = x + P1DX[d], ny = y + P1DY[d];

                    if (!p1_pass(c, nx, ny, 1) || c->occ[ny][nx]) continue;

                    if (cost < cv[ny][nx]) {
                        cv[ny][nx] = cost;
                        changed = 1;
                    }
                }
            }
        }
    } while (changed);

    allowed = c->hp - 1;

    for (d = 0; d < 4; ++d) {
        int nx = c->p.x + P1DX[d], ny = c->p.y + P1DY[d];
        int total, D, key, safe, mind = 100, i;

        if (!p1_pass(c, nx, ny, 1) || c->occ[ny][nx] ||
            cv[ny][nx] >= P1_INF * 100)
            continue;

        total = 1 + (c->danger[ny][nx] > 0 ? 1000 : 0) + cv[ny][nx];
        D = total / 1000;

        key = (total % 1000) * 1000 + D * 2000 +
            p1_contest(c, nx, ny) * 500 + (d == tie_dir ? 0 : 1);

        if (D <= allowed && key < best) {
            best = key;
            bestcmd = d;
        }

        for (i = 0; i < PLAYER_COUNT; ++i) {
            if (p1_alive(c, i)) {
                int cd = p1_cheb(nx, ny,
                    c->s.players[i].pos.x, c->s.players[i].pos.y);

                if (cd < mind) mind = cd;
            }
        }

        safe = (c->danger[ny][nx] ? 0 : 100000)
            + (mind > 3 ? 3 : mind) * 1000
            - (cv[ny][nx] % 1000) * 300
            - p1_contest(c, nx, ny) * 5000;

        if (safe > bestsafe) {
            bestsafe = safe;
            retreat = d;
        }
    }

    if (bestcmd >= 0) return (Command)(COMMAND_UP + bestcmd);
    if (retreat >= 0) return (Command)(COMMAND_UP + retreat);

    for (d = 0; d < 4; ++d)
        if (p1_pass(c, c->p.x + P1DX[d], c->p.y + P1DY[d], 1))
            return (Command)(COMMAND_UP + d);

    return COMMAND_UP;
}

static Command player1_choose_command_v1(const char* state_path)
{
    P1Ctx c;
    FILE* file = fopen(state_path, "r");
    int ok, d;

    if (!file) return COMMAND_ATTACK_UP;

    ok = snapshot_read(file, &c.s);
    fclose(file);

    if (!ok || c.s.size < 3 || c.s.self < 0 || c.s.self >= PLAYER_COUNT)
        return COMMAND_ATTACK_UP;

    p1_init(&c);




    if (!c.carrier && c.owner >= 0 && c.owner < PLAYER_COUNT &&
        p1_alive(&c, c.owner) && c.s.players[c.owner].hp == 1 &&
        c.dex[c.s.players[c.owner].pos.y][c.s.players[c.owner].pos.x] <= 2) {
        Position holder = c.s.players[c.owner].pos;
        int drop_x = holder.x, drop_y = holder.y;
        int drop_risk = 0, best_drop_dist = P1_INF, can_hit_holder = 0;
        int my_eta, rival_eta = P1_INF, best_eta = P1_INF;
        int best_move = -1, best_score = P1_INF;
        int e, a, d;



        for (a = -1; a < 4; ++a) {
            int hx = holder.x, hy = holder.y, hits = 0, hd, exit_dist;
            if (a >= 0) {
                hx += P1DX[a];
                hy += P1DY[a];
                if (!p1_pass(&c, hx, hy, 1) ||
                    (c.occ[hy][hx] && (hx != holder.x || hy != holder.y)) ||
                    c.dex[hy][hx] >= c.dex[holder.y][holder.x])
                    continue;
            }

            for (e = 0; e < PLAYER_COUNT; ++e) {
                Position rival;
                int can_hit = 0;
                if (e == c.me || e == c.owner || !p1_alive(&c, e)) continue;
                rival = c.s.players[e].pos;
                for (hd = 0; hd < 4; ++hd)
                    if (p1_fan(rival.x, rival.y, hd, hx, hy)) can_hit = 1;
                if (can_hit) ++hits;
            }

            exit_dist = c.dex[hy][hx];
            if (hits > drop_risk ||
                (hits == drop_risk && hits > 0 &&
                    exit_dist < best_drop_dist)) {
                drop_risk = hits;
                best_drop_dist = exit_dist;
                drop_x = (hx == c.ex.x && hy == c.ex.y)
                    ? c.s.key_start.x : hx;
                drop_y = (hx == c.ex.x && hy == c.ex.y)
                    ? c.s.key_start.y : hy;
            }
        }

        my_eta = p1_pickup_eta(&c, c.p.x, c.p.y, drop_x, drop_y);

        for (e = 0; e < PLAYER_COUNT; ++e) {
            int eta;
            if (e == c.me || e == c.owner || !p1_alive(&c, e)) continue;
            eta = p1_pickup_eta(&c, c.s.players[e].pos.x,
                c.s.players[e].pos.y, drop_x, drop_y);
            if (eta < rival_eta) rival_eta = eta;
        }


        for (a = -1; a < 4; ++a) {
            int hx = holder.x, hy = holder.y;
            if (a >= 0) {
                hx += P1DX[a];
                hy += P1DY[a];
                if (!p1_pass(&c, hx, hy, 1) ||
                    (c.occ[hy][hx] && (hx != holder.x || hy != holder.y)) ||
                    c.dex[hy][hx] >= c.dex[holder.y][holder.x])
                    continue;
            }
            for (d = 0; d < 4; ++d) {
                if (p1_fan(c.p.x, c.p.y, d, hx, hy))
                    can_hit_holder = 1;
            }
        }

        if (drop_risk && !can_hit_holder && my_eta < P1_INF &&
            rival_eta <= my_eta + 2 && my_eta > 1) {
            for (d = 0; d < 4; ++d) {
                int nx = c.p.x + P1DX[d], ny = c.p.y + P1DY[d];
                int eta, score;

                if (!p1_pass(&c, nx, ny, 0) || c.occ[ny][nx]) continue;
                eta = p1_pickup_eta(&c, nx, ny, drop_x, drop_y);
                if (eta >= P1_INF) continue;

                score = eta * 1000
                    + p1_imm(&c, nx, ny) * (c.hp == 1 ? 6 : 2)
                    + p1_contest(&c, nx, ny) * 250;
                if (d == ((c.p.x + 2 * c.p.y + c.me) & 3)) --score;

                if (score < best_score) {
                    best_score = score;
                    best_eta = eta;
                    best_move = d;
                }
            }

            if (best_move >= 0 && best_eta <= my_eta)
                return (Command)(COMMAND_UP + best_move);
        }
    }

    if (!c.carrier && c.owner >= 0 && c.owner < PLAYER_COUNT &&
        p1_alive(&c, c.owner) && c.s.players[c.owner].hp >= 2 &&
        c.dex[c.s.players[c.owner].pos.y][c.s.players[c.owner].pos.x] <= 1) {

        int dstart[P1_M][P1_M];
        int best_route = P1_INF;
        int best_dir = -1;

        p1_bfs(&c, c.s.key_start.x, c.s.key_start.y, 0, dstart);

        for (d = 0; d < 4; ++d) {
            int nx = c.p.x + P1DX[d];
            int ny = c.p.y + P1DY[d];
            int route;

            if (!p1_pass(&c, nx, ny, 0) || c.occ[ny][nx] ||
                dstart[ny][nx] >= P1_INF)
                continue;

            route = dstart[ny][nx] * 1000
                + p1_imm(&c, nx, ny) * 4
                + p1_contest(&c, nx, ny) * 100;

            if (route < best_route) {
                best_route = route;
                best_dir = d;
            }
        }

        if (best_dir >= 0)
            return (Command)(COMMAND_UP + best_dir);
    }

    if (!c.carrier && c.owner >= 0 &&
        c.owner < PLAYER_COUNT && p1_alive(&c, c.owner)) {

        Position target = c.s.players[c.owner].pos;
        Position predicted[5];
        int weight[5], count = 0, total_weight = 0;
        int target_exit_distance = c.dex[target.y][target.x];
        int goal_x = -1, goal_y = -1, goal_dir = -1;
        int dGoal[P1_M][P1_M];
        int has_post, old_near = 100, best_score = -100000;
        int best_action = -1, tie_dir = (c.p.x + 2 * c.p.y + c.me) & 3;
        int i;

        if (target_exit_distance <= 4 &&
            !(c.s.players[c.owner].hp >= 2 && target_exit_distance <= 1)) {

            predicted[count] = target;
            weight[count++] = 1;

            for (d = 0; d < 4; ++d) {
                int nx = target.x + P1DX[d];
                int ny = target.y + P1DY[d];
                int next_distance, w;

                if (!p1_pass(&c, nx, ny, 1)) continue;

                next_distance = c.dex[ny][nx];
                if (next_distance >= P1_INF) continue;

                if (nx == c.ex.x && ny == c.ex.y)
                    w = target_exit_distance <= 2 ? 12 : 7;
                else if (next_distance < target_exit_distance)
                    w = 6;
                else if (next_distance == target_exit_distance)
                    w = 2;
                else
                    w = 1;

                if (c.occ[ny][nx] && (nx != c.p.x || ny != c.p.y))
                    w = 1;

                predicted[count].x = nx;
                predicted[count].y = ny;
                weight[count++] = w;
            }

            for (i = 0; i < count; ++i) {
                int cd = p1_cheb(c.p.x, c.p.y,
                    predicted[i].x, predicted[i].y);

                total_weight += weight[i];

                if (cd < old_near)
                    old_near = cd;
            }

            has_post = p1_post(&c, target.x, target.y, 0,
                &goal_x, &goal_y, &goal_dir);

            if (has_post)
                p1_bfs(&c, goal_x, goal_y, 0, dGoal);

            if (total_weight > 0) {
                for (d = 0; d < 4; ++d) {
                    int nx = c.p.x + P1DX[d];
                    int ny = c.p.y + P1DY[d];
                    int near_next = 100, ready_weight = 0, score;

                    if (!p1_pass(&c, nx, ny, 0) || c.occ[ny][nx])
                        continue;

                    for (i = 0; i < count; ++i) {
                        int cd = p1_cheb(nx, ny,
                            predicted[i].x, predicted[i].y);

                        if (cd < near_next)
                            near_next = cd;

                        if (cd == 1)
                            ready_weight += weight[i];
                    }

                    score = 0;

                    if (has_post && dGoal[c.p.y][c.p.x] < P1_INF &&
                        dGoal[ny][nx] < P1_INF) {
                        score += 70 * (dGoal[c.p.y][c.p.x] - dGoal[ny][nx]);
                    }

                    if (old_near < 100 && near_next < 100)
                        score += 18 * (old_near - near_next);

                    score += 90 * ready_weight / total_weight;
                    score -= (c.hp == 1) ? p1_imm(&c, nx, ny) / 8 : p1_imm(&c, nx, ny) / 2;
                    score -= p1_contest(&c, nx, ny) *
                        (c.hp == 1 ? 45 : 18);

                    if (d == tie_dir) ++score;

                    if (score > best_score) {
                        best_score = score;
                        best_action = d;
                    }
                }

                {
                    for (d = 0; d < 4; ++d) {
                        int covered = 0, score, side_bonus = 0;

                        for (i = 0; i < count; ++i) {
                            if (p1_fan(c.p.x, c.p.y, d,
                                predicted[i].x, predicted[i].y))
                                covered += weight[i];
                        }




                        if (target_exit_distance > 1) {
                            int e;
                            for (e = 0; e < PLAYER_COUNT; ++e) {
                                Position rival;
                                int old_exit, candidates = 0, hit_moves = 0;
                                int base;

                                if (e == c.me || e == c.owner || !p1_alive(&c, e))
                                    continue;

                                rival = c.s.players[e].pos;
                                {
                                    int rival_dist = p1_cheb(c.p.x, c.p.y,
                                        rival.x, rival.y);
                                    if (rival_dist > 2) continue;




                                    if (rival_dist == 1 &&
                                        p1_fan(c.p.x, c.p.y, d,
                                            rival.x, rival.y))
                                        side_bonus += c.s.players[e].hp == 1
                                        ? 200 : 100;

                                    if (rival_dist != 2) continue;
                                }

                                old_exit = c.dex[rival.y][rival.x];
                                base = 240;
                                if (old_exit <= 4)
                                    base += 80;

                                for (i = 0; i < 4; ++i) {
                                    int rx = rival.x + P1DX[i];
                                    int ry = rival.y + P1DY[i];
                                    int approaches;

                                    if (!p1_pass(&c, rx, ry, 0) || c.occ[ry][rx])
                                        continue;

                                    approaches = c.dex[ry][rx] < old_exit ||
                                        p1_cheb(c.p.x, c.p.y, rx, ry) < 2;
                                    if (!approaches) continue;

                                    ++candidates;
                                    if (p1_fan(c.p.x, c.p.y, d, rx, ry))
                                        ++hit_moves;
                                }

                                if (candidates > 0)
                                    side_bonus += base * hit_moves / candidates;
                            }
                        }
                        if ((covered * 100 < total_weight * 25 && side_bonus < 50) ||
                            (c.hp == 1 && c.danger[c.p.y][c.p.x] > 0 &&
                                covered * 100 < total_weight * 60 && side_bonus < 120))
                            continue;

                        score = 150 * covered / total_weight + side_bonus;

                        if (c.s.players[c.owner].hp == 1) {
                            score += 180 * covered / total_weight;
                            if (target_exit_distance <= 2)
                                score += 180 * covered / total_weight;
                        }
                        else if (target_exit_distance <= 2) {
                            score += 90 * covered / total_weight;
                        }

                        if (!(c.hp == 1 && c.danger[c.p.y][c.p.x] > 0 &&
                            c.s.players[c.owner].hp == 1 &&
                            covered * 100 >= total_weight * 60))
                            score -= p1_imm(&c, c.p.x, c.p.y) /
                            (c.hp == 1 ? 1 : 2);

                        if (d == tie_dir) ++score;

                        if (score > best_score) {
                            best_score = score;
                            best_action = 4 + d;
                        }
                    }
                }
            }
        }

        if (best_action >= 0 && best_score >= 35) {
            if (best_action < 4)
                return (Command)(COMMAND_UP + best_action);

            return (Command)(COMMAND_ATTACK_UP + best_action - 4);
        }
    }

    return c.carrier ? p1_carry(&c) : p1_hunt(&c);
}




enum { P1_MODELS = 6, P1_LOOKAHEAD = 5 };
typedef struct P1Memory {
    uint32_t magic;
    int turn, self, size;
    Snapshot previous;
    double belief[P1_MODELS];
    int trail_count;
    Position trail[6];
    int bait_active, bait_age;
    Position bait_post, bait_key;
    int guard_active;
    Position guard_post, guard_key;
    int stationary[PLAYER_COUNT];
    int fight_age, fight_owner;
} P1Memory;

#define P1_MEMORY_MAGIC UINT32_C(0x50314D37)

static int p1_active(const Snapshot* s, int i)
{
    return i >= 0 && i < PLAYER_COUNT && s->players[i].hp > 0 &&
        s->players[i].rank == 0;
}

static int p1_distance(const Snapshot* s, int ax, int ay, int bx, int by);

/* Detect a sustained fight around the key, far enough from the exit that
   taking an exit-side position can cut off the leading opponents. */
static int p1_battle_state(const Snapshot* s, int* owner_out)
{
    Position anchor;
    int owner = s->key_owner, participants = 0, i;
    if (owner >= 0) {
        if (owner >= PLAYER_COUNT || !p1_active(s, owner)) return 0;
        anchor = s->players[owner].pos;
    }
    else anchor = s->key;

    if (p1_distance(s, anchor.x, anchor.y, s->exit.x, s->exit.y) < 5)
        return 0;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        if (!p1_active(s, i)) continue;
        if (p1_distance(s, anchor.x, anchor.y,
            s->players[i].pos.x, s->players[i].pos.y) <= 4)
            ++participants;
    }
    if (participants < 2) return 0;
    if (owner_out) *owner_out = owner;
    return 1;
}

static int p1_distance(const Snapshot* s, int ax, int ay, int bx, int by)
{
    (void)s;
    return abs(ax - bx) + abs(ay - by);
}



static Position p1_model_step(const Snapshot* s, int who, int model)
{
    static const int dx[4] = { 0, 0, -1, 1 }, dy[4] = { -1, 1, 0, 0 };
    Position here = s->players[who].pos, target = here, best = here;
    int best_value = P1_INF, d, i, best_enemy = -1;
    P1Ctx c;
    int dist[P1_M][P1_M];

    c.s = *s;
    c.s.self = who;
    p1_init(&c);
    if (model == 1) {
        int nearest = P1_INF;
        for (i = 0; i < PLAYER_COUNT; ++i) {
            int q;
            if (i == who || !p1_active(s, i)) continue;
            q = p1_distance(s, here.x, here.y,
                s->players[i].pos.x, s->players[i].pos.y);
            if (q < nearest) { nearest = q; best_enemy = i; }
        }
        if (best_enemy >= 0) target = s->players[best_enemy].pos;
    }
    else if (model == 2) {
        int gx = -1, gy = -1, gd = -1;
        if (s->key_owner >= 0 && s->key_owner != who &&
            p1_post(&c, s->players[s->key_owner].pos.x,
                s->players[s->key_owner].pos.y, 0, &gx, &gy, &gd)) {
            target.x = gx; target.y = gy;
        }
        else {
            target = s->exit;
        }
    }
    else if (model == 3 && s->key_owner >= 0 && s->key_owner != who) {
        target = s->players[s->key_owner].pos;
    }
    else if (model == 5) {
        int lowest_hp = MAX_HP + 1, nearest = P1_INF;
        for (i = 0; i < PLAYER_COUNT; ++i) {
            int q;
            if (i == who || !p1_active(s, i)) continue;
            q = p1_distance(s, here.x, here.y, s->players[i].pos.x,
                s->players[i].pos.y);
            if (s->players[i].hp < lowest_hp ||
                (s->players[i].hp == lowest_hp && q < nearest)) {
                lowest_hp = s->players[i].hp; nearest = q; best_enemy = i;
            }
        }
        if (best_enemy >= 0) target = s->players[best_enemy].pos;
    }
    else if (model == 4 && s->players[who].hp == 1) {
        int nearest = P1_INF;
        for (i = 0; i < PLAYER_COUNT; ++i) {
            int q;
            if (i == who || !p1_active(s, i)) continue;
            q = p1_distance(s, here.x, here.y,
                s->players[i].pos.x, s->players[i].pos.y);
            if (q < nearest) { nearest = q; best_enemy = i; }
        }
        if (best_enemy >= 0 && nearest <= 4) {
            int farthest = -1;
            for (d = 0; d < 4; ++d) {
                int nx = here.x + dx[d], ny = here.y + dy[d], q;
                if (nx < 0 || ny < 0 || nx >= s->size || ny >= s->size ||
                    s->terrain[ny][nx] == '#') continue;
                q = p1_distance(s, nx, ny, s->players[best_enemy].pos.x,
                    s->players[best_enemy].pos.y);
                if (q > farthest) { farthest = q; best.x = nx; best.y = ny; }
            }
            if (best.x != here.x || best.y != here.y) return best;
        }
    }

    if (model == 0 || (model == 3 && s->key_owner < 0) ||
        (model == 4 && best_enemy < 0)) {
        if (s->key_owner == who) target = s->exit;
        else if (s->key_owner >= 0) target = s->players[s->key_owner].pos;
        else target = s->key;
    }
    if (target.x < 0 || target.y < 0 || target.x >= s->size ||
        target.y >= s->size || s->terrain[target.y][target.x] == '#')
        return here;

    p1_bfs(&c, target.x, target.y, s->key_owner == who, dist);
    best_value = dist[here.y][here.x];
    for (d = 0; d < 4; ++d) {
        int nx = here.x + dx[d], ny = here.y + dy[d], occupied = 0;
        if (nx < 0 || ny < 0 || nx >= s->size || ny >= s->size ||
            s->terrain[ny][nx] == '#') continue;
        if (s->terrain[ny][nx] == 'E' && s->key_owner != who) continue;
        for (i = 0; i < PLAYER_COUNT; ++i)
            if (i != who && p1_active(s, i) && s->players[i].pos.x == nx &&
                s->players[i].pos.y == ny) occupied = 1;
        if (occupied) continue;
        if (dist[ny][nx] < best_value) {
            best_value = dist[ny][nx]; best.x = nx; best.y = ny;
        }
    }
    return best;
}

static void p1_memory_load(const char* path, const Snapshot* s, P1Memory* m)
{
    char memory_path[1024];
    FILE* f;
    int i;
    memset(m, 0, sizeof(*m));
    for (i = 0; i < P1_MODELS; ++i) m->belief[i] = 1.0 / P1_MODELS;
    if (!path || strlen(path) > sizeof(memory_path) - 32) return;
    snprintf(memory_path, sizeof(memory_path), "%s.p1-memory", path);
    f = fopen(memory_path, "rb");
    if (!f) return;
    if (fread(m, sizeof(*m), 1, f) != 1) memset(m, 0, sizeof(*m));
    fclose(f);
    if (m->magic != P1_MEMORY_MAGIC || m->self != s->self ||
        m->size != s->size || m->turn < 0 || m->turn >= s->turn) {
        memset(m, 0, sizeof(*m));
        for (i = 0; i < P1_MODELS; ++i) m->belief[i] = 1.0 / P1_MODELS;
    }
    else {
        double sum = 0.0;
        if (m->trail_count < 0 || m->trail_count > 6) m->trail_count = 0;
        for (i = 0; i < P1_MODELS; ++i) {
            if (!(m->belief[i] > 0.0 && m->belief[i] <= 1.0))
                m->belief[i] = 1.0 / P1_MODELS;
            sum += m->belief[i];
        }
        if (sum > 0.0) for (i = 0; i < P1_MODELS; ++i) m->belief[i] /= sum;
    }
}

static void p1_memory_update(const Snapshot* s, P1Memory* m)
{
    int i, model, count = 0, battle_owner = -1;
    double likelihood[P1_MODELS], total = 0.0;
    if (m->magic == P1_MEMORY_MAGIC && m->turn + 1 == s->turn) {
        if (m->previous.players[s->self].deaths == s->players[s->self].deaths) {
            if (m->trail_count >= 6) {
                for (i = 1; i < 6; ++i) m->trail[i - 1] = m->trail[i];
                m->trail_count = 5;
            }
            m->trail[m->trail_count++] = m->previous.players[s->self].pos;
        }
        else m->trail_count = 0;
        for (i = 0; i < PLAYER_COUNT; ++i) {
            Position before, now;
            if (i == s->self || !p1_active(&m->previous, i) || !p1_active(s, i)) {
                m->stationary[i] = 0;
                continue;
            }
            before = m->previous.players[i].pos;
            now = s->players[i].pos;
            if (before.x == now.x && before.y == now.y) {
                if (m->stationary[i] < 8) ++m->stationary[i];
            }
            else m->stationary[i] = 0;
        }
        for (i = 0; i < PLAYER_COUNT; ++i)
            if (i != s->self && p1_active(&m->previous, i)) ++count;
        for (model = 0; model < P1_MODELS; ++model) {
            int error = 0;
            for (i = 0; i < PLAYER_COUNT; ++i) {
                Position predicted, actual;
                if (i == s->self || !p1_active(&m->previous, i)) continue;
                actual = s->players[i].pos;
                if (!p1_active(s, i)) { error += 2; continue; }
                predicted = p1_model_step(&m->previous, i, model);
                error += p1_distance(s, predicted.x, predicted.y, actual.x, actual.y);
            }
            likelihood[model] = m->belief[model] * exp(-(double)error /
                (double)(count > 0 ? count * 2 : 2));
            total += likelihood[model];
        }
        if (total > 0.0) {
            for (model = 0; model < P1_MODELS; ++model)
                m->belief[model] = 0.03 + 0.82 * likelihood[model] / total;
        }
    }
    else {
        m->trail_count = 0;
        memset(m->stationary, 0, sizeof(m->stationary));
    }
    if (s->key_owner != s->self || m->bait_age > 10) m->bait_active = 0;
    else if (m->bait_active) ++m->bait_age;
    if (m->guard_active && s->key_owner == s->self)
        m->guard_active = 0;
    if (p1_battle_state(s, &battle_owner)) {
        if (m->magic == P1_MEMORY_MAGIC && m->turn + 1 == s->turn &&
            m->fight_owner == battle_owner) {
            if (m->fight_age < 10000) ++m->fight_age;
        }
        else m->fight_age = 1;
        m->fight_owner = battle_owner;
    }
    else {
        m->fight_age = 0;
        m->fight_owner = -1;
    }
    m->magic = P1_MEMORY_MAGIC;
    m->turn = s->turn; m->self = s->self; m->size = s->size;
    m->previous = *s;
}

static void p1_memory_save(const char* path, const P1Memory* m)
{
    char memory_path[1024];
    FILE* f;
    if (!path || strlen(path) > sizeof(memory_path) - 32) return;
    snprintf(memory_path, sizeof(memory_path), "%s.p1-memory", path);
    f = fopen(memory_path, "wb");
    if (!f) return;
    fwrite(m, sizeof(*m), 1, f);
    fclose(f);
}

static int p1_in_attack_fan(Position from, int dir, Position at)
{
    int fx = from.x + P1DX[dir], fy = from.y + P1DY[dir];
    return dir < 2 ? (at.y == fy && abs(at.x - fx) <= 1) :
        (at.x == fx && abs(at.y - fy) <= 1);
}

static int p1_open_degree(const P1Ctx* c, int x, int y)
{
    int d, n = 0;
    for (d = 0; d < 4; ++d) {
        int nx = x + P1DX[d], ny = y + P1DY[d];
        if (p1_pass(c, nx, ny, 0)) ++n;
    }
    return n;
}



static void p1_bfs_bait_route(const P1Ctx* c, int sx, int sy,
    int dist[P1_M][P1_M])
{
    int qx[P1_M * P1_M], qy[P1_M * P1_M], h = 0, t = 0, x, y, d;
    for (y = 0; y < P1_M; ++y) for (x = 0; x < P1_M; ++x) dist[y][x] = P1_INF;
    dist[sy][sx] = 0; qx[t] = sx; qy[t++] = sy;
    while (h < t) {
        x = qx[h]; y = qy[h++];
        for (d = 0; d < 4; ++d) {
            int nx = x + P1DX[d], ny = y + P1DY[d];
            if (!p1_pass(c, nx, ny, 0) || c->occ[ny][nx] ||
                (c->danger[ny][nx] > 0 &&
                    !(nx == c->p.x && ny == c->p.y)) ||
                dist[ny][nx] != P1_INF) continue;
            dist[ny][nx] = dist[y][x] + 1;
            qx[t] = nx; qy[t++] = ny;
        }
    }
}


static int p1_bait_coverage(const P1Ctx* c, Position post, Position key)
{
    int d, a, covered = 0;
    for (d = 0; d < 4; ++d) {
        Position cell;
        cell.x = key.x + P1DX[d]; cell.y = key.y + P1DY[d];
        if (!p1_pass(c, cell.x, cell.y, 0) ||
            (cell.x == post.x && cell.y == post.y) ||
            c->occ[cell.y][cell.x]) continue;
        for (a = 0; a < 4; ++a) {
            if (p1_in_attack_fan(post, a, cell)) { ++covered; break; }
        }
    }
    return covered;
}



static int p1_exit_crowded(const P1Ctx* c)
{
    int i, near = 0, close = 0;
    if (!c->carrier || c->hp < 2) return 0;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        int d;
        Position q;
        if (!p1_alive(c, i)) continue;
        q = c->s.players[i].pos;
        d = p1_distance(&c->s, q.x, q.y, c->ex.x, c->ex.y);
        if (d <= 5) ++near;
        if (d <= 3) ++close;
    }
    return near >= 2 && close >= 1;
}

static int p1_should_start_bait(const P1Ctx* c)
{
    return c->carrier && c->hp == 2 && c->dex[c->p.y][c->p.x] <= 8 &&
        p1_exit_crowded(c);
}



static int p1_find_bait_plan(const P1Ctx* c, Position* post_out,
    Position* key_out)
{
    int x, y, d, i, best = -P1_INF;
    int path[P1_M][P1_M];
    Position best_post = c->p, best_key = c->p;
    int nearest_exit = c->dex[c->p.y][c->p.x];
    if (!p1_should_start_bait(c)) return 0;
    p1_bfs_bait_route(c, c->p.x, c->p.y, path);

    for (y = 0; y < c->n; ++y) for (x = 0; x < c->n; ++x) {
        Position post;
        int post_path = path[y][x], nearest_enemy = P1_INF;
        if (!p1_pass(c, x, y, 0) || c->occ[y][x] ||
            post_path < 1 || post_path > 7 || c->dex[y][x] < nearest_exit + 2 ||
            p1_open_degree(c, x, y) < 2 || c->danger[y][x] > 0) continue;
        post.x = x; post.y = y;
        for (i = 0; i < PLAYER_COUNT; ++i) if (p1_alive(c, i)) {
            int q = p1_distance(&c->s, x, y,
                c->s.players[i].pos.x, c->s.players[i].pos.y);
            if (q < nearest_enemy) nearest_enemy = q;
        }
        if (nearest_enemy == P1_INF || nearest_enemy > 10) continue;

        for (d = 0; d < 4; ++d) {
            Position key;
            int coverage, score, enemy_to_key = P1_INF;
            key.x = x + P1DX[d]; key.y = y + P1DY[d];
            if (!p1_pass(c, key.x, key.y, 0) || c->occ[key.y][key.x] ||
                (key.x == c->ex.x && key.y == c->ex.y) ||
                c->dex[key.y][key.x] < nearest_exit + 2 ||
                p1_open_degree(c, key.x, key.y) < 2) continue;
            coverage = p1_bait_coverage(c, post, key);
            if (coverage < 2) continue;
            for (i = 0; i < PLAYER_COUNT; ++i) if (p1_alive(c, i)) {
                int q = p1_distance(&c->s, key.x, key.y,
                    c->s.players[i].pos.x, c->s.players[i].pos.y);
                if (q < enemy_to_key) enemy_to_key = q;
            }
            if (enemy_to_key > 10) continue;
            score = c->dex[key.y][key.x] * 5 + enemy_to_key * 4 +
                coverage * 45 + p1_open_degree(c, key.x, key.y) * 8 -
                post_path * 24 - p1_imm(c, x, y) / 4;
            if (score > best) {
                best = score; best_post = post; best_key = key;
            }
        }
    }
    if (best == -P1_INF) return 0;
    *post_out = best_post; *key_out = best_key;
    return 1;
}

static int p1_bait_command(const Snapshot* s, P1Memory* memory, Command* out)
{
    P1Ctx c;
    int d, best_dir = -1, best_dist = P1_INF, valid_post;
    Position post, key;
    memset(&c, 0, sizeof(c)); c.s = *s; p1_init(&c);
    if (!c.carrier || c.hp < 2) { memory->bait_active = 0; return 0; }

    if (!memory->bait_active) {
        if (!p1_find_bait_plan(&c, &post, &key)) return 0;
        memory->bait_active = 1; memory->bait_age = 0;
        memory->bait_post = post; memory->bait_key = key;
    }
    if (memory->bait_age > 7) { memory->bait_active = 0; return 0; }
    post = memory->bait_post; key = memory->bait_key;
    valid_post = p1_pass(&c, post.x, post.y, 0) && p1_pass(&c, key.x, key.y, 0) &&
        p1_distance(s, post.x, post.y, key.x, key.y) == 1 &&
        p1_bait_coverage(&c, post, key) >= 2;
    if (!valid_post || p1_exit_crowded(&c) == 0) {
        memory->bait_active = 0;
        return 0;
    }
    if (c.p.x == post.x && c.p.y == post.y) {
        int drop_dir;
        for (drop_dir = 0; drop_dir < 4; ++drop_dir)
            if (post.x + P1DX[drop_dir] == key.x &&
                post.y + P1DY[drop_dir] == key.y) {
                *out = (Command)(COMMAND_DROP_UP + drop_dir);
                return 1;
            }
        memory->bait_active = 0; return 0;
    }
    p1_bfs_bait_route(&c, post.x, post.y, c.val);
    for (d = 0; d < 4; ++d) {
        int nx = c.p.x + P1DX[d], ny = c.p.y + P1DY[d];
        if (!p1_pass(&c, nx, ny, 1) || c.occ[ny][nx] ||
            c.val[ny][nx] >= c.val[c.p.y][c.p.x]) continue;
        if (c.val[ny][nx] < best_dist) { best_dist = c.val[ny][nx]; best_dir = d; }
    }
    if (best_dir < 0) { memory->bait_active = 0; return 0; }
    *out = (Command)best_dir;
    return 1;
}




static int p1_boxed_key_guard(const Snapshot* s, P1Memory* memory, Command* out)
{
    P1Ctx c;
    int d, i, nearby = 0, best_dir = -1, best_score = -P1_INF;
    memset(&c, 0, sizeof(c)); c.s = *s; p1_init(&c);

    if (!memory->guard_active && c.carrier && c.dex[c.p.y][c.p.x] > 1) {
        for (i = 0; i < PLAYER_COUNT; ++i) if (i != c.me && p1_alive(&c, i) &&
            p1_cheb(c.p.x, c.p.y, s->players[i].pos.x,
                s->players[i].pos.y) <= (c.hp == 1 ? 5 : 3)) ++nearby;


        if (nearby < 1 ||
            c.danger[c.p.y][c.p.x] > 0) return 0;

        for (d = 0; d < 4; ++d) {
            int kx = c.p.x + P1DX[d], ky = c.p.y + P1DY[d];
            int nearest = P1_INF, score;
            Position post = c.p, key;
            if (!p1_pass(&c, kx, ky, 0) || c.occ[ky][kx] ||
                c.danger[ky][kx] > 0) continue;
            key.x = kx; key.y = ky;
            if (p1_bait_coverage(&c, post, key) < 1) continue;
            for (i = 0; i < PLAYER_COUNT; ++i) if (i != c.me && p1_alive(&c, i)) {
                int q = p1_distance(s, kx, ky, s->players[i].pos.x,
                    s->players[i].pos.y);
                if (q < nearest) nearest = q;
            }

            score = nearest * 80 + c.dex[ky][kx] * 8 -
                p1_open_degree(&c, kx, ky) * 12 - c.danger[ky][kx] * 50;
            if (score > best_score) { best_score = score; best_dir = d; }
        }
        if (best_dir < 0) return 0;
        memory->guard_active = 1;
        memory->guard_post = c.p;
        memory->guard_key.x = c.p.x + P1DX[best_dir];
        memory->guard_key.y = c.p.y + P1DY[best_dir];
        *out = (Command)(COMMAND_DROP_UP + best_dir);
        return 1;
    }

    if (s->key_owner == c.me) {
        memory->guard_active = 0;
        return 0;
    }




    if (s->key_owner >= 0 && s->key_owner != c.me &&
        p1_active(s, s->key_owner)) {
        Position carrier = s->players[s->key_owner].pos;
        int carrier_exit = c.dex[carrier.y][carrier.x];
        int charge = s->players[c.me].attack_charge;
        if (carrier_exit == 1 && charge > 0) for (d = 0; d < 4; ++d) {
            if (p1_in_attack_fan(c.p, d, c.ex)) {
                *out = (Command)(COMMAND_ATTACK_UP + d);
                return 1;
            }
        }
        {
            int gx = -1, gy = -1, gd = -1;
            if (p1_post(&c, carrier.x, carrier.y, 0, &gx, &gy, &gd)) {
                if (gx == c.p.x && gy == c.p.y) {




                    if (charge > 1 && p1_attack_value(&c, gd) > 0) {
                        *out = (Command)(COMMAND_ATTACK_UP + gd);
                        return 1;
                    }
                }
                else {
                    int dist[P1_M][P1_M], best_step = -1, best = P1_INF;
                    p1_bfs(&c, gx, gy, 0, dist);
                    for (d = 0; d < 4; ++d) {
                        int nx = c.p.x + P1DX[d], ny = c.p.y + P1DY[d];
                        int score;
                        if (!p1_pass(&c, nx, ny, 0) || c.occ[ny][nx] ||
                            dist[ny][nx] >= dist[c.p.y][c.p.x]) continue;
                        if (c.hp == 1 && carrier_exit > 1 && c.danger[ny][nx] > 0)
                            continue;
                        score = dist[ny][nx] * 100 + c.danger[ny][nx] *
                            (c.hp == 1 ? 90 : 25);
                        if (score < best) { best = score; best_step = d; }
                    }
                    if (best_step >= 0) {
                        *out = (Command)best_step;
                        return 1;
                    }
                }
            }
        }
    }

    if (!memory->guard_active) return 0;

    {
        int targets[PLAYER_COUNT] = { 0 };
        int charge = s->players[c.me].attack_charge;
        int best_attack = -1, best_value = 0, threatened = 0;
        int urgent_carrier = 0, attack_allowed;
        if (s->key_owner >= 0 && s->key_owner != c.me &&
            p1_active(s, s->key_owner)) {
            Position carrier = s->players[s->key_owner].pos;
            urgent_carrier = c.dex[carrier.y][carrier.x] <= 1;
        }
        for (i = 0; i < PLAYER_COUNT; ++i) if (i != c.me && p1_alive(&c, i)) {
            Position q = s->players[i].pos;
            int kd = p1_distance(s, q.x, q.y, s->key.x, s->key.y);
            int pd = p1_cheb(q.x, q.y, c.p.x, c.p.y);
            if (i == s->key_owner || kd <= 6 || pd <= 4) targets[i] = 1;
            if (pd <= 1 || (s->key_owner < 0 && kd <= 1))
                threatened = 1;
        }
        attack_allowed = charge > 0 && (charge > 1 || threatened || urgent_carrier) &&
            !(c.hp == 1 && c.danger[c.p.y][c.p.x] > 0 && !urgent_carrier);
        if (attack_allowed) for (d = 0; d < 4; ++d) {
            int value;
            if (c.hp == 1 && c.danger[c.p.y][c.p.x] > 0 && urgent_carrier) {
                int carrier_target[PLAYER_COUNT] = { 0 };
                carrier_target[s->key_owner] = 1;
                value = p1_attack_value_for(&c, c.p, d, carrier_target);
            }
            else value = p1_attack_value_for(&c, c.p, d, targets);
            if (value > best_value) { best_value = value; best_attack = d; }
        }
        if (best_attack >= 0 && best_value > 0) {
            *out = (Command)(COMMAND_ATTACK_UP + best_attack);
            return 1;
        }
    }




    {
        int targets[PLAYER_COUNT] = { 0 }, opponents = 0;
        int from[P1_M][P1_M], to[P1_M][P1_M];
        int enemy_dist[PLAYER_COUNT][P1_M][P1_M];
        int gx = -1, gy = -1, best_score = -P1_INF;
        p1_bfs(&c, c.p.x, c.p.y, 0, from);
        for (i = 0; i < PLAYER_COUNT; ++i) if (i != c.me && p1_alive(&c, i)) {
            Position q = s->players[i].pos;
            int kd = p1_distance(s, q.x, q.y, s->key.x, s->key.y);
            int pd = p1_cheb(c.p.x, c.p.y, q.x, q.y);
            if (i == s->key_owner || kd <= 6 || pd <= 4) {
                targets[i] = 1;
                ++opponents;
                p1_bfs(&c, q.x, q.y, 0, enemy_dist[i]);
            }
        }
        if (opponents > 0) {
            int x, y;
            for (y = 0; y < c.n; ++y) for (x = 0; x < c.n; ++x) {
                int nearest = P1_INF, path = from[y][x];
                int attack = 0, score;
                if (!p1_pass(&c, x, y, 0) || c.occ[y][x] ||
                    path >= P1_INF || path > 7) continue;
                if (c.hp == 1 && c.danger[y][x] > 0) continue;
                for (i = 0; i < PLAYER_COUNT; ++i) if (targets[i]) {
                    int qd = enemy_dist[i][y][x];
                    if (qd < nearest) nearest = qd;
                }
                {
                    Position post = { x, y };
                    int a;
                    for (a = 0; a < 4; ++a) {
                        int v = p1_attack_value_for(&c, post, a, targets);
                        if (v > attack) attack = v;
                    }
                }
                score = attack * 2 - nearest * 85 - path * 48;
                score -= c.danger[y][x] * (c.hp == 1 ? 130 : (attack > 0 ? 18 : 55));
                if (score > best_score) { best_score = score; gx = x; gy = y; }
            }
            if (gx >= 0 && (gx != c.p.x || gy != c.p.y)) {
                int best_step = -1, best_step_score = P1_INF;
                p1_bfs(&c, gx, gy, 0, to);
                for (d = 0; d < 4; ++d) {
                    int nx = c.p.x + P1DX[d], ny = c.p.y + P1DY[d];
                    int step_score;
                    if (!p1_pass(&c, nx, ny, 0) || c.occ[ny][nx] ||
                        to[ny][nx] >= to[c.p.y][c.p.x]) continue;
                    if (c.hp == 1 && c.danger[ny][nx] > 0) continue;
                    step_score = to[ny][nx] * 100 + c.danger[ny][nx] *
                        (c.hp == 1 ? 90 : 25);
                    if (step_score < best_step_score) {
                        best_step_score = step_score; best_step = d;
                    }
                }
                if (best_step >= 0) {
                    memory->guard_post.x = gx; memory->guard_post.y = gy;
                    *out = (Command)best_step;
                    return 1;
                }
            }


            {
                int target = -1, target_dist = P1_INF, best_step = -1;
                int best_step_score = P1_INF;
                for (i = 0; i < PLAYER_COUNT; ++i) if (targets[i] &&
                    enemy_dist[i][c.p.y][c.p.x] < target_dist) {
                    target_dist = enemy_dist[i][c.p.y][c.p.x]; target = i;
                }
                if (target >= 0) {
                    for (d = 0; d < 4; ++d) {
                        int nx = c.p.x + P1DX[d], ny = c.p.y + P1DY[d];
                        int dd, score;
                        if (!p1_pass(&c, nx, ny, 0) || c.occ[ny][nx]) continue;
                        if (c.hp == 1 && c.danger[ny][nx] > 0) continue;
                        dd = enemy_dist[target][ny][nx];
                        if (dd >= target_dist) continue;
                        score = dd * 100 + c.danger[ny][nx] *
                            (c.hp == 1 ? 90 : 25);
                        if (score < best_step_score) {
                            best_step_score = score; best_step = d;
                        }
                    }
                    if (best_step >= 0) {
                        *out = (Command)best_step;
                        return 1;
                    }
                    if (s->players[c.me].attack_charge > 1 && c.hp > 1) {
                        Position q = s->players[target].pos;
                        int face = abs(q.x - c.p.x) > abs(q.y - c.p.y) ?
                            (q.x < c.p.x ? 2 : 3) : (q.y < c.p.y ? 0 : 1);
                        *out = (Command)(COMMAND_ATTACK_UP + face);
                        return 1;
                    }
                }
            }
        }
        else {
            memory->guard_active = 0;
            return 0;
        }
    }
    memory->guard_active = 0;
    return 0;
}


/* Once a distant key fight starts (or a carrier fight lasts several turns),
   move to the exit side of the opponent closest to the door. This keeps P1
   outside the middle of the fight while putting that opponent in attack range. */
static int p1_exit_side_sweep(const Snapshot* s, P1Memory* memory,
    Command* out)
{
    P1Ctx c;
    int battle_owner = -1, targets[PLAYER_COUNT] = { 0 };
    int nearest_exit = P1_INF, target_count = 0, i, d, x, y;
    int best_attack = -1, best_attack_value = 0;
    int best_goal_x = -1, best_goal_y = -1, best_goal_score = P1_INF;
    int from[P1_M][P1_M];
    int floor_key_threat = 0, door_threat = 0;
    int holding_post = memory->guard_active && s->key_owner == -1 &&
        memory->guard_key.x == s->key.x && memory->guard_key.y == s->key.y;

    if (p1_distance(s, s->players[s->self].pos.x,
        s->players[s->self].pos.y, s->exit.x, s->exit.y) <= 8) {
        for (i = 0; i < PLAYER_COUNT; ++i) {
            if (i != s->self && p1_active(s, i) &&
                p1_distance(s, s->players[i].pos.x, s->players[i].pos.y,
                    s->exit.x, s->exit.y) <= 4) {
                door_threat = 1;
                break;
            }
        }
    }

    if (s->key_owner == -1 &&
        p1_distance(s, s->key.x, s->key.y, s->exit.x, s->exit.y) >= 5) {
        for (i = 0; i < PLAYER_COUNT; ++i) {
            if (i != s->self && p1_active(s, i) &&
                p1_distance(s, s->players[i].pos.x, s->players[i].pos.y,
                    s->key.x, s->key.y) <= 4) {
                floor_key_threat = 1;
                break;
            }
        }
    }
    if (!p1_battle_state(s, &battle_owner) && !holding_post &&
        !floor_key_threat && !door_threat) return 0;
    /* Floor-key and door-side threats are immediate. Distant carrier fights
       still need to become a standoff before P1 leaves its current route. */
    if (battle_owner >= 0 && !holding_post && !door_threat) {
        Position carrier = s->players[battle_owner].pos;
        if (memory->fight_age < 5 ||
            p1_distance(s, carrier.x, carrier.y, s->exit.x, s->exit.y) <= 2)
            return 0;
    }

    memset(&c, 0, sizeof(c)); c.s = *s; p1_init(&c);
    if (c.carrier || c.hp <= 0) return 0;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        Position q;
        int near_battle;
        if (i == c.me || !p1_alive(&c, i)) continue;
        q = s->players[i].pos;
        near_battle = holding_post
            ? (p1_distance(s, q.x, q.y, s->key.x, s->key.y) <= 6 ||
                p1_cheb(q.x, q.y, c.p.x, c.p.y) <= 4)
            : (battle_owner >= 0 &&
                p1_distance(s, q.x, q.y,
                    s->players[battle_owner].pos.x,
                    s->players[battle_owner].pos.y) <= 4) ||
            (door_threat && p1_distance(s, q.x, q.y,
                s->exit.x, s->exit.y) <= 4) ||
            (battle_owner < 0 && !door_threat &&
                p1_distance(s, q.x, q.y, s->key.x, s->key.y) <= 4);
        if (!near_battle) continue;
        if (c.dex[q.y][q.x] < nearest_exit) {
            nearest_exit = c.dex[q.y][q.x];
            memset(targets, 0, sizeof(targets));
            target_count = 0;
        }
        if (c.dex[q.y][q.x] == nearest_exit) {
            targets[i] = 1;
            ++target_count;
        }
    }
    if (!target_count || nearest_exit <= 1) return 0;

    p1_bfs(&c, c.p.x, c.p.y, 0, from);
    for (y = 0; y < c.n; ++y) for (x = 0; x < c.n; ++x) {
        Position post = { x, y };
        int path = from[y][x], separation = P1_INF, target = -1, score;
        if (!p1_pass(&c, x, y, 0) || c.occ[y][x] || path >= P1_INF ||
            c.dex[y][x] >= nearest_exit || (c.hp == 1 && c.danger[y][x] > 0))
            continue;
        for (i = 0; i < PLAYER_COUNT; ++i) if (targets[i]) {
            Position q = s->players[i].pos;
            int gap = p1_cheb(x, y, q.x, q.y);
            if (gap < separation) { separation = gap; target = i; }
        }
        /* Keep at least one cell of breathing room from the front opponent;
           prefer a two-cell gap where the three-cell fan can reach. */
        if (target < 0 || separation < 2 || separation > 4) continue;
        score = path * 24 + abs(separation - 2) * 22 +
            (nearest_exit - c.dex[y][x] - 1) * 9 +
            c.danger[y][x] * (c.hp == 1 ? 180 : 45);
        if (score < best_goal_score) {
            best_goal_score = score;
            best_goal_x = x; best_goal_y = y;
        }
    }
    if (best_goal_x < 0) return 0;
    memory->guard_active = 1;
    memory->guard_key = s->key;
    memory->guard_post.x = best_goal_x;
    memory->guard_post.y = best_goal_y;

    /* Save the post before attacking so the guard behavior persists even
       when an opponent is already in range on the first defensive turn. */
    if (s->players[c.me].attack_charge > 0) {
        for (d = 0; d < 4; ++d) {
            int value = p1_attack_value_for(&c, c.p, d, targets);
            if (value > best_attack_value) {
                best_attack_value = value;
                best_attack = d;
            }
        }
        if (best_attack >= 0) {
            *out = (Command)(COMMAND_ATTACK_UP + best_attack);
            return 1;
        }
    }

    if (best_goal_x == c.p.x && best_goal_y == c.p.y) {
        int best_step = -1, best_step_score = P1_INF;
        for (d = 0; d < 4; ++d) {
            int nx = c.p.x + P1DX[d], ny = c.p.y + P1DY[d];
            int gap = P1_INF, step_score;
            if (!p1_pass(&c, nx, ny, 0) || c.occ[ny][nx] ||
                c.dex[ny][nx] >= nearest_exit ||
                (c.hp == 1 && c.danger[ny][nx] > 0)) continue;
            for (i = 0; i < PLAYER_COUNT; ++i) if (targets[i]) {
                int q = p1_cheb(nx, ny, s->players[i].pos.x,
                    s->players[i].pos.y);
                if (q < gap) gap = q;
            }
            if (gap < 2 || gap > 4) continue;
            step_score = abs(gap - 2) * 22 +
                (nearest_exit - c.dex[ny][nx] - 1) * 9 +
                c.danger[ny][nx] * (c.hp == 1 ? 180 : 45);
            if (step_score < best_step_score) {
                best_step_score = step_score; best_step = d;
            }
        }
        if (best_step >= 0) { *out = (Command)best_step; return 1; }
        return 0;
    }

    p1_bfs(&c, best_goal_x, best_goal_y, 0, from);
    {
        int best_step = -1, best_step_score = P1_INF;
        for (d = 0; d < 4; ++d) {
            int nx = c.p.x + P1DX[d], ny = c.p.y + P1DY[d], score;
            if (!p1_pass(&c, nx, ny, 0) || c.occ[ny][nx] ||
                from[ny][nx] >= from[c.p.y][c.p.x]) continue;
            if (c.hp == 1 && c.danger[ny][nx] > 0) continue;
            score = from[ny][nx] * 100 + c.danger[ny][nx] *
                (c.hp == 1 ? 100 : 25);
            if (score < best_step_score) {
                best_step_score = score; best_step = d;
            }
        }
        if (best_step >= 0) { *out = (Command)best_step; return 1; }
    }
    return 0;
}




static Command p1_carrier_progress_override(const Snapshot* s,
    const P1Memory* memory, Command original)
{
    P1Ctx c;
    int i, j, repeats = 0, looping, best_dir = -1, best = P1_INF;
    if (s->key_owner != s->self) return original;
    memset(&c, 0, sizeof(c)); c.s = *s; p1_init(&c);
    for (i = 0; i < memory->trail_count; ++i) {
        int same = memory->trail[i].x == c.p.x && memory->trail[i].y == c.p.y;
        if (same) ++repeats;
        for (j = i + 1; j < memory->trail_count; ++j)
            if (memory->trail[i].x == memory->trail[j].x &&
                memory->trail[i].y == memory->trail[j].y) ++repeats;
    }
    looping = repeats >= 3;
    if (!looping && original >= COMMAND_UP && original <= COMMAND_RIGHT) {
        int d = original - COMMAND_UP;
        int nx = c.p.x + P1DX[d], ny = c.p.y + P1DY[d];
        if (p1_pass(&c, nx, ny, 1) && !c.occ[ny][nx] &&
            c.dex[ny][nx] < c.dex[c.p.y][c.p.x]) return original;
    }
    if (!looping) return original;

    for (i = 0; i < 4; ++i) {
        int nx = c.p.x + P1DX[i], ny = c.p.y + P1DY[i];
        int score, seen = 0, k;
        if (!p1_pass(&c, nx, ny, 1) || c.occ[ny][nx] ||
            c.dex[ny][nx] >= c.dex[c.p.y][c.p.x]) continue;
        for (k = 0; k < memory->trail_count; ++k)
            if (memory->trail[k].x == nx && memory->trail[k].y == ny) seen = 1;
        score = c.dex[ny][nx] * 100 + c.danger[ny][nx] *
            (c.hp == 1 ? 10000 : 30) + seen * 250;
        if (score < best) { best = score; best_dir = i; }
    }
    return best_dir >= 0 ? (Command)best_dir : original;
}



static int p1_last_charge_is_emergency(const P1Ctx* c, int dir)
{
    Position carrier;
    if (c->owner < 0 || c->owner == c->me || !p1_active(&c->s, c->owner)) return 0;
    if (c->occ[c->ex.y][c->ex.x]) return 0;
    carrier = c->s.players[c->owner].pos;
    if (c->dex[carrier.y][carrier.x] != 1) return 0;
    return p1_in_attack_fan(c->p, dir, c->ex);
}

static int p1_carrier_can_escape_next_turn(const P1Ctx* c)
{
    Position carrier;
    if (c->owner < 0 || c->owner == c->me || !p1_active(&c->s, c->owner)) return 0;
    carrier = c->s.players[c->owner].pos;
    return c->dex[carrier.y][carrier.x] == 1;
}

static int p1_standoff_targets(const P1Ctx* c, const P1Memory* memory,
    int target[PLAYER_COUNT])
{
    int i, count = 0;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        target[i] = 0;
        if (i == c->me || i == c->owner || !p1_alive(c, i) ||
            c->s.players[i].attack_charge <= 0 || memory->stationary[i] < 2 ||
            p1_cheb(c->p.x, c->p.y, c->s.players[i].pos.x,
                c->s.players[i].pos.y) > 5) continue;
        target[i] = 1;
        ++count;
    }
    return count;
}

static int p1_standoff_attack_value(const P1Ctx* c,
    const int target[PLAYER_COUNT], Position attacker, int dir)
{
    return p1_attack_value_for(c, attacker, dir, target);
}




static int p1_find_standoff_post(const P1Ctx* c,
    const int target[PLAYER_COUNT], Position* goal)
{
    int x, y, d, best_score = -P1_INF, best_found = 0;
    for (y = 0; y < c->n; ++y) for (x = 0; x < c->n; ++x) {
        Position q;
        int value = 0, score, path = c->dme[y][x];
        if (!p1_pass(c, x, y, 0) || c->occ[y][x] ||
            path >= P1_INF || path > 6) continue;
        q.x = x; q.y = y;
        for (d = 0; d < 4; ++d) {
            int v = p1_standoff_attack_value(c, target, q, d);
            if (v > value) value = v;
        }
        if (value <= 0) continue;
        score = value * 2 - path * 45 - p1_imm(c, x, y) * 2 -
            c->danger[y][x] * 25;
        if (score > best_score) {
            best_score = score;
            *goal = q;
            best_found = 1;
        }
    }
    return best_found;
}

static void p1_bfs_clear_route(const P1Ctx* c, int sx, int sy,
    int dist[P1_M][P1_M])
{
    int qx[P1_M * P1_M], qy[P1_M * P1_M], h = 0, t = 0, x, y, d;
    for (y = 0; y < P1_M; ++y) for (x = 0; x < P1_M; ++x) dist[y][x] = P1_INF;
    if (!p1_pass(c, sx, sy, 1)) return;
    dist[sy][sx] = 0; qx[t] = sx; qy[t++] = sy;
    while (h < t) {
        x = qx[h]; y = qy[h++];
        for (d = 0; d < 4; ++d) {
            int nx = x + P1DX[d], ny = y + P1DY[d];
            if (!p1_pass(c, nx, ny, 1) || c->occ[ny][nx] ||
                c->danger[ny][nx] || dist[ny][nx] != P1_INF) continue;
            dist[ny][nx] = dist[y][x] + 1;
            qx[t] = nx; qy[t++] = ny;
        }
    }
}

static void p1_nearest_rival_map(const P1Ctx* c, int carrier,
    int dist[P1_M][P1_M])
{
    int qx[P1_M * P1_M], qy[P1_M * P1_M], h = 0, t = 0, x, y, d, i;
    for (y = 0; y < P1_M; ++y) for (x = 0; x < P1_M; ++x) dist[y][x] = P1_INF;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        Position p;
        if (i == c->me || i == carrier || !p1_active(&c->s, i)) continue;
        p = c->s.players[i].pos;
        if (dist[p.y][p.x] == 0) continue;
        dist[p.y][p.x] = 0; qx[t] = p.x; qy[t++] = p.y;
    }
    while (h < t) {
        x = qx[h]; y = qy[h++];
        for (d = 0; d < 4; ++d) {
            int nx = x + P1DX[d], ny = y + P1DY[d];
            if (!p1_pass(c, nx, ny, 0) || dist[ny][nx] != P1_INF) continue;
            dist[ny][nx] = dist[y][x] + 1;
            qx[t] = nx; qy[t++] = ny;
        }
    }
}



static int p1_find_escape_challenge(const P1Ctx* c, Position* goal)
{
    int owner = c->owner, finished = 0, i, x, y;
    int rivals[P1_M][P1_M], safe_exit[P1_M][P1_M];
    int best_score = -P1_INF, found = 0;
    int target[PLAYER_COUNT] = { 0 };
    Position holder;
    if (owner < 0 || owner == c->me || !p1_active(&c->s, owner) || c->hp <= 0)
        return 0;
    for (i = 0; i < PLAYER_COUNT; ++i) if (c->s.players[i].rank > 0) ++finished;
    if (finished >= 2 || c->dex[c->s.players[owner].pos.y][c->s.players[owner].pos.x] <= 1)
        return 0;

    holder = c->s.players[owner].pos;
    target[owner] = 1;
    p1_nearest_rival_map(c, owner, rivals);
    p1_bfs_clear_route(c, c->ex.x, c->ex.y, safe_exit);

    for (y = 0; y < c->n; ++y) for (x = 0; x < c->n; ++x) {
        Position post;
        int path = c->dme[y][x], best_value = 0, best_dir = -1, d;
        int charge, attack_turns = 0, pre_key, post_dist[P1_M][P1_M];
        if (!p1_pass(c, x, y, 0) || c->occ[y][x] || path > 6 ||
            path >= P1_INF || (c->hp == 1 && c->danger[y][x])) continue;
        post.x = x; post.y = y;
        for (d = 0; d < 4; ++d) {
            int value = p1_standoff_attack_value(c, target, post, d);
            if (value > best_value) { best_value = value; best_dir = d; }
        }
        if (best_dir < 0 || best_value <
            (c->s.players[owner].hp == 1 ? 270 : 135)) continue;
        charge = c->s.players[c->me].attack_charge + path;
        if (charge > MAX_ATTACK_CHARGE) charge = MAX_ATTACK_CHARGE;
        for (i = 0; i < c->s.players[owner].hp; ++i) {
            while (charge <= 1) {
                ++attack_turns;
                if (charge < MAX_ATTACK_CHARGE) ++charge;
            }
            --charge;
            ++attack_turns;
        }
        pre_key = path + attack_turns;
        if (c->dex[holder.y][holder.x] <= pre_key) continue;

        p1_bfs(c, x, y, 0, post_dist);
        for (d = -1; d < 4; ++d) {
            Position drop;
            int a;
            if (d < 0) drop = holder;
            else {
                drop.x = holder.x + P1DX[d];
                drop.y = holder.y + P1DY[d];
            }
            if (!p1_pass(c, drop.x, drop.y, 0) ||
                (drop.x == x && drop.y == y) ||
                !p1_fan(post.x, post.y, best_dir, drop.x, drop.y)) continue;

            for (a = 0; a < 4; ++a) {
                int sx = drop.x + P1DX[a], sy = drop.y + P1DY[a];
                int own_pick, rival_pick, finish_eta, score;
                if (!p1_pass(c, sx, sy, 0) || c->occ[sy][sx] ||
                    post_dist[sy][sx] >= P1_INF) continue;
                if (c->hp == 1 && safe_exit[sy][sx] >= P1_INF) continue;
                own_pick = pre_key + post_dist[sy][sx] + 1;
                rival_pick = (rivals[sy][sx] > pre_key ? rivals[sy][sx] : pre_key) + 1;
                if (own_pick >= rival_pick) continue;
                finish_eta = own_pick + (c->hp == 1 ? safe_exit[sy][sx] : c->dex[sy][sx]);
                if ((c->hp == 1 && finish_eta >= P1_INF) || c->dex[sy][sx] >= P1_INF)
                    continue;
                score = best_value * 3 - finish_eta * 24 - path * 18 -
                    p1_imm(c, x, y) * 2;
                if (score > best_score) {
                    best_score = score; *goal = post; found = 1;
                }
            }
        }
    }
    return found;
}

static Command p1_adaptive_choice(const Snapshot* s, const P1Memory* memory,
    Command original)
{
    P1Ctx c;
    Position goal;
    int gx = -1, gy = -1, gd = -1, go_key = 0;
    int dist[P1_M][P1_M], exit_dist[P1_M][P1_M];
    int best_score = -P1_INF, best_action = -1;
    int original_score = -P1_INF;
    int combat_targets[PLAYER_COUNT], combat_mode = 0, challenge_mode = 0;
    int nearby_standoff;
    int action, model, i;
    double beliefs[P1_MODELS];
    Position forecast[P1_MODELS][P1_LOOKAHEAD][PLAYER_COUNT];

    memset(&c, 0, sizeof(c)); c.s = *s; p1_init(&c);


    if (c.carrier) return original;
    nearby_standoff = p1_standoff_targets(&c, memory, combat_targets);
    if (!p1_carrier_can_escape_next_turn(&c) &&
        nearby_standoff > 0 &&
        p1_find_standoff_post(&c, combat_targets, &goal)) {
        combat_mode = 1;
    }
    else if (!p1_carrier_can_escape_next_turn(&c) && nearby_standoff == 0 &&
        p1_find_escape_challenge(&c, &goal)) {
        challenge_mode = 1;
    }
    else if (c.owner >= 0 && c.owner != c.me && p1_active(s, c.owner) &&
        c.dex[s->players[c.owner].pos.y][s->players[c.owner].pos.x] >
        p1_intercept_range(c.n) &&
        p1_carrier_chase_goal(&c, c.owner, &gx, &gy)) {
        goal.x = gx; goal.y = gy;
    }
    else if (c.owner >= 0 && c.owner != c.me && p1_active(s, c.owner) &&
        p1_post(&c, s->players[c.owner].pos.x, s->players[c.owner].pos.y,
            0, &gx, &gy, &gd)) {
        goal.x = gx; goal.y = gy;
    }
    else if (c.owner < 0) {
        int my_eta, enemy_eta = P1_INF, slack = c.n / 2;
        int key_dist[P1_M][P1_M];
        p1_bfs(&c, s->key.x, s->key.y, 0, key_dist);
        my_eta = p1_pickd(key_dist[c.p.y][c.p.x]);
        for (i = 0; i < PLAYER_COUNT; ++i) if (i != c.me && p1_active(s, i)) {
            int eta = p1_pickd(key_dist[s->players[i].pos.y][s->players[i].pos.x]);
            if (eta < enemy_eta) enemy_eta = eta;
        }
        if (slack < 3) slack = 3; if (slack > 8) slack = 8;
        if (my_eta <= enemy_eta + slack + (s->turn / P1_SLACK_DIV < 3 ? s->turn / P1_SLACK_DIV : 3))
            go_key = 1;
        if (go_key) {
            int near[P1_M][P1_M], best = P1_INF, d;
            p1_bfs(&c, c.p.x, c.p.y, 0, near);
            goal = s->key;
            for (d = 0; d < 4; ++d) {
                int nx = s->key.x + P1DX[d], ny = s->key.y + P1DY[d];
                int occupied = 0;
                if (!p1_pass(&c, nx, ny, 0)) continue;
                for (i = 0; i < PLAYER_COUNT; ++i)
                    if (i != c.me && p1_active(s, i) && s->players[i].pos.x == nx &&
                        s->players[i].pos.y == ny) occupied = 1;
                if (occupied) continue;
                if (near[ny][nx] < best) { best = near[ny][nx]; goal.x = nx; goal.y = ny; }
            }
        }
        else if (p1_post(&c, s->key.x, s->key.y, enemy_eta < P1_INF ? enemy_eta + 1 : 0,
            &gx, &gy, &gd)) {
            goal.x = gx; goal.y = gy;
        }
        else goal = s->key;
    }
    else goal = c.p;
    p1_bfs(&c, goal.x, goal.y, c.carrier, dist);
    p1_bfs(&c, c.ex.x, c.ex.y, 1, exit_dist);

    for (model = 0; model < P1_MODELS; ++model) {
        Snapshot sim = *s;
        int t;
        beliefs[model] = memory->belief[model];
        if (!(beliefs[model] > 0.0)) beliefs[model] = 1.0 / P1_MODELS;
        for (t = 0; t < P1_LOOKAHEAD; ++t) {
            Position next[PLAYER_COUNT];
            for (i = 0; i < PLAYER_COUNT; ++i) next[i] = sim.players[i].pos;
            for (i = 0; i < PLAYER_COUNT; ++i)
                if (i != s->self && p1_active(&sim, i))
                    next[i] = p1_model_step(&sim, i, model);
            for (i = 0; i < PLAYER_COUNT; ++i) {
                forecast[model][t][i] = next[i];
                sim.players[i].pos = next[i];
            }
        }
    }

    for (action = 0; action < 12; ++action) {
        int kind = action / 4, dir = action % 4;
        const int (*risk_dist)[P1_M] = kind == 2 ? exit_dist : dist;
        Position dest = c.p;
        int valid = 1, progress, attack_value = 0;
        double mean_risk = 0.0, worst_risk = 0.0;
        if (kind == 0) {
            dest.x += P1DX[dir]; dest.y += P1DY[dir];
            if (!p1_pass(&c, dest.x, dest.y, c.carrier) || c.occ[dest.y][dest.x]) valid = 0;
        }
        else if (kind == 1) {
            int charge = s->players[c.me].attack_charge;
            if (c.carrier || charge <= 0 ||
                (p1_carrier_can_escape_next_turn(&c) &&
                    !p1_last_charge_is_emergency(&c, dir)) ||
                (charge == 1 && !p1_last_charge_is_emergency(&c, dir)))
                valid = 0;
            else attack_value = combat_mode ?
                p1_standoff_attack_value(&c, combat_targets, c.p, dir) :
                p1_attack_value(&c, dir);
        }
        else if (s->key_owner != -1 || c.p.x + P1DX[dir] != s->key.x ||
            c.p.y + P1DY[dir] != s->key.y) valid = 0;
        if (!valid) continue;

        progress = dist[c.p.y][c.p.x] - dist[dest.y][dest.x];
        if (dist[c.p.y][c.p.x] >= P1_INF || dist[dest.y][dest.x] >= P1_INF) progress = 0;
        {
            int score = progress * (c.hp == 2 ? 34 : 28) + attack_value / 3;
            if (kind == 2) score += go_key ? 620 : 90;
            if (kind == 1) {
                int charge = s->players[c.me].attack_charge;
                score -= charge <= 1 ? 70 : charge == 2 ? 28 : 8;
            }
            if (kind == 0 && progress <= 0) {
                int seen;
                for (seen = 0; seen < memory->trail_count; ++seen)
                    if (memory->trail[seen].x == dest.x && memory->trail[seen].y == dest.y)
                        score -= 22;
            }
            for (model = 0; model < P1_MODELS; ++model) {
                double risk = 0.0;
                Position self_future = dest;
                int t;
                for (t = 0; t < P1_LOOKAHEAD; ++t) {
                    int horizon_weight = t == 0 ? 100 : t == 1 ? 44 : 20;
                    if (t > 0) {
                        int best_dist = risk_dist[self_future.y][self_future.x];
                        int step_dir, best_dir = -1;
                        for (step_dir = 0; step_dir < 4; ++step_dir) {
                            int nx = self_future.x + P1DX[step_dir];
                            int ny = self_future.y + P1DY[step_dir];
                            int occupied = 0, e;
                            if (!p1_pass(&c, nx, ny, kind == 2 || c.carrier) ||
                                risk_dist[ny][nx] >= best_dist) continue;
                            for (e = 0; e < PLAYER_COUNT; ++e)
                                if (e != c.me && p1_active(s, e) &&
                                    forecast[model][t - 1][e].x == nx &&
                                    forecast[model][t - 1][e].y == ny) occupied = 1;
                            if (!occupied) {
                                best_dist = risk_dist[ny][nx]; best_dir = step_dir;
                            }
                        }
                        if (best_dir >= 0) {
                            self_future.x += P1DX[best_dir];
                            self_future.y += P1DY[best_dir];
                        }
                    }
                    for (i = 0; i < PLAYER_COUNT; ++i) {
                        Position enemy = forecast[model][t][i];
                        int dist_enemy;
                        if (i == c.me || !p1_active(s, i) || i == s->key_owner) continue;
                        dist_enemy = p1_distance(s, enemy.x, enemy.y,
                            self_future.x, self_future.y);
                        if (t == 0 && s->players[i].attack_charge > 0) {
                            int a, can_hit = 0;
                            for (a = 0; a < 4; ++a)
                                if (p1_in_attack_fan(s->players[i].pos, a,
                                    self_future)) can_hit = 1;
                            if (can_hit && (model == 1 || model == 3 || model == 5))
                                risk += horizon_weight * (c.hp == 1 ? 7 : 2);
                        }
                        if (dist_enemy == 0) risk += horizon_weight * 9;
                        else if (dist_enemy == 1) risk += horizon_weight * (c.hp == 1 ? 5 : 2);
                        else if (dist_enemy == 2 && t > 0) risk += horizon_weight;
                    }
                }
                mean_risk += beliefs[model] * risk;
                if (risk > worst_risk) worst_risk = risk;
            }
            score -= (int)(mean_risk * (kind == 2 ?
                (c.hp == 1 ? 1.35 : 0.45) : (c.hp == 1 ? 0.85 : 0.25)) +
                worst_risk * (kind == 2 ?
                    (c.hp == 1 ? 0.50 : 0.14) : (c.hp == 1 ? 0.28 : 0.08)));


            if (kind == 1 && attack_value > 0 && c.hp == 2) score += 35;
            if (kind == 1 && combat_mode) score += attack_value * 2;
            if (kind == 1 && challenge_mode) score += attack_value;
            score += (s->turn * 17 + s->self * 11 + action * 7) % 7;
            if ((Command)action == original) original_score = score;
            if (score > best_score) { best_score = score; best_action = action; }
        }
    }
    if (original_score > -P1_INF && best_action >= 0) {
        int keep_margin = 110;
        if (original >= COMMAND_ATTACK_UP && original <= COMMAND_ATTACK_RIGHT) {
            int charge = s->players[c.me].attack_charge;
            keep_margin = charge <= 1 ? 35 : charge == 2 ? 70 : 110;
        }
        if (best_score - original_score <= keep_margin) return original;
    }
    if (best_action < 0 && s->players[c.me].attack_charge == 1 &&
        original >= COMMAND_ATTACK_UP && original <= COMMAND_ATTACK_RIGHT)
        return COMMAND_UP;
    return best_action >= 0 ? (Command)best_action : original;
}




/* Estimate the danger of entering a tile while carrying the key. */
static int p1_escape_cell_risk(const P1Ctx* c, int x, int y)
{
    int i, risk = 0;
    risk += c->danger[y][x] * (c->hp == 1 ? 100 : 30);

    for (i = 0; i < PLAYER_COUNT; ++i) {
        int d;
        Position enemy;
        if (i == c->me || !p1_alive(c, i) ||
            c->s.players[i].attack_charge <= 0) continue;
        enemy = c->s.players[i].pos;
        for (d = 0; d < 4; ++d) {
            Position target = { x, y };
            if (p1_in_attack_fan(enemy, d, target)) {
                risk += c->hp == 1 ? 180 : 65;
                break;
            }
        }
        if (p1_cheb(x, y, enemy.x, enemy.y) <= 1)
            risk += c->hp == 1 ? 100 : 35;
    }
    return risk;
}

/* Dijkstra cost-to-exit map: occupied tiles are blocked and danger adds cost. */
static void p1_escape_route_map(const P1Ctx* c,
    int dist[P1_M][P1_M])
{
    unsigned char visited[P1_M][P1_M] = { 0 };
    int x, y, i, d;
    for (y = 0; y < P1_M; ++y)
        for (x = 0; x < P1_M; ++x) dist[y][x] = P1_INF;

    if (!p1_pass(c, c->ex.x, c->ex.y, 1) ||
        c->occ[c->ex.y][c->ex.x]) return;
    dist[c->ex.y][c->ex.x] = 0;

    for (i = 0; i < c->n * c->n; ++i) {
        int bx = -1, by = -1, best = P1_INF;
        for (y = 0; y < c->n; ++y) {
            for (x = 0; x < c->n; ++x) {
                if (!visited[y][x] && dist[y][x] < best) {
                    best = dist[y][x]; bx = x; by = y;
                }
            }
        }
        if (bx < 0) break;
        visited[by][bx] = 1;

        for (d = 0; d < 4; ++d) {
            int nx = bx + P1DX[d], ny = by + P1DY[d];
            int cost;
            if (!p1_pass(c, nx, ny, 1) || c->occ[ny][nx] ||
                visited[ny][nx]) continue;
            cost = 10 + p1_escape_cell_risk(c, nx, ny);
            if (best + cost < dist[ny][nx])
                dist[ny][nx] = best + cost;
        }
    }
}

static Command p1_fast_carrier_escape(const Snapshot* s, const P1Memory* memory)
{
    P1Ctx c;
    int route[P1_M][P1_M];
    int d, best_dir = -1, best_score = P1_INF;

    memset(&c, 0, sizeof(c)); c.s = *s; p1_init(&c);
    if (!c.carrier) return COMMAND_UP;
    if (c.p.x == c.ex.x && c.p.y == c.ex.y) return COMMAND_UP;

    p1_escape_route_map(&c, route);

    for (d = 0; d < 4; ++d) {
        int nx = c.p.x + P1DX[d], ny = c.p.y + P1DY[d];
        int progress, risk, score;
        if (!p1_pass(&c, nx, ny, 1) || c.occ[ny][nx] ||
            route[ny][nx] >= P1_INF) continue;

        progress = c.dex[c.p.y][c.p.x] - c.dex[ny][nx];
        risk = p1_escape_cell_risk(&c, nx, ny);
        score = route[ny][nx] * 10 +
            risk * (c.hp == 1 ? 3 : 1);
        if (progress > 0) score -= progress * 25;

        if (memory) {
            int k;
            for (k = 0; k < memory->trail_count; ++k) {
                if (memory->trail[k].x == nx && memory->trail[k].y == ny)
                    score += c.hp == 1 ? 100 : 35;
            }
        }
        if (score < best_score) {
            best_score = score;
            best_dir = d;
        }
    }

    if (best_dir >= 0) return (Command)(COMMAND_UP + best_dir);
    return p1_carry(&c);
}

static int p1_carrier_has_clear_step(const Snapshot* s)
{
    P1Ctx c;
    int d, i;
    memset(&c, 0, sizeof(c)); c.s = *s; p1_init(&c);
    if (!c.carrier || c.dex[c.p.y][c.p.x] <= 1) return 1;
    for (d = 0; d < 4; ++d) {
        int nx = c.p.x + P1DX[d], ny = c.p.y + P1DY[d], threatened = 0;
        if (!p1_pass(&c, nx, ny, 1) || c.occ[ny][nx] ||
            c.dex[ny][nx] >= c.dex[c.p.y][c.p.x] || c.danger[ny][nx] > 0)
            continue;
        for (i = 0; i < PLAYER_COUNT && !threatened; ++i) {
            Position enemy, destination;
            int a;
            if (i == c.me || !p1_alive(&c, i) ||
                s->players[i].attack_charge <= 0) continue;
            enemy = s->players[i].pos;
            destination.x = nx; destination.y = ny;
            for (a = 0; a < 4; ++a) if (p1_in_attack_fan(enemy, a,
                destination)) {
                threatened = 1;
                break;
            }
        }
        if (!threatened) return 1;
    }
    return 0;
}

static int p1_carrier_drop_under_attack(const Snapshot* s, P1Memory* memory,
    Command* out)
{
    P1Ctx c;
    int i, a, d, threatened = 0, best_dir = -1, best_score = -P1_INF;
    memset(&c, 0, sizeof(c)); c.s = *s; p1_init(&c);
    if (!c.carrier || c.hp < 2) return 0;

    for (i = 0; i < PLAYER_COUNT && !threatened; ++i) {
        Position enemy;
        if (!p1_alive(&c, i) || s->players[i].attack_charge <= 0) continue;
        enemy = s->players[i].pos;
        for (a = 0; a < 4; ++a)
            if (p1_in_attack_fan(enemy, a, c.p)) { threatened = 1; break; }
    }
    if (!threatened) return 0;

    for (d = 0; d < 4; ++d) {
        int kx = c.p.x + P1DX[d], ky = c.p.y + P1DY[d];
        int nearest_enemy = P1_INF, score;
        if (!p1_pass(&c, kx, ky, 0) || c.occ[ky][kx] ||
            (kx == c.ex.x && ky == c.ex.y) ||
            c.dex[ky][kx] <= c.dex[c.p.y][c.p.x]) continue;
        for (i = 0; i < PLAYER_COUNT; ++i) if (p1_alive(&c, i)) {
            int q = p1_distance(s, kx, ky, s->players[i].pos.x,
                s->players[i].pos.y);
            if (q < nearest_enemy) nearest_enemy = q;
        }
        score = nearest_enemy * 100 + c.dex[ky][kx] * 10 -
            c.danger[ky][kx] * 25;
        if (score > best_score) { best_score = score; best_dir = d; }
    }
    if (best_dir < 0) return 0;

    memory->bait_active = 0;
    memory->guard_active = 1;
    memory->guard_post = c.p;
    memory->guard_key.x = c.p.x + P1DX[best_dir];
    memory->guard_key.y = c.p.y + P1DY[best_dir];
    *out = (Command)(COMMAND_DROP_UP + best_dir);
    return 1;
}



static int p1_spacious_map(const P1Ctx* c)
{
    int x, y, d, floor = 0, links = 0;
    if (c->n < 19) return 0;
    for (y = 0; y < c->n; ++y) for (x = 0; x < c->n; ++x) {
        if (c->s.terrain[y][x] == '#') continue;
        ++floor;
        for (d = 0; d < 4; ++d)
            if (p1_pass(c, x + P1DX[d], y + P1DY[d], 1)) ++links;
    }
    return floor * 100 >= c->n * c->n * 38 && links >= floor * 2;
}



static int p1_spacious_capture(const Snapshot* s, Command* out)
{
    P1Ctx c;
    unsigned char goal[P1_M][P1_M];
    int gx = -1, gy = -1, holder_exit, eta, attack_eta;
    int d, best_dir = -1, best_score = P1_INF, charge;
    memset(&c, 0, sizeof(c)); c.s = *s; p1_init(&c);
    if (!p1_spacious_map(&c) || c.carrier || c.hp < 2 ||
        c.owner < 0 || c.owner >= PLAYER_COUNT || !p1_alive(&c, c.owner) ||
        s->players[c.owner].hp != 1) return 0;

    holder_exit = c.dex[s->players[c.owner].pos.y][s->players[c.owner].pos.x];
    if (holder_exit < 4 ||
        !p1_carrier_chase_goal(&c, c.owner, &gx, &gy)) return 0;
    eta = c.dme[gy][gx];
    attack_eta = eta + 1;


    if (eta >= P1_INF || attack_eta + 1 >= holder_exit) return 0;

    charge = s->players[c.me].attack_charge;
    if (charge > 0) for (d = 0; d < 4; ++d) {
        Position holder = s->players[c.owner].pos;
        int score;
        if (!p1_in_attack_fan(c.p, d, holder)) continue;
        score = -p1_attack_value(&c, d);
        if (score < best_score) { best_score = score; best_dir = d; }
    }
    if (best_dir >= 0) {
        *out = (Command)(COMMAND_ATTACK_UP + best_dir);
        return 1;
    }

    memset(goal, 0, sizeof(goal));
    goal[gy][gx] = 1;
    p1_field(&c, goal, c.hp == 1 ? P1_K1 : P1_K2);
    for (d = 0; d < 4; ++d) {
        int nx = c.p.x + P1DX[d], ny = c.p.y + P1DY[d], score;
        if (!p1_pass(&c, nx, ny, 0) || c.occ[ny][nx]) continue;
        if (c.val[ny][nx] >= c.val[c.p.y][c.p.x]) continue;
        score = c.val[ny][nx] + p1_imm(&c, nx, ny) +
            p1_contest(&c, nx, ny) * 60;
        if (score < best_score) { best_score = score; best_dir = d; }
    }
    if (best_dir < 0) return 0;
    *out = (Command)best_dir;
    return 1;
}


static Command p1_require_attack_charge(const Snapshot* s, Command command)
{
    if (command >= COMMAND_ATTACK_UP && command <= COMMAND_ATTACK_RIGHT &&
        s->players[s->self].attack_charge <= 0)
        return COMMAND_UP;
    return command;
}

static int p1_key_race_command(const Snapshot* s, Command* out)
{
    P1Ctx c;
    int from[P1_M][P1_M], to[P1_M][P1_M];
    int my_eta, rival_eta = P1_INF, best_x = -1, best_y = -1;
    int best_score = P1_INF, i, d, x, y;
    memset(&c, 0, sizeof(c)); c.s = *s; p1_init(&c);
    if (c.carrier || c.hp <= 0 || c.owner != -1) return 0;

    my_eta = p1_pickup_eta(&c, c.p.x, c.p.y, s->key.x, s->key.y);
    if (my_eta >= P1_INF) return 0;
    for (i = 0; i < PLAYER_COUNT; ++i) if (p1_alive(&c, i)) {
        int eta = p1_pickup_eta(&c, s->players[i].pos.x,
            s->players[i].pos.y, s->key.x, s->key.y);
        if (eta < rival_eta) rival_eta = eta;
    }

    if (rival_eta < P1_INF && my_eta > rival_eta + 1) return 0;

    p1_bfs(&c, c.p.x, c.p.y, 0, from);
    for (d = 0; d < 4; ++d) {
        int ax = s->key.x + P1DX[d], ay = s->key.y + P1DY[d];
        int path, nearest_enemy = P1_INF, score;
        if (!p1_pass(&c, ax, ay, 0) || c.occ[ay][ax]) continue;
        if (c.hp == 1 && c.danger[ay][ax] > 0) continue;
        path = from[ay][ax];
        if (path >= P1_INF) continue;
        for (i = 0; i < PLAYER_COUNT; ++i) if (p1_alive(&c, i)) {
            int gap = p1_cheb(ax, ay, s->players[i].pos.x,
                s->players[i].pos.y);
            if (gap < nearest_enemy) nearest_enemy = gap;
        }
        score = path * 120 + p1_imm(&c, ax, ay) *
            (c.hp == 1 ? 3 : 1) + c.danger[ay][ax] *
            (c.hp == 1 ? 220 : 65) - nearest_enemy * 8 +
            p1_contest(&c, ax, ay) * (c.hp == 1 ? 70 : 30);
        if (score < best_score) {
            best_score = score;
            best_x = ax; best_y = ay;
        }
    }
    if (best_x < 0 || (best_x == c.p.x && best_y == c.p.y)) return 0;

    p1_bfs(&c, best_x, best_y, 0, to);
    {
        int best_step = -1, step_score = P1_INF;
        for (d = 0; d < 4; ++d) {
            int nx = c.p.x + P1DX[d], ny = c.p.y + P1DY[d], score;
            if (!p1_pass(&c, nx, ny, 0) || c.occ[ny][nx] ||
                to[ny][nx] >= to[c.p.y][c.p.x]) continue;
            if (c.hp == 1 && c.danger[ny][nx] > 0) continue;
            score = to[ny][nx] * 100 + p1_imm(&c, nx, ny) *
                (c.hp == 1 ? 3 : 1) + c.danger[ny][nx] *
                (c.hp == 1 ? 220 : 65);
            if (score < step_score) { step_score = score; best_step = d; }
        }
        if (best_step >= 0) {
            *out = (Command)best_step;
            return 1;
        }
    }
    return 0;
}

static int p1_low_hp_evade(const Snapshot* s, Command* out)
{
    P1Ctx c;
    int targets[PLAYER_COUNT] = { 0 };
    int i, d, threatened = 0, counter_target = 0;
    int best_attack = -1, best_attack_value = 0;
    int best_dir = -1, best_score = -P1_INF;
    memset(&c, 0, sizeof(c)); c.s = *s; p1_init(&c);
    if (c.hp != 1 || c.carrier) return 0;

    for (i = 0; i < PLAYER_COUNT; ++i) {
        Position enemy;
        int a, can_hit = 0;
        if (i == c.me || !p1_alive(&c, i)) continue;
        enemy = s->players[i].pos;
        if (p1_cheb(c.p.x, c.p.y, enemy.x, enemy.y) <= 1) {
            can_hit = 1;
        }
        if (s->players[i].attack_charge > 0) {
            for (a = 0; a < 4; ++a) if (p1_in_attack_fan(enemy, a, c.p)) {
                can_hit = 1;
                break;
            }
        }
        if (can_hit) {
            targets[i] = 1;
            threatened = 1;
            if (i == c.owner || s->players[i].hp == 1) counter_target = 1;
        }
    }
    if (!threatened) return 0;

    if (counter_target && s->players[c.me].attack_charge > 0) {
        for (d = 0; d < 4; ++d) {
            int value = p1_attack_value_for(&c, c.p, d, targets);
            if (value > best_attack_value) {
                best_attack_value = value;
                best_attack = d;
            }
        }
        if (best_attack >= 0 && best_attack_value >= 80) {
            *out = (Command)(COMMAND_ATTACK_UP + best_attack);
            return 1;
        }
    }

    for (d = 0; d < 4; ++d) {
        int nx = c.p.x + P1DX[d], ny = c.p.y + P1DY[d];
        int nearest = P1_INF, incoming = 0, score;
        if (!p1_pass(&c, nx, ny, 0) || c.occ[ny][nx] ||
            c.danger[ny][nx] > 0) continue;
        for (i = 0; i < PLAYER_COUNT; ++i) {
            Position enemy, destination;
            int a, gap;
            if (i == c.me || !p1_active(s, i)) continue;
            enemy = s->players[i].pos;
            gap = p1_distance(s, nx, ny, enemy.x, enemy.y);
            if (gap < nearest) nearest = gap;
            if (p1_cheb(nx, ny, enemy.x, enemy.y) <= 1) incoming = 1;
            if (s->players[i].attack_charge <= 0) continue;
            destination.x = nx; destination.y = ny;
            for (a = 0; a < 4; ++a) if (p1_in_attack_fan(enemy, a,
                destination)) {
                incoming = 1;
                break;
            }
        }
        if (incoming) continue;
        score = nearest * 100 - c.dex[ny][nx] * 2;
        if (score > best_score) { best_score = score; best_dir = d; }
    }
    if (best_dir < 0) return 0;
    *out = (Command)best_dir;
    return 1;
}

static int p1_guard_exit_step(const Snapshot* s, Command* out)
{
    P1Ctx c;
    int d, best_dir = -1, best_score = P1_INF;
    memset(&c, 0, sizeof(c)); c.s = *s; p1_init(&c);
    for (d = 0; d < 4; ++d) {
        int nx = c.p.x + P1DX[d], ny = c.p.y + P1DY[d], score;
        if (!p1_pass(&c, nx, ny, 0) || c.occ[ny][nx] ||
            c.dex[ny][nx] >= c.dex[c.p.y][c.p.x] ||
            (c.hp == 1 && c.danger[ny][nx] > 0)) continue;
        score = c.dex[ny][nx] * 100 + c.danger[ny][nx] *
            (c.hp == 1 ? 500 : 40);
        if (score < best_score) { best_score = score; best_dir = d; }
    }
    if (best_dir < 0) return 0;
    *out = (Command)best_dir;
    return 1;
}

static int p1_pick_adjacent_key(const Snapshot* s, Command* out)
{
    P1Ctx c;
    int d;
    if (s->key_owner != -1) return 0;
    memset(&c, 0, sizeof(c)); c.s = *s; p1_init(&c);
    if (c.hp <= 0) return 0;

    for (d = 0; d < 4; ++d) {
        int kx = c.p.x + P1DX[d];
        int ky = c.p.y + P1DY[d];
        if (kx == s->key.x && ky == s->key.y &&
            p1_pass(&c, kx, ky, 0)) {
            *out = (Command)(COMMAND_PICK_UP + d);
            return 1;
        }
    }
    return 0;
}

Command player1_choose_command(const char* state_path)
{
    Snapshot state;
    P1Memory memory;
    FILE* file;
    Command original, choice;
    int loaded;
    file = fopen(state_path, "r");
    if (!file) return COMMAND_UP;
    loaded = snapshot_read(file, &state);
    fclose(file);
    if (!loaded || state.self < 0 || state.self >= PLAYER_COUNT) return COMMAND_UP;

    p1_memory_load(state_path, &state, &memory);
    p1_memory_update(&state, &memory);
    if (state.key_owner == state.self) {
        memory.bait_active = 0;
        memory.guard_active = 0;
        choice = p1_fast_carrier_escape(&state, &memory);
        p1_memory_save(state_path, &memory);
        return p1_require_attack_charge(&state, choice);
    }
    if (state.key_owner == -1 &&
        p1_exit_side_sweep(&state, &memory, &choice)) {
        memory.bait_active = 0;
        p1_memory_save(state_path, &memory);
        return p1_require_attack_charge(&state, choice);
    }
    if (state.key_owner == -1 && memory.guard_active &&
        memory.guard_key.x == state.key.x &&
        memory.guard_key.y == state.key.y) {
        if (p1_boxed_key_guard(&state, &memory, &choice)) {
            p1_memory_save(state_path, &memory);
            return p1_require_attack_charge(&state, choice);
        }
    }
    if (p1_low_hp_evade(&state, &choice)) {
        memory.bait_active = 0;
        p1_memory_save(state_path, &memory);
        return p1_require_attack_charge(&state, choice);
    }
    if (state.key_owner == -1 && memory.guard_active &&
        memory.guard_key.x == state.key.x &&
        memory.guard_key.y == state.key.y) {
        if (p1_guard_exit_step(&state, &choice)) {
            p1_memory_save(state_path, &memory);
            return p1_require_attack_charge(&state, choice);
        }
        memory.guard_active = 0;
    }
    if (p1_pick_adjacent_key(&state, &choice)) {
        memory.guard_active = 0;
        memory.bait_active = 0;
        p1_memory_save(state_path, &memory);
        return p1_require_attack_charge(&state, choice);
    }
    if (p1_key_race_command(&state, &choice)) {
        memory.guard_active = 0;
        memory.bait_active = 0;
        p1_memory_save(state_path, &memory);
        return p1_require_attack_charge(&state, choice);
    }
    if (p1_spacious_capture(&state, &choice)) {
        memory.guard_active = 0;
        memory.bait_active = 0;
        p1_memory_save(state_path, &memory);
        return p1_require_attack_charge(&state, choice);
    }
    if (p1_exit_side_sweep(&state, &memory, &choice)) {
        memory.bait_active = 0;
        p1_memory_save(state_path, &memory);
        return p1_require_attack_charge(&state, choice);
    }
    if (p1_boxed_key_guard(&state, &memory, &choice)) {
        p1_memory_save(state_path, &memory);
        return p1_require_attack_charge(&state, choice);
    }
    if (p1_bait_command(&state, &memory, &choice)) {
        p1_memory_save(state_path, &memory);
        return p1_require_attack_charge(&state, choice);
    }
    original = player1_choose_command_v1(state_path);
    original = p1_carrier_progress_override(&state, &memory, original);
    choice = p1_adaptive_choice(&state, &memory, original);
    p1_memory_save(state_path, &memory);
    return p1_require_attack_charge(&state, choice);
}

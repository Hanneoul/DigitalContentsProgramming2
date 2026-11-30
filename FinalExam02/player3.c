#include "player_api.h"
#include <time.h>
#include <math.h>
#include <string.h>
#include <stdlib.h>

/* FinalExam02: 화면 표시 이름 (UTF-8 u8 리터럴) */
char player3_name[PLAYER_NAME_BYTES] = u8"칼춤조";

#ifndef MAX_ATTACK_CHARGE
#define MAX_ATTACK_CHARGE 3
#endif

enum { P2_WIDTH = 36, P2_DEPTH = 10, P2_MODELS = 6, P2_INF = 1000000 };
static const int p2_dx[4] = { 0, 0, -1, 1 };
static const int p2_dy[4] = { -1, 1, 0, 0 };

typedef struct P3Node {
    Snapshot state;
    int first, winner, cost;
    Position last, previous;
    int travel_history;
    double score;
} P3Node;

typedef struct P3Map {
    const Snapshot* terrain;
    int cells;
    unsigned char ready[2][MAP_MAX * MAP_MAX];
    int* distance;
} P3Map;

/* [신규] 맵 지형 특성(개활도 및 일자통로 여부) 분석 구조체 */
typedef struct P3Topology {
    double open_ratio;      /* 전체 타일 중 이동 가능 타일 비율 (높으면 뻥 뚫린 맵) */
    double corridor_ratio;  /* 이동 가능 타일 중 열린 방향이 <=2인 좁은 통로 비율 */
    int is_wide_open;       /* 1: 뻥 뚫린 개활지 맵 */
    int is_corridor_heavy;  /* 1: 일자 통로/외길 비중이 높은 맵 */
} P3Topology;

static int p2_same(Position a, Position b) { return a.x == b.x && a.y == b.y; }
static int p2_inside(const Snapshot* s, Position p)
{
    return p.x >= 0 && p.y >= 0 && p.x < s->size && p.y < s->size;
}

static P3Topology p2_analyze_topology(const Snapshot* s)
{
    P3Topology topo = { 0.5, 0.3, 0, 0 };
    int x, y, d, walkable = 0, narrow = 0;
    int total = s->size * s->size;
    if (total <= 0) return topo;

    for (y = 0; y < s->size; ++y) {
        for (x = 0; x < s->size; ++x) {
            int exits = 0;
            if (s->terrain[y][x] == '#') continue;
            ++walkable;
            for (d = 0; d < 4; ++d) {
                int nx = x + p2_dx[d], ny = y + p2_dy[d];
                if (nx >= 0 && ny >= 0 && nx < s->size && ny < s->size && s->terrain[ny][nx] != '#') {
                    ++exits;
                }
            }
            if (exits <= 2) ++narrow;
        }
    }
    if (walkable > 0) {
        topo.open_ratio = (double)walkable / (double)total;
        topo.corridor_ratio = (double)narrow / (double)walkable;
    }
    /* 벽이 거의 없는 광장형 맵 vs 외길/복도 위주 맵 판별 */
    if (topo.open_ratio >= 0.78 && topo.corridor_ratio <= 0.25) topo.is_wide_open = 1;
    if (topo.corridor_ratio >= 0.62) topo.is_corridor_heavy = 1;
    return topo;
}

static int p2_local_open_dirs(const Snapshot* s, Position p)
{
    int d, cnt = 0;
    for (d = 0; d < 4; ++d) {
        Position q = { p.x + p2_dx[d], p.y + p2_dy[d] };
        if (p2_inside(s, q) && s->terrain[q.y][q.x] != '#') ++cnt;
    }
    return cnt;
}

static const int* p2_distances(P3Map* map, Position goal, int unlocked)
{
    const Snapshot* s = map->terrain;
    int queue[MAP_MAX * MAP_MAX], head = 0, tail = 0, i, d, x, y, at;
    int index = goal.y * s->size + goal.x;
    int* distance = map->distance + (unlocked * map->cells + index) * map->cells;
    if (map->ready[unlocked][index]) return distance;
    for (i = 0; i < map->cells; ++i) distance[i] = P2_INF;
    distance[index] = 0; queue[tail++] = index;
    while (head < tail) {
        int cell = queue[head++];
        for (d = 0; d < 4; ++d) {
            x = cell % s->size + p2_dx[d]; y = cell / s->size + p2_dy[d];
            if (x < 0 || y < 0 || x >= s->size || y >= s->size) continue;
            at = y * s->size + x;
            if (s->terrain[y][x] == '#' || (!unlocked && s->terrain[y][x] == 'E')) continue;
            if (distance[at] != P2_INF) continue;
            distance[at] = distance[cell] + 1; queue[tail++] = at;
        }
    }
    map->ready[unlocked][index] = 1;
    return distance;
}

static int p2_steps(P3Map* map, Position from, Position to, int unlocked)
{
    const int* distance;
    if (!p2_inside(map->terrain, to)) return 1000;
    distance = p2_distances(map, to, unlocked);
    return distance[from.y * map->terrain->size + from.x] > 1000 ?
        1000 : distance[from.y * map->terrain->size + from.x];
}

static int p2_pickup_steps(P3Map* map, const Snapshot* s, Position from)
{
    int d, distance = 1000;
    for (d = 0; d < 4; ++d) {
        Position p = { s->key.x + p2_dx[d], s->key.y + p2_dy[d] };
        int steps;
        if (!p2_inside(s, p) || s->terrain[p.y][p.x] == '#' || s->terrain[p.y][p.x] == 'E') continue;
        steps = p2_steps(map, from, p, 0);
        if (steps < distance) distance = steps;
    }
    return distance;
}

static int p2_occupied(const Snapshot* s, Position p)
{
    int i;
    for (i = 0; i < PLAYER_COUNT; ++i)
        if (i != s->self && s->players[i].hp > 0 && s->players[i].rank == 0 && p2_same(s->players[i].pos, p)) return 1;
    return 0;
}

static int p2_all_players_alive(const Snapshot* s)
{
    int i;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        if (s->players[i].rank != 0 || s->players[i].hp <= 0) return 0;
    }
    return 1;
}

static int p2_near_threats(const Snapshot* s, Position p)
{
    int i, count = 0;
    for (i = 0; i < PLAYER_COUNT; ++i)
        if (i != s->self && s->players[i].hp > 0 && s->players[i].rank == 0 &&
            s->key_owner != i && s->players[i].attack_charge > 0 &&
            abs(p.x - s->players[i].pos.x) <= 1 && abs(p.y - s->players[i].pos.y) <= 1) ++count;
    return count;
}

static int p2_area_crowd(const Snapshot* s, Position p)
{
    int i, count = 0;
    for (i = 0; i < PLAYER_COUNT; ++i)
        if (i != s->self && s->players[i].hp > 0 && s->players[i].rank == 0 &&
            abs(p.x - s->players[i].pos.x) + abs(p.y - s->players[i].pos.y) <= 2) ++count;
    return count;
}

static int p2_respawn_zone_danger(const Snapshot* s, Position p)
{
    int i, danger = 0;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        int dist;
        if (i == s->self || s->players[i].rank != 0) continue;
        if (s->players[i].hp <= 0 && s->players[i].rest <= 1) {
            dist = abs(p.x - s->players[i].spawn.x) + abs(p.y - s->players[i].spawn.y);
            if (dist == 0) danger += 3;
            else if (dist <= 2) danger += 2;
        }
    }
    return danger;
}

static int p2_fan_covers(Position from, Command action, Position cell)
{
    int d = (int)action - 4, ax = cell.x - from.x, ay = cell.y - from.y;
    if (d < 0 || d >= 4) return 0;
    return d < 2 ? (ay == p2_dy[d] && abs(ax) <= 1) : (ax == p2_dx[d] && abs(ay) <= 1);
}

/* 부활 직후(풀피 + 공격 충전 3칸) 열쇠 보유자 즉시 덮치기 타이밍 감지 (맵 크기 동적 스케일링) */
static int p2_detect_respawn_rush(P3Map* map, const Snapshot* s, const P3Topology* topo, Position* out_rush_target)
{
    const PlayerState* me = &s->players[s->self];
    int d_spawn;
    int max_key_range = (s->size * 3) / 4;
    if (max_key_range < 7) max_key_range = 7;

    *out_rush_target = s->key;
    if (me->hp < MAX_HP || me->attack_charge < MAX_ATTACK_CHARGE || me->deaths == 0) return 0;
    if (s->key_owner == s->self) return 0;

    d_spawn = abs(me->pos.x - me->spawn.x) + abs(me->pos.y - me->spawn.y);
    if (d_spawn > 3) return 0;

    if (s->key_owner >= 0) {
        Position carrier = s->players[s->key_owner].pos;
        int d_me_carrier = p2_steps(map, me->pos, carrier, 0);
        int d_carrier_exit = p2_steps(map, carrier, s->exit, 1);
        int slack = topo->is_corridor_heavy ? 6 : 4;
        if (d_carrier_exit >= 1 && d_me_carrier <= d_carrier_exit + slack) {
            *out_rush_target = carrier;
            return 1;
        }
    }
    else {
        int d_me_key = p2_pickup_steps(map, s, me->pos);
        if (d_me_key <= max_key_range) {
            *out_rush_target = s->key;
            return 1;
        }
    }
    return 0;
}

/* 미끼 투하 전략 (일자통로 막다른 길 자폭 방지 + 출구 코앞 투하 방지) */
static int p2_evaluate_bait_drop_plan(P3Map* map, const Snapshot* s, const P3Topology* topo, int* out_drop_dir, Position* out_far_goal)
{
    const PlayerState* me = &s->players[s->self];
    int all_alive = p2_all_players_alive(s);
    int x, y, i, d;
    double best_far = -1e30;
    Position far_pos = me->pos;

    *out_drop_dir = -1;
    *out_far_goal = me->pos;

    if (!all_alive || me->hp > 1 || me->hp <= 0) return 0;

    /* 외길 통로(열린 방향 <= 2)에 갇혀 있을 때는 미끼 투하 후 도주로가 없으므로 해제 */
    if (topo->is_corridor_heavy && p2_local_open_dirs(s, me->pos) <= 2) return 0;

    for (y = 0; y < s->size; ++y) for (x = 0; x < s->size; ++x) {
        Position p = { x, y };
        int d_ex, min_en = 1000, sum_en = 0, exits;
        double sc;
        if (s->terrain[y][x] == '#' || s->terrain[y][x] == 'E' || p2_occupied(s, p)) continue;
        exits = p2_local_open_dirs(s, p);
        if (exits <= 1) continue; /* 막다른 골목 제외 */
        d_ex = p2_steps(map, p, s->exit, 1);
        for (i = 0; i < PLAYER_COUNT; ++i) {
            int de;
            if (i == s->self || s->players[i].hp <= 0 || s->players[i].rank != 0) continue;
            de = p2_steps(map, p, s->players[i].pos, 1);
            if (de < min_en) min_en = de;
            sum_en += de;
        }
        sc = 28.0 * d_ex + 35.0 * min_en + 8.0 * sum_en + 12.0 * exits;
        if (sc > best_far) {
            best_far = sc;
            far_pos = p;
        }
    }
    *out_far_goal = far_pos;

    if (s->key_owner == s->self) {
        int dist_me_exit = p2_steps(map, me->pos, s->exit, 1);
        int threats = p2_near_threats(s, me->pos);
        /* 출구 3칸 이내까지 접근했다면 적이 있더라도 열쇠를 버리지 않고 골인/회피 각을 봄 */
        if (dist_me_exit <= 3 || (dist_me_exit <= 4 && threats == 0)) return 0;

        double best_drop = -1e30;
        for (d = 0; d < 4; ++d) {
            Position dp = { me->pos.x + p2_dx[d], me->pos.y + p2_dy[d] };
            int d_ex, min_en = 1000, sum_en = 0;
            double sc;
            if (!p2_inside(s, dp) || s->terrain[dp.y][dp.x] == '#' ||
                s->terrain[dp.y][dp.x] == 'E' || p2_occupied(s, dp)) continue;
            d_ex = p2_steps(map, dp, s->exit, 1);
            for (i = 0; i < PLAYER_COUNT; ++i) {
                int de;
                if (i == s->self || s->players[i].hp <= 0 || s->players[i].rank != 0) continue;
                de = p2_steps(map, dp, s->players[i].pos, 1);
                if (de < min_en) min_en = de;
                sum_en += de;
            }
            sc = 30.0 * d_ex + 40.0 * min_en + 10.0 * sum_en;
            if (sc > best_drop) {
                best_drop = sc;
                *out_drop_dir = d;
            }
        }
        if (*out_drop_dir < 0) return 0; /* 버릴 수 있는 빈 칸이 없으면 미끼 모드 해제 */
        return 1;
    }

    return 1;
}

/* 포위 회피 기동 (일자통로 막다른 골목 후퇴 방지 및 맵 크기 비례 회피 거리) */
static int p2_evaluate_key_hold_evasion(P3Map* map, const Snapshot* s, const P3Topology* topo, Position* out_evade_goal)
{
    const PlayerState* me = &s->players[s->self];
    int i, exit_guards = 0, min_enemy_dist = 1000;
    int min_esc = 3;
    int max_esc = (s->size / 2) > 6 ? (s->size / 2) : 6;

    *out_evade_goal = s->exit;
    if (s->key_owner != s->self || me->hp <= 0) return 0;

    /* 일자 통로에 갇힌 상태에서는 후퇴하면 막다른 길에 몰리므로 정면 돌파 유지 */
    if (topo->is_corridor_heavy && p2_local_open_dirs(s, me->pos) <= 2) return 0;

    for (i = 0; i < PLAYER_COUNT; ++i) {
        int d_me, d_ex;
        if (i == s->self || s->players[i].hp <= 0 || s->players[i].rank != 0) continue;
        d_me = p2_steps(map, me->pos, s->players[i].pos, 1);
        d_ex = p2_steps(map, s->players[i].pos, s->exit, 1);
        if (d_me < min_enemy_dist) min_enemy_dist = d_me;
        if (d_ex <= 2 && s->players[i].attack_charge > 0) ++exit_guards;
    }

    if (me->hp == 1 && exit_guards >= 2 && min_enemy_dist <= 3) {
        int x, y, found = 0;
        double best_far = -1e30;
        for (y = 0; y < s->size; ++y) for (x = 0; x < s->size; ++x) {
            Position p = { x, y };
            int d_ex, d_en = 1000, open_cnt = 0, rd;
            double sc;
            if (s->terrain[y][x] == '#' || s->terrain[y][x] == 'E' || p2_occupied(s, p)) continue;
            d_ex = p2_steps(map, p, s->exit, 1);
            if (d_ex < min_esc || d_ex > max_esc) continue;
            for (rd = 0; rd < 4; ++rd) {
                Position rp = { x + p2_dx[rd], y + p2_dy[rd] };
                if (p2_inside(s, rp) && s->terrain[rp.y][rp.x] != '#' && s->terrain[rp.y][rp.x] != 'E') ++open_cnt;
            }
            if (open_cnt <= 1) continue; /* 막다른 골목 회피 금지 */
            for (i = 0; i < PLAYER_COUNT; ++i) {
                int de;
                if (i == s->self || s->players[i].hp <= 0 || s->players[i].rank != 0) continue;
                de = p2_steps(map, p, s->players[i].pos, 1);
                if (de < d_en) d_en = de;
            }
            sc = 22.0 * d_en + 18.0 * open_cnt - 50.0 * p2_near_threats(s, p);
            if (sc > best_far) { best_far = sc; *out_evade_goal = p; found = 1; }
        }
        return found;
    }
    return 0;
}

static int p2_detect_scavenge_spot(P3Map* map, const Snapshot* s, const P3Topology* topo, Position* out_spot, int* out_ready_to_rush)
{
    Position me = s->players[s->self].pos;
    int i, j, alive_enemies = 0, dead_enemies = 0;
    int best_cluster = -1;
    double best_score = -1e30;

    *out_ready_to_rush = 0;
    if (s->key_owner == s->self) return 0;

    for (i = 0; i < PLAYER_COUNT; ++i) {
        if (i == s->self || s->players[i].rank != 0) continue;
        if (s->players[i].hp > 0) ++alive_enemies;
        else ++dead_enemies;
    }

    if (s->key_owner < 0) {
        int armed_near_key = p2_near_threats(s, s->key);
        int key_crowd = p2_area_crowd(s, s->key);
        int my_pick = p2_pickup_steps(map, s, me);
        int min_enemy_pick = 1000;
        for (i = 0; i < PLAYER_COUNT; ++i) {
            int ep;
            if (i == s->self || s->players[i].hp <= 0 || s->players[i].rank != 0) continue;
            ep = p2_pickup_steps(map, s, s->players[i].pos);
            if (ep < min_enemy_pick) min_enemy_pick = ep;
        }
        if (key_crowd >= 2 && armed_near_key >= 1 && my_pick >= 1) {
            /* 뻥 뚫린 맵에서는 출구 대기 대신 열쇠 외곽에서 선점 각을 노림 */
            *out_spot = topo->is_wide_open ? s->key : s->exit;
            *out_ready_to_rush = 0;
            return 1;
        }
        if ((dead_enemies >= 1 || alive_enemies <= 3 || armed_near_key == 0 || topo->is_wide_open) &&
            (armed_near_key == 0 || (s->players[s->self].hp >= 2 && my_pick <= min_enemy_pick))) {
            *out_spot = s->key;
            *out_ready_to_rush = 1;
            return 1;
        }
        if (armed_near_key > 0 && my_pick <= (s->size / 2)) {
            *out_spot = s->key;
            *out_ready_to_rush = 0;
            return 1;
        }
    }

    for (i = 0; i < PLAYER_COUNT; ++i) {
        int close_foes = 0, low_hp_foes = 0, dist_me;
        double sc;
        if (i == s->self || s->players[i].hp <= 0 || s->players[i].rank != 0) continue;
        if (s->players[i].hp == 1) ++low_hp_foes;
        for (j = 0; j < PLAYER_COUNT; ++j) {
            if (j == s->self || j == i || s->players[j].hp <= 0 || s->players[j].rank != 0) continue;
            if (abs(s->players[i].pos.x - s->players[j].pos.x) +
                abs(s->players[i].pos.y - s->players[j].pos.y) <= 2) {
                ++close_foes;
                if (s->players[j].hp == 1) ++low_hp_foes;
            }
        }
        if (close_foes >= 1 && (low_hp_foes >= 1 || s->key_owner == i || dead_enemies >= 1)) {
            dist_me = p2_steps(map, me, s->players[i].pos, 0);
            sc = 40.0 * close_foes + 55.0 * low_hp_foes + (s->key_owner == i ? 70.0 : 0.0) - 8.0 * dist_me;
            if (sc > best_score) {
                best_score = sc;
                best_cluster = i;
            }
        }
    }

    if (best_cluster >= 0) {
        *out_spot = s->players[best_cluster].pos;
        if ((dead_enemies >= 1 || alive_enemies <= 3) &&
            (s->players[best_cluster].hp == 1 || s->key_owner == best_cluster)) {
            *out_ready_to_rush = 1;
        }
        return 1;
    }
    return 0;
}

static int p2_astar_route(const Snapshot* s, Position start, Position goal, int unlocked, int aggressive)
{
    int g[MAP_MAX * MAP_MAX], closed[MAP_MAX * MAP_MAX] = { 0 };
    int first[MAP_MAX * MAP_MAX], n = s->size * s->size;
    int i, d, at, score, best, from, to, step, penalty, j;
    Position p, q, e, pred[PLAYER_COUNT];
    if (!p2_inside(s, start) || !p2_inside(s, goal)) return -1;
    if (s->terrain[goal.y][goal.x] == '#' || (!unlocked && s->terrain[goal.y][goal.x] == 'E')) return -1;

    for (j = 0; j < PLAYER_COUNT; ++j) {
        Position aim_pos;
        int best_md;
        pred[j] = s->players[j].pos;
        if (j == s->self || s->players[j].hp <= 0 || s->players[j].rank) continue;
        aim_pos = (s->key_owner == s->self) ? start : ((s->key_owner < 0) ? s->key : s->exit);
        best_md = abs(pred[j].x - aim_pos.x) + abs(pred[j].y - aim_pos.y);
        for (d = 0; d < 4; ++d) {
            Position np = { pred[j].x + p2_dx[d], pred[j].y + p2_dy[d] };
            int md;
            if (!p2_inside(s, np) || s->terrain[np.y][np.x] == '#') continue;
            md = abs(np.x - aim_pos.x) + abs(np.y - aim_pos.y);
            if (md < best_md) { best_md = md; pred[j] = np; }
        }
    }

    for (i = 0; i < n; ++i) { g[i] = P2_INF; first[i] = -1; }
    from = start.y * s->size + start.x;
    to = goal.y * s->size + goal.x;
    g[from] = 0;
    for (i = 0; i < n; ++i) {
        at = -1; best = P2_INF;
        for (j = 0; j < n; ++j) if (!closed[j] && g[j] < P2_INF) {
            p.x = j % s->size; p.y = j / s->size;
            score = g[j] + 10 * (abs(p.x - goal.x) + abs(p.y - goal.y));
            if (score < best) { best = score; at = j; }
        }
        if (at < 0) break;
        if (at == to) return first[at];
        closed[at] = 1;
        p.x = at % s->size; p.y = at / s->size;
        for (d = 0; d < 4; ++d) {
            q.x = p.x + p2_dx[d]; q.y = p.y + p2_dy[d];
            if (!p2_inside(s, q) || s->terrain[q.y][q.x] == '#' ||
                (!unlocked && s->terrain[q.y][q.x] == 'E')) continue;
            step = q.y * s->size + q.x;
            if (closed[step]) continue;
            for (j = 0; j < PLAYER_COUNT; ++j) if (j != s->self && s->players[j].hp > 0 &&
                !s->players[j].rank && p2_same(s->players[j].pos, q)) break;
            if (j < PLAYER_COUNT) continue;
            penalty = 0;
            for (j = 0; j < PLAYER_COUNT; ++j) {
                int dx, dy, pdx, pdy, armed;
                if (j == s->self || s->players[j].rank || s->key_owner == j) continue;
                if (s->players[j].hp <= 0) {
                    if (s->players[j].rest <= 1) {
                        int sdx = abs(s->players[j].spawn.x - q.x);
                        int sdy = abs(s->players[j].spawn.y - q.y);
                        if (sdx == 0 && sdy == 0) penalty += 45;
                        else if (sdx <= 1 && sdy <= 1) penalty += 24;
                        else if (sdx + sdy <= 2) penalty += 12;
                    }
                    continue;
                }
                e = s->players[j].pos;
                armed = s->players[j].attack_charge > 0;
                dx = abs(e.x - q.x); dy = abs(e.y - q.y);
                pdx = abs(pred[j].x - q.x); pdy = abs(pred[j].y - q.y);
                if (dx <= 1 && dy <= 1) penalty += armed ? (aggressive ? 7 : 28) : (aggressive ? 1 : 6);
                else if (dx <= 2 && dy <= 2) penalty += armed ? (aggressive ? 2 : 10) : 1;
                if (pdx <= 1 && pdy <= 1) penalty += aggressive ? 5 : 22;
            }
            if (g[at] + 10 + penalty < g[step]) {
                g[step] = g[at] + 10 + penalty;
                first[step] = (at == from) ? d : first[at];
            }
        }
    }
    return -1;
}

static int p2_simulate(Snapshot* s, const Command commands[PLAYER_COUNT], int* cancelled_self)
{
    Position start[PLAYER_COUNT], target[PLAYER_COUNT];
    int active[PLAYER_COUNT], kind[PLAYER_COUNT], valid[PLAYER_COUNT];
    int cancelled[PLAYER_COUNT] = { 0 }, damaged[PLAYER_COUNT] = { 0 };
    int i, j, d, changed;
    *cancelled_self = 0;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        int command = commands[i];
        start[i] = target[i] = s->players[i].pos;
        active[i] = valid[i] = s->players[i].hp > 0 && s->players[i].rank == 0;
        kind[i] = -1;
        if (!active[i]) continue;
        if (command < 0 || command >= COMMAND_COUNT) { valid[i] = 0; continue; }
        kind[i] = command / 4;
        if (kind[i] == 1 && (s->key_owner == i || s->players[i].attack_charge <= 0)) {
            valid[i] = 0;
            continue;
        }
        target[i].x += p2_dx[command % 4]; target[i].y += p2_dy[command % 4];
        if (kind[i] == 1) continue;
        if (!p2_inside(s, target[i]) || s->terrain[target[i].y][target[i].x] == '#') valid[i] = 0;
        else if (kind[i] == 0 && p2_same(target[i], s->exit) && s->key_owner != i) valid[i] = 0;
        else if (kind[i] == 2 && (s->key_owner != -1 || !p2_same(target[i], s->key))) valid[i] = 0;
        else if (kind[i] == 3 && (s->key_owner != i || p2_same(target[i], s->exit))) valid[i] = 0;
    }
    for (i = 0; i < PLAYER_COUNT; ++i) for (j = i + 1; j < PLAYER_COUNT; ++j) {
        if (!valid[i] || !valid[j] || !p2_same(target[i], target[j])) continue;
        if (((kind[i] == 0 || kind[i] == 3) && (kind[j] == 0 || kind[j] == 3)) ||
            (kind[i] == 2 && kind[j] == 2)) cancelled[i] = cancelled[j] = 1;
    }
    for (i = 0; i < PLAYER_COUNT; ++i) if (cancelled[i]) valid[i] = 0;
    do {
        changed = 0;
        for (i = 0; i < PLAYER_COUNT; ++i) {
            if (!valid[i] || (kind[i] != 0 && kind[i] != 3)) continue;
            for (j = 0; j < PLAYER_COUNT; ++j)
                if (i != j && active[j] && p2_same(target[i], start[j]) && !(valid[j] && kind[j] == 0)) {
                    valid[i] = 0; changed = 1; break;
                }
        }
    } while (changed);
    for (i = 0; i < PLAYER_COUNT; ++i) {
        if (!active[i]) continue;
        if (kind[i] == 0 || kind[i] == 2 || kind[i] == 3) {
            if (s->players[i].attack_charge < MAX_ATTACK_CHARGE) ++s->players[i].attack_charge;
        }
        else if (kind[i] == 1 && valid[i]) {
            if (s->players[i].attack_charge > 0) --s->players[i].attack_charge;
        }
        if (!valid[i]) { damaged[i] = 1; if (i == s->self) *cancelled_self = 1; continue; }
        if (kind[i] == 0) s->players[i].pos = target[i];
        else if (kind[i] == 2) s->key_owner = i;
        else if (kind[i] == 3) { s->key_owner = -1; s->key = target[i]; }
    }
    for (i = 0; i < PLAYER_COUNT; ++i) {
        if (!valid[i] || kind[i] != 1) continue;
        for (d = -1; d <= 1; ++d) {
            Position hit = target[i];
            if (commands[i] % 4 < 2) hit.x += d; else hit.y += d;
            if (!p2_inside(s, hit) || s->terrain[hit.y][hit.x] == '#') continue;
            for (j = 0; j < PLAYER_COUNT; ++j)
                if (i != j && active[j] && p2_same(s->players[j].pos, hit)) damaged[j] = 1;
        }
    }
    for (i = 0; i < PLAYER_COUNT; ++i) {
        PlayerState* p = &s->players[i];
        if (!active[i] || !damaged[i]) continue;
        if (--p->hp > 0) continue;
        p->attack_charge = 0;
        ++p->deaths;
        p->rest = p->deaths <= 64 ? UINT64_C(1) << (p->deaths - 1) : UINT64_MAX;
        if (s->key_owner == i) { s->key_owner = -1; s->key = p2_same(p->pos, s->exit) ? s->key_start : p->pos; }
    }
    if (s->key_owner >= 0 && s->players[s->key_owner].hp > 0 &&
        p2_same(s->players[s->key_owner].pos, s->exit)) {
        s->players[s->key_owner].attack_charge = 0;
        return s->key_owner;
    }
    return -1;
}

static void p2_next_turn(Snapshot* s)
{
    int i, j;
    ++s->turn;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        PlayerState* p = &s->players[i];
        if (p->hp > 0 || p->rank) continue;
        if (p->rest) { --p->rest; continue; }
        for (j = 0; j < PLAYER_COUNT; ++j)
            if (s->players[j].hp > 0 && s->players[j].rank == 0 && p2_same(s->players[j].pos, p->spawn)) break;
        if (j == PLAYER_COUNT) {
            p->pos = p->spawn;
            p->hp = MAX_HP;
            p->attack_charge = MAX_ATTACK_CHARGE;
        }
    }
}

static Command p2_model(const Snapshot* state)
{
    const int style = state->self;
    Snapshot s = *state;
    int field[8][MAP_MAX][MAP_MAX], occupied[MAP_MAX][MAP_MAX];
    int used[MAP_MAX][MAP_MAX] = { 0 };
    double route[MAP_MAX][MAP_MAX], threat[MAP_MAX][MAP_MAX];
    Position queue[MAP_MAX * MAP_MAX], predicted[PLAYER_COUNT], me, goal;
    int i, j, k, d, x, y, nx, ny, head, tail, carrying, owner, can_attack, charge;
    int target = -1, mode = 0, rival = 9999, eta, nearest = 9999;
    int ax, ay, bx, by, hit, future_hit, steps, choice, count;
    double best, value, cost, risk, attack, conflict, pickup_risk, stationary;
    double aggression, caution, weight;
    Command result = COMMAND_UP;

    me = s.players[s.self].pos;
    carrying = s.key_owner == s.self;
    owner = s.key_owner;
    charge = s.players[s.self].attack_charge;
    can_attack = !carrying && charge > 0;
    memset(occupied, -1, sizeof(occupied));
    for (j = 0; j < PLAYER_COUNT; ++j)
        if (s.players[j].hp > 0 && s.players[j].rank == 0)
            occupied[s.players[j].pos.y][s.players[j].pos.x] = j;

    for (k = 0; k < 8; ++k) {
        for (y = 0; y < s.size; ++y)
            for (x = 0; x < s.size; ++x) field[k][y][x] = 9999;
        head = tail = 0;
        goal = k < 6 ? s.players[k].pos : (k == 6 ? s.key : s.exit);
        for (i = 0; i < (k == 6 ? 4 : 1); ++i) {
            x = goal.x + (k == 6 ? p2_dx[i] : 0);
            y = goal.y + (k == 6 ? p2_dy[i] : 0);
            if (x < 0 || y < 0 || x >= s.size || y >= s.size) continue;
            if (s.terrain[y][x] == '#') continue;
            if (k != 7 && !carrying && s.terrain[y][x] == 'E') continue;
            field[k][y][x] = 0;
            queue[tail].x = x; queue[tail++].y = y;
        }
        while (head < tail) {
            Position p = queue[head++];
            for (d = 0; d < 4; ++d) {
                x = p.x + p2_dx[d]; y = p.y + p2_dy[d];
                if (x < 0 || y < 0 || x >= s.size || y >= s.size) continue;
                if (field[k][y][x] != 9999 || s.terrain[y][x] == '#') continue;
                if (k != 7 && !carrying && s.terrain[y][x] == 'E') continue;
                field[k][y][x] = field[k][p.y][p.x] + 1;
                queue[tail].x = x; queue[tail++].y = y;
            }
        }
    }
    for (j = 0; j < PLAYER_COUNT; ++j) {
        if (j == s.self || s.players[j].hp <= 0 || s.players[j].rank != 0) continue;
        x = s.players[j].pos.x; y = s.players[j].pos.y;
        if (field[6][y][x] < rival) rival = field[6][y][x];
        eta = field[j][me.y][me.x];
        if (eta < nearest) { nearest = eta; target = j; }
    }
    if (owner >= 0 && !carrying) { target = owner; mode = 1; }
    if (!carrying && owner < 0) {
        if (style == 2 && nearest <= 5) mode = 1;
        if (style == 4 && rival < field[6][me.y][me.x] && nearest <= 5) mode = 1;
        if ((style == 3 || style == 5) && rival + 2 < field[6][me.y][me.x]) mode = 2;
        if (style == 1 && rival < field[6][me.y][me.x]) mode = 2;
    }
    if (!carrying && owner >= 0 && (style == 1 || style == 3 || style == 5)) mode = 2;
    goal = s.key;
    if (carrying) goal = s.exit;
    else if (mode == 1 && target >= 0) goal = s.players[target].pos;
    else if (mode == 2) {
        Position p = owner >= 0 ? s.players[owner].pos : s.key;
        goal = p; best = 1e30;
        for (steps = 0; steps < s.size * s.size; ++steps) {
            int self_eta = field[s.self][p.y][p.x];
            if (s.terrain[p.y][p.x] != 'E' && self_eta < 9999) {
                value = abs(self_eta - steps) * 4.0 + self_eta;
                if (self_eta <= steps + 1) value -= 8;
                if (value < best) { best = value; goal = p; }
            }
            choice = -1;
            for (d = 0; d < 4; ++d) {
                x = p.x + p2_dx[d]; y = p.y + p2_dy[d];
                if (x < 0 || y < 0 || x >= s.size || y >= s.size) continue;
                if (field[7][y][x] < field[7][p.y][p.x]) { choice = d; break; }
            }
            if (choice < 0) break;
            p.x += p2_dx[choice]; p.y += p2_dy[choice];
        }
    }
    for (j = 0; j < PLAYER_COUNT; ++j) {
        predicted[j] = s.players[j].pos;
        if (s.players[j].hp <= 0 || s.players[j].rank != 0 || j == s.self) continue;
        k = owner == j ? 7 : (owner < 0 ? 6 : owner);
        x = predicted[j].x; y = predicted[j].y;
        choice = -1; count = field[k][y][x];
        for (i = 0; i < 4; ++i) {
            d = (i + j + s.turn % 4) % 4;
            nx = x + p2_dx[d]; ny = y + p2_dy[d];
            if (nx < 0 || ny < 0 || nx >= s.size || ny >= s.size) continue;
            if (s.terrain[ny][nx] == 'E' && owner != j) continue;
            if (occupied[ny][nx] >= 0) continue;
            if (field[k][ny][nx] < count) { count = field[k][ny][nx]; choice = d; }
        }
        if (choice >= 0) { predicted[j].x += p2_dx[choice]; predicted[j].y += p2_dy[choice]; }
    }
    caution = carrying ? 1.5 : (style == 0 || style == 2 ? 0.45 : 0.85);
    if (s.players[s.self].hp == 1) caution *= 1.75;
    aggression = style == 2 ? 1.6 : (style == 4 ? 1.25 : 0.95);
    if (carrying) aggression = 0.25;
    for (y = 0; y < s.size; ++y) for (x = 0; x < s.size; ++x) {
        threat[y][x] = 0; route[y][x] = 1e30;
        for (j = 0; j < PLAYER_COUNT; ++j) {
            if (j == s.self || s.players[j].hp <= 0 || s.players[j].rank != 0 || owner == j) continue;
            ax = abs(x - s.players[j].pos.x); ay = abs(y - s.players[j].pos.y);
            if (ax <= 1 && ay <= 1 && ax + ay) {
                double t = (s.players[j].attack_charge > 0) ? 1.0 : 0.15;
                if (t > threat[y][x]) threat[y][x] = t;
            }
        }
        if (x == goal.x && y == goal.y && (carrying || mode == 2)) route[y][x] = 0;
        if ((mode == 0 && !carrying && field[6][y][x] == 0) ||
            (mode == 1 && abs(x - goal.x) + abs(y - goal.y) == 1)) route[y][x] = 0;
        if (s.terrain[y][x] == '#' || (!carrying && s.terrain[y][x] == 'E')) route[y][x] = 1e30;
    }
    for (steps = 0; steps < s.size * s.size; ++steps) {
        best = 1e30; bx = by = -1;
        for (y = 0; y < s.size; ++y) for (x = 0; x < s.size; ++x)
            if (!used[y][x] && route[y][x] < best) { best = route[y][x]; bx = x; by = y; }
        if (bx < 0) break;
        used[by][bx] = 1;
        cost = 10 + 11 * caution * threat[by][bx];
        if (occupied[by][bx] >= 0 && occupied[by][bx] != s.self) cost += 25;
        for (d = 0; d < 4; ++d) {
            x = bx + p2_dx[d]; y = by + p2_dy[d];
            if (x < 0 || y < 0 || x >= s.size || y >= s.size) continue;
            if (s.terrain[y][x] == '#' || (!carrying && s.terrain[y][x] == 'E')) continue;
            if (best + cost < route[y][x]) route[y][x] = best + cost;
        }
    }
    best = -1e30;
    for (i = 0; i < 12; ++i) {
        d = (i % 4 + s.turn % 4 + s.self) % 4;
        x = me.x; y = me.y; attack = conflict = pickup_risk = 0;
        if (i < 4) {
            x += p2_dx[d]; y += p2_dy[d];
            if (x < 0 || y < 0 || x >= s.size || y >= s.size) continue;
            if (s.terrain[y][x] == '#' || occupied[y][x] >= 0) continue;
            if (!carrying && s.terrain[y][x] == 'E') continue;
            for (j = 0; j < PLAYER_COUNT; ++j)
                if (j != s.self && s.players[j].hp > 0 && s.players[j].rank == 0 &&
                    predicted[j].x == x && predicted[j].y == y) conflict = 0.75;
        }
        else if (i >= 8) {
            if (owner != -1 || me.x + p2_dx[d] != s.key.x || me.y + p2_dy[d] != s.key.y) continue;
            for (j = 0; j < PLAYER_COUNT; ++j)
                if (j != s.self && s.players[j].hp > 0 && s.players[j].rank == 0 &&
                    field[6][s.players[j].pos.y][s.players[j].pos.x] == 0) pickup_risk = 1;
            attack = pickup_risk ? (style == 0 ? 15 : -35) : 115;
        }
        else {
            int hit_carrier = 0;
            if (!can_attack) continue;
            for (j = 0; j < PLAYER_COUNT; ++j) {
                if (j == s.self || s.players[j].hp <= 0 || s.players[j].rank != 0) continue;
                ax = s.players[j].pos.x - me.x; ay = s.players[j].pos.y - me.y;
                bx = predicted[j].x - me.x; by = predicted[j].y - me.y;
                hit = d < 2 ? (ay == p2_dy[d] && abs(ax) <= 1) : (ax == p2_dx[d] && abs(ay) <= 1);
                future_hit = d < 2 ? (by == p2_dy[d] && abs(bx) <= 1) : (bx == p2_dx[d] && abs(by) <= 1);
                stationary = predicted[j].x == s.players[j].pos.x && predicted[j].y == s.players[j].pos.y ? 1.0 : 0.45;
                if (owner == j && (hit || future_hit)) hit_carrier = 1;
                weight = (owner >= 0 && owner != j) ? 2.0 : (22 + (s.players[j].hp == 1 ? 14 : 0) + (owner == j ? 85 : 0));
                if (owner < 0 && field[6][s.players[j].pos.y][s.players[j].pos.x] == 0) weight += 24;
                attack += aggression * weight * (stationary * hit + (1 - stationary) * future_hit);
            }
            if (owner >= 0 && !hit_carrier) attack -= 120;
            if (charge == 1) attack -= (attack <= 0 ? 80 : 26);
            else if (charge == 2 && attack <= 0) attack -= 32;
            else if (attack <= 0) attack -= 12;
        }
        risk = threat[y][x];
        value = route[y][x] >= 1e29 ? -100000 : -route[y][x];
        value += attack - caution * (14 * risk + 26 * conflict);
        if (i < 4) value -= 1;
        if ((i < 4 || i >= 8) && charge < MAX_ATTACK_CHARGE)
            value += (charge == 0 ? 18 : (charge == 1 ? 11 : 4));
        if (carrying && i < 4 && x == s.exit.x && y == s.exit.y) {
            if (s.players[s.self].hp == 2) value += 10000;
            else value += risk >= 0.9 ? 0 : 10000;
        }
        if (value > best) { best = value; result = (Command)((i / 4) * 4 + d); }
    }
    return result;
}

static Command p2_general_policy(P3Map* map, const Snapshot* s, int role)
{
    const PlayerState* me = &s->players[s->self];
    Position goal = s->key, target, next;
    int occupied[MAP_MAX][MAP_MAX] = { 0 }, nearest = 1000, rival = -1, i, d, adjacent = 1;
    int current_distance = 1000, contenders = 0, goal_distance, ax, ay;
    double best = -1e30, attack, risk, value;
    Command result = COMMAND_UP;

    if (me->hp <= 0 || me->rank != 0) return result;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        int distance;
        if (i == s->self || s->players[i].hp <= 0 || s->players[i].rank != 0) continue;
        occupied[s->players[i].pos.y][s->players[i].pos.x] = 1;
        distance = p2_steps(map, me->pos, s->players[i].pos, s->key_owner == s->self);
        if (distance < nearest) { nearest = distance; rival = i; }
        if (s->key_owner < 0 && abs(s->players[i].pos.x - s->key.x) + abs(s->players[i].pos.y - s->key.y) == 1) ++contenders;
    }

    if (role == 3 && s->key_owner != s->self) {
        int threats_near_key = p2_near_threats(s, s->key);
        int crowd_near_key = p2_area_crowd(s, s->key);
        if (s->key_owner < 0 && threats_near_key == 0 && crowd_near_key <= 1) {
            goal = s->key; adjacent = 1;
        }
        else {
            int best_safe = -1000;
            goal = me->pos; adjacent = 0;
            for (d = 0; d < 4; ++d) {
                Position np = { me->pos.x + p2_dx[d], me->pos.y + p2_dy[d] };
                int min_e = 1000;
                if (!p2_inside(s, np) || s->terrain[np.y][np.x] == '#' || s->terrain[np.y][np.x] == 'E' || occupied[np.y][np.x]) continue;
                for (i = 0; i < PLAYER_COUNT; ++i) {
                    int de;
                    if (i == s->self || s->players[i].hp <= 0 || s->players[i].rank != 0) continue;
                    de = p2_steps(map, np, s->players[i].pos, 0);
                    if (de < min_e) min_e = de;
                }
                if (min_e > best_safe) { best_safe = min_e; goal = np; }
            }
        }
    }
    else if (s->key_owner == s->self) { goal = s->exit; adjacent = 0; }
    else if (s->key_owner >= 0) goal = s->players[s->key_owner].pos;
    else if (role == 1 && nearest <= 4 && rival >= 0) goal = s->players[rival].pos;
    else if (role == 2 && s->key_owner != s->self) {
        int exit_steps = p2_steps(map, me->pos, s->exit, 1);
        int key_steps = p2_steps(map, me->pos, s->key, 1);
        if (exit_steps <= 4 || key_steps <= 2) { goal = me->pos; adjacent = 0; }
        else {
            Position p = s->key_owner >= 0 ? s->players[s->key_owner].pos : s->key;
            const int* exit_distance = p2_distances(map, s->exit, 1);
            int step, chosen = -1;
            double best_point = 1e30;
            for (step = 0; step < s->size * s->size; ++step) {
                int eta = p2_steps(map, me->pos, p, 0);
                double point = eta + 3.0 * abs(eta - step);
                if (s->terrain[p.y][p.x] != 'E' && point < best_point) { best_point = point; goal = p; adjacent = 0; }
                chosen = -1;
                for (d = 0; d < 4; ++d) {
                    next.x = p.x + p2_dx[d]; next.y = p.y + p2_dy[d];
                    if (p2_inside(s, next) && exit_distance[next.y * s->size + next.x] < exit_distance[p.y * s->size + p.x]) { chosen = d; break; }
                }
                if (chosen < 0) break; p.x += p2_dx[chosen]; p.y += p2_dy[chosen];
            }
        }
    }
    if (adjacent) {
        for (d = 0; d < 4; ++d) {
            target.x = goal.x + p2_dx[d]; target.y = goal.y + p2_dy[d];
            if (!p2_inside(s, target) || s->terrain[target.y][target.x] == '#' || (s->terrain[target.y][target.x] == 'E' && s->key_owner != s->self)) continue;
            goal_distance = p2_steps(map, me->pos, target, s->key_owner == s->self);
            if (goal_distance < current_distance) current_distance = goal_distance;
        }
    }
    else current_distance = p2_steps(map, me->pos, goal, s->key_owner == s->self);

    for (i = 0; i < 12; ++i) {
        d = (i % 4 + s->self + s->turn % 4) % 4; target = me->pos; attack = 0; risk = 0;
        if (i < 4) {
            target.x += p2_dx[d]; target.y += p2_dy[d];
            if (!p2_inside(s, target) || s->terrain[target.y][target.x] == '#' || occupied[target.y][target.x]) continue;
            if (s->terrain[target.y][target.x] == 'E' && s->key_owner != s->self) continue;
        }
        else if (i >= 8) {
            if (s->key_owner != -1 || me->pos.x + p2_dx[d] != s->key.x || me->pos.y + p2_dy[d] != s->key.y) continue;
            attack = contenders ? (role == 0 ? 60 : -45) : 130;
        }
        else {
            int j, hit_carrier = 0;
            if (s->key_owner == s->self || me->attack_charge <= 0) continue;
            for (j = 0; j < PLAYER_COUNT; ++j) {
                int hit; double weight;
                if (j == s->self || s->players[j].hp <= 0 || s->players[j].rank != 0) continue;
                ax = s->players[j].pos.x - me->pos.x; ay = s->players[j].pos.y - me->pos.y;
                hit = d < 2 ? (ay == p2_dy[d] && abs(ax) <= 1) : (ax == p2_dx[d] && abs(ay) <= 1);
                if (s->key_owner == j && hit) hit_carrier = 1;
                weight = (s->key_owner >= 0 && s->key_owner != j) ? 2.0 : (24 + (s->players[j].hp == 1 ? 22 : 0) + (s->key_owner == j ? 95 : 0));
                attack += hit * weight * (role == 1 ? 1.65 : (role == 2 ? 1.25 : 0.65));
            }
            if (s->key_owner >= 0 && !hit_carrier) attack -= 120;
            if (me->attack_charge == 1) attack -= (attack <= 0 ? 80 : 25);
            else if (me->attack_charge == 2 && attack <= 0) attack -= 30;
            else if (attack <= 0) attack -= 12;
        }
        goal_distance = current_distance;
        if (i < 4) {
            goal_distance = 1000;
            if (adjacent) {
                for (d = 0; d < 4; ++d) {
                    next.x = goal.x + p2_dx[d]; next.y = goal.y + p2_dy[d];
                    if (!p2_inside(s, next) || s->terrain[next.y][next.x] == '#' || (s->terrain[next.y][next.x] == 'E' && s->key_owner != s->self)) continue;
                    ax = p2_steps(map, target, next, s->key_owner == s->self); if (ax < goal_distance) goal_distance = ax;
                }
            }
            else goal_distance = p2_steps(map, target, goal, s->key_owner == s->self);
        }
        for (d = 0; d < PLAYER_COUNT; ++d) {
            if (d == s->self || s->players[d].hp <= 0 || s->players[d].rank != 0 || s->key_owner == d) continue;
            ax = abs(target.x - s->players[d].pos.x); ay = abs(target.y - s->players[d].pos.y);
            if (ax <= 1 && ay <= 1 && ax + ay) {
                double t = (s->players[d].attack_charge > 0) ? 1.0 : 0.15;
                if (t > risk) risk = t;
            }
        }
        value = -12 * goal_distance + attack - risk * (role == 3 ? 65 : 12);
        if ((i < 4 || i >= 8) && me->attack_charge < MAX_ATTACK_CHARGE)
            value += (me->attack_charge == 0 ? 18 : (me->attack_charge == 1 ? 11 : 4));
        if (i < 4 && s->key_owner == s->self && p2_same(target, s->exit) && (me->hp == 2 || risk < 0.9)) value += 12000;
        d = (i % 4 + s->self + s->turn % 4) % 4;
        if (value > best) { best = value; result = (Command)((i / 4) * 4 + d); }
    }
    return result;
}

static void p2_hypothesis(P3Map* map, const Snapshot* s, int model, Command commands[PLAYER_COUNT])
{
    Snapshot view = *s; int i;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        view.self = i; commands[i] = COMMAND_UP;
        if (i == s->self || s->players[i].hp <= 0 || s->players[i].rank != 0) continue;
        if (model <= 1) commands[i] = p2_model(&view);
        else commands[i] = p2_general_policy(map, &view, model - 2);
    }
}

static int p2_reachable_goal(const Snapshot* s, Position start, int ignored, unsigned int* frontier)
{
    int occupied[MAP_MAX][MAP_MAX] = { 0 }, seen[MAP_MAX][MAP_MAX] = { 0 };
    Position queue[MAP_MAX * MAP_MAX]; int head = 0, tail = 0, i, d, reached = 0;
    unsigned int blockers = 0;
    for (i = 0; i < PLAYER_COUNT; ++i)
        if (i != s->self && i != ignored && s->players[i].hp > 0 && s->players[i].rank == 0)
            occupied[s->players[i].pos.y][s->players[i].pos.x] = i + 1;
    queue[tail++] = start; seen[start.y][start.x] = 1;
    while (head < tail) {
        Position p = queue[head++];
        if ((s->key_owner == s->self && p2_same(p, s->exit)) ||
            (s->key_owner < 0 && abs(p.x - s->key.x) + abs(p.y - s->key.y) == 1) ||
            (s->key_owner >= 0 && s->key_owner != s->self && abs(p.x - s->players[s->key_owner].pos.x) + abs(p.y - s->players[s->key_owner].pos.y) == 1)) reached = 1;
        for (d = 0; d < 4; ++d) {
            Position q = { p.x + p2_dx[d], p.y + p2_dy[d] };
            if (!p2_inside(s, q) || seen[q.y][q.x] || s->terrain[q.y][q.x] == '#' || (s->terrain[q.y][q.x] == 'E' && s->key_owner != s->self)) continue;
            if (occupied[q.y][q.x]) { blockers |= 1u << (occupied[q.y][q.x] - 1); continue; }
            seen[q.y][q.x] = 1; queue[tail++] = q;
        }
    }
    if (frontier) *frontier = blockers;
    return reached;
}

static unsigned int p2_blockers(const Snapshot* s)
{
    unsigned int frontier = 0, useful = 0; int i;
    if (p2_reachable_goal(s, s->players[s->self].pos, -1, &frontier)) return 0;
    for (i = 0; i < PLAYER_COUNT; ++i) if (frontier & (1u << i))
        if (p2_reachable_goal(s, s->players[i].pos, i, NULL)) useful |= 1u << i;
    return useful ? useful : frontier;
}

static void p2_model_weights(P3Map* map, const Snapshot* root, const P3Topology* topo, unsigned int blockers, double weights[P2_MODELS])
{
    int model, i, step;
    int blocker_turn_thresh = topo->is_corridor_heavy ? 3 : 7;
    for (model = 0; model < P2_MODELS; ++model) {
        weights[model] = (model == 5) ? 1.85 : (model < 2 ? 1.2 : 1.0);
        if (root->turn > 1 && root->turn <= 7) {
            Snapshot replay = *root; double error = 0; int samples = 0;
            replay.turn = 1; replay.key = replay.key_start; replay.key_owner = -1;
            for (i = 0; i < PLAYER_COUNT; ++i) {
                replay.players[i].pos = replay.players[i].spawn;
                replay.players[i].hp = MAX_HP;
                replay.players[i].attack_charge = MAX_ATTACK_CHARGE;
                replay.players[i].deaths = 0;
                replay.players[i].rest = 0;
                replay.players[i].rank = 0;
            }
            for (step = 1; step < root->turn; ++step) {
                Command commands[PLAYER_COUNT]; int cancelled, winner;
                p2_hypothesis(map, &replay, model, commands);
                commands[root->self] = p2_general_policy(map, &replay, 0);
                winner = p2_simulate(&replay, commands, &cancelled);
                if (winner >= 0) break;
                p2_next_turn(&replay);
            }
            for (i = 0; i < PLAYER_COUNT; ++i) {
                if (i == root->self) continue;
                error += p2_steps(map, root->players[i].pos, replay.players[i].pos, 0);
                error += 2 * abs(root->players[i].hp - replay.players[i].hp);
                error += 0.5 * abs(root->players[i].attack_charge - replay.players[i].attack_charge);
                ++samples;
            }
            error /= samples ? samples : 1;
            weights[model] = (model == 5 ? 0.65 : 0.25) + 3.0 / (1.0 + error * error);
        }
        /* 일자 통로 맵에서는 길막(blockers) 감지 시 조기부터 돌파 모델 가중치 증폭 */
        if (blockers && root->turn >= blocker_turn_thresh && model == 4) weights[model] *= 2.8;
    }
}

static int p2_post_exits(const Snapshot* s, Position p, int* safe)
{
    int d, count = 0; *safe = 0;
    for (d = 0; d < 4; ++d) {
        Position q = { p.x + p2_dx[d], p.y + p2_dy[d] };
        if (!p2_inside(s, q) || s->terrain[q.y][q.x] == '#' || s->terrain[q.y][q.x] == 'E' || p2_occupied(s, q)) continue;
        ++count;
        if (!p2_near_threats(s, q)) ++*safe;
    }
    return count;
}

static int p2_find_exit_guard_post(P3Map* map, const Snapshot* s, const P3Topology* topo, Position* out_post, int* out_dir)
{
    Position me = s->players[s->self].pos;
    int x, y, d, found = 0;
    double best = -1e30;
    int carrier_pushing = (s->key_owner >= 0 && s->key_owner != s->self &&
        p2_steps(map, s->players[s->key_owner].pos, s->exit, 1) <= 6);
    int max_guard_dist = s->size > 11 ? s->size : 11;

    /* 뻥 뚫린 개활지 맵에서 열쇠 보유자가 아직 멀리 있다면 정적 출구 매복 대신 추격/선점 우선 */
    if (topo->is_wide_open && !carrier_pushing) return 0;

    for (y = 0; y < s->size; ++y) for (x = 0; x < s->size; ++x) {
        Position p = { x, y };
        int dist_exit, dist_me, threats, respawn_risk, safe, exits, best_a = -1;
        double fan_score = 0, sc;
        if (s->terrain[y][x] == '#' || s->terrain[y][x] == 'E') continue;
        if (p2_occupied(s, p) && !p2_same(p, me)) continue;
        dist_exit = p2_steps(map, p, s->exit, 1);
        if (dist_exit < 1 || dist_exit > 2) continue;
        dist_me = p2_steps(map, me, p, 0);
        if (dist_me > max_guard_dist) continue;
        threats = p2_near_threats(s, p);
        respawn_risk = p2_respawn_zone_danger(s, p);
        if (s->players[s->self].hp == 1 && !carrier_pushing && (threats > 0 || respawn_risk > 0)) continue;
        exits = p2_post_exits(s, p, &safe);
        /* 일자 통로 맵에서는 출구 앞 외길에서도 매복 허용 */
        if (exits < 1 && !carrier_pushing && !topo->is_corridor_heavy) continue;

        for (d = 0; d < 4; ++d) {
            double f = 0; int j;
            for (j = 0; j < 4; ++j) {
                Position choke = { s->exit.x + p2_dx[j], s->exit.y + p2_dy[j] };
                if (p2_inside(s, choke) && s->terrain[choke.y][choke.x] != '#' &&
                    p2_fan_covers(p, (Command)(4 + d), choke)) {
                    f += 1.4;
                }
            }
            if (p2_fan_covers(p, (Command)(4 + d), s->exit)) f += 1.8;
            for (j = 0; j < PLAYER_COUNT; ++j) {
                if (j == s->self || s->players[j].hp <= 0 || s->players[j].rank != 0) continue;
                if (p2_fan_covers(p, (Command)(4 + d), s->players[j].pos)) {
                    f += (s->key_owner == j ? 7.5 : 1.0) + (s->players[j].hp == 1 ? 1.8 : 0);
                }
            }
            if (f > fan_score) { fan_score = f; best_a = d; }
        }
        sc = 42.0 * fan_score + 12.0 * safe - (carrier_pushing ? 5.0 : 22.0) * threats - 18.0 * respawn_risk - 8.0 * dist_me;
        if (dist_exit == 1) sc += 32.0;
        else sc += 18.0;

        if (sc > best) { best = sc; *out_post = p; *out_dir = best_a; found = 1; }
    }
    return found;
}

static double p2_kite_and_opposite_flank_bonus(P3Map* map, const Snapshot* s, const P3Topology* topo)
{
    Position me = s->players[s->self].pos;
    int i, exit_dist = p2_steps(map, me, s->exit, 1);
    int near_armed = 0, exit_guard_armed = 0;
    double bonus = 0.0, ex_sum_x = 0.0, ex_sum_y = 0.0, w_sum = 0.0;
    int local_dirs = p2_local_open_dirs(s, me);

    for (i = 0; i < PLAYER_COUNT; ++i) {
        Position ep; int d_me, d_ex, armed; double danger_scale, w;
        if (i == s->self || s->players[i].rank != 0) continue;
        if (s->players[i].hp <= 0) {
            if (s->players[i].rest <= 1) {
                int d_sp = abs(me.x - s->players[i].spawn.x) + abs(me.y - s->players[i].spawn.y);
                if (d_sp <= 1) bonus -= 260.0;
                else if (d_sp == 2) bonus -= 90.0;
            }
            continue;
        }
        ep = s->players[i].pos;
        d_me = p2_steps(map, me, ep, 1);
        d_ex = p2_steps(map, ep, s->exit, 1);
        armed = s->players[i].attack_charge > 0;
        danger_scale = armed ? 1.0 : 0.4;
        if (d_me <= 2 && armed) ++near_armed;
        if (d_ex <= 2 && armed) ++exit_guard_armed;

        if (d_me == 0) bonus -= 950.0;
        else if (d_me == 1) bonus -= (s->players[s->self].hp == 1 ? 450.0 : 180.0) * danger_scale;
        else if (d_me == 2) bonus -= (s->players[s->self].hp == 1 ? 140.0 : 45.0) * danger_scale;
        else bonus += 15.0 * (d_me > 6 ? 6 : d_me);

        w = (armed ? 1.0 : 0.65) / (1.0 + d_ex);
        ex_sum_x += ep.x * w;
        ex_sum_y += ep.y * w;
        w_sum += w;
    }

    /* 일자 통로(local_dirs <= 2)에서는 우회가 불가능하므로 측면 보너스를 줄여 쓸데없는 왕복 방지 */
    if (w_sum > 0.0 && local_dirs >= 3) {
        double vx_enemy = (ex_sum_x / w_sum) - s->exit.x;
        double vy_enemy = (ex_sum_y / w_sum) - s->exit.y;
        double vx_me = me.x - s->exit.x;
        double vy_me = me.y - s->exit.y;
        double len_e = sqrt(vx_enemy * vx_enemy + vy_enemy * vy_enemy);
        double len_m = sqrt(vx_me * vx_me + vy_me * vy_me);
        if (len_e > 0.1 && len_m > 0.1) {
            double cos_sim = (vx_enemy * vx_me + vy_enemy * vy_me) / (len_e * len_m);
            double weight = (exit_guard_armed > 0 || near_armed > 0) ? 290.0 : (topo->is_wide_open ? 170.0 : 130.0);
            bonus += weight * (-cos_sim);
        }
    }

    if (exit_dist <= 2 && exit_guard_armed > 0 && near_armed >= s->players[s->self].hp && local_dirs >= 3) {
        bonus -= 550.0;
    }
    return bonus;
}

static double p2_evaluate(P3Map* map, const P3Node* node, const Snapshot* root, const P3Topology* topo, unsigned int blockers,
    int scavenge_mode, int scavenge_rush, Position scavenge_spot,
    int evade_mode, Position evade_goal, int bait_mode, Position bait_far_goal,
    int respawn_rush, Position respawn_rush_target)
{
    static const double charge_val[4] = { 0.0, 125.0, 210.0, 250.0 };
    const Snapshot* s = &node->state;
    const PlayerState* me = &s->players[s->self];
    double value;
    int i, steps, rival = 1000, cleared = 0;
    double blocker_mult = topo->is_corridor_heavy ? 1.45 : 1.0;

    if (node->winner >= 0) return node->winner == s->self ? 14000 - node->cost : -14000;
    value = (blockers ? 290 : (bait_mode ? 340 : 510)) * me->hp -
        (blockers ? 620.0 : (bait_mode ? 520.0 : 1650.0)) * (me->deaths - root->players[s->self].deaths);
    if (me->hp <= 0) value -= (blockers ? 750 : (bait_mode ? 650 : 2600));
    else if (s->key_owner != s->self) {
        int c = me->attack_charge;
        if (c < 0) c = 0;
        if (c > 3) c = 3;
        value += charge_val[c];
        value -= 115.0 * p2_respawn_zone_danger(s, me->pos);
        if (!bait_mode && !respawn_rush && !topo->is_corridor_heavy && p2_area_crowd(s, me->pos) >= 2 && me->hp <= 2) value -= 95.0;
    }
    for (i = 0; i < PLAYER_COUNT; ++i) {
        if (i == s->self || s->players[i].rank != 0) continue;
        value -= (bait_mode || respawn_rush ? 145 : 65) * s->players[i].hp;
        if (me->hp > 0 && s->players[i].hp > 0 && s->key_owner != i && s->players[i].attack_charge == 0 &&
            p2_steps(map, me->pos, s->players[i].pos, s->key_owner == s->self) <= 2) {
            value += 24.0;
        }
        if (blockers & (1u << i)) {
            int window = p2_steps(map, root->players[i].spawn, root->players[i].pos, 0) -
                p2_steps(map, root->players[root->self].spawn, root->players[i].pos, 0);
            double leverage = (500 + 40.0 * window) * blocker_mult;
            if (leverage < 250) leverage = 250; if (leverage > 1350) leverage = 1350;
            value += leverage * (root->players[i].hp - s->players[i].hp);
            if (s->players[i].hp <= 0 || p2_steps(map, s->players[i].pos, root->players[i].pos, 0) > 1) {
                value += (0.7 + s->players[i].hp) * leverage; cleared = 1;
            }
        }
    }
    if (s->key_owner == s->self) {
        if (bait_mode) {
            int d_far = p2_steps(map, me->pos, bait_far_goal, 1);
            value += 1400 - 55 * d_far;
        }
        else if (evade_mode) {
            int d_esc = p2_steps(map, me->pos, evade_goal, 1);
            value += 2900 - 45 * d_esc + p2_kite_and_opposite_flank_bonus(map, s, topo);
        }
        else {
            steps = p2_steps(map, me->pos, s->exit, 1);
            value += (respawn_rush ? 4200 : 3600) - 90 * steps + p2_kite_and_opposite_flank_bonus(map, s, topo);
        }
    }
    else if (s->key_owner < 0) {
        steps = p2_pickup_steps(map, s, me->pos);
        if (bait_mode) {
            int d_key = p2_steps(map, me->pos, s->key, 0);
            value += 1950 - 30 * abs(d_key - 2);
            if (steps == 0) value -= 240;
        }
        else if (respawn_rush || (scavenge_mode && scavenge_rush)) {
            value -= 90 * steps;
            if (me->hp > 0 && steps <= 1) value += 920;
        }
        else if (scavenge_mode) {
            int d_ex = p2_steps(map, me->pos, s->exit, 1);
            value -= 28 * abs(d_ex - 1);
            if (steps == 0 && p2_near_threats(s, s->key) > 0) value -= 320;
        }
        else {
            int best_trip = 100000, d;
            value -= 65 * steps;
            for (i = 0; i < PLAYER_COUNT; ++i) {
                int eta;
                if (i == s->self || s->players[i].hp <= 0 || s->players[i].rank != 0) continue;
                eta = p2_pickup_steps(map, s, s->players[i].pos); if (eta < rival) rival = eta;
            }
            if (me->hp > 0 && steps < rival && steps <= 1) value += 700;
            for (d = 0; d < 4; ++d) {
                Position p = { s->key.x + p2_dx[d], s->key.y + p2_dy[d] }; int trip;
                if (!p2_inside(s, p) || s->terrain[p.y][p.x] == '#' || s->terrain[p.y][p.x] == 'E') continue;
                trip = 3 * p2_steps(map, me->pos, p, 0) + p2_steps(map, p, s->exit, 1); if (trip < best_trip) best_trip = trip;
            }
            value -= 8 * best_trip;
        }
    }
    else {
        Position carrier = s->players[s->key_owner].pos;
        int d_carrier_exit = p2_steps(map, carrier, s->exit, 1);
        int d_me_exit = p2_steps(map, me->pos, s->exit, 1);
        int d_me_carrier = p2_steps(map, me->pos, carrier, 0);
        if (respawn_rush) {
            value -= 850 + 55 * d_me_carrier;
            value += 40 * d_carrier_exit - 340 * s->players[s->key_owner].hp;
        }
        else if (topo->is_wide_open) {
            /* 뻥 뚫린 개활지 맵에서는 출구 매복보다 열쇠 보유자 직접 추격 비중 강화 */
            value -= 1150 + 38 * d_me_carrier;
            value += 36 * d_carrier_exit - 210 * s->players[s->key_owner].hp;
        }
        else {
            value -= 1150 + 26 * (d_me_carrier < d_me_exit ? d_me_carrier : d_me_exit);
            value += 36 * d_carrier_exit - (bait_mode ? 260 : 180) * s->players[s->key_owner].hp;
            if (d_carrier_exit <= 5 && d_me_exit <= 2) value += 340.0;
            if (scavenge_mode && !bait_mode) {
                int d_spot = p2_steps(map, me->pos, scavenge_spot, 0);
                value -= scavenge_rush ? (25 * d_spot) : (20 * abs(d_spot - 2));
            }
        }
    }
    if (blockers && me->hp > 0) {
        int closest = 1000;
        for (i = 0; i < PLAYER_COUNT; ++i) if ((blockers & (1u << i)) && s->players[i].hp > 0 && s->players[i].rank == 0) {
            steps = p2_steps(map, me->pos, s->players[i].pos, s->key_owner == s->self); if (steps < closest) closest = steps;
        }
        if (closest < 1000) value -= 35 * closest;
        if (cleared && p2_reachable_goal(s, me->pos, -1, NULL)) value += 1000;
    }
    return value - node->cost;
}

static void p2_root_uncertainty(P3Map* map, const Snapshot* root, const double weights[P2_MODELS],
    int max_actions, double risk[COMMAND_COUNT], double whiff_risk[COMMAND_COUNT], int fatal[COMMAND_COUNT])
{
    int action, model, j, k;
    Command forecasts[P2_MODELS][PLAYER_COUNT];
    for (model = 0; model < P2_MODELS; ++model) p2_hypothesis(map, root, model, forecasts[model]);
    for (action = 0; action < max_actions; ++action) {
        double damage_sum = 0, fatal_sum = 0, cancel_sum = 0, whiff_sum = 0, total = 0;
        int is_attack = (action >= 4 && action < 8);
        fatal[action] = 0;
        whiff_risk[action] = 0;
        for (model = 0; model < P2_MODELS; ++model) {
            Command commands[PLAYER_COUNT], replies[2][3]; int enemies[2], counts[2] = { 1, 1 }, found = 0;
            Position destination = root->players[root->self].pos;
            memcpy(commands, forecasts[model], sizeof(commands)); commands[root->self] = (Command)action;
            if (action < 4) { destination.x += p2_dx[action]; destination.y += p2_dy[action]; }
            for (j = 0; j < PLAYER_COUNT; ++j) {
                int d, n = 1, closer = 0, other, distance; Position p;
                if (j == root->self || root->players[j].hp <= 0 || root->players[j].rank != 0 || found >= 2) continue;
                p = root->players[j].pos;
                if (abs(p.x - destination.x) + abs(p.y - destination.y) > 3 &&
                    !(action >= 8 && action < 12 && abs(p.x - root->key.x) + abs(p.y - root->key.y) == 1)) continue;
                distance = abs(p.x - destination.x) + abs(p.y - destination.y);
                for (other = 0; other < PLAYER_COUNT; ++other) {
                    int qdistance;
                    if (other == root->self || other == j || root->players[other].hp <= 0 || root->players[other].rank != 0) continue;
                    qdistance = abs(root->players[other].pos.x - destination.x) + abs(root->players[other].pos.y - destination.y);
                    if (qdistance < distance || (qdistance == distance && other < j)) ++closer;
                }
                if (closer >= 2) continue;
                enemies[found] = j; replies[found][0] = commands[j];
                if (root->players[j].attack_charge > 0 && root->key_owner != j) {
                    for (d = 0; d < 4 && n < 3; ++d) {
                        int ax = destination.x - p.x, ay = destination.y - p.y;
                        int hit = d < 2 ? (ay == p2_dy[d] && abs(ax) <= 1) : (ax == p2_dx[d] && abs(ay) <= 1);
                        if (hit && (Command)(4 + d) != commands[j]) { replies[found][n++] = (Command)(4 + d); break; }
                    }
                }
                for (d = 0; d < 4 && n < 3; ++d) {
                    Position q = { p.x + p2_dx[d], p.y + p2_dy[d] }; Command alternative = (Command)d;
                    int useful = action < 4 && p2_same(q, destination);
                    if (action >= 8 && action < 12 && root->key_owner < 0 && p2_same(q, root->key)) { alternative = (Command)(8 + d); useful = 1; }
                    if (useful && p2_inside(root, q) && root->terrain[q.y][q.x] != '#' &&
                        !(alternative < 4 && p2_same(q, root->exit) && root->key_owner != j) && alternative != commands[j]) {
                        replies[found][n++] = alternative; break;
                    }
                }
                counts[found] = n; ++found;
            }
            for (j = 0; j < counts[0]; ++j) for (k = 0; k < counts[1]; ++k) {
                Snapshot after = *root; int cancelled, winner; double weight = weights[model] * (j == 0 ? 0.7 : 0.15) * (k == 0 ? 0.7 : 0.15);
                Command saved0 = COMMAND_UP, saved1 = COMMAND_UP;
                if (found > 0) { saved0 = commands[enemies[0]]; commands[enemies[0]] = replies[0][j]; }
                if (found > 1) { saved1 = commands[enemies[1]]; commands[enemies[1]] = replies[1][k]; }
                winner = p2_simulate(&after, commands, &cancelled); (void)winner;
                total += weight;
                if (after.players[root->self].hp < root->players[root->self].hp) damage_sum += weight;
                if (root->players[root->self].hp > 0 && after.players[root->self].hp <= 0) { fatal_sum += weight; fatal[action] = 1; }
                if (cancelled) cancel_sum += weight;
                if (is_attack && root->key_owner != root->self && root->players[root->self].attack_charge > 0) {
                    int hit_any = 0, e;
                    for (e = 0; e < PLAYER_COUNT; ++e) {
                        if (e == root->self || root->players[e].hp <= 0 || root->players[e].rank != 0) continue;
                        if (p2_fan_covers(root->players[root->self].pos, (Command)action, after.players[e].pos)) {
                            if (root->key_owner < 0 || root->key_owner == e) {
                                hit_any = 1; break;
                            }
                        }
                    }
                    if (!hit_any) whiff_sum += weight;
                }
                if (found > 0) commands[enemies[0]] = saved0;
                if (found > 1) commands[enemies[1]] = saved1;
            }
        }
        risk[action] = total ? (300 * damage_sum + 2100 * fatal_sum + 180 * cancel_sum) / total : 0;
        if (is_attack && root->key_owner != root->self && root->players[root->self].attack_charge > 0) {
            double whiff_prob = total ? whiff_sum / total : 1.0;
            int ac = root->players[root->self].attack_charge;
            double whiff_weight = (ac == 1) ? 105.0 : (ac == 2 ? 50.0 : 22.0);
            whiff_risk[action] = whiff_weight * whiff_prob;
        }
    }
}

Command player3_choose_command(const char* state_path)
{
    Snapshot root; P3Map map; P3Node* beams, * next, * swap;
    FILE* file = fopen(state_path, "r");
    clock_t started = clock();
    int ok, model, depth, i, j, action, n, at, cancelled, counts[P2_MODELS];
    double risk[COMMAND_COUNT] = { 0 }, whiff_risk[COMMAND_COUNT] = { 0 }, values[P2_MODELS][COMMAND_COUNT], weights[P2_MODELS];
    double plan_bonus[COMMAND_COUNT] = { 0 };
    int fatal[COMMAND_COUNT] = { 0 };
    unsigned int blockers;
    Command result = COMMAND_UP;
    int forced = -1;

    if (!file) return result;
    ok = snapshot_read(file, &root);
    fclose(file);
    if (!ok || root.turn < 0 || !p2_inside(&root, root.key) || !p2_inside(&root, root.key_start) || !p2_inside(&root, root.exit)) return result;

    if (root.key_owner == root.self) {
        for (i = 0; i < 4; ++i) {
            Position p = { root.players[root.self].pos.x + p2_dx[i], root.players[root.self].pos.y + p2_dy[i] };
            if (p2_same(p, root.exit)) {
                int exit_threats = 0;
                int colliding_foes = 0;
                for (j = 0; j < PLAYER_COUNT; ++j) {
                    if (j == root.self || root.players[j].hp <= 0 || root.players[j].rank != 0) continue;
                    if (root.players[j].attack_charge > 0 &&
                        abs(root.players[j].pos.x - root.exit.x) <= 1 &&
                        abs(root.players[j].pos.y - root.exit.y) <= 1) {
                        ++exit_threats;
                    }
                    if (abs(root.players[j].pos.x - root.exit.x) + abs(root.players[j].pos.y - root.exit.y) == 1) {
                        ++colliding_foes;
                    }
                }
                if ((root.players[root.self].hp >= 2 && (exit_threats + colliding_foes <= 1 || exit_threats <= 1)) ||
                    (root.players[root.self].hp == 1 && exit_threats == 0)) {
                    return (Command)i;
                }
            }
        }
    }

    result = p2_model(&root);
    memset(&map, 0, sizeof(map));
    map.terrain = &root;
    map.cells = root.size * root.size;
    map.distance = (int*)malloc((size_t)2 * map.cells * map.cells * sizeof(int));
    beams = (P3Node*)calloc(P2_MODELS * P2_WIDTH, sizeof(*beams));
    next = (P3Node*)calloc(P2_MODELS * P2_WIDTH, sizeof(*next));
    if (!map.distance || !beams || !next) {
        free(map.distance); free(beams); free(next);
        return result;
    }

    P3Topology topo = p2_analyze_topology(&root);
    blockers = p2_blockers(&root);
    p2_model_weights(&map, &root, &topo, blockers, weights);

    int bait_drop_dir = -1;
    Position bait_far_goal = root.players[root.self].pos;
    int bait_mode = p2_evaluate_bait_drop_plan(&map, &root, &topo, &bait_drop_dir, &bait_far_goal);

    Position respawn_rush_target = root.key;
    int respawn_rush = bait_mode ? 0 : p2_detect_respawn_rush(&map, &root, &topo, &respawn_rush_target);

    int root_action_limit = (root.key_owner == root.self && bait_mode) ? 16 : 12;
    Position evade_goal = root.exit;
    int evade_mode = bait_mode ? 0 : p2_evaluate_key_hold_evasion(&map, &root, &topo, &evade_goal);

    Position guard_post = root.exit;
    int guard_dir = -1;
    int has_guard_post = 0;

    Position scavenge_spot = root.key;
    int scavenge_rush = 0;
    int scavenge_mode = bait_mode ? 0 : p2_detect_scavenge_spot(&map, &root, &topo, &scavenge_spot, &scavenge_rush);

    if (root.key_owner != root.self) {
        Position me = root.players[root.self].pos;
        int my_key_dist = (root.key_owner < 0) ? p2_pickup_steps(&map, &root, me) : 1000;
        int min_rival_dist = 1000;
        for (i = 0; i < PLAYER_COUNT; ++i) {
            int d_rival;
            if (i == root.self || root.players[i].hp <= 0 || root.players[i].rank != 0) continue;
            d_rival = p2_pickup_steps(&map, &root, root.players[i].pos);
            if (d_rival < min_rival_dist) min_rival_dist = d_rival;
        }

        if (!bait_mode && root.key_owner < 0 && my_key_dist == 0) {
            int key_threats = p2_near_threats(&root, me);
            if (root.players[root.self].hp >= 2 || key_threats == 0) {
                for (i = 0; i < 4; ++i) {
                    Position adj = { me.x + p2_dx[i], me.y + p2_dy[i] };
                    if (p2_same(adj, root.key)) { forced = 8 + i; break; }
                }
            }
        }

        int clear_lead = (!bait_mode && root.key_owner < 0 && my_key_dist <= 3 && my_key_dist + 1 < min_rival_dist);
        if (forced < 0 && !clear_lead && !respawn_rush) {
            has_guard_post = p2_find_exit_guard_post(&map, &root, &topo, &guard_post, &guard_dir);
        }
    }

    p2_root_uncertainty(&map, &root, weights, root_action_limit, risk, whiff_risk, fatal);

    /* [신규] 일자 통로(외길)에서 정면으로 길을 막는 적 즉각 선제 타격 */
    if (forced < 0 && blockers && root.key_owner != root.self && root.players[root.self].attack_charge > 0) {
        Position me = root.players[root.self].pos;
        for (action = 4; action < 8; ++action) {
            for (j = 0; j < PLAYER_COUNT; ++j) {
                if (j == root.self || root.players[j].hp <= 0 || root.players[j].rank != 0) continue;
                if ((blockers & (1u << j)) && p2_fan_covers(me, (Command)action, root.players[j].pos)) {
                    plan_bonus[action] += topo.is_corridor_heavy ? 195.0 : 120.0;
                }
            }
        }
    }

    if (forced < 0 && respawn_rush && root.key_owner != root.self) {
        Position me = root.players[root.self].pos;
        int before_r = p2_steps(&map, me, respawn_rush_target, 0);
        for (action = 0; action < 4; ++action) {
            Position p = { me.x + p2_dx[action], me.y + p2_dy[action] };
            if (p2_inside(&root, p) && root.terrain[p.y][p.x] != '#' && root.terrain[p.y][p.x] != 'E') {
                int after_r = p2_steps(&map, p, respawn_rush_target, 0);
                if (before_r > 0) plan_bonus[action] += 135.0 * (before_r - after_r);
            }
        }
        if (root.key_owner >= 0 && root.players[root.self].attack_charge > 0) {
            for (action = 4; action < 8; ++action) {
                if (p2_fan_covers(me, (Command)action, root.players[root.key_owner].pos)) {
                    plan_bonus[action] += 240.0;
                }
            }
        }
    }

    if (forced < 0 && bait_mode) {
        Position me = root.players[root.self].pos;
        if (root.key_owner == root.self) {
            int d_far_now = p2_steps(&map, me, bait_far_goal, 1);
            int min_en_now = 1000;
            for (j = 0; j < PLAYER_COUNT; ++j) {
                int de;
                if (j == root.self || root.players[j].hp <= 0 || root.players[j].rank != 0) continue;
                de = p2_steps(&map, me, root.players[j].pos, 1);
                if (de < min_en_now) min_en_now = de;
            }
            if (bait_drop_dir >= 0 && (d_far_now <= 2 || min_en_now <= 2)) {
                plan_bonus[12 + bait_drop_dir] += 420.0;
            }
            else {
                for (action = 0; action < 4; ++action) {
                    Position p = { me.x + p2_dx[action], me.y + p2_dy[action] };
                    if (p2_inside(&root, p) && root.terrain[p.y][p.x] != '#' && !p2_occupied(&root, p)) {
                        int d_far_next = p2_steps(&map, p, bait_far_goal, 1);
                        if (d_far_now > 0) plan_bonus[action] += 130.0 * (d_far_now - d_far_next);
                    }
                }
                if (bait_drop_dir >= 0) plan_bonus[12 + bait_drop_dir] += 180.0;
            }
        }
        else {
            for (action = 8; action < 12; ++action) {
                plan_bonus[action] -= 600.0;
            }
            if (root.players[root.self].attack_charge > 0) {
                for (action = 4; action < 8; ++action) {
                    for (j = 0; j < PLAYER_COUNT; ++j) {
                        int d_j_key;
                        if (j == root.self || root.players[j].hp <= 0 || root.players[j].rank != 0) continue;
                        d_j_key = abs(root.players[j].pos.x - root.key.x) + abs(root.players[j].pos.y - root.key.y);
                        if (p2_fan_covers(me, (Command)action, root.players[j].pos) &&
                            (root.key_owner == j || (root.key_owner < 0 && d_j_key <= 2))) {
                            plan_bonus[action] += 210.0;
                        }
                    }
                }
            }
        }
    }

    if (forced < 0 && root.key_owner >= 0 && root.key_owner != root.self && root.players[root.self].attack_charge > 0) {
        Position me = root.players[root.self].pos;
        Position carrier = root.players[root.key_owner].pos;
        for (action = 4; action < 8; ++action) {
            int hits_carrier = p2_fan_covers(me, (Command)action, carrier);
            int hits_bystander = 0;
            for (j = 0; j < PLAYER_COUNT; ++j) {
                if (j == root.self || j == root.key_owner || root.players[j].hp <= 0 || root.players[j].rank != 0) continue;
                if (p2_fan_covers(me, (Command)action, root.players[j].pos)) { hits_bystander = 1; break; }
            }
            if (hits_carrier) {
                plan_bonus[action] += 185.0;
            }
            else if (hits_bystander && !(blockers & (1u << j))) {
                plan_bonus[action] -= 220.0;
            }
        }
    }

    if (forced < 0 && root.key_owner == root.self && evade_mode) {
        Position me = root.players[root.self].pos;
        int before_esc = p2_steps(&map, me, evade_goal, 1);
        for (action = 0; action < 4; ++action) {
            Position p = { me.x + p2_dx[action], me.y + p2_dy[action] };
            if (p2_inside(&root, p) && root.terrain[p.y][p.x] != '#' && !p2_occupied(&root, p)) {
                int after_esc = p2_steps(&map, p, evade_goal, 1);
                if (before_esc > 0) plan_bonus[action] += 80.0 * (before_esc - after_esc);
            }
        }
    }

    if (forced < 0 && root.key_owner >= 0 && root.key_owner != root.self &&
        root.players[root.self].hp >= 2 && root.players[root.key_owner].hp == 1) {
        Position me = root.players[root.self].pos;
        Position carrier = root.players[root.key_owner].pos;
        int d_me_exit = abs(me.x - root.exit.x) + abs(me.y - root.exit.y);
        int d_ca_exit = abs(carrier.x - root.exit.x) + abs(carrier.y - root.exit.y);
        if (d_me_exit == 1 && d_ca_exit == 1) {
            for (action = 0; action < 4; ++action) {
                Position p = { me.x + p2_dx[action], me.y + p2_dy[action] };
                if (p2_same(p, root.exit)) {
                    plan_bonus[action] += 160;
                    break;
                }
            }
        }
    }

    if (forced < 0 && scavenge_mode && !respawn_rush && root.key_owner != root.self) {
        Position me = root.players[root.self].pos;
        int before_s = p2_steps(&map, me, scavenge_spot, 0);
        for (action = 0; action < 4; ++action) {
            Position p = { me.x + p2_dx[action], me.y + p2_dy[action] };
            if (p2_inside(&root, p) && root.terrain[p.y][p.x] != '#' && root.terrain[p.y][p.x] != 'E') {
                int after_s = p2_steps(&map, p, scavenge_spot, 0);
                if (scavenge_rush) {
                    if (before_s > 0) plan_bonus[action] += 90 * (before_s - after_s);
                }
                else {
                    int diff_before = abs(before_s - 2);
                    int diff_after = abs(after_s - 2);
                    if (diff_after < diff_before) plan_bonus[action] += 55 * (diff_before - diff_after);
                }
            }
        }
        if (scavenge_rush && root.players[root.self].attack_charge > 0) {
            for (action = 4; action < 8; ++action) {
                for (j = 0; j < PLAYER_COUNT; ++j) {
                    if (j == root.self || root.players[j].hp <= 0 || root.players[j].rank != 0) continue;
                    if (p2_fan_covers(me, (Command)action, root.players[j].pos) &&
                        (root.key_owner == j || (root.key_owner < 0 && root.players[j].hp == 1))) {
                        plan_bonus[action] += 80;
                    }
                }
            }
        }
    }

    if (has_guard_post && forced < 0 && !respawn_rush && (!scavenge_rush || root.key_owner >= 0) && !(bait_mode && root.key_owner == root.self)) {
        Position me = root.players[root.self].pos;
        int before_g = p2_steps(&map, me, guard_post, 0);
        int my_charge = root.players[root.self].attack_charge;
        int carrier_close = (root.key_owner >= 0 && p2_steps(&map, root.players[root.key_owner].pos, root.exit, 1) <= 6);
        if (!scavenge_mode || root.key_owner >= 0 || p2_steps(&map, root.key, root.exit, 1) <= 7) {
            for (action = 0; action < 4; ++action) {
                Position p = { me.x + p2_dx[action], me.y + p2_dy[action] };
                if (p2_inside(&root, p) && root.terrain[p.y][p.x] != '#' && root.terrain[p.y][p.x] != 'E') {
                    int after_g = p2_steps(&map, p, guard_post, 0);
                    if (before_g > 0) plan_bonus[action] += (carrier_close ? 110 : 75) * (before_g - after_g);
                    else if (my_charge <= 1 && p2_steps(&map, p, root.exit, 1) <= 2 && !p2_occupied(&root, p))
                        plan_bonus[action] += 36;
                }
            }
            if (p2_same(me, guard_post) && guard_dir >= 0 && my_charge > 0) {
                int fan_carrier = 0;
                if (root.key_owner >= 0 && p2_fan_covers(me, (Command)(4 + guard_dir), root.players[root.key_owner].pos)) {
                    fan_carrier = 1;
                }
                if (fan_carrier || (my_charge >= 2 && root.key_owner >= 0 &&
                    p2_steps(&map, root.players[root.key_owner].pos, root.exit, 1) <= 3)) {
                    plan_bonus[4 + guard_dir] += 65;
                }
            }
        }
    }

    for (model = 0; model < P2_MODELS; ++model) {
        counts[model] = 1;
        beams[model * P2_WIDTH].state = root;
        beams[model * P2_WIDTH].winner = -1;
        beams[model * P2_WIDTH].last = beams[model * P2_WIDTH].previous = root.players[root.self].pos;
        beams[model * P2_WIDTH].travel_history = 1;
    }

    for (depth = 0; depth < P2_DEPTH && forced < 0; ++depth) {
        int complete = 1, next_counts[P2_MODELS];
        for (model = 0; model < P2_MODELS && complete; ++model) {
            int offset = model * P2_WIDTH; n = 0;
            for (action = 0; action < COMMAND_COUNT; ++action) values[model][action] = -1e30;
            for (i = 0; i < counts[model]; ++i) {
                P3Node* parent = &beams[offset + i];
                Snapshot start = parent->state;
                Command commands[PLAYER_COUNT];
                int action_limit;
                if (depth && (double)(clock() - started) / CLOCKS_PER_SEC > 0.85) { complete = 0; break; }
                if (depth && parent->winner < 0) p2_next_turn(&start);
                p2_hypothesis(&map, &start, model, commands);
                action_limit = (parent->winner >= 0) ? 1 : ((start.key_owner == start.self && bait_mode) ? 16 : 12);
                for (action = 0; action < action_limit; ++action) {
                    P3Node candidate = *parent;
                    int moved = 0, hits = 0, decisive_hit = 0;
                    if (action >= 4 && action < 8 &&
                        (start.key_owner == start.self || start.players[start.self].attack_charge <= 0)) continue;
                    if (bait_mode && action >= 8 && action < 12) continue;
                    if (action >= 12 && (start.key_owner != start.self || !bait_mode)) continue;
                    candidate.state = start;
                    commands[start.self] = (Command)action;
                    if (parent->winner < 0) {
                        candidate.winner = p2_simulate(&candidate.state, commands, &cancelled);
                        if (start.players[start.self].hp > 0 && cancelled) continue;
                        candidate.cost += 7;
                        for (j = 0; j < PLAYER_COUNT; ++j) {
                            if (j != start.self && candidate.state.players[j].hp < start.players[j].hp) {
                                hits = 1;
                                if (candidate.state.players[j].hp <= 0 || start.key_owner == j || (blockers & (1u << j)))
                                    decisive_hit = 1;
                            }
                        }
                        if (action >= 4 && action < 8) {
                            int ac = start.players[start.self].attack_charge;
                            if (!hits) candidate.cost += (ac <= 1 ? 55 : (ac == 2 ? 35 : 22));
                            else if (start.key_owner >= 0 && !decisive_hit) candidate.cost += 65;
                            else if (ac <= 1 && !decisive_hit) candidate.cost += 14;
                        }
                        moved = !p2_same(candidate.state.players[start.self].pos, start.players[start.self].pos);
                        if (moved && parent->travel_history >= 2 &&
                            p2_same(candidate.state.players[start.self].pos, parent->previous) &&
                            candidate.state.key_owner == start.key_owner && !hits) candidate.cost += 80;
                        if (candidate.state.players[start.self].hp > 0) {
                            candidate.previous = parent->last;
                            candidate.last = candidate.state.players[start.self].pos;
                            candidate.travel_history = parent->travel_history + 1;
                        }
                        else candidate.travel_history = 0;
                        if (candidate.state.key_owner == start.self && !bait_mode)
                            candidate.cost += 2 * p2_steps(&map, candidate.state.players[start.self].pos, start.exit, 1);
                        else if (candidate.state.key_owner < 0 && !bait_mode)
                            candidate.cost += 2 * p2_pickup_steps(&map, &candidate.state, candidate.state.players[start.self].pos);
                    }
                    if (!depth) candidate.first = action;
                    candidate.score = p2_evaluate(&map, &candidate, &root, &topo, blockers, scavenge_mode, scavenge_rush, scavenge_spot,
                        evade_mode, evade_goal, bait_mode, bait_far_goal, respawn_rush, respawn_rush_target);
                    {
                        int same_first = 0, worst = -1;
                        for (j = 0; j < n; ++j) if (next[offset + j].first == candidate.first) { ++same_first; worst = j; }
                        if (same_first >= 3) {
                            if (next[offset + worst].score >= candidate.score) continue;
                            for (j = worst; j + 1 < n; ++j) next[offset + j] = next[offset + j + 1]; --n;
                        }
                    }
                    for (j = 0; j < n; ++j) if (next[offset + j].first == candidate.first && next[offset + j].winner == candidate.winner &&
                        !memcmp(&next[offset + j].state, &candidate.state, sizeof(Snapshot))) break;
                    if (j < n) {
                        if (next[offset + j].score >= candidate.score) continue;
                        for (at = j; at + 1 < n; ++at) next[offset + at] = next[offset + at + 1]; --n;
                    }
                    at = n; while (at > 0 && candidate.score > next[offset + at - 1].score) --at;
                    if (at >= P2_WIDTH) continue;
                    if (n < P2_WIDTH) ++n;
                    for (j = n - 1; j > at; --j) next[offset + j] = next[offset + j - 1];
                    next[offset + at] = candidate;
                }
            }
            next_counts[model] = n;
            for (i = 0; i < n; ++i) if (next[offset + i].score > values[model][next[offset + i].first]) values[model][next[offset + i].first] = next[offset + i].score;
        }
        if (!complete) break;
        {
            double best = -1e30;
            for (action = 0; action < root_action_limit; ++action) {
                double mean = 0, worst = 1e30, total = 0, value, ordered[P2_MODELS], mass[P2_MODELS], cumulative = 0;
                double risk_scale;
                int viable = 0;
                for (model = 0; model < P2_MODELS; ++model) {
                    double v = values[model][action]; int index = model;
                    if (v < -1e20) v = -10000; else ++viable;
                    mean += weights[model] * v; total += weights[model];
                    while (index > 0 && v < ordered[index - 1]) { ordered[index] = ordered[index - 1]; mass[index] = mass[index - 1]; --index; }
                    ordered[index] = v; mass[index] = weights[model];
                }
                if (!viable) continue;
                for (model = 0; model < P2_MODELS; ++model) { cumulative += mass[model]; worst = ordered[model]; if (cumulative >= total * 0.2) break; }
                if (fatal[action] && worst > -7000) worst = -7000;
                if (bait_mode) risk_scale = 0.55;
                else if (respawn_rush) risk_scale = 0.62;
                else if (root.key_owner == root.self) risk_scale = 1.45;
                else if (root.key_owner >= 0 && p2_steps(&map, root.players[root.key_owner].pos, root.exit, 1) <= 5) risk_scale = 0.72;
                else risk_scale = (root.players[root.self].hp == 1 ? 1.35 : 1.05);

                value = 0.65 * (mean / total) + 0.35 * worst - risk[action] * risk_scale - whiff_risk[action] + plan_bonus[action];
                if (value > best) { best = value; result = (Command)action; }
            }
        }
        swap = beams; beams = next; next = swap;
        for (model = 0; model < P2_MODELS; ++model) counts[model] = next_counts[model];
    }

    if (forced >= 0) result = (Command)forced;
    if (root.key_owner == root.self && result >= 4 && result < 8) {
        Position target_pos = bait_mode ? bait_far_goal : (evade_mode ? evade_goal : root.exit);
        int astar = p2_astar_route(&root, root.players[root.self].pos, target_pos, 1, !evade_mode && !bait_mode);
        if (astar >= 0) result = (Command)astar;
    }
    if (result >= 4 && result < 8 &&
        (root.key_owner == root.self || root.players[root.self].attack_charge <= 0)) {
        Position me = root.players[root.self].pos;
        Position fallback_goal = (root.key_owner == root.self) ? (bait_mode ? bait_far_goal : (evade_mode ? evade_goal : root.exit)) :
            (bait_mode ? root.key :
                (respawn_rush ? respawn_rush_target :
                    (scavenge_mode ? scavenge_spot :
                        (root.key_owner >= 0 ? root.players[root.key_owner].pos : root.key))));
        int d, best_score = 100000;
        if (!bait_mode && root.key_owner < 0) {
            for (d = 0; d < 4; ++d) {
                Position adj = { me.x + p2_dx[d], me.y + p2_dy[d] };
                if (p2_same(adj, root.key)) { result = (Command)(8 + d); best_score = -1; break; }
            }
        }
        if (best_score >= 0) {
            int astar = p2_astar_route(&root, me, fallback_goal, root.key_owner == root.self, respawn_rush);
            if (astar >= 0) result = (Command)astar;
            else {
                for (d = 0; d < 4; ++d) {
                    Position n = { me.x + p2_dx[d], me.y + p2_dy[d] }; int sc;
                    if (!p2_inside(&root, n) || root.terrain[n.y][n.x] == '#' || p2_occupied(&root, n)) continue;
                    if (root.key_owner != root.self && root.terrain[n.y][n.x] == 'E') continue;
                    sc = p2_steps(&map, n, fallback_goal, root.key_owner == root.self) + 4 * p2_near_threats(&root, n);
                    if (sc < best_score) { best_score = sc; result = (Command)d; }
                }
            }
        }
    }
    free(map.distance); free(beams); free(next);
    return result;
}

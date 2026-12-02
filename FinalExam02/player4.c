/* 제출본 player4.c — 팀 "밥풀릭스" (출구 고정 어부지리 매복 + 다중 골목 우회 + 전략적 열쇠 투하 & 근접 정밀 타격 미니맥스) */
#include "player_api.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#endif

char player4_name[PLAYER_NAME_BYTES] = u8"밥풀릭스";

/* =============================== 1. 상수 =============================== */

enum Direction { DIR_UP, DIR_DOWN, DIR_LEFT, DIR_RIGHT, DIR_COUNT };
enum ActionKind { KIND_MOVE, KIND_ATTACK, KIND_PICK, KIND_DROP };
#define ACTION_COUNT 12

static const int DX[DIR_COUNT] = { 0, 0, -1, 1 };
static const int DY[DIR_COUNT] = { -1, 1, 0, 0 };

#define UNREACHABLE 1000000
#define SEARCH_MAX_SCORE (UNREACHABLE * 10)
#define SEARCH_MIN_SCORE (-UNREACHABLE * 10)
#define NO_SCORE (-1000000000)
#define REPLY_IDLE (-2)

/* --- 연산 시간 및 깊이 --- */
#define SEARCH_TIME_MS 180
#ifndef MAX_SEARCH_DEPTH
#define MAX_SEARCH_DEPTH 6
#endif
#define DEPTH_TIME_GROWTH 3
#define TIME_CHECK_MASK 255

/* --- 공격 충전 규칙 --- */
#define CHARGE_MAX MAX_ATTACK_CHARGE
#define ATTACK_COST 1
#define CHARGE_GAIN 1
static const int CHARGE_VALUE[CHARGE_MAX + 1] = { 0, 95, 155, 185 };

/* --- 위험 및 어부지리 가중치 --- */
#define RISK_PENALTY_HP1 820
#define RISK_PENALTY_HP2 500
#define RISK_PENALTY_STEP 60
#define CARRY_RISK_FACTOR 2
#define CROWD_PENALTY_HP1 280
#define CROWD_PENALTY_HP2 200

/* --- 출구 권역 사수(어부지리 앵커) 설정 --- */
#define EXIT_ANCHOR_RADIUS 4     /* 출구로부터 유지할 최대 반경 */
#define EXIT_DRIFT_PENALTY 140   /* 반경 밖으로 벗어나려 할 때 칸당 이동 감점 */
#define KEY_OPPORTUNITY_DIST 3   /* 열쇠가 출구 반경 이 거리 이내로 오면 직접 회수 시도 */

/* --- A* 및 우회 다익스트라 칸 비용 --- */
#define ASTAR_DANGER_NOW 3
#define ASTAR_DANGER_AHEAD 3
#define ASTAR_LOOKAHEAD 4
#define BYPASS_ENEMY_OCC 35
#define BYPASS_DANGER_COST 14
#define BYPASS_CORRIDOR_BLK 18

/* --- 생존 보장 경로 --- */
#define SAFE_PATH_HORIZON 3
#define SAFE_PATH_MAX_TURNS 42

/* --- 열쇠 거리 및 어부지리 전환 / 근접 정밀 공격 --- */
#define MOVE_STEP_SCORE 45
#define PICK_SCORE 2200
#define PICK_CONTESTED_SCORE 900
#define HIT_VALUE_HP2 110
#define HIT_VALUE_HP1 380
#define KEY_OWNER_HIT_MULT 5
#define ATTACK_CONSIDER_RANGE 2
#define MIN_ATTACK_RAW_SCORE 45
#define OWNER_EXIT_WEIGHT 4
#define DUEL_EXIT_RANGE 4

/* --- 미니맥스 --- */
#define MM_MIN_DEPTH 4
#define MM_REPLY_ENEMIES 2
#define MM_REPLY_RANGE 4
#define MM_ATTACK_NEARBY 2
#define MM_SLACK 560
#define MM_NODE_CAP 240000

/* --- 평가 함수 --- */
#define EVAL_WIN 1000000
#define EVAL_WIN_PER_TURN_LEFT 1000
#define EVAL_OTHER_ESCAPED 200000
#define EVAL_DEATH 7500
#define EVAL_HP_LOSS 1050
#define EVAL_CARRY_BONUS 3000
#define EXIT_DIST_WEIGHT 55
#define GOAL_DIST_WEIGHT 45
#define EVAL_FAR_DIST 60
#define EVAL_HIT_OWNER 1750
#define EVAL_OWNER_DROPPED 2800
#define EVAL_HIT_OTHER 130
#define EVAL_ADJ_HP1 560
#define EVAL_ADJ_HP2 230

/* --- 고착 해결사 및 진동 방지 --- */
#define STALL_BREAK_COUNT 240
#define STALL_DIRECT_COUNT 520
#define STALL_COUNT_CAP 1000000
#define STALL_BREAK_SLACK 1600
#define STALL_REVISIT_PENALTY 65
#define NORMAL_REVISIT_PENALTY 14
#define STALL_SCENE_HISTORY 16
#define STALL_POS_HISTORY 12
#define STALL_DIRECT_DIST_MULT 16

#define HL_MIN_CHANCES 8
#define AB_TAG " AB"
#define AB_FIELDS (3 + 3 * PLAYER_COUNT)
#define MEMO_SUFFIX ".p4_babpul_stall.txt"
#define MEMO_TAG "GS4 "
#define MEMO_HEADER_FIELDS 6
#define MEMO_FIELDS (MEMO_HEADER_FIELDS + STALL_SCENE_HISTORY + STALL_POS_HISTORY)
#define POS_PACK 64
#define SCENE_ABSENT 4095
#define SCENE_OWNER_STRIDE 4096
#define FNV_OFFSET 2166136261u
#define FNV_PRIME 16777619u

enum StallLevel { STALL_NONE, STALL_BREAK, STALL_DIRECT };

/* ============================== 2. 자료구조 ============================== */

static int g_charge[PLAYER_COUNT];
static int g_stall_level;
static int g_slack;
static int g_stall_count;
static int g_harmless[PLAYER_COUNT];
static unsigned char g_recent_visits[MAP_MAX][MAP_MAX];

typedef struct {
    int turn, last_owner, ranked, no_progress, scene_next, pos_next;
    unsigned scenes[STALL_SCENE_HISTORY];
    int positions[STALL_POS_HISTORY];
} StallMemo;
static StallMemo g_memo;
static char g_memo_path[1024];

typedef struct {
    int turn, streak, approach;
    int charge[PLAYER_COUNT], chances[PLAYER_COUNT], attacks[PLAYER_COUNT];
} AbMemo;
static AbMemo g_ab;
static int g_ab_loaded;

typedef struct {
    signed char x[PLAYER_COUNT], y[PLAYER_COUNT], hp[PLAYER_COUNT], alive[PLAYER_COUNT], charge[PLAYER_COUNT];
    signed char owner, key_x, key_y;
    signed char escaped;
    signed char lost_key;
} SimState;

typedef struct {
    const Snapshot* s;
    int me, nodes, cap, timed, stop;
    int dist_goal[MAP_MAX][MAP_MAX], dist_exit[MAP_MAX][MAP_MAX];
} SearchCtx;

typedef struct {
    int from_x[PLAYER_COUNT], from_y[PLAYER_COUNT], to_x[PLAYER_COUNT], to_y[PLAYER_COUNT];
    int kind[PLAYER_COUNT], ok[PLAYER_COUNT], hit[PLAYER_COUNT];
} Intents;

typedef struct {
    const Snapshot* s;
    int me, hp, carrier;
    Position pos;
    int danger[MAP_MAX][MAP_MAX];
    int dist_key[MAP_MAX][MAP_MAX];
    int dist_me[MAP_MAX][MAP_MAX];
    int dist_exit[MAP_MAX][MAP_MAX];
    int bypass_exit[MAP_MAX][MAP_MAX];
    int reach[PLAYER_COUNT][MAP_MAX][MAP_MAX];
    int choke[MAP_MAX][MAP_MAX];
    int open_deg[MAP_MAX][MAP_MAX];
    double openness;
    int cost[MAP_MAX][MAP_MAX];
    int alive_enemies;
    int finish;
    int escape_possible;
    int defend_key;
    int vulture_mode;    /* 출구 인근 어부지리 매복 모드 활성화 여부 */
    int tx, ty;
} Turn;

static inline int kind_of(int action) { return action / DIR_COUNT; }
static inline int dir_of(int action) { return action % DIR_COUNT; }
static inline int manhattan(int ax, int ay, int bx, int by) { return abs(ax - bx) + abs(ay - by); }
static inline int chebyshev(int ax, int ay, int bx, int by) { return abs(ax - bx) > abs(ay - by) ? abs(ax - bx) : abs(ay - by); }
static inline int in_map(const Snapshot* s, int x, int y) { return x >= 0 && y >= 0 && x < s->size && y < s->size; }
static inline int not_wall(const Snapshot* s, int x, int y) { return in_map(s, x, y) && s->terrain[y][x] != '#'; }
static inline int walkable(const Snapshot* s, int x, int y, int exit_open)
{
    return not_wall(s, x, y) && (exit_open || s->terrain[y][x] != 'E');
}
static inline int is_floor(const Snapshot* s, int x, int y) { return walkable(s, x, y, 0); }
static inline int is_active(const Snapshot* s, int i) { return s->players[i].hp > 0 && !s->players[i].rank; }

static int other_player_at(const Snapshot* s, int me, int x, int y)
{
    int j;
    for (j = 0; j < PLAYER_COUNT; ++j)
        if (j != me && is_active(s, j) && s->players[j].pos.x == x && s->players[j].pos.y == y) return 1;
    return 0;
}

static inline int in_attack_fan(int ax, int ay, int dir, int tx, int ty)
{
    const int fx = tx - (ax + DX[dir]), fy = ty - (ay + DY[dir]);
    return dir < 2 ? (fy == 0 && abs(fx) <= 1) : (fx == 0 && abs(fy) <= 1);
}

static inline int can_attack(int charge) { return charge >= 1; }
static inline int is_armed(int player) { return can_attack(g_charge[player]) && !g_harmless[player]; }

static inline int charge_after(int charge, int kind, int was_owner)
{
    if (kind == KIND_ATTACK) return !was_owner && can_attack(charge) ? charge - ATTACK_COST : charge;
    if (kind >= 0) { charge += CHARGE_GAIN; if (charge > CHARGE_MAX) charge = CHARGE_MAX; }
    return charge;
}
static int attack_charge_cost(int charge) { return can_attack(charge) ? CHARGE_VALUE[charge] - CHARGE_VALUE[charge - ATTACK_COST] : 0; }
static int move_charge_gain(int charge) { return CHARGE_VALUE[charge_after(charge, KIND_MOVE, 1)] - CHARGE_VALUE[charge]; }

/* =============================== 3. 입출력 및 타이머 =============================== */

#ifdef _WIN32
static LONGLONG g_t0, g_freq;
static void timer_start(void)
{
    LARGE_INTEGER q;
    QueryPerformanceFrequency(&q); g_freq = q.QuadPart;
    QueryPerformanceCounter(&q); g_t0 = q.QuadPart;
}
static double elapsed_ms(void)
{
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (double)(now.QuadPart - g_t0) * 1000.0 / (double)g_freq;
}
#else
static clock_t g_t0;
static void timer_start(void) { g_t0 = clock(); }
static double elapsed_ms(void) { return (double)(clock() - g_t0) * 1000.0 / (double)CLOCKS_PER_SEC; }
#endif

static FILE* safe_fopen(const char* path, const char* mode)
{
    FILE* f = NULL;
#ifdef _WIN32
    if (fopen_s(&f, path, mode) != 0) return NULL;
#else
    f = fopen(path, mode);
#endif
    return f;
}

static int memo_field_is_scene(int i) { return i >= MEMO_HEADER_FIELDS && i < MEMO_HEADER_FIELDS + STALL_SCENE_HISTORY; }

static int ab_parse(const char* cursor, AbMemo* m)
{
    long v[AB_FIELDS];
    char* end;
    int i;
    if (strncmp(cursor, AB_TAG, sizeof(AB_TAG) - 1)) return 0;
    for (cursor += sizeof(AB_TAG) - 1, i = 0; i < AB_FIELDS; ++i, cursor = end) {
        v[i] = strtol(cursor, &end, 10);
        if (end == cursor) return 0;
    }
    m->turn = (int)v[0]; m->streak = (int)v[1]; m->approach = (int)v[2];
    for (i = 0; i < PLAYER_COUNT; ++i) {
        m->charge[i] = (int)v[3 + 3 * i];
        m->chances[i] = (int)v[4 + 3 * i];
        m->attacks[i] = (int)v[5 + 3 * i];
    }
    return 1;
}

static int memo_load(const char* path, StallMemo* m)
{
    FILE* file = safe_fopen(path, "r");
    char line[1024], * cursor, * end;
    long v[MEMO_FIELDS];
    int i, ok;
    if (!file) return 0;
    ok = fgets(line, sizeof(line), file) && !strncmp(line, MEMO_TAG, 4);
    for (cursor = line + 4, i = 0; ok && i < MEMO_FIELDS; ++i, cursor = end) {
        v[i] = memo_field_is_scene(i) ? (long)strtoul(cursor, &end, 10) : strtol(cursor, &end, 10);
        if (end == cursor) ok = 0;
    }
    fclose(file);
    if (!ok) return 0;
    g_ab_loaded = ab_parse(cursor, &g_ab);
    m->turn = (int)v[0]; m->last_owner = (int)v[1]; m->ranked = (int)v[2];
    m->no_progress = (int)v[3]; m->scene_next = (int)v[4]; m->pos_next = (int)v[5];
    for (i = 0; i < STALL_SCENE_HISTORY; ++i) m->scenes[i] = (unsigned)v[MEMO_HEADER_FIELDS + i];
    for (i = 0; i < STALL_POS_HISTORY; ++i) m->positions[i] = (int)v[MEMO_HEADER_FIELDS + STALL_SCENE_HISTORY + i];
    return 1;
}

static void memo_save(const char* path, const StallMemo* m)
{
    FILE* file = safe_fopen(path, "w");
    int i;
    if (!file) return;
    fprintf(file, MEMO_TAG "%d %d %d %d %d %d", m->turn, m->last_owner, m->ranked, m->no_progress, m->scene_next, m->pos_next);
    for (i = 0; i < STALL_SCENE_HISTORY; ++i) fprintf(file, " %u", m->scenes[i]);
    for (i = 0; i < STALL_POS_HISTORY; ++i) fprintf(file, " %d", m->positions[i]);
    fprintf(file, AB_TAG " %d %d %d", g_ab.turn, g_ab.streak, g_ab.approach);
    for (i = 0; i < PLAYER_COUNT; ++i) fprintf(file, " %d %d %d", g_ab.charge[i], g_ab.chances[i], g_ab.attacks[i]);
    fputc('\n', file);
    fclose(file);
}

/* ============================== 4. 맵·경로 및 우회 다익스트라 ============================== */

static void bfs_fill_blocked(const Snapshot* s, int sx, int sy, int exit_open, int bx, int by, int dist[MAP_MAX][MAP_MAX])
{
    int qx[MAP_MAX * MAP_MAX], qy[MAP_MAX * MAP_MAX], head = 0, tail = 0, x, y, d;
    for (y = 0; y < MAP_MAX; ++y) for (x = 0; x < MAP_MAX; ++x) dist[y][x] = UNREACHABLE;
    if (!in_map(s, sx, sy)) return;
    dist[sy][sx] = 0; qx[tail] = sx; qy[tail++] = sy;
    while (head < tail) {
        const int cx = qx[head], cy = qy[head++];
        for (d = 0; d < DIR_COUNT; ++d) {
            const int nx = cx + DX[d], ny = cy + DY[d];
            if ((nx == bx && ny == by) || !walkable(s, nx, ny, exit_open) || dist[ny][nx] != UNREACHABLE) continue;
            dist[ny][nx] = dist[cy][cx] + 1; qx[tail] = nx; qy[tail++] = ny;
        }
    }
}

static void bfs_fill(const Snapshot* s, int sx, int sy, int exit_open, int dist[MAP_MAX][MAP_MAX])
{
    bfs_fill_blocked(s, sx, sy, exit_open, -1, -1, dist);
}

static void analyze_map_topology(Turn* t)
{
    const Snapshot* s = t->s;
    int tmp[MAP_MAX][MAP_MAX], x, y, d;
    int walkable_cnt = 0, open_cnt = 0;
    const int base_ke = t->dist_exit[s->key.y][s->key.x];

    memset(t->choke, 0, sizeof(t->choke));
    memset(t->open_deg, 0, sizeof(t->open_deg));

    for (y = 0; y < s->size; ++y) {
        for (x = 0; x < s->size; ++x) {
            int deg = 0;
            if (s->terrain[y][x] == '#') continue;
            ++walkable_cnt;
            for (d = 0; d < DIR_COUNT; ++d) {
                if (not_wall(s, x + DX[d], y + DY[d])) ++deg;
            }
            t->open_deg[y][x] = deg;
            if (deg >= 3) ++open_cnt;

            if (deg <= 3 && s->terrain[y][x] == ' ' && !(x == s->key.x && y == s->key.y)) {
                bfs_fill_blocked(s, s->key.x, s->key.y, 1, x, y, tmp);
                if (tmp[s->exit.y][s->exit.x] >= UNREACHABLE) {
                    t->choke[y][x] = 15;
                }
                else if (base_ke < UNREACHABLE && tmp[s->exit.y][s->exit.x] > base_ke) {
                    t->choke[y][x] = tmp[s->exit.y][s->exit.x] - base_ke;
                }
            }
        }
    }
    t->openness = walkable_cnt > 0 ? (double)open_cnt / (double)walkable_cnt : 0.5;
}

static void build_bypass_exit_map(Turn* t)
{
    const Snapshot* s = t->s;
    const int n = s->size;
    unsigned char done[MAP_MAX][MAP_MAX];
    int step_cost[MAP_MAX][MAP_MAX];
    int x, y, i, d;

    for (y = 0; y < MAP_MAX; ++y) {
        for (x = 0; x < MAP_MAX; ++x) {
            t->bypass_exit[y][x] = UNREACHABLE;
            done[y][x] = 0;
            step_cost[y][x] = 1;
        }
    }

    for (y = 0; y < n; ++y) {
        for (x = 0; x < n; ++x) {
            int c = 1;
            if (s->terrain[y][x] == '#') continue;
            if (other_player_at(s, t->me, x, y)) {
                c += BYPASS_ENEMY_OCC;
                if (t->open_deg[y][x] <= 2) c += BYPASS_CORRIDOR_BLK;
            }
            if (t->danger[y][x] > 0) {
                c += BYPASS_DANGER_COST * t->danger[y][x];
                if (t->open_deg[y][x] <= 2) c += BYPASS_CORRIDOR_BLK;
            }
            step_cost[y][x] = c;
        }
    }

    t->bypass_exit[s->exit.y][s->exit.x] = 0;
    for (i = 0; i < n * n; ++i) {
        int bx = -1, by = -1, best = UNREACHABLE;
        for (y = 0; y < n; ++y) {
            for (x = 0; x < n; ++x) {
                if (!done[y][x] && t->bypass_exit[y][x] < best) {
                    best = t->bypass_exit[y][x];
                    bx = x;
                    by = y;
                }
            }
        }
        if (bx < 0) break;
        done[by][bx] = 1;

        for (d = 0; d < DIR_COUNT; ++d) {
            const int nx = bx + DX[d], ny = by + DY[d];
            int nc;
            if (!not_wall(s, nx, ny) || done[ny][nx]) continue;
            nc = best + step_cost[ny][nx];
            if (nc < t->bypass_exit[ny][nx]) t->bypass_exit[ny][nx] = nc;
        }
    }
}

static int astar_cost(const Turn* t, int sx, int sy, int first_turn, int gx, int gy, int carrier,
    const int reach[PLAYER_COUNT][MAP_MAX][MAP_MAX])
{
    const Snapshot* s = t->s;
    int g[MAP_MAX][MAP_MAX], step[MAP_MAX][MAP_MAX];
    unsigned char closed[MAP_MAX][MAP_MAX], open[MAP_MAX][MAP_MAX];
    const int n = s->size;
    int x, y, d, e;
    if (sx == gx && sy == gy) return 0;
    for (y = 0; y < n; ++y) for (x = 0; x < n; ++x) { g[y][x] = UNREACHABLE; closed[y][x] = open[y][x] = 0; }
    g[sy][sx] = 0; step[sy][sx] = first_turn; open[sy][sx] = 1;
    for (;;) {
        int bx = -1, by = -1, best_f = UNREACHABLE;
        for (y = 0; y < n; ++y) for (x = 0; x < n; ++x)
            if (open[y][x]) { const int f = g[y][x] + manhattan(x, y, gx, gy); if (f < best_f) { best_f = f; bx = x; by = y; } }
        if (bx < 0) return UNREACHABLE;
        if (bx == gx && by == gy) return g[by][bx];
        open[by][bx] = 0; closed[by][bx] = 1;
        for (d = 0; d < DIR_COUNT; ++d) {
            const int nx = bx + DX[d], ny = by + DY[d], k = step[by][bx] + 1;
            int c = 1;
            if (!walkable(s, nx, ny, carrier) || closed[ny][nx]) continue;

            if (other_player_at(s, t->me, nx, ny)) {
                c += (t->open_deg[ny][nx] <= 2) ? (BYPASS_ENEMY_OCC + BYPASS_CORRIDOR_BLK) : 14;
            }
            if (k == 1) {
                c += ASTAR_DANGER_NOW * t->danger[ny][nx];
                if (t->danger[ny][nx] > 0 && t->open_deg[ny][nx] <= 2) c += BYPASS_CORRIDOR_BLK;
            }
            else if (k <= ASTAR_LOOKAHEAD) {
                int threats = 0;
                for (e = 0; e < PLAYER_COUNT; ++e) if (reach[e][ny][nx] <= k - 1) ++threats;
                c += ASTAR_DANGER_AHEAD * threats * 2 / k;
                if (threats > 0 && t->open_deg[ny][nx] <= 2) c += 8;
            }
            if (g[by][bx] + c < g[ny][nx]) { g[ny][nx] = g[by][bx] + c; step[ny][nx] = k; open[ny][nx] = 1; }
        }
    }
}

/* ================================ 5. 위험 및 생존 경로 판정 ================================ */

static void add_threat_area(const Snapshot* s, int px, int py, int delta, int danger[MAP_MAX][MAP_MAX])
{
    int ox, oy;
    for (oy = -1; oy <= 1; ++oy) for (ox = -1; ox <= 1; ++ox) {
        const int cx = px + ox, cy = py + oy;
        if ((!ox && !oy) || !not_wall(s, cx, cy)) continue;
        if (delta < 0 && danger[cy][cx] <= 0) continue;
        danger[cy][cx] += delta;
    }
}

static void build_danger_map(Turn* t)
{
    const Snapshot* s = t->s;
    int i;
    memset(t->danger, 0, sizeof(t->danger));
    for (i = 0; i < PLAYER_COUNT; ++i) {
        if (i == t->me || s->players[i].hp <= 0 || !is_armed(i)) continue;
        if (g_stall_level != STALL_NONE && i == s->key_owner) continue;
        add_threat_area(s, s->players[i].pos.x, s->players[i].pos.y, +1, t->danger);
    }
}

static void enemy_reach(const Snapshot* s, int me, int reach[PLAYER_COUNT][MAP_MAX][MAP_MAX])
{
    int dist[MAP_MAX][MAP_MAX], e, x, y, ax, ay;
    for (e = 0; e < PLAYER_COUNT; ++e) {
        for (y = 0; y < MAP_MAX; ++y) for (x = 0; x < MAP_MAX; ++x) reach[e][y][x] = UNREACHABLE;
        if (e == me || !is_active(s, e) || s->key_owner == e || g_harmless[e]) continue;
        bfs_fill(s, s->players[e].pos.x, s->players[e].pos.y, 0, dist);
        for (y = 0; y < s->size; ++y) for (x = 0; x < s->size; ++x) {
            int best = UNREACHABLE;
            if (s->terrain[y][x] == '#') continue;
            for (ay = y - 1; ay <= y + 1; ++ay) for (ax = x - 1; ax <= x + 1; ++ax)
                if ((ax != x || ay != y) && in_map(s, ax, ay) && dist[ay][ax] < best) best = dist[ay][ax];
            if (best == 0 && !is_armed(e)) best = 1;
            reach[e][y][x] = best;
        }
    }
}

static int safe_path_from(const Snapshot* s, int me, int sx, int sy, int start_turn, const int reach[PLAYER_COUNT][MAP_MAX][MAP_MAX])
{
    unsigned char seen[2][MAP_MAX][MAP_MAX][2];
    signed char first[2][MAP_MAX][MAP_MAX][2];
    const int budget = s->players[me].hp - 1;
    int turn, x, y, h, d, e, cur = 0;
    if (budget < 0 || !in_map(s, sx, sy)) return -1;
    memset(seen, 0, sizeof(seen));
    seen[0][sy][sx][0] = 1;
    first[0][sy][sx][0] = -1;
    for (turn = 1; turn <= SAFE_PATH_MAX_TURNS; ++turn) {
        const int nxt = cur ^ 1;
        const int sim_turn = start_turn + turn;
        int goal_dir = -1, any = 0;
        memset(seen[nxt], 0, sizeof(seen[nxt]));
        for (y = 0; y < s->size; ++y) for (x = 0; x < s->size; ++x) for (h = 0; h <= budget; ++h) {
            if (!seen[cur][y][x][h]) continue;
            for (d = 0; d < DIR_COUNT; ++d) {
                const int nx = x + DX[d], ny = y + DY[d];
                int hits = h;
                if (!not_wall(s, nx, ny)) continue;
                if (sim_turn == 1 && other_player_at(s, me, nx, ny)) continue;
                for (e = 0; e < PLAYER_COUNT; ++e)
                    if (reach[e][ny][nx] <= sim_turn - 1 && reach[e][ny][nx] <= SAFE_PATH_HORIZON) { ++hits; break; }
                if (hits > budget) continue;
                if (s->terrain[ny][nx] == 'E') { if (goal_dir < 0) goal_dir = turn == 1 ? d : first[cur][y][x][h]; continue; }
                if (seen[nxt][ny][nx][hits]) continue;
                seen[nxt][ny][nx][hits] = 1; any = 1;
                first[nxt][ny][nx][hits] = (signed char)(turn == 1 ? d : first[cur][y][x][h]);
            }
        }
        if (goal_dir >= 0) return goal_dir;
        if (!any) return -1;
        cur = nxt;
    }
    return -1;
}

static int safe_path_first_step(const Snapshot* s, int me, const int reach[PLAYER_COUNT][MAP_MAX][MAP_MAX])
{
    return safe_path_from(s, me, s->players[me].pos.x, s->players[me].pos.y, 0, reach);
}

static int tactical_key_drop(const Turn* t)
{
    const Snapshot* s = t->s;
    int d, j, best_dir = -1, best_score = -1000000;
    if (!t->carrier || t->escape_possible || g_stall_level != STALL_NONE) return -1;

    for (d = 0; d < DIR_COUNT; ++d) {
        const int nx = t->pos.x + DX[d], ny = t->pos.y + DY[d];
        int min_enemy_dist = 100, score = 0;
        if (!is_floor(s, nx, ny) || other_player_at(s, t->me, nx, ny)) continue;

        for (j = 0; j < PLAYER_COUNT; ++j) {
            int ed;
            if (j == t->me || !is_active(s, j)) continue;
            ed = manhattan(s->players[j].pos.x, s->players[j].pos.y, nx, ny);
            if (ed < min_enemy_dist) min_enemy_dist = ed;
        }
        if (min_enemy_dist <= 1) continue;

        score += min_enemy_dist * 25;
        score -= t->dist_exit[ny][nx] * 6;
        if (t->open_deg[ny][nx] == 1) score += 30;
        else if (t->open_deg[ny][nx] == 2) score += 12;
        score -= t->danger[ny][nx] * 15;

        if (score > best_score) {
            best_score = score;
            best_dir = d;
        }
    }
    return best_dir >= 0 ? COMMAND_DROP_UP + best_dir : -1;
}

/* ================================ 6. 평가 ================================ */

static int evaluate(const SearchCtx* c, const SimState* st, const SimState* root, int depth_left)
{
    const int me = c->me;
    int v = 0, i;
    if (st->escaped == me) return EVAL_WIN + depth_left * EVAL_WIN_PER_TURN_LEFT;
    if (st->escaped >= 0) v -= EVAL_OTHER_ESCAPED;
    if (!st->alive[me]) return v - EVAL_DEATH;
    v -= EVAL_HP_LOSS * (root->hp[me] - st->hp[me]);
    v += CHARGE_VALUE[st->charge[me]] - CHARGE_VALUE[root->charge[me]];
    if (st->owner == me) v += EVAL_CARRY_BONUS - EXIT_DIST_WEIGHT * c->dist_exit[st->y[me]][st->x[me]];
    else {
        const int goal = c->dist_goal[st->y[me]][st->x[me]];
        v -= GOAL_DIST_WEIGHT * (goal >= UNREACHABLE ? EVAL_FAR_DIST : goal);
    }
    for (i = 0; i < PLAYER_COUNT; ++i) {
        int hp_lost;
        if (i == me || !root->alive[i]) continue;
        hp_lost = root->hp[i] - (st->alive[i] ? st->hp[i] : 0);
        if (root->owner == i) v += hp_lost * EVAL_HIT_OWNER + (st->owner != i && st->escaped != i ? EVAL_OWNER_DROPPED : 0);
        else v += hp_lost * EVAL_HIT_OTHER;
        if (st->alive[i] && abs(st->x[i] - st->x[me]) <= 1 && abs(st->y[i] - st->y[me]) <= 1 && st->owner != i)
            v -= st->hp[me] == 1 ? EVAL_ADJ_HP1 : EVAL_ADJ_HP2;
    }
    return v;
}

/* ================================ 7. 탐색 (시뮬레이터 & 미니맥스) ================================ */

static inline void read_intents(const Snapshot* s, SimState* st, const int cmd[PLAYER_COUNT], int owner0, Intents* in)
{
    int i;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        int kind;
        in->from_x[i] = in->to_x[i] = st->x[i]; in->from_y[i] = in->to_y[i] = st->y[i];
        in->ok[i] = st->alive[i]; in->kind[i] = -1; in->hit[i] = 0;
        if (!st->alive[i]) continue;
        if (cmd[i] < 0 || cmd[i] >= ACTION_COUNT) { in->ok[i] = 0; continue; }
        kind = in->kind[i] = kind_of(cmd[i]);
        in->to_x[i] += DX[dir_of(cmd[i])]; in->to_y[i] += DY[dir_of(cmd[i])];
        if (kind == KIND_ATTACK && (owner0 == i || !can_attack(st->charge[i]))) in->ok[i] = 0;
        st->charge[i] = (signed char)charge_after(st->charge[i], kind, owner0 == i);
        if (kind == KIND_ATTACK) continue;
        if (!not_wall(s, in->to_x[i], in->to_y[i])) in->ok[i] = 0;
        else if (kind == KIND_MOVE && s->terrain[in->to_y[i]][in->to_x[i]] == 'E' && owner0 != i) in->ok[i] = 0;
        else if (kind == KIND_PICK && (owner0 != -1 || in->to_x[i] != st->key_x || in->to_y[i] != st->key_y)) in->ok[i] = 0;
    }
}

static inline void cancel_same_destination(Intents* in)
{
    int cancel[PLAYER_COUNT] = { 0 }, i, j;
    for (i = 0; i < PLAYER_COUNT; ++i) for (j = i + 1; j < PLAYER_COUNT; ++j)
        if (in->ok[i] && in->ok[j] && in->to_x[i] == in->to_x[j] && in->to_y[i] == in->to_y[j] && in->kind[i] == in->kind[j] &&
            (in->kind[i] == KIND_MOVE || in->kind[i] == KIND_PICK))
            cancel[i] = cancel[j] = 1;
    for (i = 0; i < PLAYER_COUNT; ++i) if (cancel[i]) in->ok[i] = 0;
}

static inline void cancel_blocked_moves(const SimState* st, Intents* in)
{
    int changed, i, j;
    do {
        changed = 0;
        for (i = 0; i < PLAYER_COUNT; ++i) {
            if (!in->ok[i] || in->kind[i] != KIND_MOVE) continue;
            for (j = 0; j < PLAYER_COUNT; ++j)
                if (i != j && st->alive[j] && in->to_x[i] == in->from_x[j] && in->to_y[i] == in->from_y[j] &&
                    !(in->ok[j] && in->kind[j] == KIND_MOVE)) {
                    in->ok[i] = 0; changed = 1; break;
                }
        }
    } while (changed);
}

static inline void apply_moves_and_picks(SimState* st, Intents* in)
{
    int i;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        if (!st->alive[i]) continue;
        if (!in->ok[i]) { in->hit[i] = 1; continue; }
        if (in->kind[i] == KIND_MOVE) { st->x[i] = (signed char)in->to_x[i]; st->y[i] = (signed char)in->to_y[i]; }
        else if (in->kind[i] == KIND_PICK) st->owner = (signed char)i;
    }
}

static inline void apply_attacks(const Snapshot* s, const SimState* st, const int cmd[PLAYER_COUNT], Intents* in)
{
    int i, j, k;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        int spread_x;
        if (!st->alive[i] || !in->ok[i] || in->kind[i] != KIND_ATTACK) continue;
        spread_x = dir_of(cmd[i]) < 2;
        for (k = -1; k <= 1; ++k) {
            const int hx = in->to_x[i] + (spread_x ? k : 0), hy = in->to_y[i] + (spread_x ? 0 : k);
            if (!not_wall(s, hx, hy)) continue;
            for (j = 0; j < PLAYER_COUNT; ++j) if (j != i && st->alive[j] && st->x[j] == hx && st->y[j] == hy) in->hit[j] = 1;
        }
    }
}

static inline void apply_damage(const SearchCtx* c, SimState* st, const Intents* in)
{
    const Snapshot* s = c->s;
    int i;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        if (!st->alive[i] || !in->hit[i]) continue;
        if (--st->hp[i] > 0) continue;
        st->alive[i] = 0;
        if (st->owner != i) continue;
        st->owner = -1;
        if (s->terrain[st->y[i]][st->x[i]] == 'E') { st->key_x = (signed char)s->key_start.x; st->key_y = (signed char)s->key_start.y; }
        else { st->key_x = st->x[i]; st->key_y = st->y[i]; }
        if (i == c->me) st->lost_key = 1;
    }
}

static inline void apply_escape(const Snapshot* s, SimState* st)
{
    if (st->owner < 0 || !st->alive[st->owner] || s->terrain[st->y[st->owner]][st->x[st->owner]] != 'E') return;
    st->escaped = st->owner; st->alive[st->owner] = 0; st->owner = -1;
    st->key_x = (signed char)s->key_start.x; st->key_y = (signed char)s->key_start.y;
}

static void resolve_turn(const SearchCtx* c, SimState* st, const int cmd[PLAYER_COUNT])
{
    Intents in;
    const int owner0 = st->owner;
    st->escaped = -1; st->lost_key = 0;
    read_intents(c->s, st, cmd, owner0, &in);
    cancel_same_destination(&in);
    cancel_blocked_moves(st, &in);
    apply_moves_and_picks(st, &in);
    apply_attacks(c->s, st, cmd, &in);
    apply_damage(c, st, &in);
    apply_escape(c->s, st);
}

static int enemy_options(const SearchCtx* c, const SimState* st, int e, int out[8])
{
    const Snapshot* s = c->s;
    const int me = c->me;
    int n = 0, d, m, best_me = UNREACHABLE, dir_me = -1, best_goal = UNREACHABLE, dir_goal = -1;
    if (st->owner == e) {
        for (d = 0; d < DIR_COUNT; ++d) {
            const int nx = st->x[e] + DX[d], ny = st->y[e] + DY[d];
            if (not_wall(s, nx, ny) && c->dist_exit[ny][nx] < c->dist_exit[st->y[e]][st->x[e]]) out[n++] = d;
        }
        if (!n) out[n++] = KIND_MOVE * DIR_COUNT + DIR_UP;
        return n;
    }
    for (d = 0; d < DIR_COUNT && !g_harmless[e]; ++d) {
        int hit = 0;
        for (m = 0; m < 5 && !hit; ++m) {
            const int px = st->x[me] + (m ? DX[m - 1] : 0), py = st->y[me] + (m ? DY[m - 1] : 0);
            if (in_attack_fan(st->x[e], st->y[e], d, px, py)) hit = 1;
        }
        if (hit) out[n++] = KIND_ATTACK * DIR_COUNT + d;
    }
    for (d = 0; d < DIR_COUNT; ++d) {
        const int nx = st->x[e] + DX[d], ny = st->y[e] + DY[d];
        int to_me, to_goal;
        if (!is_floor(s, nx, ny)) continue;
        to_me = manhattan(nx, ny, st->x[me], st->y[me]);
        if (to_me < best_me) { best_me = to_me; dir_me = d; }
        to_goal = st->owner < 0 ? manhattan(nx, ny, st->key_x, st->key_y) : manhattan(nx, ny, s->exit.x, s->exit.y);
        if (to_goal < best_goal) { best_goal = to_goal; dir_goal = d; }
    }
    if (dir_me >= 0) out[n++] = dir_me;
    if (dir_goal >= 0 && dir_goal != dir_me) out[n++] = dir_goal;
    if (st->owner < 0 && manhattan(st->x[e], st->y[e], st->key_x, st->key_y) == 1)
        for (d = 0; d < DIR_COUNT; ++d)
            if (st->x[e] + DX[d] == st->key_x && st->y[e] + DY[d] == st->key_y) out[n++] = KIND_PICK * DIR_COUNT + d;
    out[n++] = REPLY_IDLE;
    return n;
}

static int my_options(const SearchCtx* c, const SimState* st, int out[ACTION_COUNT])
{
    const Snapshot* s = c->s;
    const int me = c->me;
    int n = 0, d, i, enemy_near = 0;
    for (d = 0; d < DIR_COUNT; ++d)
        if (walkable(s, st->x[me] + DX[d], st->y[me] + DY[d], st->owner == me)) out[n++] = d;
    for (i = 0; i < PLAYER_COUNT; ++i)
        if (i != me && st->alive[i] &&
            abs(st->x[i] - st->x[me]) <= ATTACK_CONSIDER_RANGE &&
            abs(st->y[i] - st->y[me]) <= ATTACK_CONSIDER_RANGE) enemy_near = 1;
    if (st->owner != me && can_attack(st->charge[me]) && enemy_near) {
        for (d = 0; d < DIR_COUNT; ++d) {
            if (not_wall(s, st->x[me] + DX[d], st->y[me] + DY[d]))
                out[n++] = KIND_ATTACK * DIR_COUNT + d;
        }
    }
    if (st->owner < 0)
        for (d = 0; d < DIR_COUNT; ++d)
            if (st->x[me] + DX[d] == st->key_x && st->y[me] + DY[d] == st->key_y) out[n++] = KIND_PICK * DIR_COUNT + d;
    return n;
}

static int pick_reply_set(const SearchCtx* c, const SimState* st, int set[3])
{
    const int me = c->me;
    int n = 0, k, i, j;
    if (st->owner >= 0 && st->owner != me && st->alive[st->owner]) set[n++] = st->owner;
    for (k = 0; k < MM_REPLY_ENEMIES; ++k) {
        int best = -1, best_dist = MM_REPLY_RANGE;
        for (i = 0; i < PLAYER_COUNT; ++i) {
            int dist, used = 0;
            if (i == me || !st->alive[i]) continue;
            for (j = 0; j < n; ++j) if (set[j] == i) used = 1;
            if (used) continue;
            dist = abs(st->x[i] - st->x[me]);
            if (abs(st->y[i] - st->y[me]) > dist) dist = abs(st->y[i] - st->y[me]);
            if (dist < best_dist) { best_dist = dist; best = i; }
        }
        if (best >= 0) set[n++] = best;
    }
    return n;
}

static inline int idle_reply(const SearchCtx* c, const SimState* st, int e)
{
    int d;
    if (st->owner == e) return KIND_MOVE * DIR_COUNT + DIR_UP;
    for (d = 0; d < DIR_COUNT; ++d) {
        const int fx = st->x[e] + DX[d], fy = st->y[e] + DY[d];
        if (abs(fx - st->x[c->me]) > 2 || abs(fy - st->y[c->me]) > 2) return KIND_ATTACK * DIR_COUNT + d;
    }
    return KIND_ATTACK * DIR_COUNT + DIR_UP;
}

static inline void build_joint_command(const SearchCtx* c, const SimState* st, const int set[3], int set_count,
    int options[3][8], const int idx[3], int my_cmd, int cmd[PLAYER_COUNT])
{
    int i, j;
    for (i = 0; i < PLAYER_COUNT; ++i) cmd[i] = KIND_ATTACK * DIR_COUNT + DIR_UP;
    cmd[c->me] = my_cmd;
    for (j = 0; j < set_count; ++j) {
        const int o = options[j][idx[j]];
        cmd[set[j]] = o == REPLY_IDLE ? idle_reply(c, st, set[j]) : o;
    }
    for (i = 0; i < PLAYER_COUNT; ++i) if (i != c->me && st->owner == i && cmd[i] >= KIND_ATTACK * DIR_COUNT) cmd[i] = KIND_MOVE * DIR_COUNT;
}

static inline int next_combination(int idx[3], const int count[3], int set_count)
{
    int j;
    for (j = 0; j < set_count; ++j) { if (++idx[j] < count[j]) return 1; idx[j] = 0; }
    return 0;
}

static int search_max(SearchCtx* c, const SimState* st, const SimState* root, int depth, int alpha, int beta, int first_cmd, int* vals);

static int min_over_replies(SearchCtx* c, const SimState* st, const SimState* root, int depth, int floor, int beta, int my_cmd)
{
    int set[3], options[3][8], count[3], idx[3] = { 0, 0, 0 }, j, worst = SEARCH_MAX_SCORE, b = beta;
    const int set_count = pick_reply_set(c, st, set);
    for (j = 0; j < set_count; ++j) count[j] = enemy_options(c, st, set[j], options[j]);
    for (;;) {
        int cmd[PLAYER_COUNT], v;
        SimState next = *st;
        build_joint_command(c, st, set, set_count, options, idx, my_cmd, cmd);
        resolve_turn(c, &next, cmd);
        ++c->nodes;
        if (c->timed && (c->nodes & TIME_CHECK_MASK) == 0 && elapsed_ms() > SEARCH_TIME_MS) c->stop = 1;
        if (c->stop) return 0;
        if (depth <= 1 || next.escaped >= 0 || !next.alive[c->me] || c->nodes > c->cap) v = evaluate(c, &next, root, depth - 1);
        else v = search_max(c, &next, root, depth - 1, floor, b, -1, NULL);
        if (c->stop) return 0;
        if (v < worst) worst = v;
        if (worst < b) b = worst;
        if (worst <= floor) break;
        if (!next_combination(idx, count, set_count)) break;
    }
    return worst;
}

static int search_max(SearchCtx* c, const SimState* st, const SimState* root, int depth, int alpha, int beta, int first_cmd, int* vals)
{
    int my[ACTION_COUNT], n_my = my_options(c, st, my), a, best = SEARCH_MIN_SCORE;
    if (c->stop) return 0;
    if (first_cmd >= 0) { my[0] = first_cmd; n_my = 1; }
    for (a = 0; a < n_my; ++a) {
        const int worst = min_over_replies(c, st, root, depth, alpha > best ? alpha : best, beta, my[a]);
        if (c->stop) return 0;
        if (vals) vals[a] = worst;
        if (worst > best) best = worst;
        if (best >= beta && !vals) break;
    }
    return best;
}

static void init_root_state(const Snapshot* s, SimState* root)
{
    int i;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        root->x[i] = (signed char)s->players[i].pos.x; root->y[i] = (signed char)s->players[i].pos.y;
        root->hp[i] = (signed char)s->players[i].hp; root->alive[i] = (signed char)is_active(s, i);
        root->charge[i] = (signed char)g_charge[i];
    }
    root->owner = (signed char)s->key_owner; root->key_x = (signed char)s->key.x; root->key_y = (signed char)s->key.y;
    root->escaped = -1; root->lost_key = 0;
}

static int root_action_legal(const Snapshot* s, int me, int action)
{
    const int nx = s->players[me].pos.x + DX[dir_of(action)], ny = s->players[me].pos.y + DY[dir_of(action)];
    switch (kind_of(action)) {
    case KIND_ATTACK: return s->key_owner != me && can_attack(g_charge[me]);
    case KIND_PICK: return s->key_owner == -1 && nx == s->key.x && ny == s->key.y;
    default: return not_wall(s, nx, ny);
    }
}

static void order_by_previous(int order[ACTION_COUNT], const int prev[ACTION_COUNT])
{
    int n, j;
    for (n = 0; n < ACTION_COUNT; ++n)
        for (j = n + 1; j < ACTION_COUNT; ++j)
            if (prev[order[j]] > prev[order[n]]) { const int swap = order[n]; order[n] = order[j]; order[j] = swap; }
}

static void iterative_deepening(SearchCtx* c, const SimState* root, int out[ACTION_COUNT])
{
    int depth, order[ACTION_COUNT], vals[ACTION_COUNT], prev[ACTION_COUNT], last_ms = 0, n, k;
    for (k = 0; k < ACTION_COUNT; ++k) { order[k] = k; prev[k] = 0; out[k] = SEARCH_MIN_SCORE; }
    for (depth = MM_MIN_DEPTH; depth <= MAX_SEARCH_DEPTH; ++depth) {
        const double t_start = elapsed_ms();
        int vmax = SEARCH_MIN_SCORE;
        if (depth > MM_MIN_DEPTH && t_start + last_ms * (double)DEPTH_TIME_GROWTH > SEARCH_TIME_MS) break;
        c->nodes = 0; c->stop = 0; c->timed = depth > MM_MIN_DEPTH; c->cap = depth > MM_MIN_DEPTH ? 2000000000 : MM_NODE_CAP;
        order_by_previous(order, prev);
        for (n = 0; n < ACTION_COUNT; ++n) {
            int v;
            k = order[n];
            vals[k] = SEARCH_MIN_SCORE;
            if (!root_action_legal(c->s, c->me, k)) continue;
            search_max(c, root, root, depth, vmax > SEARCH_MIN_SCORE / 2 ? vmax - g_slack - 1 : SEARCH_MIN_SCORE, SEARCH_MAX_SCORE, k, &v);
            if (c->stop) break;
            vals[k] = v;
            if (v > vmax) vmax = v;
        }
        if (c->stop) break;
        for (k = 0; k < ACTION_COUNT; ++k) { out[k] = vals[k]; prev[k] = vals[k]; }
        last_ms = (int)(elapsed_ms() - t_start) + 1;
    }
}

static void search_root(const Snapshot* s, int me, int tx, int ty, const int bypass_exit[MAP_MAX][MAP_MAX], int out[ACTION_COUNT])
{
    SearchCtx c;
    SimState root;
    c.s = s; c.me = me; c.nodes = 0; c.cap = MM_NODE_CAP; c.timed = 0; c.stop = 0;
    bfs_fill(s, tx, ty, 0, c.dist_goal);
    memcpy(c.dist_exit, bypass_exit, sizeof(c.dist_exit));
    init_root_state(s, &root);
    iterative_deepening(&c, &root, out);
}

/* ============================== 8. 고착 해결 & 무해 판정 ============================== */

static unsigned scene_hash(const Snapshot* s)
{
    unsigned h = FNV_OFFSET;
    int i;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        const int cell = is_active(s, i) ? s->players[i].pos.x * POS_PACK + s->players[i].pos.y : SCENE_ABSENT;
        h = (h ^ (unsigned)cell) * FNV_PRIME;
    }
    h = (h ^ (unsigned)((s->key_owner + 1) * SCENE_OWNER_STRIDE + s->key.x * POS_PACK + s->key.y)) * FNV_PRIME;
    return h ? h : 1;
}

static void memo_reset(StallMemo* m, const Snapshot* s, int ranked)
{
    int i;
    m->turn = s->turn; m->last_owner = s->key_owner; m->ranked = ranked;
    m->no_progress = 0; m->scene_next = m->pos_next = 0;
    for (i = 0; i < STALL_SCENE_HISTORY; ++i) m->scenes[i] = 0;
    for (i = 0; i < STALL_POS_HISTORY; ++i) m->positions[i] = -1;
}

static int memo_usable(const StallMemo* m, const Snapshot* s)
{
    return m->turn < s->turn && m->scene_next >= 0 && m->scene_next < STALL_SCENE_HISTORY &&
        m->pos_next >= 0 && m->pos_next < STALL_POS_HISTORY && m->no_progress >= 0;
}

static void rebuild_recent_visits(const StallMemo* m)
{
    int i;
    memset(g_recent_visits, 0, sizeof(g_recent_visits));
    for (i = 0; i < STALL_POS_HISTORY; ++i) {
        const int packed = m->positions[i];
        if (packed >= 0 && packed / POS_PACK < MAP_MAX && packed % POS_PACK < MAP_MAX) ++g_recent_visits[packed % POS_PACK][packed / POS_PACK];
    }
}

static void stall_update(const Snapshot* s, const char* state_path)
{
    StallMemo memo;
    unsigned scene;
    int ranked = 0, repeated = 0, i;
    const Position mine = s->players[s->self].pos;
    const int near_exit = manhattan(mine.x, mine.y, s->exit.x, s->exit.y) <= EXIT_ANCHOR_RADIUS;
    g_ab_loaded = 0;
    if (snprintf(g_memo_path, sizeof(g_memo_path), "%s" MEMO_SUFFIX, state_path) < 0) {
        g_memo_path[0] = 0;
        g_stall_level = STALL_NONE; g_slack = MM_SLACK;
        return;
    }
    for (i = 0; i < PLAYER_COUNT; ++i) if (s->players[i].rank) ++ranked;
    if (!memo_load(g_memo_path, &memo) || !memo_usable(&memo, s)) memo_reset(&memo, s, ranked);

    scene = scene_hash(s);
    for (i = 0; i < STALL_SCENE_HISTORY; ++i) if (memo.scenes[i] == scene) repeated = 1;
    if (ranked != memo.ranked || (s->key_owner >= 0 && s->key_owner != memo.last_owner)) memo.no_progress = 0;
    else {
        int inc = s->turn - memo.turn + (near_exit ? 0 : repeated);
        if (near_exit && s->key_owner != s->self) inc = (s->turn % 3 == 0) ? 1 : 0;
        memo.no_progress += inc;
        if (memo.no_progress > STALL_COUNT_CAP) memo.no_progress = STALL_COUNT_CAP;
    }
    if (s->key_owner >= 0) memo.last_owner = s->key_owner;
    memo.scenes[memo.scene_next] = scene; memo.scene_next = (memo.scene_next + 1) % STALL_SCENE_HISTORY;
    memo.positions[memo.pos_next] = mine.x * POS_PACK + mine.y; memo.pos_next = (memo.pos_next + 1) % STALL_POS_HISTORY;
    rebuild_recent_visits(&memo);

    g_stall_count = memo.no_progress;
    g_stall_level = memo.no_progress >= STALL_DIRECT_COUNT ? STALL_DIRECT : memo.no_progress >= STALL_BREAK_COUNT ? STALL_BREAK : STALL_NONE;
    g_slack = (g_stall_level != STALL_NONE) && s->players[s->self].hp == MAX_HP ? STALL_BREAK_SLACK : MM_SLACK;
    memo.turn = s->turn; memo.ranked = ranked;
    g_memo = memo;
}

static void ab_update(const Snapshot* s)
{
    int i, j, ok = g_ab_loaded;
    AbMemo m = g_ab;
    if (!ok || m.turn >= s->turn) { memset(&m, 0, sizeof(m)); m.turn = -1; for (i = 0; i < PLAYER_COUNT; ++i) m.charge[i] = -1; }
    for (i = 0; i < PLAYER_COUNT; ++i) {
        int crowded = 0;
        if (i == s->self) continue;
        if (!is_active(s, i)) { m.charge[i] = -1; continue; }
        if (m.turn == s->turn - 1 && m.charge[i] >= 0 && g_charge[i] < m.charge[i]) ++m.attacks[i];
        for (j = 0; j < PLAYER_COUNT; ++j)
            if (j != i && is_active(s, j) && abs(s->players[j].pos.x - s->players[i].pos.x) <= 1 && abs(s->players[j].pos.y - s->players[i].pos.y) <= 1) crowded = 1;
        if (crowded && can_attack(g_charge[i])) ++m.chances[i];
        m.charge[i] = g_charge[i];
        g_harmless[i] = m.attacks[i] == 0 && m.chances[i] >= HL_MIN_CHANCES;
    }
    m.turn = s->turn;
    g_ab = m;
}

static int stall_direct_move(const Snapshot* s)
{
    int dist[MAP_MAX][MAP_MAX], d, tx, ty, best = -1, best_value = 1000000000;
    const int me = s->self, carrier = s->key_owner == me;
    const Position p = s->players[me].pos;
    if (carrier) { tx = s->exit.x; ty = s->exit.y; }
    else if (s->key_owner < 0) {
        tx = s->key.x; ty = s->key.y;
        for (d = 0; d < DIR_COUNT; ++d) if (p.x + DX[d] == tx && p.y + DY[d] == ty) return COMMAND_PICK_UP + d;
    }
    else {
        const Position o = s->players[s->key_owner].pos;
        tx = o.x; ty = o.y;
        if (can_attack(g_charge[me]))
            for (d = 0; d < DIR_COUNT; ++d) if (in_attack_fan(p.x, p.y, d, o.x, o.y)) return COMMAND_ATTACK_UP + d;
    }
    bfs_fill(s, tx, ty, 0, dist);
    for (d = 0; d < DIR_COUNT; ++d) {
        const int nx = p.x + DX[d], ny = p.y + DY[d];
        int value;
        if (!not_wall(s, nx, ny)) continue;
        if (s->terrain[ny][nx] == 'E') { if (carrier) return d; continue; }
        if (other_player_at(s, me, nx, ny) || dist[ny][nx] >= UNREACHABLE) continue;
        value = dist[ny][nx] * STALL_DIRECT_DIST_MULT + g_recent_visits[ny][nx];
        if (value < best_value) { best_value = value; best = d; }
    }
    return best;
}

/* ============================= 9. 명령 선택 & 출구 고정 어부지리 전략 ============================= */

static int exit_approach_open(const Turn* t, int lone)
{
    const Snapshot* s = t->s;
    int d;
    for (d = 0; d < DIR_COUNT; ++d) {
        const int nx = s->exit.x + DX[d], ny = s->exit.y + DY[d];
        if (!is_floor(s, nx, ny)) continue;
        if (s->players[lone].pos.x == nx && s->players[lone].pos.y == ny) continue;
        if (t->danger[ny][nx] == 0) return 1;
    }
    return 0;
}

static int lone_duel(Turn* t)
{
    const Snapshot* s = t->s;
    int lone = -1, i, d, best_dist = -1, best_dir = -1;
    Position enemy;
    if (t->alive_enemies != 1 || t->hp != MAX_HP) return -1;
    for (i = 0; i < PLAYER_COUNT; ++i) if (i != t->me && s->players[i].hp > 0) lone = i;
    if (lone < 0 || s->players[lone].hp != 1) return -1;
    enemy = s->players[lone].pos;
    if (!t->carrier || manhattan(enemy.x, enemy.y, s->exit.x, s->exit.y) > DUEL_EXIT_RANGE) return -1;
    if (exit_approach_open(t, lone)) return -1;
    for (d = 0; d < DIR_COUNT; ++d) {
        const int nx = t->pos.x + DX[d], ny = t->pos.y + DY[d];
        int dist;
        if (!is_floor(s, nx, ny) || (enemy.x == nx && enemy.y == ny)) continue;
        dist = manhattan(enemy.x, enemy.y, nx, ny);
        if (dist > best_dist) { best_dist = dist; best_dir = d; }
    }
    return best_dir >= 0 ? COMMAND_DROP_UP + best_dir : -1;
}

static void build_distance_maps(Turn* t)
{
    const Snapshot* s = t->s;
    Position anchor;
    if (t->carrier) anchor = s->exit;
    else if (s->key_owner < 0) anchor = s->key;
    else anchor = s->players[s->key_owner].pos;
    bfs_fill(s, anchor.x, anchor.y, t->carrier, t->dist_key);
    bfs_fill(s, t->pos.x, t->pos.y, t->carrier, t->dist_me);
    bfs_fill(s, s->exit.x, s->exit.y, t->carrier, t->dist_exit);
}

static void evaluate_escape_and_defense(Turn* t)
{
    const Snapshot* s = t->s;
    t->escape_possible = 1;
    t->defend_key = 0;

    if (g_stall_level != STALL_NONE) return;

    if (t->carrier) {
        t->escape_possible = (safe_path_from(s, t->me, t->pos.x, t->pos.y, 0, t->reach) >= 0);
    }
    else if (s->key_owner < 0) {
        const int dist_to_key = t->dist_key[t->pos.y][t->pos.x];
        if (dist_to_key <= 3) {
            const int can_escape = (safe_path_from(s, t->me, t->pos.x, t->pos.y, 0, t->reach) >= 0);
            t->escape_possible = can_escape;
            if (!can_escape && t->alive_enemies > 0) {
                t->defend_key = 1;
            }
        }
    }
}

static double eval_vulture_cell(const Turn* t, int x, int y)
{
    const Snapshot* s = t->s;
    int d, i;
    double score = 0.0;
    const int de = t->dist_exit[y][x];
    const int byp = t->bypass_exit[y][x];
    const int dm = t->dist_me[y][x];

    if (s->terrain[y][x] != ' ' || dm >= UNREACHABLE || de >= UNREACHABLE || de < 1 || de > EXIT_ANCHOR_RADIUS) return -1e9;
    if ((x != t->pos.x || y != t->pos.y) && other_player_at(s, t->me, x, y)) return -1e9;

    score += 45.0 - 5.5 * abs(de - 2) - 1.2 * (byp - de);

    if (t->choke[y][x] > 0 && t->open_deg[y][x] <= 2) {
        score -= 22.0;
    }

    {
        int best_cover = 0;
        for (d = 0; d < DIR_COUNT; ++d) {
            int cover = 0, k;
            for (k = -1; k <= 1; ++k) {
                const int ax = x + DX[d] + (d < 2 ? k : 0), ay = y + DY[d] + (d < 2 ? 0 : k);
                if (!not_wall(s, ax, ay)) continue;
                if (ax == s->exit.x && ay == s->exit.y) cover += 5;
                else if (t->dist_exit[ay][ax] == 1) cover += 7;
                if (t->choke[ay][ax] > 0) cover += 6;
            }
            if (cover > best_cover) best_cover = cover;
        }
        score += (double)best_cover * 2.0;
    }

    if (t->open_deg[y][x] >= 3) score += 7.0;

    score -= (double)t->danger[y][x] * 30.0;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        if (i == t->me || !is_active(s, i)) continue;
        int cd = chebyshev(x, y, s->players[i].pos.x, s->players[i].pos.y);
        if (cd <= 2) score -= (3 - cd) * 14.0;
    }

    score -= (double)dm * 1.6;
    return score;
}

static int find_vulture_spot(const Turn* t, int* gx, int* gy)
{
    const Snapshot* s = t->s;
    int x, y;
    double best = -1e9;
    double cur_score = eval_vulture_cell(t, t->pos.x, t->pos.y);

    *gx = -1; *gy = -1;
    for (y = 0; y < s->size; ++y) {
        for (x = 0; x < s->size; ++x) {
            double v = eval_vulture_cell(t, x, y);
            if (v > best) {
                best = v;
                *gx = x;
                *gy = y;
            }
        }
    }

    if (cur_score > -1e8 && best > -1e8 && cur_score >= best * 0.85) {
        *gx = t->pos.x;
        *gy = t->pos.y;
    }
    return (*gx >= 0 && best > -1e8);
}

static int find_key_defense_spot(const Turn* t, int* dx_out, int* dy_out)
{
    const Snapshot* s = t->s;
    int d, j, best_score = -1000000, found = 0;
    for (d = 0; d < DIR_COUNT; ++d) {
        const int cx = s->key.x + DX[d], cy = s->key.y + DY[d];
        int score = 0;
        if (!is_floor(s, cx, cy)) continue;
        if ((cx != t->pos.x || cy != t->pos.y) && other_player_at(s, t->me, cx, cy)) continue;
        if (t->dist_me[cy][cx] >= UNREACHABLE) continue;

        score -= t->danger[cy][cx] * 40;
        score -= t->dist_me[cy][cx] * 5;
        for (j = 0; j < PLAYER_COUNT; ++j) {
            if (j == t->me || !is_active(s, j)) continue;
            int ed_key = manhattan(s->players[j].pos.x, s->players[j].pos.y, s->key.x, s->key.y);
            int ed_cell = manhattan(s->players[j].pos.x, s->players[j].pos.y, cx, cy);
            if (ed_cell < ed_key) score += 15;
        }
        if (score > best_score) {
            best_score = score;
            *dx_out = cx;
            *dy_out = cy;
            found = 1;
        }
    }
    return found;
}

static int find_flank_cell(const Turn* t, int* tx, int* ty)
{
    const Snapshot* s = t->s;
    int d, q, ax = -1, ay = -1, a_dist = UNREACHABLE, best = UNREACHABLE, found = 0;
    int cand_x[4], cand_y[4], ux, uy;
    for (d = 0; d < DIR_COUNT; ++d) {
        const int nx = s->exit.x + DX[d], ny = s->exit.y + DY[d];
        int score_a;
        if (!is_floor(s, nx, ny)) continue;
        score_a = t->dist_key[ny][nx] + (t->bypass_exit[ny][nx] - 1);
        if (score_a < a_dist) { a_dist = score_a; ax = nx; ay = ny; }
    }
    if (ax < 0 || a_dist >= UNREACHABLE) return 0;
    ux = s->exit.x - ax; uy = s->exit.y - ay;
    cand_x[0] = ax + uy; cand_y[0] = ay + ux; cand_x[1] = ax - uy; cand_y[1] = ay - ux;
    cand_x[2] = s->exit.x + uy; cand_y[2] = s->exit.y + ux; cand_x[3] = s->exit.x - uy; cand_y[3] = s->exit.y - ux;
    for (q = 0; q < 4; ++q) {
        const int cx = cand_x[q], cy = cand_y[q];
        if (!is_floor(s, cx, cy)) continue;
        if (t->dist_exit[cy][cx] > EXIT_ANCHOR_RADIUS) continue;
        if (t->dist_me[cy][cx] > t->dist_key[ay][ax] - 1 || t->dist_me[cy][cx] >= best) continue;
        if (other_player_at(s, t->me, cx, cy) || t->danger[cy][cx] > 0) continue;
        best = t->dist_me[cy][cx]; *tx = cx; *ty = cy; found = 1;
    }
    return found;
}

static void choose_target(Turn* t)
{
    const Snapshot* s = t->s;
    int gx = -1, gy = -1, has_guard = 0, i;
    t->vulture_mode = 0;

    if (!t->carrier) has_guard = find_vulture_spot(t, &gx, &gy);

    if (t->carrier) {
        t->tx = s->exit.x;
        t->ty = s->exit.y;
        return;
    }

    if (s->key_owner < 0) {
        if (t->defend_key) {
            int dx_def = s->key.x, dy_def = s->key.y;
            if (find_key_defense_spot(t, &dx_def, &dy_def)) {
                t->tx = dx_def; t->ty = dy_def;
            }
            else {
                t->tx = s->key.x; t->ty = s->key.y;
            }
            return;
        }

        const int my_dist = t->dist_key[t->pos.y][t->pos.x];
        const int key_to_exit = t->dist_exit[s->key.y][s->key.x];
        int enemy_min = 1000000;
        for (i = 0; i < PLAYER_COUNT; ++i) {
            if (i != t->me && s->players[i].hp > 0) {
                int ed = t->dist_key[s->players[i].pos.y][s->players[i].pos.x];
                if (ed < enemy_min) enemy_min = ed;
            }
        }

        int free_grab = (my_dist <= 2 && my_dist < enemy_min) ||
            (key_to_exit <= KEY_OPPORTUNITY_DIST && my_dist <= enemy_min);

        if (free_grab) {
            t->tx = s->key.x;
            t->ty = s->key.y;
        }
        else if (has_guard) {
            t->vulture_mode = 1;
            t->tx = gx;
            t->ty = gy;
        }
        else {
            t->tx = s->exit.x;
            t->ty = s->exit.y;
        }
    }
    else {
        t->vulture_mode = 1;
        if (find_flank_cell(t, &t->tx, &t->ty)) return;
        if (has_guard) {
            t->tx = gx;
            t->ty = gy;
        }
        else {
            t->tx = s->exit.x;
            t->ty = s->exit.y;
        }
    }
}

static int exit_entry_move(const Turn* t)
{
    const Snapshot* s = t->s;
    int d;
    if (!t->carrier) return -1;
    for (d = 0; d < DIR_COUNT; ++d) {
        const int nx = t->pos.x + DX[d], ny = t->pos.y + DY[d];
        if (walkable(s, nx, ny, 1) && s->terrain[ny][nx] == 'E' && !other_player_at(s, t->me, nx, ny)) return d;
    }
    return -1;
}

static void fill_astar_costs(Turn* t)
{
    const Snapshot* s = t->s;
    int x, y, d;
    for (y = 0; y < MAP_MAX; ++y) for (x = 0; x < MAP_MAX; ++x) t->cost[y][x] = UNREACHABLE;
    t->cost[t->pos.y][t->pos.x] = astar_cost(t, t->pos.x, t->pos.y, 0, t->tx, t->ty, t->carrier, t->reach);
    for (d = 0; d < DIR_COUNT; ++d) {
        const int nx = t->pos.x + DX[d], ny = t->pos.y + DY[d];
        if (!walkable(s, nx, ny, t->carrier)) continue;
        t->cost[ny][nx] = astar_cost(t, nx, ny, 1, t->tx, t->ty, t->carrier, t->reach);
    }
}

static int score_move(const Turn* t, int nx, int ny)
{
    const Snapshot* s = t->s;
    int j, crowd = 0, score = 0;
    if (!walkable(s, nx, ny, t->carrier)) return NO_SCORE;
    for (j = 0; j < PLAYER_COUNT; ++j) {
        if (j == t->me || s->players[j].hp <= 0) continue;
        if (s->players[j].pos.x == nx && s->players[j].pos.y == ny) return NO_SCORE;
        if (manhattan(s->players[j].pos.x, s->players[j].pos.y, nx, ny) == 1) ++crowd;
    }
    score -= crowd * (t->hp == 1 ? CROWD_PENALTY_HP1 : CROWD_PENALTY_HP2);
    score += move_charge_gain(g_charge[t->me]);

    if (g_stall_level != STALL_NONE) score -= g_recent_visits[ny][nx] * STALL_REVISIT_PENALTY;
    else score -= g_recent_visits[ny][nx] * NORMAL_REVISIT_PENALTY;

    if (!t->carrier && t->vulture_mode && g_stall_level == STALL_NONE) {
        const int de = t->dist_exit[ny][nx];
        if (de > EXIT_ANCHOR_RADIUS && de < UNREACHABLE) {
            score -= (de - EXIT_ANCHOR_RADIUS) * EXIT_DRIFT_PENALTY;
        }
    }

    if (t->defend_key && s->key_owner < 0) {
        const int d_key = manhattan(nx, ny, s->key.x, s->key.y);
        if (d_key > 2) score -= (d_key - 2) * 120;
    }

    if (t->cost[ny][nx] < UNREACHABLE)
        score += (t->cost[t->pos.y][t->pos.x] - t->cost[ny][nx]) * MOVE_STEP_SCORE;
    return score;
}

static int score_pick(const Turn* t, int dir)
{
    const Snapshot* s = t->s;
    int j, contest = 0;
    if (t->finish || t->defend_key) return NO_SCORE;
    if (s->key_owner != -1 || t->pos.x + DX[dir] != s->key.x || t->pos.y + DY[dir] != s->key.y) return NO_SCORE;
    for (j = 0; j < PLAYER_COUNT; ++j) {
        int dist;
        if (j == t->me || s->players[j].hp <= 0) continue;
        dist = manhattan(s->players[j].pos.x, s->players[j].pos.y, s->key.x, s->key.y);
        if (dist == 1) ++contest;
    }
    return (contest ? PICK_CONTESTED_SCORE : PICK_SCORE) + move_charge_gain(g_charge[t->me]);
}

static int score_attack(const Turn* t, int dir, int* hits_owner)
{
    const Snapshot* s = t->s;
    int j, d, m, raw_score = 0;
    const int fx = t->pos.x + DX[dir], fy = t->pos.y + DY[dir];
    int any_target_in_fan = 0;

    /* 공격 정면 바로 앞이 벽이면 유효 타격 범위가 극도로 제한되므로 제외 */
    if (!not_wall(s, fx, fy)) return NO_SCORE;

    for (j = 0; j < PLAYER_COUNT; ++j) {
        const Position e = s->players[j].pos;
        int px[5], py[5], n = 0, covered = 0, weight_sum = 0, value;
        if (j == t->me || s->players[j].hp <= 0) continue;

        /* 1. 일정 거리(체비쇼프 2칸) 밖의 적은 공격 대상에서 제외 */
        if (abs(e.x - t->pos.x) > ATTACK_CONSIDER_RANGE || abs(e.y - t->pos.y) > ATTACK_CONSIDER_RANGE) continue;

        /* 2. 상대가 제자리에 서 있거나 상하좌우로 1칸 이동했을 때의 후보 좌표 수집 */
        px[n] = e.x; py[n++] = e.y;
        for (d = 0; d < DIR_COUNT; ++d) {
            const int ex = e.x + DX[d], ey = e.y + DY[d];
            if (!walkable(s, ex, ey, s->key_owner == j) || (ex == t->pos.x && ey == t->pos.y)) continue;
            px[n] = ex; py[n++] = ey;
        }

        /* 3. 해당 공격 방향(dir)의 부채꼴 3칸 안에 상대가 들어올 확률(가중치 비율) 계산 */
        for (m = 0; m < n; ++m) {
            int w = 1;
            /* 현재 위치에 그대로 있을 확률(제자리 공격/집기/버리기/대기)에 더 높은 가중치 부여 */
            if (m == 0) w = 2;
            /* 열쇠 소유자가 출구로 진입하려는 칸이면 최우선 가중치 */
            if (j == s->key_owner && px[m] == s->exit.x && py[m] == s->exit.y) w = OWNER_EXIT_WEIGHT;

            weight_sum += w;
            if (in_attack_fan(t->pos.x, t->pos.y, dir, px[m], py[m])) {
                covered += w;
                any_target_in_fan = 1;
            }
        }

        if (covered == 0) continue;

        value = s->players[j].hp == 1 ? HIT_VALUE_HP1 : HIT_VALUE_HP2;
        if (j == s->key_owner) {
            value *= KEY_OWNER_HIT_MULT;
            *hits_owner = 1;
        }
        if (t->defend_key && manhattan(e.x, e.y, s->key.x, s->key.y) <= 3) {
            value = value * 3 / 2;
        }
        raw_score += value * covered / weight_sum;
    }

    /* 사거리 내에 적이 없거나, 해당 방향으로 공격해도 맞출 가능성이 낮으면 공격하지 않음 */
    if (!any_target_in_fan || raw_score < MIN_ATTACK_RAW_SCORE) return NO_SCORE;

    return raw_score - attack_charge_cost(g_charge[t->me]);
}

static int risk_penalty(const Turn* t, int x, int y)
{
    const int risk = t->danger[y][x];
    int penalty;
    if (!risk) return 0;
    penalty = (t->hp == 1 ? RISK_PENALTY_HP1 : RISK_PENALTY_HP2) * (t->carrier ? CARRY_RISK_FACTOR : 1) + RISK_PENALTY_STEP * (risk - 1);
    if (g_stall_level != STALL_NONE && t->hp == MAX_HP) penalty /= 4;
    return penalty;
}

static int score_actions(const Turn* t, int scores[ACTION_COUNT])
{
    int k, best = COMMAND_ATTACK_UP, best_score = NO_SCORE;
    for (k = 0; k < ACTION_COUNT; ++k) {
        const int dir = dir_of(k);
        int x = t->pos.x, y = t->pos.y, score, hits_owner = 0;
        scores[k] = NO_SCORE;
        switch (kind_of(k)) {
        case KIND_MOVE:
            x += DX[dir]; y += DY[dir];
            score = score_move(t, x, y);
            break;
        case KIND_PICK:
            score = score_pick(t, dir);
            break;
        default:
            score = t->carrier || !can_attack(g_charge[t->me]) ? NO_SCORE : score_attack(t, dir, &hits_owner);
            break;
        }
        if (score == NO_SCORE) continue;
        if (!hits_owner) score -= risk_penalty(t, x, y);
        scores[k] = score;
        if (score > best_score) { best_score = score; best = k; }
    }
    return best;
}

static int minimax_filter(const Turn* t, const int scores[ACTION_COUNT], int best)
{
    int values[ACTION_COUNT], k, vmax = SEARCH_MIN_SCORE, filtered = -1, filtered_score = NO_SCORE;
    search_root(t->s, t->me, t->tx, t->ty, t->bypass_exit, values);
    for (k = 0; k < ACTION_COUNT; ++k) if (scores[k] > NO_SCORE && values[k] > vmax) vmax = values[k];
    for (k = 0; k < ACTION_COUNT; ++k)
        if (scores[k] > NO_SCORE && values[k] >= vmax - g_slack && scores[k] > filtered_score) { filtered_score = scores[k]; filtered = k; }
    return filtered >= 0 ? filtered : best;
}

static int avoid_blocked_attack(const Turn* t, int best)
{
    int d;
    if (kind_of(best) != KIND_ATTACK || !(t->carrier || !can_attack(g_charge[t->me]))) return best;
    for (d = 0; d < DIR_COUNT; ++d) {
        const int nx = t->pos.x + DX[d], ny = t->pos.y + DY[d];
        if (is_floor(t->s, nx, ny) && !other_player_at(t->s, t->me, nx, ny)) return d;
    }
    return best;
}

static void init_turn(Turn* t, const Snapshot* s)
{
    int i;
    t->s = s;
    t->me = s->self;
    t->hp = s->players[t->me].hp;
    t->pos = s->players[t->me].pos;
    t->carrier = s->key_owner == t->me;
    t->alive_enemies = 0;
    for (i = 0; i < PLAYER_COUNT; ++i) if (i != t->me && s->players[i].hp > 0) ++t->alive_enemies;
    t->finish = 0;
    t->escape_possible = 1; t->defend_key = 0; t->vulture_mode = 0;
    t->tx = t->pos.x; t->ty = t->pos.y;
    t->openness = 0.5;
}

static Command choose_command(const Snapshot* s)
{
    Turn t;
    int scores[ACTION_COUNT], command;
    init_turn(&t, s);

    if (g_stall_level == STALL_DIRECT && (command = stall_direct_move(s)) >= 0) return (Command)command;

    build_danger_map(&t);
    if ((command = lone_duel(&t)) >= 0) return (Command)command;

    build_distance_maps(&t);
    analyze_map_topology(&t);
    build_bypass_exit_map(&t);
    enemy_reach(s, t.me, t.reach);
    evaluate_escape_and_defense(&t);

    /* 1. 출구 바로 앞이면 무조건 탈출 */
    if ((command = exit_entry_move(&t)) >= 0) return (Command)command;

    /* 2. 열쇠를 들고 있을 때 살아서 탈출 가능하면 안전 경로로 이동 */
    if (t.carrier && t.escape_possible) {
        if ((command = safe_path_first_step(s, t.me, t.reach)) >= 0) return (Command)command;
    }

    /* 3. 열쇠를 들고 있는데 살아서 탈출할 경로가 없다면, 안전한 칸에 열쇠를 버리고 수비 모드로 전환 */
    if (t.carrier && !t.escape_possible) {
        if ((command = tactical_key_drop(&t)) >= 0) return (Command)command;
    }

    choose_target(&t);
    fill_astar_costs(&t);
    command = score_actions(&t, scores);
    command = minimax_filter(&t, scores, command);
    return (Command)avoid_blocked_attack(&t, command);
}

/* ================================ 10. 진입점 ================================ */

Command player4_choose_command(const char* state_path)
{
    Snapshot snapshot;
    FILE* file;
    int read_ok, i;
    Command command;
    timer_start();
    file = safe_fopen(state_path, "r");
    if (!file) return COMMAND_ATTACK_UP;
    read_ok = snapshot_read(file, &snapshot);
    fclose(file);
    if (!read_ok) return COMMAND_ATTACK_UP;
    for (i = 0; i < PLAYER_COUNT; ++i) g_charge[i] = snapshot.players[i].attack_charge;
    stall_update(&snapshot, state_path);
    if (g_memo_path[0]) ab_update(&snapshot);
    command = choose_command(&snapshot);
    if (g_memo_path[0]) memo_save(g_memo_path, &g_memo);
    return command;
}
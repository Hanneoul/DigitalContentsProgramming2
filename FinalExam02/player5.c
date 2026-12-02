#include "player_api.h"
#include <time.h>
#include <math.h>
#ifndef P5_TIME_LIMIT
#define P5_TIME_LIMIT 0.70 /* 함수 시작부터 잰 탐색 마감(초). 1.5초 제한 + VS Debug 빌드 여유 */
#endif

/* [P6] 번호→예측 성격 매핑. 시작 위치는 매 경기 섞이므로 번호가 아니라
   관측된 행동 프로필로 정한다(관측 전에는 기존처럼 번호 사용). p6_me = 나의 번호 */
static int p6_id_style[6] = { 0, 1, 2, 3, 4, 5 };
static int p6_me = 5;
static double p6_pick_scale = 1.0; /* [P7] 줍기~탈출 묶음 평가로 정한 줍기 보너스 배율 */

char player5_name[PLAYER_NAME_BYTES] = u8"건우야 돌아와 조";

/* 다른 플레이어의 행동을 여섯 가지 성격(열쇠 직행, 사냥, 길목 차단, 방어 등)으로 가정해
   예측하는 모델. 매 턴 공개되는 상태 파일만 사용하며, 다른 플레이어의 함수나 파일은
   호출·열람하지 않는다(다른 조의 코드를 참조한 것이 아니다). */
static Command p5_model(const Snapshot* state)
{
    const int style = p6_id_style[state->self];
    const int dx[4] = { 0, 0, -1, 1 }, dy[4] = { -1, 1, 0, 0 };
    Snapshot s = *state;

    /* Fields 0..5: player distances; 6: pickup cells; 7: exit. */
    int field[8][MAP_MAX][MAP_MAX], occupied[MAP_MAX][MAP_MAX];
    int used[MAP_MAX][MAP_MAX] = { 0 };
    double route[MAP_MAX][MAP_MAX], threat[MAP_MAX][MAP_MAX];
    Position queue[MAP_MAX * MAP_MAX], predicted[PLAYER_COUNT], me, goal;
    int i, j, k, d, x, y, nx, ny, head, tail, carrying, owner;
    int target = -1, mode = 0, rival = 9999, eta, nearest = 9999;
    int ax, ay, bx, by, hit, future_hit, steps, choice, count;
    double best, value, cost, risk, attack, conflict, pickup_risk, stationary;
    double aggression, caution, weight, candidate;
    Command result = COMMAND_ATTACK_UP;
    me = s.players[s.self].pos;
    carrying = s.key_owner == s.self;
    owner = s.key_owner;
    memset(occupied, -1, sizeof(occupied));
    for (j = 0; j < PLAYER_COUNT; ++j)
        if (s.players[j].hp > 0)
            occupied[s.players[j].pos.y][s.players[j].pos.x] = j;

    /* BFS uses terrain, not Manhattan distance. A locked exit is never a bridge.
       Field 7 permits the exit so it can also predict a carrier's route. */
    for (k = 0; k < 8; ++k) {
        for (y = 0; y < s.size; ++y)
            for (x = 0; x < s.size; ++x) field[k][y][x] = 9999;
        head = tail = 0;
        goal = k < 6 ? s.players[k].pos : (k == 6 ? s.key : s.exit);
        for (i = 0; i < (k == 6 ? 4 : 1); ++i) {
            x = goal.x + (k == 6 ? dx[i] : 0);
            y = goal.y + (k == 6 ? dy[i] : 0);
            if (x < 0 || y < 0 || x >= s.size || y >= s.size) continue;
            if (s.terrain[y][x] == '#') continue;
            if (k != 7 && !carrying && s.terrain[y][x] == 'E') continue;
            field[k][y][x] = 0;
            queue[tail].x = x; queue[tail++].y = y;
        }
        while (head < tail) {
            Position p = queue[head++];
            for (d = 0; d < 4; ++d) {
                x = p.x + dx[d]; y = p.y + dy[d];
                if (x < 0 || y < 0 || x >= s.size || y >= s.size) continue;
                if (field[k][y][x] != 9999 || s.terrain[y][x] == '#') continue;
                if (k != 7 && !carrying && s.terrain[y][x] == 'E') continue;
                field[k][y][x] = field[k][p.y][p.x] + 1;
                queue[tail].x = x; queue[tail++].y = y;
            }
        }
    }
    for (j = 0; j < PLAYER_COUNT; ++j) {
        if (j == s.self || s.players[j].hp <= 0) continue;
        x = s.players[j].pos.x; y = s.players[j].pos.y;
        if (field[6][y][x] < rival) rival = field[6][y][x];
        eta = field[j][me.y][me.x];
        if (eta < nearest) { nearest = eta; target = j; }
    }
    /* Modes: 0 race for key; 1 hunt; 2 intercept along the exit route.
       P5 switches by race timing. P1 is its predictive interception counter. */
    if (owner >= 0 && !carrying) { target = owner; mode = 1; }
    if (!carrying && owner < 0) {
        if (style == 2 && nearest <= 5) mode = 1;
        if (style == 4 && rival < field[6][me.y][me.x] && nearest <= 5) mode = 1;
        if (style == 3 && rival + 2 < field[6][me.y][me.x]) mode = 2;
        if (style == 5 && rival + 2 < field[6][me.y][me.x]) mode = 2;
        if (style == 1 && rival < field[6][me.y][me.x]) mode = 2;
    }
    if (!carrying && owner >= 0 && (style == 1 || style == 3 || style == 5)) mode = 2;
    /* Opportunist prefers wounded targets, using path distance to break ties. */
    if (style == 4 && mode == 1 && owner < 0) {
        best = 1e30;
        for (j = 0; j < PLAYER_COUNT; ++j) {
            if (j == s.self || s.players[j].hp <= 0) continue;
            value = field[j][me.y][me.x] + 3 * s.players[j].hp;
            if (value < best) { best = value; target = j; }
        }
    }
    goal = s.key;
    if (carrying) goal = s.exit;
    else if (mode == 1 && target >= 0) goal = s.players[target].pos;
    else if (mode == 2) {
        /* Predict several steps along the carrier's shortest exit route.
           Before pickup, use the key as the expected starting region. */
        Position p = owner >= 0 ? s.players[owner].pos : s.key;
        goal = p;
        best = 1e30;
        for (steps = 0; steps < s.size * s.size; ++steps) {
            int self_eta = field[s.self][p.y][p.x];
            if (s.terrain[p.y][p.x] != 'E' && self_eta < 9999) {
                value = abs(self_eta - steps) * 4.0 + self_eta;
                if (self_eta <= steps + 1) value -= 8;
                if (value < best) { best = value; goal = p; }
            }
            choice = -1;
            for (d = 0; d < 4; ++d) {
                x = p.x + dx[d]; y = p.y + dy[d];
                if (x < 0 || y < 0 || x >= s.size || y >= s.size) continue;
                if (field[7][y][x] < field[7][p.y][p.x]) { choice = d; break; }
            }
            if (choice < 0) break;
            p.x += dx[choice]; p.y += dy[choice];
        }
    }
    /* Predict opponents independently from their public objectives.
       This is an estimate, never access to their actual commands. */
    for (j = 0; j < PLAYER_COUNT; ++j) {
        predicted[j] = s.players[j].pos;
        if (s.players[j].hp <= 0 || j == s.self) continue;
        k = owner == j ? 7 : (owner < 0 ? 6 : owner);
        x = predicted[j].x; y = predicted[j].y;
        choice = -1; count = field[k][y][x];
        for (i = 0; i < 4; ++i) {
            d = (i + j + s.turn % 4) % 4;
            nx = x + dx[d]; ny = y + dy[d];
            if (nx < 0 || ny < 0 || nx >= s.size || ny >= s.size) continue;
            if (s.terrain[ny][nx] == 'E' && owner != j) continue;
            if (occupied[ny][nx] >= 0) continue;
            if (field[k][ny][nx] < count) { count = field[k][ny][nx]; choice = d; }
        }
        if (choice >= 0) { predicted[j].x += dx[choice]; predicted[j].y += dy[choice]; }
    }
    caution = carrying ? 1.4 : (style == 0 || style == 2 ? 0.35 : 0.8);
    if (s.players[s.self].hp == 1) caution *= 1.6;
    aggression = style == 2 ? 1.8 : (style == 4 ? 1.3 : 1.0);
    if (carrying) aggression = 0.25;
    for (y = 0; y < s.size; ++y) for (x = 0; x < s.size; ++x) {
        threat[y][x] = 0;
        route[y][x] = 1e30;
        for (j = 0; j < PLAYER_COUNT; ++j) {
            if (j == s.self || s.players[j].hp <= 0) continue;
            ax = abs(x - s.players[j].pos.x); ay = abs(y - s.players[j].pos.y);
            if (ax <= 1 && ay <= 1 && ax + ay) threat[y][x] = 1;
        }
        if (x == goal.x && y == goal.y && (carrying || mode == 2)) route[y][x] = 0;
        if ((mode == 0 && !carrying && field[6][y][x] == 0) ||
            (mode == 1 && abs(x - goal.x) + abs(y - goal.y) == 1)) route[y][x] = 0;
        if (s.terrain[y][x] == '#' || (!carrying && s.terrain[y][x] == 'E')) route[y][x] = 1e30;
    }
    /* Weighted Dijkstra includes danger and occupancy in the whole route,
       avoiding the approach/retreat oscillation of a local danger penalty. */
    for (steps = 0; steps < s.size * s.size; ++steps) {
        best = 1e30; bx = by = -1;
        for (y = 0; y < s.size; ++y) for (x = 0; x < s.size; ++x)
            if (!used[y][x] && route[y][x] < best) { best = route[y][x]; bx = x; by = y; }
        if (bx < 0) break;
        used[by][bx] = 1;
        cost = 10 + 9 * caution * threat[by][bx];
        if (occupied[by][bx] >= 0 && occupied[by][bx] != s.self) cost += 25;
        for (d = 0; d < 4; ++d) {
            x = bx + dx[d]; y = by + dy[d];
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
            x += dx[d]; y += dy[d];
            if (x < 0 || y < 0 || x >= s.size || y >= s.size) continue;
            if (s.terrain[y][x] == '#' || occupied[y][x] >= 0) continue;
            if (!carrying && s.terrain[y][x] == 'E') continue;
            for (j = 0; j < PLAYER_COUNT; ++j)
                if (j != s.self && s.players[j].hp > 0 &&
                    predicted[j].x == x && predicted[j].y == y) conflict = 0.7;
        }
        else if (i >= 8) {
            if (owner != -1 || me.x + dx[d] != s.key.x || me.y + dy[d] != s.key.y) continue;
            for (j = 0; j < PLAYER_COUNT; ++j)
                if (j != s.self && s.players[j].hp > 0 &&
                    field[6][s.players[j].pos.y][s.players[j].pos.x] == 0) pickup_risk = 1;
            attack = pickup_risk ? (style == 0 ? 18 : -35) : 110;
        }
        else {
            for (j = 0; j < PLAYER_COUNT; ++j) {
                if (j == s.self || s.players[j].hp <= 0) continue;
                ax = s.players[j].pos.x - me.x; ay = s.players[j].pos.y - me.y;
                bx = predicted[j].x - me.x; by = predicted[j].y - me.y;
                hit = d < 2 ? (ay == dy[d] && abs(ax) <= 1) : (ax == dx[d] && abs(ay) <= 1);
                future_hit = d < 2 ? (by == dy[d] && abs(bx) <= 1) : (bx == dx[d] && abs(by) <= 1);
                stationary = predicted[j].x == s.players[j].pos.x && predicted[j].y == s.players[j].pos.y ? 1.0 : 0.45;
                weight = 24 + (s.players[j].hp == 1 ? 16 : 0) + (owner == j ? 40 : 0);
                if (owner < 0 && field[6][s.players[j].pos.y][s.players[j].pos.x] == 0) weight += 22;
                attack += aggression * weight * (stationary * hit + (1 - stationary) * future_hit);
            }
        }
        risk = threat[y][x];
        /* Multiple attacks still cost only one HP: never sum damage counts. */
        value = route[y][x] >= 1e29 ? -100000 : -route[y][x];
        value += attack - caution * (12 * risk + 24 * conflict);
        if (i < 4) value -= 1; /* Stationary attack is a legal fallback. */
        if (carrying && i < 4 && x == s.exit.x && y == s.exit.y) {
            if (s.players[s.self].hp == 2) value += 10000;
            else value += risk ? 0 : 10000;
        }
        /* Late tied decisions vary with the turn and self, without a fixed spawn. */
        candidate = value;
        if (candidate > best) { best = candidate; result = (Command)((i / 4) * 4 + d); }
    }
    return result;
}

/* Search helpers below use only player_api.h. They do not call or modify the
   live game core. All storage is reset/released during each decision. */
enum { P5_WIDTH = 48, P5_DEPTH = 12, P5_MODELS = 6, P5_INF = 1000000 };
enum { P5_PLAN_NONE, P5_PLAN_SKIRMISH, P5_PLAN_INTERCEPT };
/* 과제 규칙: 교착 판정 턴 수. 남은 상대가 1명 이하면 18턴, 상대 수와 무관하게는 60턴 동안 진척이 없을 때 */
enum { P5X_STALL_TURNS = 18, P5X_STALL_LONG = 60 };
static const int p5_dx[4] = { 0, 0, -1, 1 };
static const int p5_dy[4] = { -1, 1, 0, 0 };
typedef struct P5Node {
    Snapshot state;
    int first, winner, cost, released;
    Position last, previous;
    int travel_history;
    double score;
} P5Node;
typedef struct P5Map {
    const Snapshot* terrain;
    int cells;
    unsigned char ready[2][MAP_MAX * MAP_MAX];
    int* distance;
    unsigned int guards;
    int escape_cost[MAP_MAX * MAP_MAX];
} P5Map;

/* Disposable workers cannot retain globals. This bounded, versioned record
   contains ONLY this AI's public observations and its own previous command. */
/* ======================================================================
 *  [P6] 성향 분석용 영구 기록 — P5Memory 안에 함께 저장되어 턴을 넘어 유지된다.
 *  공개 상태 파일의 변화(위치·HP·공격 충전)만으로 상대의 행동을 추론한다.
 * ====================================================================== */
enum { P6_RUNNER, P6_HUNTER, P6_INTERCEPT, P6_BREAKER, P6_SURVIVOR, P6_VULTURE, P6_NEXTKEY, P6_STYLES };

typedef struct P6Profile {
    float aggression; /* 교전 거리(체비셰프 2 이내)에서 실제로 공격한 비율 */
    float camping;    /* 제자리에 머문 비율 (길막·출구지기 성향) */
    float keylust;    /* 열쇠가 바닥일 때 열쇠 쪽으로 다가간 비율 */
    float hunting;    /* 소유자(없으면 나)에게 다가간 비율 */
    float guarding;   /* 출구 3칸 이내에 머문 비율 */
    int samples;      /* 관측한 턴 수 */
    int hits_on_me;   /* 이 상대 옆에서 내가 맞은 횟수 */
} P6Profile;

typedef struct P6Brain {
    P6Profile prof[PLAYER_COUNT];
    int style, style_turns;          /* 현재 성향과 유지한 턴 수 */
    int style_fail[P6_STYLES];       /* 진척 없이 교체된 횟수 (높을수록 덜 고름) */
    int idle_attacks;                /* 연속으로 아무도 못 맞힌 공격 수 */
    int my_hits;
    int initialized;
    int drop_turn, drop_target, drop_target_hp; /* 교착 돌파용 열쇠 내려놓기 기록 */
    int pick_wait; /* [P9] 위협이 많아 줍기를 미룬 연속 턴 수 */
    int rush_mode; /* [P10] -1 미정, 1 직행 모드(열쇠 경쟁에서 앞선 스폰), 0 신중 모드 */
} P6Brain;

typedef struct P5Memory {
    uint32_t magic;
    Snapshot observed;
    int action, trail_count, stagnation, best_distance;
    int stationary[PLAYER_COUNT];
    int tactic, target, until, plan_start, plan_progress, last_eta, cooldown;
    Position waypoint, aim;
    Position trail[8];
    double belief[P5_MODELS];
    int breaker; /* 과제 규칙: 교착 돌파 중이면 1 (죽거나 누가 탈출하면 해제) */
    P6Brain brain; /* [P6] 상대 성향 프로필과 내 성향 상태 */
} P5Memory;

static int p5_same(Position a, Position b) { return a.x == b.x && a.y == b.y; }
static int p5_inside(const Snapshot* s, Position p)
{
    return p.x >= 0 && p.y >= 0 && p.x < s->size && p.y < s->size;
}

/* Cache by terrain goal and lock state, not player number or starting position. */
static const int* p5_distances(P5Map* map, Position goal, int unlocked)
{
    const Snapshot* s = map->terrain;
    int queue[MAP_MAX * MAP_MAX], head = 0, tail = 0, i, d, x, y, at;
    int index = goal.y * s->size + goal.x;
    int* distance = map->distance + (unlocked * map->cells + index) * map->cells;
    if (map->ready[unlocked][index]) return distance;
    for (i = 0; i < map->cells; ++i) distance[i] = P5_INF;
    distance[index] = 0; queue[tail++] = index;
    while (head < tail) {
        int cell = queue[head++];
        for (d = 0; d < 4; ++d) {
            x = cell % s->size + p5_dx[d]; y = cell / s->size + p5_dy[d];
            if (x < 0 || y < 0 || x >= s->size || y >= s->size) continue;
            at = y * s->size + x;
            if (s->terrain[y][x] == '#' || (!unlocked && s->terrain[y][x] == 'E')) continue;
            if (distance[at] != P5_INF) continue;
            distance[at] = distance[cell] + 1; queue[tail++] = at;
        }
    }
    map->ready[unlocked][index] = 1;
    return distance;
}

static int p5_steps(P5Map* map, Position from, Position to, int unlocked)
{
    const int* distance;
    if (!p5_inside(map->terrain, to)) return 1000;
    distance = p5_distances(map, to, unlocked);
    return distance[from.y * map->terrain->size + from.x] > 1000 ?
        1000 : distance[from.y * map->terrain->size + from.x];
}

static int p5_pickup_steps(P5Map* map, const Snapshot* s, Position from)
{
    int d, distance = 1000;
    for (d = 0; d < 4; ++d) {
        Position p = { s->key.x + p5_dx[d], s->key.y + p5_dy[d] };
        int steps;
        if (!p5_inside(s, p) || s->terrain[p.y][p.x] == '#' || s->terrain[p.y][p.x] == 'E') continue;
        steps = p5_steps(map, from, p, 0);
        if (steps < distance) distance = steps;
    }
    return distance;
}

/* A local copy of the PUBLIC simultaneous rules, used only for prediction.
   Duplicate claims, cascading occupancy, movement-before-fan attacks, boolean
   damage, death drops and death-before-victory all match the real resolver. */
static int p5_simulate(Snapshot* s, const Command commands[PLAYER_COUNT], int* cancelled_self)
{
    Position start[PLAYER_COUNT], target[PLAYER_COUNT];
    int active[PLAYER_COUNT], kind[PLAYER_COUNT], valid[PLAYER_COUNT];
    int cancelled[PLAYER_COUNT] = { 0 }, damaged[PLAYER_COUNT] = { 0 };
    int i, j, d, changed, key_changed = 0;
    *cancelled_self = 0;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        int command = commands[i];
        start[i] = target[i] = s->players[i].pos;
        active[i] = valid[i] = s->players[i].hp > 0;
        kind[i] = -1;
        if (!active[i]) continue;
        if (command < 0 || command >= COMMAND_COUNT) { valid[i] = 0; continue; }
        kind[i] = command / 4;
        if (kind[i] == 1 && s->key_owner == i) { valid[i] = 0; continue; } /* 과제 규칙: 열쇠 소유자의 공격은 취소되고 피해 1 */
        /* FinalExam02: 충전 0 공격은 취소+피해 1(충전 없음). 이동/집기/버리기는 성공 여부와 무관하게 +1 */
        if (kind[i] == 1 && s->players[i].attack_charge <= 0) { valid[i] = 0; continue; }
        if (kind[i] == 1) --s->players[i].attack_charge;
        else if (s->players[i].attack_charge < 3) ++s->players[i].attack_charge;
        target[i].x += p5_dx[command % 4]; target[i].y += p5_dy[command % 4];
        if (kind[i] == 1) continue;
        if (!p5_inside(s, target[i]) || s->terrain[target[i].y][target[i].x] == '#') valid[i] = 0;
        else if (kind[i] == 0 && p5_same(target[i], s->exit) && s->key_owner != i) valid[i] = 0;
        else if (kind[i] == 2 && (s->key_owner != -1 || !p5_same(target[i], s->key))) valid[i] = 0;
        else if (kind[i] == 3 && (s->key_owner != i || p5_same(target[i], s->exit))) valid[i] = 0;
    }
    for (i = 0; i < PLAYER_COUNT; ++i) for (j = i + 1; j < PLAYER_COUNT; ++j) {
        if (!valid[i] || !valid[j] || !p5_same(target[i], target[j])) continue;
        if (((kind[i] == 0 || kind[i] == 3) && (kind[j] == 0 || kind[j] == 3)) ||
            (kind[i] == 2 && kind[j] == 2)) cancelled[i] = cancelled[j] = 1;
    }
    for (i = 0; i < PLAYER_COUNT; ++i) if (cancelled[i]) valid[i] = 0;
    do {
        changed = 0;
        for (i = 0; i < PLAYER_COUNT; ++i) {
            if (!valid[i] || (kind[i] != 0 && kind[i] != 3)) continue;
            for (j = 0; j < PLAYER_COUNT; ++j)
                if (i != j && active[j] && p5_same(target[i], start[j]) && !(valid[j] && kind[j] == 0)) {
                    valid[i] = 0; changed = 1; break;
                }
        }
    } while (changed);
    for (i = 0; i < PLAYER_COUNT; ++i) {
        if (!active[i]) continue;
        if (!valid[i]) { damaged[i] = 1; if (i == s->self) *cancelled_self = 1; continue; }
        if (kind[i] == 0) s->players[i].pos = target[i];
        else if (kind[i] == 2) { s->key_owner = i; key_changed = 1; }
        else if (kind[i] == 3) { s->key_owner = -1; s->key = target[i]; key_changed = 1; }
    }
    for (i = 0; i < PLAYER_COUNT; ++i) {
        if (!valid[i] || kind[i] != 1) continue;
        for (d = -1; d <= 1; ++d) {
            Position hit = target[i];
            if (commands[i] % 4 < 2) hit.x += d; else hit.y += d;
            if (!p5_inside(s, hit) || s->terrain[hit.y][hit.x] == '#') continue;
            for (j = 0; j < PLAYER_COUNT; ++j)
                if (i != j && active[j] && p5_same(s->players[j].pos, hit)) damaged[j] = 1;
        }
    }
    for (i = 0; i < PLAYER_COUNT; ++i) {
        PlayerState* p = &s->players[i];
        if (!active[i] || !damaged[i]) continue;
        if (--p->hp > 0) continue;
        ++p->deaths; p->attack_charge = 0;
        p->rest = p->deaths <= 64 ? UINT64_C(1) << (p->deaths - 1) : UINT64_MAX;
        if (s->key_owner == i) {
            key_changed = 1;
            s->key_owner = -1;
            s->key = p5_same(p->pos, s->exit) ? s->key_start : p->pos;
        }
    }
    if (s->key_owner >= 0) s->key_respawn_remaining = 0;
    else if (key_changed) s->key_respawn_remaining = KEY_RESPAWN_TURNS;
    else if (s->key_respawn_remaining > 1) --s->key_respawn_remaining;
    else {
        s->key = s->key_start;
        s->key_respawn_remaining = KEY_RESPAWN_TURNS;
    }
    if (s->key_owner >= 0 && s->players[s->key_owner].hp > 0 &&
        p5_same(s->players[s->key_owner].pos, s->exit)) return s->key_owner;
    return -1;
}

static void p5_next_turn(Snapshot* s)
{
    int i, j;
    ++s->turn;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        PlayerState* p = &s->players[i];
        if (p->hp > 0 || p->rank) continue; /* 과제 규칙: 탈출한 플레이어는 부활하지 않는다 */
        if (p->rest) { --p->rest; continue; }
        for (j = 0; j < PLAYER_COUNT; ++j)
            if (s->players[j].hp > 0 && p5_same(s->players[j].pos, p->spawn)) break;
        if (j == PLAYER_COUNT) { p->pos = p->spawn; p->hp = MAX_HP; p->attack_charge = 3; }
    }
}

static Command p5_counter_model(const Snapshot* state)
{
    const int style = p6_id_style[state->self];
    const int dx[4] = { 0, 0, -1, 1 }, dy[4] = { -1, 1, 0, 0 };
    Snapshot s = *state;

    int field[8][MAP_MAX][MAP_MAX], occupied[MAP_MAX][MAP_MAX];
    int used[MAP_MAX][MAP_MAX] = { 0 };
    double route[MAP_MAX][MAP_MAX], threat[MAP_MAX][MAP_MAX];
    Position queue[MAP_MAX * MAP_MAX], predicted[PLAYER_COUNT], me, goal;
    int i, j, k, d, x, y, nx, ny, head, tail, owner, carrying;
    int nearest = 9999, target = -1, rival = 9999, mode = 0, distance;
    int choice, steps, bx, by, ax, ay, hit, future_hit, contender = 0;
    double best, value, cost, caution, aggression, attack, conflict, weight;
    uint32_t seed, noise;
    Command result = COMMAND_ATTACK_UP;
    me = s.players[s.self].pos; owner = s.key_owner; carrying = owner == s.self;
    memset(occupied, -1, sizeof(occupied));
    seed = (uint32_t)s.turn * 747796405u + (uint32_t)(s.self + 1) * 2891336453u;
    for (j = 0; j < PLAYER_COUNT; ++j) {
        if (s.players[j].hp > 0) occupied[s.players[j].pos.y][s.players[j].pos.x] = j;
        seed ^= ((uint32_t)s.players[j].pos.x + 37u * (uint32_t)s.players[j].pos.y +
            103u * (uint32_t)s.players[j].hp) * (uint32_t)(j + 11) * 277803737u;
    }
    seed ^= (uint32_t)(owner + 2) * 1597334677u;
    /* BFS: player distances, cells from which a key can be picked up, exit.
       The locked exit is not a shortcut for non-carriers. */
    for (k = 0; k < 8; ++k) {
        for (y = 0; y < s.size; ++y) for (x = 0; x < s.size; ++x) field[k][y][x] = 9999;
        goal = k < 6 ? s.players[k].pos : (k == 6 ? s.key : s.exit);
        head = tail = 0;
        for (i = 0; i < (k == 6 ? 4 : 1); ++i) {
            x = goal.x + (k == 6 ? dx[i] : 0); y = goal.y + (k == 6 ? dy[i] : 0);
            if (x < 0 || y < 0 || x >= s.size || y >= s.size || s.terrain[y][x] == '#') continue;
            if (k != 7 && !carrying && s.terrain[y][x] == 'E') continue;
            field[k][y][x] = 0; queue[tail].x = x; queue[tail++].y = y;
        }
        while (head < tail) {
            Position p = queue[head++];
            for (d = 0; d < 4; ++d) {
                x = p.x + dx[d]; y = p.y + dy[d];
                if (x < 0 || y < 0 || x >= s.size || y >= s.size) continue;
                if (field[k][y][x] != 9999 || s.terrain[y][x] == '#') continue;
                if (k != 7 && !carrying && s.terrain[y][x] == 'E') continue;
                field[k][y][x] = field[k][p.y][p.x] + 1;
                queue[tail].x = x; queue[tail++].y = y;
            }
        }
    }
    for (j = 0; j < PLAYER_COUNT; ++j) {
        if (j == s.self || s.players[j].hp <= 0) continue;
        x = s.players[j].pos.x; y = s.players[j].pos.y;
        if (field[6][y][x] < rival) rival = field[6][y][x];
        if (owner < 0 && field[6][y][x] == 0) ++contender;
        distance = field[j][me.y][me.x];
        if (distance < nearest) { nearest = distance; target = j; }
    }
    if (!carrying && owner >= 0) { mode = 1; target = owner; }
    if (!carrying && owner < 0) {
        if (style == 1 && rival + 1 < field[6][me.y][me.x]) mode = 2;
        if (style == 2 && nearest <= 3 && (field[6][me.y][me.x] <= 3 || rival == 0)) mode = 1;
        if (style == 4 && nearest <= 3 && field[6][me.y][me.x] > rival + 1) mode = 1;
    }
    if (!carrying && owner >= 0 && (style == 1 || style == 4)) mode = 2;
    goal = carrying ? s.exit : (mode == 1 && target >= 0 ? s.players[target].pos : s.key);
    if (mode == 2) {
        Position p = owner >= 0 ? s.players[owner].pos : s.key;
        best = 1e30; goal = p;
        for (steps = 0; steps < s.size * s.size; ++steps) {
            distance = field[s.self][p.y][p.x];
            if (s.terrain[p.y][p.x] != 'E' && distance < 9999) {
                value = abs(distance - steps) * 3.0 + distance;
                if (distance <= steps + 1) value -= 10;
                /* Stop the carrier BEFORE it reaches the exit at full HP. */
                if (field[7][p.y][p.x] >= 2 && field[7][p.y][p.x] <= 4) value -= 6;
                if (value < best) { best = value; goal = p; }
            }
            choice = -1;
            for (d = 0; d < 4; ++d) {
                x = p.x + dx[d]; y = p.y + dy[d];
                if (x < 0 || y < 0 || x >= s.size || y >= s.size) continue;
                if (field[7][y][x] < field[7][p.y][p.x]) { choice = d; break; }
            }
            if (choice < 0) break;
            p.x += dx[choice]; p.y += dy[choice];
        }
    }
    /* Estimate goal-directed movement without assuming that the enemy MUST
       move. Attack scoring below considers both current and future positions. */
    for (j = 0; j < PLAYER_COUNT; ++j) {
        predicted[j] = s.players[j].pos;
        if (j == s.self || s.players[j].hp <= 0) continue;
        k = owner == j ? 7 : (owner < 0 ? 6 : owner);
        x = predicted[j].x; y = predicted[j].y; distance = field[k][y][x]; choice = -1;
        for (i = 0; i < 4; ++i) {
            d = (i + j + s.turn % 4) % 4;
            nx = x + dx[d]; ny = y + dy[d];
            if (nx < 0 || ny < 0 || nx >= s.size || ny >= s.size) continue;
            if (occupied[ny][nx] >= 0 || (s.terrain[ny][nx] == 'E' && owner != j)) continue;
            if (field[k][ny][nx] < distance) { distance = field[k][ny][nx]; choice = d; }
        }
        if (choice >= 0) { predicted[j].x += dx[choice]; predicted[j].y += dy[choice]; }
    }
    caution = style == 3 ? 1.2 : (style == 0 ? 0.4 : 0.7);
    if (s.players[s.self].hp == 1) caution *= 1.5;
    aggression = style == 2 ? 1.6 : (style == 4 ? 1.2 : 0.9);
    if (carrying) { caution *= 1.2; aggression *= 0.3; }
    for (y = 0; y < s.size; ++y) for (x = 0; x < s.size; ++x) {
        threat[y][x] = 0; route[y][x] = 1e30;
        for (j = 0; j < PLAYER_COUNT; ++j) {
            if (j == s.self || s.players[j].hp <= 0) continue;
            ax = abs(x - s.players[j].pos.x); ay = abs(y - s.players[j].pos.y);
            if (ax <= 1 && ay <= 1 && ax + ay) threat[y][x] = 1;
        }
        if ((carrying || mode == 2) && x == goal.x && y == goal.y) route[y][x] = 0;
        if (!carrying && mode == 0 && field[6][y][x] == 0) route[y][x] = 0;
        if (mode == 1 && abs(x - goal.x) + abs(y - goal.y) == 1) route[y][x] = 0;
        if (s.terrain[y][x] == '#' || (!carrying && s.terrain[y][x] == 'E')) route[y][x] = 1e30;
    }
    /* Weighted path cost encourages safer routes without abandoning progress. */
    for (steps = 0; steps < s.size * s.size; ++steps) {
        best = 1e30; bx = by = -1;
        for (y = 0; y < s.size; ++y) for (x = 0; x < s.size; ++x)
            if (!used[y][x] && route[y][x] < best) { best = route[y][x]; bx = x; by = y; }
        if (bx < 0) break;
        used[by][bx] = 1; cost = 10 + 20 * caution * threat[by][bx];
        if (occupied[by][bx] >= 0 && occupied[by][bx] != s.self) cost += 30;
        for (d = 0; d < 4; ++d) {
            x = bx + dx[d]; y = by + dy[d];
            if (x < 0 || y < 0 || x >= s.size || y >= s.size) continue;
            if (s.terrain[y][x] == '#' || (!carrying && s.terrain[y][x] == 'E')) continue;
            if (best + cost < route[y][x]) route[y][x] = best + cost;
        }
    }
    best = -1e30;
    for (i = 0; i < 12; ++i) {
        d = (i % 4 + s.turn % 4 + s.self) % 4;
        x = me.x; y = me.y; attack = conflict = 0;
        if (i < 4) {
            x += dx[d]; y += dy[d];
            if (x < 0 || y < 0 || x >= s.size || y >= s.size) continue;
            if (s.terrain[y][x] == '#' || occupied[y][x] >= 0) continue;
            if (!carrying && s.terrain[y][x] == 'E') continue;
            for (j = 0; j < PLAYER_COUNT; ++j)
                if (j != s.self && s.players[j].hp > 0 && predicted[j].x == x && predicted[j].y == y) conflict = 1;
        }
        else if (i >= 8) {
            if (owner != -1 || me.x + dx[d] != s.key.x || me.y + dy[d] != s.key.y) continue;
            attack = contender ? (style == 0 ? 15 : -45) : 135;
        }
        else {
            for (j = 0; j < PLAYER_COUNT; ++j) {
                if (j == s.self || s.players[j].hp <= 0) continue;
                ax = s.players[j].pos.x - me.x; ay = s.players[j].pos.y - me.y;
                bx = predicted[j].x - me.x; by = predicted[j].y - me.y;
                hit = d < 2 ? (ay == dy[d] && abs(ax) <= 1) : (ax == dx[d] && abs(ay) <= 1);
                future_hit = d < 2 ? (by == dy[d] && abs(bx) <= 1) : (bx == dx[d] && abs(by) <= 1);
                weight = 25 + (s.players[j].hp == 1 ? 25 : 0) + (owner == j ? 55 : 0);
                if (owner < 0 && field[6][s.players[j].pos.y][s.players[j].pos.x] == 0) weight += 30;
                if (j == p6_me && (owner == p6_me || field[6][s.players[p6_me].pos.y][s.players[p6_me].pos.x] <= 1)) weight += 12;
                attack += aggression * weight * (0.55 * hit + 0.45 * future_hit);
            }
        }
        value = route[y][x] < 1e29 ? -route[y][x] : -100000;
        value += attack - 20 * caution * threat[y][x] - (s.players[s.self].hp == 1 ? 60 : 22) * conflict;
        /* Change the move/attack preference only in tactically relevant fights.
           Hash-based mixing is repeatable across tests and separate processes. */
        noise = seed ^ ((uint32_t)i + 1u) * 2246822519u;
        noise ^= noise >> 16; noise *= 3266489917u; noise ^= noise >> 13;
        if (nearest <= 2 && (i < 4 || attack > 0)) {
            value += ((double)(noise & 65535u) / 65535.0 - 0.5) * (style == 4 ? 65 : (style == 3 ? 35 : 25));
            if (style == 4 && i < 4 && (seed & 1u)) value += 15;
        }
        if (carrying && i < 4 && x == s.exit.x && y == s.exit.y) {
            if (s.players[s.self].hp == 2 || !threat[y][x]) value += 10000;
        }
        if (value > best) { best = value; result = (Command)((i / 4) * 4 + d); }
    }
    return result;
}



/* Broad behavioral hypotheses. These are not predictions of hidden commands:
   race, combat, defensive hold and evasive movement supplement the two known
   public-policy families. The same engine is used at EVERY spawn. */
static Command p5_general_policy(P5Map* map, const Snapshot* s, int role)
{
    const PlayerState* me = &s->players[s->self];
    Position goal = s->key, target, next;
    int occupied[MAP_MAX][MAP_MAX] = { 0 }, nearest = 1000, rival = -1, i, d, adjacent = 1;
    int current_distance = 1000, contenders = 0, goal_distance, ax, ay;
    double scores[12], best = -1e30, attack, risk, value;
    Command actions[12], result = COMMAND_ATTACK_UP;
    int count = 0;
    if (me->hp <= 0)return result;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        int distance;
        if (i == s->self || s->players[i].hp <= 0)continue;
        occupied[s->players[i].pos.y][s->players[i].pos.x] = 1;
        distance = p5_steps(map, me->pos, s->players[i].pos, s->key_owner == s->self);
        if (distance < nearest) { nearest = distance; rival = i; }
        if (s->key_owner < 0 && abs(s->players[i].pos.x - s->key.x) + abs(s->players[i].pos.y - s->key.y) == 1)++contenders;
    }
    if (s->key_owner == s->self) { goal = s->exit; adjacent = 0; }
    else if (s->key_owner >= 0)goal = s->players[s->key_owner].pos;
    else if (role == 1 && nearest <= 4 && rival >= 0)goal = s->players[rival].pos;
    if (role == 2 && s->key_owner != s->self) {
        /* Defenders already covering a route may stand and attack instead of
           obeying the goal-chasing assumption. Far defenders seek a cut-off. */
        int exit_steps = p5_steps(map, me->pos, s->exit, 1);
        int key_steps = p5_steps(map, me->pos, s->key, 1);
        if (exit_steps <= 4 || key_steps <= 2) { goal = me->pos; adjacent = 0; }
        else {
            Position p = s->key_owner >= 0 ? s->players[s->key_owner].pos : s->key;
            const int* exit_distance = p5_distances(map, s->exit, 1);
            int step, chosen = -1;
            double best_point = 1e30;
            for (step = 0; step < s->size * s->size; ++step) {
                int eta = p5_steps(map, me->pos, p, 0);
                double point = eta + 3.0 * abs(eta - step);
                if (s->terrain[p.y][p.x] != 'E' && point < best_point) { best_point = point; goal = p; adjacent = 0; }
                chosen = -1;
                for (d = 0; d < 4; ++d) {
                    next.x = p.x + p5_dx[d]; next.y = p.y + p5_dy[d];
                    if (p5_inside(s, next) && exit_distance[next.y * s->size + next.x] < exit_distance[p.y * s->size + p.x]) { chosen = d; break; }
                }
                if (chosen < 0)break; p.x += p5_dx[chosen]; p.y += p5_dy[chosen];
            }
        }
    }
    if (adjacent) {
        for (d = 0; d < 4; ++d) {
            target.x = goal.x + p5_dx[d]; target.y = goal.y + p5_dy[d];
            if (!p5_inside(s, target) || s->terrain[target.y][target.x] == '#' || (s->terrain[target.y][target.x] == 'E' && s->key_owner != s->self))continue;
            goal_distance = p5_steps(map, me->pos, target, s->key_owner == s->self);
            if (goal_distance < current_distance)current_distance = goal_distance;
        }
    }
    else current_distance = p5_steps(map, me->pos, goal, s->key_owner == s->self);
    for (i = 0; i < 12; ++i) {
        d = (i % 4 + s->self + s->turn % 4) % 4; target = me->pos; attack = 0; risk = 0;
        if (i < 4) {
            target.x += p5_dx[d]; target.y += p5_dy[d];
            if (!p5_inside(s, target) || s->terrain[target.y][target.x] == '#' || occupied[target.y][target.x])continue;
            if (s->terrain[target.y][target.x] == 'E' && s->key_owner != s->self)continue;
        }
        else if (i >= 8) {
            if (s->key_owner != -1 || me->pos.x + p5_dx[d] != s->key.x || me->pos.y + p5_dy[d] != s->key.y)continue;
            attack = contenders ? (role == 0 ? 65 : -20) : 130;
        }
        else {
            int j;
            for (j = 0; j < PLAYER_COUNT; ++j) {
                int hit; double weight;
                if (j == s->self || s->players[j].hp <= 0)continue;
                ax = s->players[j].pos.x - me->pos.x; ay = s->players[j].pos.y - me->pos.y;
                hit = d < 2 ? (ay == p5_dy[d] && abs(ax) <= 1) : (ax == p5_dx[d] && abs(ay) <= 1);
                weight = 25 + (s->players[j].hp == 1 ? 25 : 0) + (s->key_owner == j ? 50 : 0);
                attack += hit * weight * (role == 1 ? 1.8 : (role == 2 ? 1.3 : 0.65));
            }
            if (s->key_owner == s->self)attack *= 0.25;
        }
        goal_distance = current_distance;
        if (i < 4) {
            goal_distance = 1000;
            if (adjacent) {
                for (d = 0; d < 4; ++d) {
                    next.x = goal.x + p5_dx[d]; next.y = goal.y + p5_dy[d];
                    if (!p5_inside(s, next) || s->terrain[next.y][next.x] == '#' || (s->terrain[next.y][next.x] == 'E' && s->key_owner != s->self))continue;
                    ax = p5_steps(map, target, next, s->key_owner == s->self); if (ax < goal_distance)goal_distance = ax;
                }
            }
            else goal_distance = p5_steps(map, target, goal, s->key_owner == s->self);
        }
        for (d = 0; d < PLAYER_COUNT; ++d) {
            if (d == s->self || s->players[d].hp <= 0)continue;
            ax = abs(target.x - s->players[d].pos.x); ay = abs(target.y - s->players[d].pos.y);
            if (ax <= 1 && ay <= 1 && ax + ay)risk = 1;
        }
        value = -12 * goal_distance + attack - risk * (role == 3 ? (me->hp == 1 ? 70 : 28) : 8);
        if (i < 4 && s->key_owner == s->self && p5_same(target, s->exit) && (me->hp == 2 || !risk))value += 12000;
        d = (i % 4 + s->self + s->turn % 4) % 4;
        actions[count] = (Command)((i / 4) * 4 + d); scores[count++] = value;
        if (value > best) { best = value; result = actions[count - 1]; }
    }
    if (role == 3 && nearest <= 2) {
        /* Deterministic alternatives represent uncertainty, not a claim to
           know the seed of a genuinely stochastic opponent. */
        unsigned int phase = (unsigned int)s->turn * 747796405u + (unsigned int)s->self * 2891336453u;
        if ((phase & 3u) == 0)for (i = count - 1; i >= 0; --i)if (scores[i] >= best - 18) { result = actions[i]; break; }
    }
    return result;
}

/* [P6] 예측 보정: 충전 0이거나 열쇠를 든 상대는 공격하지 않는다고 본다.
   (규칙상 그 공격은 취소+피해 1이므로 정상적인 AI라면 이동해서 충전한다) */
static Command p6_fallback_move(P5Map* map, const Snapshot* s, int who)
{
    const PlayerState* p = &s->players[who];
    int d, j, best = 100000; Command result = COMMAND_UP;
    int carrying = s->key_owner == who;
    for (d = 0; d < 4; ++d) {
        Position q = { p->pos.x + p5_dx[d], p->pos.y + p5_dy[d] }; int v, taken = 0;
        if (!p5_inside(s, q) || s->terrain[q.y][q.x] == '#') continue;
        if (s->terrain[q.y][q.x] == 'E' && !carrying) continue;
        for (j = 0; j < PLAYER_COUNT; ++j)
            if (j != who && s->players[j].hp > 0 && p5_same(s->players[j].pos, q)) taken = 1;
        if (taken) continue;
        if (carrying) v = p5_steps(map, q, s->exit, 1);
        else if (s->key_owner < 0) v = p5_pickup_steps(map, s, q);
        else v = p5_steps(map, q, s->players[s->key_owner].pos, 0);
        if (v < best) { best = v; result = (Command)d; }
    }
    return result;
}

static void p6_fix_charge(P5Map* map, const Snapshot* s, Command commands[PLAYER_COUNT])
{
    int i;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        if (i == s->self || s->players[i].hp <= 0) continue;
        if (commands[i] >= 4 && commands[i] < 8 &&
            (s->players[i].attack_charge <= 0 || s->key_owner == i))
            commands[i] = p6_fallback_move(map, s, i);
    }
}

static void p5_hypothesis(P5Map* map, const Snapshot* s, int model, Command commands[PLAYER_COUNT])
{
    Snapshot view = *s; int i;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        view.self = i; commands[i] = COMMAND_ATTACK_UP;
        if (i == s->self || s->players[i].hp <= 0)continue;
        if (model == 0)commands[i] = p5_counter_model(&view);
        else if (model == 1)commands[i] = p5_model(&view);
        else commands[i] = p5_general_policy(map, &view, model - 2);
    }
    p6_fix_charge(map, s, commands); /* [P6] 충전 0 상대는 공격하지 않는다 */
}

/* Identify living opponents on the frontier of paths blocked by occupancy.
   A blocked key/exit triggers a siege objective instead of endless retreat. */
static int p5_reachable_goal(const Snapshot* s, Position start, int ignored, unsigned int* frontier)
{
    int occupied[MAP_MAX][MAP_MAX] = { 0 }, seen[MAP_MAX][MAP_MAX] = { 0 };
    Position queue[MAP_MAX * MAP_MAX]; int head = 0, tail = 0, i, d, reached = 0;
    unsigned int blockers = 0;
    for (i = 0; i < PLAYER_COUNT; ++i)if (i != s->self && i != ignored && s->players[i].hp > 0)occupied[s->players[i].pos.y][s->players[i].pos.x] = i + 1;
    queue[tail++] = start; seen[start.y][start.x] = 1;
    while (head < tail) {
        Position p = queue[head++];
        if ((s->key_owner == s->self && p5_same(p, s->exit)) ||
            (s->key_owner < 0 && abs(p.x - s->key.x) + abs(p.y - s->key.y) == 1) ||
            (s->key_owner >= 0 && s->key_owner != s->self && abs(p.x - s->players[s->key_owner].pos.x) + abs(p.y - s->players[s->key_owner].pos.y) == 1))reached = 1;
        for (d = 0; d < 4; ++d) {
            Position q = { p.x + p5_dx[d],p.y + p5_dy[d] };
            if (!p5_inside(s, q) || seen[q.y][q.x] || s->terrain[q.y][q.x] == '#' || (s->terrain[q.y][q.x] == 'E' && s->key_owner != s->self))continue;
            if (occupied[q.y][q.x]) { blockers |= 1u << (occupied[q.y][q.x] - 1); continue; }
            seen[q.y][q.x] = 1; queue[tail++] = q;
        }
    }
    if (frontier)*frontier = blockers;
    return reached;
}

static unsigned int p5_blockers(const Snapshot* s)
{
    unsigned int frontier = 0, useful = 0; int i;
    if (p5_reachable_goal(s, s->players[s->self].pos, -1, &frontier))return 0;
    /* Ignore unrelated enemies around the reachable room: prioritize a guard
       whose removal actually reconnects the room to the key/exit. */
    for (i = 0; i < PLAYER_COUNT; ++i)if (frontier & (1u << i))
        if (p5_reachable_goal(s, s->players[i].pos, i, NULL))useful |= 1u << i;
    return useful ? useful : frontier;
}

/* A stateless likelihood estimate: compare a short reconstruction from the
   public spawn state with the CURRENT observed state. It never assumes access
   to hidden past commands, and retains a floor for every hypothesis. */
static void p5_model_weights(P5Map* map, const Snapshot* root, unsigned int blockers, double weights[P5_MODELS])
{
    int model, i, step;
    for (model = 0; model < P5_MODELS; ++model) {
        weights[model] = model < 2 ? 1.2 : 1.0;
        if (root->turn > 1 && root->turn <= 7) {
            Snapshot replay = *root; double error = 0; int samples = 0;
            replay.turn = 1; replay.key = replay.key_start; replay.key_owner = -1;
            for (i = 0; i < PLAYER_COUNT; ++i) { replay.players[i].pos = replay.players[i].spawn; replay.players[i].hp = MAX_HP; replay.players[i].deaths = 0; replay.players[i].rest = 0; }
            for (step = 1; step < root->turn; ++step) {
                Command commands[PLAYER_COUNT]; int cancelled, winner;
                p5_hypothesis(map, &replay, model, commands);
                commands[root->self] = p5_general_policy(map, &replay, 0);
                winner = p5_simulate(&replay, commands, &cancelled);
                if (winner >= 0)break;
                p5_next_turn(&replay);
            }
            for (i = 0; i < PLAYER_COUNT; ++i) {
                if (i == root->self)continue;
                error += p5_steps(map, root->players[i].pos, replay.players[i].pos, 0);
                error += 2 * abs(root->players[i].hp - replay.players[i].hp); ++samples;
            }
            error /= samples ? samples : 1;
            weights[model] = 0.2 + 3.0 / (1.0 + error * error);
        }
        if (blockers && root->turn >= 12 && model == 4)weights[model] *= 3.0;
        if (root->key_owner >= 0 && model == 5 && root->players[root->key_owner].hp == 1)weights[model] *= 1.5;
    }
}

static int p5_memory_load(const char* path, const Snapshot* root, P5Memory* memory)
{
    FILE* file; int ok, i;
    memset(memory, 0, sizeof(*memory));
    if (root->turn <= 1 || !path[0])return 0;
    file = fopen(path, "rb"); if (!file)return 0;
    ok = fread(memory, sizeof(*memory), 1, file) == 1; fclose(file);
    if (!ok || memory->magic != UINT32_C(0x50414D31) || memory->observed.size != root->size ||
        memory->observed.self != root->self || memory->observed.turn<1 || memory->observed.turn>root->turn ||
        memory->observed.key_owner < -1 || memory->observed.key_owner >= PLAYER_COUNT ||
        memory->action < 0 || memory->action >= COMMAND_COUNT || memory->trail_count < 0 || memory->trail_count>8 ||
        memory->stagnation < 0 || memory->stagnation>10000 || memory->best_distance < 0 || memory->best_distance>1000 ||
        memory->tactic<P5_PLAN_NONE || memory->tactic>P5_PLAN_INTERCEPT || memory->target < -1 || memory->target >= PLAYER_COUNT ||
        memory->until<0 || memory->until>memory->observed.turn + 6 || memory->cooldown<0 || memory->cooldown>memory->observed.turn + 6 ||
        memory->plan_start<0 || memory->plan_start>memory->observed.turn || memory->plan_progress<0 || memory->plan_progress>memory->observed.turn ||
        memory->last_eta < 0 || memory->last_eta>1000 || memory->breaker < 0 || memory->breaker>1 ||
        !p5_inside(root, memory->observed.key) || !p5_same(memory->observed.key_start, root->key_start) ||
        !p5_same(memory->observed.exit, root->exit) || memcmp(memory->observed.terrain, root->terrain, sizeof(root->terrain)))return 0;
    for (i = 0; i < PLAYER_COUNT; ++i)
        if (memory->stationary[i] < 0 || memory->stationary[i]>10000 || !p5_inside(root, memory->observed.players[i].pos) || !p5_same(memory->observed.players[i].spawn, root->players[i].spawn) ||
            memory->observed.players[i].hp<0 || memory->observed.players[i].hp>MAX_HP)return 0;
    for (i = 0; i < P5_MODELS; ++i)if (!(memory->belief[i] >= 0 && memory->belief[i] <= 1))return 0;
    for (i = 0; i < memory->trail_count; ++i)if (!p5_inside(root, memory->trail[i]))return 0;
    if (memory->tactic != P5_PLAN_NONE && (!p5_inside(root, memory->waypoint) || !p5_inside(root, memory->aim)))return 0;
    if (memory->observed.turn == root->turn && memcmp(&memory->observed, root, sizeof(*root)))return 0;
    return 1;
}

static void p5_observe(P5Map* map, const Snapshot* root, P5Memory* memory, int valid, double weights[P5_MODELS])
{
    int i, model, consecutive = valid && memory->observed.turn + 1 == root->turn, metric;
    double sum = 0;
    if (root->key_owner == root->self)metric = p5_steps(map, root->players[root->self].pos, root->exit, 1);
    else if (root->key_owner < 0)metric = p5_pickup_steps(map, root, root->players[root->self].pos);
    else metric = p5_steps(map, root->players[root->self].pos, root->players[root->key_owner].pos, 0);
    if (consecutive) {
        int changed = root->key_owner != memory->observed.key_owner ||
            (root->key_owner < 0 && !p5_same(root->key, memory->observed.key));
        int progress = changed;
        /* [P11] 남이 맞은 것은 내 진척이 아니다(6인 난전에서 정체 카운트가 계속 0으로 되돌아가던 문제) */
        /* A return from B to A is not new progress if A was already reached. */
        if (changed || metric < memory->best_distance) { memory->best_distance = metric; progress = 1; }
        if (progress)memory->stagnation = 0; else if (memory->stagnation < 10000)++memory->stagnation;
        for (model = 0; model < P5_MODELS; ++model) {
            Snapshot predicted = memory->observed; Command commands[PLAYER_COUNT];
            double error = 0; int cancelled, winner;
            p5_hypothesis(map, &predicted, model, commands); commands[root->self] = (Command)memory->action;
            winner = p5_simulate(&predicted, commands, &cancelled); p5_next_turn(&predicted);
            for (i = 0; i < PLAYER_COUNT; ++i) {
                if (i != root->self)error += p5_steps(map, predicted.players[i].pos, root->players[i].pos, 0);
                error += (i == root->self ? 4 : 2) * abs(predicted.players[i].hp - root->players[i].hp);
                error += 2.0 * (predicted.players[i].deaths != root->players[i].deaths);
            }
            error += 3.0 * (predicted.key_owner != root->key_owner) + 4.0 * (winner >= 0);
            error /= PLAYER_COUNT;
            weights[model] = (0.8 * memory->belief[model] + 0.2 / P5_MODELS) / (1 + error * error); sum += weights[model];
        }
        if (sum > 0)for (model = 0; model < P5_MODELS; ++model)weights[model] = 0.025 + 0.85 * weights[model] / sum;
    }
    if (valid && !consecutive)for (model = 0; model < P5_MODELS; ++model)
        weights[model] = 0.5 * memory->belief[model] + 0.5 / P5_MODELS;
    if (!consecutive || memory->observed.players[root->self].deaths != root->players[root->self].deaths) {
        memory->trail_count = 0; memory->stagnation = 0; memory->best_distance = metric;
        memory->tactic = P5_PLAN_NONE; memory->target = -1; memory->until = memory->cooldown = 0;
    }
    for (i = 0; i < PLAYER_COUNT; ++i) {
        if (consecutive && root->players[i].hp > 0 && memory->observed.players[i].hp > 0 &&
            root->players[i].deaths == memory->observed.players[i].deaths &&
            p5_same(root->players[i].pos, memory->observed.players[i].pos)) {
            if (memory->stationary[i] < 10000)++memory->stationary[i];
        }
        else memory->stationary[i] = 0;
    }
    if (memory->trail_count == 8) { for (i = 1; i < 8; ++i)memory->trail[i - 1] = memory->trail[i]; --memory->trail_count; }
    memory->trail[memory->trail_count++] = root->players[root->self].pos;
    sum = 0; for (model = 0; model < P5_MODELS; ++model)sum += weights[model];
    for (model = 0; model < P5_MODELS; ++model)memory->belief[model] = weights[model] / sum;
}

static void p5_memory_save(const char* path, const Snapshot* root, Command action, P5Memory* memory)
{
    FILE* file; if (!path[0])return;
    memory->magic = UINT32_C(0x50414D31); memory->observed = *root; memory->action = action;
    file = fopen(path, "wb"); if (!file)return;
    fwrite(memory, sizeof(*memory), 1, file); fclose(file);
}

static int p5_fan_covers(Position from, Command action, Position cell)
{
    int d = (int)action - 4, ax = cell.x - from.x, ay = cell.y - from.y;
    if (d < 0 || d >= 4)return 0;
    return d < 2 ? (ay == p5_dy[d] && abs(ax) <= 1) : (ax == p5_dx[d] && abs(ay) <= 1);
}

static int p5_free_post(const Snapshot* s, Position p)
{
    int i;
    if (!p5_inside(s, p) || s->terrain[p.y][p.x] == '#' || s->terrain[p.y][p.x] == 'E')return 0;
    for (i = 0; i < PLAYER_COUNT; ++i)
        if (i != s->self && s->players[i].hp > 0 && p5_same(p, s->players[i].pos))return 0;
    return 1;
}

static int p5_near_threats(const Snapshot* s, Position p)
{
    int i, count = 0;
    for (i = 0; i < PLAYER_COUNT; ++i)if (i != s->self && s->players[i].hp > 0 &&
        abs(p.x - s->players[i].pos.x) <= 1 && abs(p.y - s->players[i].pos.y) <= 1)++count;
    return count;
}

static int p5_post_exits(const Snapshot* s, Position p, int* safe)
{
    int d, count = 0; *safe = 0;
    for (d = 0; d < 4; ++d) {
        Position q = { p.x + p5_dx[d],p.y + p5_dy[d] };
        if (!p5_free_post(s, q))continue; ++count; if (!p5_near_threats(s, q))++*safe;
    }
    return count;
}

static int p5_battle_count(P5Map* map, const Snapshot* s)
{
    int i, j, count = 0;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        if (i == s->self || s->players[i].hp <= 0 || p5_steps(map, s->players[i].pos, s->key, 0) > 3)continue;
        for (j = 0; j < PLAYER_COUNT; ++j)
            if (j != i && j != s->self && s->players[j].hp > 0 && p5_steps(map, s->players[j].pos, s->key, 0) <= 3 &&
                abs(s->players[i].pos.x - s->players[j].pos.x) <= 2 && abs(s->players[i].pos.y - s->players[j].pos.y) <= 2)break;
        if (j < PLAYER_COUNT)++count;
    }
    return count;
}

static int p5_precarrier_eta(P5Map* map, const Snapshot* s, int leader, Position aim)
{
    int d, best = 1000;
    if (leader < 0 || s->players[leader].hp <= 0)return best;
    for (d = 0; d < 4; ++d) {
        Position p = { s->key.x + p5_dx[d],s->key.y + p5_dy[d] }; int eta;
        if (!p5_inside(s, p) || s->terrain[p.y][p.x] == '#' || s->terrain[p.y][p.x] == 'E')continue;
        eta = p5_steps(map, s->players[leader].pos, p, 0) + 1 + p5_steps(map, p, aim, 1);
        if (eta < best)best = eta;
    }
    return best;
}

static int p5_plan_eta(P5Map* map, const Snapshot* s, const P5Memory* memory)
{
    if (s->key_owner >= 0 && s->key_owner != s->self)
        return p5_steps(map, s->players[s->key_owner].pos, memory->aim, 1);
    if (s->key_owner < 0 && memory->target >= 0 && s->players[memory->target].hp>0)
        return p5_precarrier_eta(map, s, memory->target, memory->aim);
    return 1000;
}

static int p5_plan_relevant(P5Map* map, const Snapshot* s, const P5Memory* memory)
{
    int eta, ours;
    if (memory->tactic == P5_PLAN_NONE || s->turn > memory->until || s->key_owner == s->self ||
        !p5_free_post(s, memory->waypoint) || s->players[s->self].hp <= 0)return 0;
    if (s->players[s->self].hp == 1 && p5_near_threats(s, memory->waypoint))return 0;
    if (memory->tactic == P5_PLAN_SKIRMISH)
        return s->key_owner < 0 && s->players[s->self].hp == 2 && p5_battle_count(map, s) >= 2 &&
        memory->target >= 0 && s->players[memory->target].hp>0 &&
        p5_steps(map, s->players[s->self].pos, memory->waypoint, 0) <= 4;
    if (s->key_owner < 0 || memory->target < 0 || s->players[memory->target].hp <= 0 || s->key_owner != memory->target)return 0;
    eta = p5_plan_eta(map, s, memory); ours = p5_steps(map, s->players[s->self].pos, memory->waypoint, 0);
    if (eta > 10 || (eta == 0 ? ours != 0 : ours + 1 > eta))return 0;
    if (s->key_owner >= 0) {
        Position carrier = s->players[s->key_owner].pos;
        int left = p5_steps(map, carrier, s->exit, 1), post_left = p5_steps(map, memory->aim, s->exit, 1);
        if (left + 1 < post_left || eta + post_left > left + 2)return 0;
    }
    return 1;
}

/* Empty attacks covering a live tactical approach are legal space-holding,
   not failed attacks. Expired, bypassed and unoccupied approaches do not qualify. */
static int p5_holding_attack(P5Map* map, const Snapshot* s, const P5Memory* memory, Command action)
{
    if (!p5_same(s->players[s->self].pos, memory->waypoint) ||
        !p5_fan_covers(memory->waypoint, action, memory->aim) || !p5_plan_relevant(map, s, memory))return 0;
    return memory->tactic == P5_PLAN_SKIRMISH || p5_plan_eta(map, s, memory) <= 5;
}

static int p5_skirmish_post(P5Map* map, const Snapshot* s, P5Memory* plan)
{
    Position me = s->players[s->self].pos; double best = -1e30; int x, y, i, d, found = 0;
    for (y = 0; y < s->size; ++y)for (x = 0; x < s->size; ++x) {
        Position p = { x,y }, aim = { 0,0 }; int safe, exits, eta, threats, target = -1; double fan_best = 0;
        if (abs(x - me.x) + abs(y - me.y) > 4 || p5_same(p, s->key) || !p5_free_post(s, p))continue;
        eta = p5_steps(map, me, p, 0); if (eta > 4)continue;
        exits = p5_post_exits(s, p, &safe); threats = p5_near_threats(s, p);
        if (exits < 2 || safe < 1 || threats>2)continue;
        for (d = 0; d < 4; ++d) {
            double fan = 0; int victim = -1;
            for (i = 0; i < PLAYER_COUNT; ++i) {
                if (i == s->self || s->players[i].hp <= 0 || p5_steps(map, s->players[i].pos, s->key, 0) > 3)continue;
                if (p5_fan_covers(p, (Command)(4 + d), s->players[i].pos)) {
                    fan += s->players[i].hp == 1 ? 1.8 : 1.0;
                    if (victim < 0 || s->players[i].hp < s->players[victim].hp)victim = i;
                }
            }
            if (fan > fan_best) { fan_best = fan; target = victim; aim = s->players[victim].pos; }
        }
        if (target >= 0) {
            double score = 55 * fan_best + 18 * safe - 22 * threats - 18 * eta - 2 * p5_steps(map, p, s->exit, 1);
            if (score > best) { best = score; plan->waypoint = p; plan->aim = aim; plan->target = target; found = 1; }
        }
    }
    return found;
}

static int p5_intercept_coverage(P5Map* map, const Snapshot* s, Position post, Position hit)
{
    int a, d, best = 0, left = p5_steps(map, hit, s->exit, 1);
    for (a = 4; a < 8; ++a) {
        int cells = 0;
        if (!p5_fan_covers(post, (Command)a, hit))continue;
        for (d = 0; d < 4; ++d) {
            Position q = { hit.x + p5_dx[d],hit.y + p5_dy[d] };
            if (p5_inside(s, q) && s->terrain[q.y][q.x] != '#' &&
                p5_steps(map, q, s->exit, 1) == left - 1 && p5_fan_covers(post, (Command)a, q))++cells;
        }
        if (p5_fan_covers(post, (Command)a, s->exit))++cells;
        if (cells > best)best = cells;
    }
    return best;
}

static int p5_intercept_post(P5Map* map, const Snapshot* s, const double weights[P5_MODELS], int leader, P5Memory* plan)
{
    Position origin = s->key, me = s->players[s->self].pos;
    int delay = 0, hp = 2, x, y, i, d, found = 0; double best = -1e30, votes[4] = { 0.15,0.15,0.15,0.15 };
    if (s->key_owner >= 0) {
        leader = s->key_owner; origin = s->players[leader].pos; hp = s->players[leader].hp;
        for (i = 0; i < P5_MODELS; ++i) {
            Command commands[PLAYER_COUNT]; p5_hypothesis(map, s, i, commands);
            if (commands[leader] >= 0 && commands[leader] < 4)votes[commands[leader]] += weights[i];
        }
    }
    else {
        int best_pick = 10000;
        if (leader < 0)return 0;
        hp = s->players[leader].hp; delay = p5_pickup_steps(map, s, s->players[leader].pos) + 1;
        for (d = 0; d < 4; ++d) {
            Position p = { s->key.x + p5_dx[d],s->key.y + p5_dy[d] }; int cost;
            if (!p5_inside(s, p) || s->terrain[p.y][p.x] == '#' || s->terrain[p.y][p.x] == 'E')continue;
            cost = 10 * p5_steps(map, s->players[leader].pos, p, 0) + p5_steps(map, p, s->exit, 1);
            if (cost < best_pick) { best_pick = cost; origin = p; }
        }
    }
    for (y = 0; y < s->size; ++y)for (x = 0; x < s->size; ++x) {
        Position hit = { x,y }; int arrival, left = p5_steps(map, origin, s->exit, 1), remaining, eta;
        double support = 0;
        if (s->terrain[y][x] == '#')continue;
        arrival = p5_steps(map, origin, hit, 1); remaining = p5_steps(map, hit, s->exit, 1);
        if (arrival + delay > 10 || arrival + remaining != left || (hp == 2 && remaining < 2))continue;
        eta = s->key_owner >= 0 ? arrival : p5_precarrier_eta(map, s, leader, hit);
        if (eta > 10)continue;
        if (s->key_owner >= 0 && arrival > 0) {
            for (d = 0; d < 4; ++d) {
                Position q = { origin.x + p5_dx[d],origin.y + p5_dy[d] };
                if (p5_inside(s, q) && s->terrain[q.y][q.x] != '#' && p5_steps(map, q, hit, 1) == arrival - 1)support += votes[d];
            }
        }
        else support = 1;
        for (i = -1; i <= 1; ++i)for (d = -1; d <= 1; ++d) {
            Position post = { x + i,y + d }; int ours, safe, exits, threats; double score;
            if ((i == 0 && d == 0) || !p5_free_post(s, post))continue;
            ours = p5_steps(map, me, post, 0);
            if (ours > 6 || (eta == 0 ? ours != 0 : ours + 1 > eta))continue;
            threats = p5_near_threats(s, post); if (s->players[s->self].hp == 1 && threats)continue;
            exits = p5_post_exits(s, post, &safe); if (exits < 2)continue;
            score = 35 * support - 14 * ours - 4 * (eta - ours) + 8 * safe - 22 * threats +
                12 * p5_intercept_coverage(map, s, post, hit);
            if (score > best) { best = score; plan->waypoint = post; plan->aim = hit; plan->target = leader; found = 1; }
        }
    }
    return found;
}


/* 칸 p의 상하좌우 중 벽이 아닌 칸의 수. 2이면 폭 1칸 통로(길목)이다. */
static int p5x_floor_neighbors(const Snapshot* s, Position p)
{
    int d, n = 0;
    for (d = 0; d < 4; ++d) {
        Position q = { p.x + p5_dx[d], p.y + p5_dy[d] };
        if (p5_inside(s, q) && s->terrain[q.y][q.x] != '#') ++n;
    }
    return n;
}

/* 규칙 기반 행동에 쓰는 작은 보조 함수들. */
static int p5x_dx(int d) { return p5_dx[d]; }
static int p5x_dy(int d) { return p5_dy[d]; }
/* 칸 p에 살아 있는 상대가 서 있는가. */
static int p5x_occupied(const Snapshot* s, Position p)
{
    int i;
    for (i = 0; i < PLAYER_COUNT; ++i) if (i != s->self && s->players[i].hp > 0 && p5_same(s->players[i].pos, p)) return 1;
    return 0;
}
/* 칸 p 기준 체비셰프 거리 r 이내의 살아 있는 상대 수. r=1이면 "이번 턴에 p를 때릴 수 있는 상대 수"다. */
static int p5x_enemies_near(const Snapshot* s, Position p, int r)
{
    int i, n = 0;
    for (i = 0; i < PLAYER_COUNT; ++i)
        if (i != s->self && s->players[i].hp > 0 && abs(s->players[i].pos.x - p.x) <= r && abs(s->players[i].pos.y - p.y) <= r) ++n;
    return n;
}

/* 모든 길목: 열쇠 시작점->출구 최단경로 위의 폭 1칸 통로. */
static int p5x_gates(P5Map* map, const Snapshot* s, Position* out, int cap)
{
    int L = p5_steps(map, s->key_start, s->exit, 1), x, y, n = 0;
    for (y = 0; y < s->size && n < cap; ++y) for (x = 0; x < s->size && n < cap; ++x) {
        Position c = { x, y };
        if (s->terrain[y][x] == '#' || s->terrain[y][x] == 'E' || p5_same(c, s->key_start)) continue;
        if (p5x_floor_neighbors(s, c) != 2) continue;
        if (p5_steps(map, s->key_start, c, 1) + p5_steps(map, c, s->exit, 1) != L) continue;
        out[n++] = c;
    }
    return n;
}

static void p5_update_plan(P5Map* map, const Snapshot* root, const double weights[P5_MODELS], P5Memory* memory)
{
    P5Memory prior = *memory; int i, leader = -1, rival = 1000, ours, battle, found = 0;
    memory->tactic = P5_PLAN_NONE; memory->target = -1; memory->until = 0;
    if (root->key_owner == root->self)return;
    ours = p5_pickup_steps(map, root, root->players[root->self].pos);
    for (i = 0; i < PLAYER_COUNT; ++i)if (i != root->self && root->players[i].hp > 0) {
        int eta = p5_pickup_steps(map, root, root->players[i].pos);
        if (eta < rival) { rival = eta; leader = i; }
    }
    if (root->key_owner < 0 && ours < rival)return; /* Do not abandon a winning key race. */
    battle = root->key_owner < 0 ? p5_battle_count(map, root) : 0;
    if (p5_plan_relevant(map, root, &prior)) {
        int eta = p5_plan_eta(map, root, &prior);
        if (prior.tactic == P5_PLAN_INTERCEPT) {
            if (eta < prior.last_eta)prior.plan_progress = root->turn;
            if (p5_same(root->players[root->self].pos, prior.waypoint) && root->turn - prior.plan_progress >= 5) {
                memory->cooldown = root->turn + 3; return;
            }
            prior.last_eta = eta;
        }
        memory->tactic = prior.tactic; memory->target = prior.target; memory->waypoint = prior.waypoint; memory->aim = prior.aim;
        memory->until = prior.until; memory->plan_start = prior.plan_start; memory->plan_progress = prior.plan_progress; memory->last_eta = prior.last_eta;
        return;
    }
    if (root->key_owner < 0 && root->players[root->self].hp == 2 && battle >= 2 && ours <= 5) {
        found = p5_skirmish_post(map, root, memory); if (found)memory->tactic = P5_PLAN_SKIRMISH;
    }
    /* Do not camp for a guessed future winner of an unresolved key fight.
       Lock interception only after the public snapshot identifies a carrier. */
    if (!found && root->turn > memory->cooldown && root->key_owner >= 0) {
        found = p5_intercept_post(map, root, weights, leader, memory); if (found)memory->tactic = P5_PLAN_INTERCEPT;
    }
    if (found) {
        memory->until = root->turn + (memory->tactic == P5_PLAN_SKIRMISH ? 3 : 4);
        memory->plan_start = root->turn; memory->plan_progress = root->turn; memory->last_eta = p5_plan_eta(map, root, memory);
        if (prior.tactic == memory->tactic && prior.target == memory->target && p5_same(prior.waypoint, memory->waypoint)) {
            memory->plan_start = prior.plan_start; memory->plan_progress = prior.plan_progress;
            if (memory->last_eta < prior.last_eta)memory->plan_progress = root->turn;
        }
    }
}

static double p5_plan_value(P5Map* map, const Snapshot* s, const Snapshot* root, const P5Memory* memory)
{
    int i, eta; double value = 0;
    if (!p5_plan_relevant(map, s, memory))return 0;
    eta = p5_steps(map, s->players[s->self].pos, memory->waypoint, 0);
    value -= (memory->tactic == P5_PLAN_SKIRMISH ? 35 : 50) * eta;
    if (eta == 0)value += 60;
    if (memory->tactic == P5_PLAN_SKIRMISH) {
        for (i = 0; i < PLAYER_COUNT; ++i) {
            if (i == s->self || root->players[i].hp <= 0 || p5_steps(map, root->players[i].pos, root->key, 0) > 3)continue;
            if (s->players[i].hp <= 0)value += 160;
            else if (p5_steps(map, s->players[i].pos, root->key, 0) <= 4)value += 100 * (root->players[i].hp - s->players[i].hp);
        }
    }
    else if (eta + 1 <= p5_plan_eta(map, s, memory))value += 80;
    return value;
}

/* Persistent public observations identify guards. Cache weighted escape paths
   once per decision; the joint simulator still decides whether to fight. */
static void p5_escape_routes(P5Map* map, const Snapshot* s, const P5Memory* memory)
{
    int i, x, y, d, step, used[MAP_MAX * MAP_MAX] = { 0 }, danger[MAP_MAX * MAP_MAX] = { 0 };
    int blocked[MAP_MAX * MAP_MAX] = { 0 };
    map->guards = 0;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        Position p = s->players[i].pos;
        if (i == s->self || s->players[i].hp <= 0 || s->key_owner == i || memory->stationary[i] < 3 ||
            p5_steps(map, p, s->exit, 1)>5)continue;
        map->guards |= 1u << i; blocked[p.y * s->size + p.x] = 1;
        for (y = p.y - 1; y <= p.y + 1; ++y)for (x = p.x - 1; x <= p.x + 1; ++x) {
            Position q = { x,y };
            if (p5_inside(s, q) && !p5_same(q, p))danger[y * s->size + x] = 1;
        }
    }
    for (i = 0; i < map->cells; ++i)map->escape_cost[i] = P5_INF;
    map->escape_cost[s->exit.y * s->size + s->exit.x] = 0;
    for (step = 0; step < map->cells; ++step) {
        int best = P5_INF, at = -1;
        for (i = 0; i < map->cells; ++i)if (!used[i] && map->escape_cost[i] < best) { best = map->escape_cost[i]; at = i; }
        if (at < 0)break; used[at] = 1;
        for (d = 0; d < 4; ++d) {
            x = at % s->size + p5_dx[d]; y = at / s->size + p5_dy[d];
            if (x < 0 || y < 0 || x >= s->size || y >= s->size || s->terrain[y][x] == '#')continue;
            i = y * s->size + x; if (blocked[i])continue;
            {
                int cost = best + 1 + 3 * danger[at];
                if (cost < map->escape_cost[i])map->escape_cost[i] = cost;
            }
        }
    }
}

static double p5_escape_value(P5Map* map, const Snapshot* s, const Snapshot* root)
{
    int i, d, excess = 1000, live = 0; double value = 0;
    if (!map->guards || s->players[s->self].hp <= 0)return 0;
    for (i = 0; i < PLAYER_COUNT; ++i)if (map->guards & (1u << i)) {
        if (s->players[i].hp > 0 && p5_same(s->players[i].pos, root->players[i].pos)) {
            ++live; value += 180 * (root->players[i].hp - s->players[i].hp);
        }
        else value += 300;
    }
    if (!live)return value;
    if (s->key_owner == s->self) {
        Position p = s->players[s->self].pos;
        excess = map->escape_cost[p.y * s->size + p.x] - p5_steps(map, p, s->exit, 1);
    }
    else if (s->key_owner < 0) {
        for (d = 0; d < 4; ++d) {
            Position p = { s->key.x + p5_dx[d],s->key.y + p5_dy[d] }; int cost;
            if (!p5_inside(s, p) || s->terrain[p.y][p.x] == '#' || s->terrain[p.y][p.x] == 'E')continue;
            cost = map->escape_cost[p.y * s->size + p.x] - p5_steps(map, p, s->exit, 1);
            if (cost < excess)excess = cost;
        }
    }
    else return 0; /* An escaping rival takes priority over clearing a post. */
    if (excess < 0)excess = 0; if (excess > 12)excess = 12;
    value -= excess * (s->key_owner == s->self ? 30 : 12) * live;
    return value;
}

static double p5_evaluate(P5Map* map, const P5Node* node, const Snapshot* root, unsigned int blockers, int reset)
{
    const Snapshot* s = &node->state; const PlayerState* me = &s->players[s->self];
    double value; int i, steps, rival = 1000, cleared = 0;
    if (node->winner >= 0)return node->winner == s->self ? 12000 - node->cost : -12000;
    value = (blockers ? 250 : 450) * me->hp - (reset ? 80.0 : (blockers ? 550.0 : 1400.0)) * (me->deaths - root->players[s->self].deaths);
    if (me->hp <= 0)value -= reset ? 50 : (blockers ? 650 : 2200);
    for (i = 0; i < PLAYER_COUNT; ++i) {
        if (i == s->self)continue;
        value -= 65 * s->players[i].hp;
        if (blockers & (1u << i)) {
            int window = p5_steps(map, root->players[i].spawn, root->players[i].pos, 0) -
                p5_steps(map, root->players[root->self].spawn, root->players[i].pos, 0);
            double leverage = 500 + 40.0 * window;
            if (leverage < 200)leverage = 200; if (leverage > 1000)leverage = 1000;
            value += leverage * (root->players[i].hp - s->players[i].hp);
            if (s->players[i].hp <= 0 || p5_steps(map, s->players[i].pos, root->players[i].pos, 0) > 1) {
                /* A guard respawning away from its post is still dislodged,
                   even if it has recovered HP. Reward the real opening. */
                value += (0.7 + s->players[i].hp) * leverage; cleared = 1;
            }
        }
    }
    if (s->key_owner == s->self) {
        steps = p5_steps(map, me->pos, s->exit, 1); value += 2900 - 85 * steps;
    }
    else if (s->key_owner < 0) {
        int best_trip = 100000, d;
        steps = p5_pickup_steps(map, s, me->pos); value -= 65 * steps;
        for (i = 0; i < PLAYER_COUNT; ++i) {
            int eta;
            if (i == s->self || s->players[i].hp <= 0)continue;
            eta = p5_pickup_steps(map, s, s->players[i].pos); if (eta < rival)rival = eta;
        }
        /* 확실히 앞선 열쇠 경쟁은 안전한 2등보다 우승으로 연결될 가능성이
           높다. 한 턴 안에 선점할 수 있으면 적극적으로 유지한다. */
        if (me->hp > 0 && steps < rival && steps <= 1)value += 1100 * p6_pick_scale; /* [P7] 탈출 가능성으로 조정 */
        for (d = 0; d < 4; ++d) {
            Position p = { s->key.x + p5_dx[d],s->key.y + p5_dy[d] }; int trip;
            if (!p5_inside(s, p) || s->terrain[p.y][p.x] == '#' || s->terrain[p.y][p.x] == 'E')continue;
            trip = 3 * p5_steps(map, me->pos, p, 0) + p5_steps(map, p, s->exit, 1); if (trip < best_trip)best_trip = trip;
        }
        value -= 8 * best_trip;
    }
    else {
        Position carrier = s->players[s->key_owner].pos;
        {
            int exit_steps = p5_steps(map, carrier, s->exit, 1);
            value -= 1050 + 30 * p5_steps(map, me->pos, carrier, 0);
            value += 30 * exit_steps - 130 * s->players[s->key_owner].hp;
            /* 탈출 직전의 소유자는 일반 추격보다 훨씬 긴급하다. */
            if (exit_steps <= 1)value -= 5000;
            else if (exit_steps <= 3)value -= 2500;
            else if (exit_steps <= 5)value -= 1200;
        }
    }
    if (blockers && me->hp > 0) {
        int closest = 1000;
        for (i = 0; i < PLAYER_COUNT; ++i)if ((blockers & (1u << i)) && s->players[i].hp > 0) {
            steps = p5_steps(map, me->pos, s->players[i].pos, s->key_owner == s->self); if (steps < closest)closest = steps;
        }
        if (closest < 1000)value -= 35 * closest;
        if (cleared && p5_reachable_goal(s, me->pos, -1, NULL))value += 1000;
    }
    return value - node->cost;
}

/* Up to two replies per relevant opponent: a fan hitting the destination,
   a duplicate move claim or competing pickup, plus its nominal command.
   Joint deviations of two rivals are resolved TOGETHER, including HP1 exits. */
static void p5_root_uncertainty(P5Map* map, const Snapshot* root, const double weights[P5_MODELS], double risk[COMMAND_COUNT], int fatal[COMMAND_COUNT])
{
    int action, model, j, k;
    Command forecasts[P5_MODELS][PLAYER_COUNT];
    for (model = 0; model < P5_MODELS; ++model)p5_hypothesis(map, root, model, forecasts[model]);
    for (action = 0; action < COMMAND_COUNT; ++action) {
        double damage_sum = 0, fatal_sum = 0, cancel_sum = 0, total = 0;
        fatal[action] = 0;
        for (model = 0; model < P5_MODELS; ++model) {
            Command commands[PLAYER_COUNT], replies[2][3]; int enemies[2], counts[2] = { 1,1 }, found = 0;
            Position destination = root->players[root->self].pos;
            memcpy(commands, forecasts[model], sizeof(commands)); commands[root->self] = (Command)action;
            if (action < 4) { destination.x += p5_dx[action]; destination.y += p5_dy[action]; }
            for (j = 0; j < PLAYER_COUNT; ++j) {
                int d, n = 1, closer = 0, other, distance; Position p;
                if (j == root->self || root->players[j].hp <= 0 || found >= 2)continue;
                p = root->players[j].pos;
                if (abs(p.x - destination.x) + abs(p.y - destination.y) > 3 &&
                    !(action >= 8 && action < 12 && abs(p.x - root->key.x) + abs(p.y - root->key.y) == 1))continue;
                distance = abs(p.x - destination.x) + abs(p.y - destination.y);
                for (other = 0; other < PLAYER_COUNT; ++other) {
                    int qdistance;
                    if (other == root->self || other == j || root->players[other].hp <= 0)continue;
                    qdistance = abs(root->players[other].pos.x - destination.x) + abs(root->players[other].pos.y - destination.y);
                    if (qdistance < distance || (qdistance == distance && other < j))++closer;
                }
                if (closer >= 2)continue;
                enemies[found] = j; replies[found][0] = commands[j];
                for (d = 0; d < 4 && n < 3; ++d) {
                    int ax = destination.x - p.x, ay = destination.y - p.y;
                    int hit = d < 2 ? (ay == p5_dy[d] && abs(ax) <= 1) : (ax == p5_dx[d] && abs(ay) <= 1);
                    if (hit && (Command)(4 + d) != commands[j]) { replies[found][n++] = (Command)(4 + d); break; }
                }
                for (d = 0; d < 4 && n < 3; ++d) {
                    Position q = { p.x + p5_dx[d],p.y + p5_dy[d] }; Command alternative = (Command)d;
                    int useful = action < 4 && p5_same(q, destination);
                    if (action >= 8 && action < 12 && root->key_owner < 0 && p5_same(q, root->key)) { alternative = (Command)(8 + d); useful = 1; }
                    if (useful && p5_inside(root, q) && root->terrain[q.y][q.x] != '#' &&
                        !(alternative < 4 && p5_same(q, root->exit) && root->key_owner != j) && alternative != commands[j]) {
                        replies[found][n++] = alternative; break;
                    }
                }
                counts[found] = n; ++found;
            }
            for (j = 0; j < counts[0]; ++j)for (k = 0; k < counts[1]; ++k) {
                Snapshot after = *root; int cancelled, winner; double weight = weights[model] * (j == 0 ? 0.7 : 0.15) * (k == 0 ? 0.7 : 0.15);
                Command saved0 = COMMAND_ATTACK_UP, saved1 = COMMAND_ATTACK_UP;
                if (found > 0) { saved0 = commands[enemies[0]]; commands[enemies[0]] = replies[0][j]; }
                if (found > 1) { saved1 = commands[enemies[1]]; commands[enemies[1]] = replies[1][k]; }
                winner = p5_simulate(&after, commands, &cancelled); (void)winner;
                total += weight;
                if (after.players[root->self].hp < root->players[root->self].hp)damage_sum += weight;
                if (root->players[root->self].hp > 0 && after.players[root->self].hp <= 0) { fatal_sum += weight; fatal[action] = 1; }
                if (cancelled)cancel_sum += weight;
                if (found > 0)commands[enemies[0]] = saved0; if (found > 1)commands[enemies[1]] = saved1;
            }
        }
        risk[action] = total ? (280 * damage_sum + 1800 * fatal_sum + 180 * cancel_sum) / total : 0;
    }
}

/* ======================================================================
 *  [P6] 분석·판단 레이어
 *   1) 관측   : 지난 턴과 비교해 상대별 행동 추론 → 성향 프로필 누적
 *   2) 셀 데이터: 즉시 피격확률 / 다음 턴 노출 / 길목 / 혼잡 / 길막 / 점유
 *   3) 플레이어 가중치: 공격확률(성향 기반), 중요도(소유자·경쟁자·길막·출구지기)
 *   4) 성향 5종: 각자 다른 셀 가중치로 Dijkstra → 명령별 점수
 *   5) 판단   : 상황 효용으로 성향 선택·혼합, 진척 없이 반복되면 성향 교체
 * ====================================================================== */
#define P6_CELLS (MAP_MAX * MAP_MAX)
#define P6_FAR 1e17

typedef struct P6Style {
    /* 셀(간선) 가중치 계수 */
    double k_hit, k_hit2, k_choke, k_block, k_crowd;
    /* 명령 점수 계수 */
    double k_prog, k_attack, k_pick, k_risk, death_scale;
} P6Style;

static const char* const p6_style_name[P6_STYLES] = { "RUNNER", "HUNTER", "INTERCEPT", "BREAKER", "SURVIVOR", "VULTURE", "NEXTKEY" };
static const P6Style p6_styles[P6_STYLES] = {
    /*               hit  hit2 choke block crowd | prog atk  pick risk death */
    /* RUNNER    */ { 3.0, 0.8, 0.6,  8.0, 0.2,   45, 0.6, 1.0, 0.8, 1.0 },  /* 열쇠·출구 직행 */
    /* HUNTER    */ { 0.6, 0.2, 0.0,  1.0, 0.0,   35, 1.6, 0.7, 0.5, 0.8 },  /* 약한 상대·소유자 사냥 */
    /* INTERCEPT */ { 2.0, 0.6, 0.0,  4.0, 0.1,   40, 1.2, 0.8, 0.8, 1.0 },  /* 소유자 경로 길목 선점 */
    /* BREAKER   */ { 0.3, 0.1, 0.0,  0.0, 0.0,   40, 2.0, 1.0, 0.25, 0.25 },/* 길막 돌파·맞교환(희생) */
    /* SURVIVOR  */ { 7.0, 2.5, 2.0,  8.0, 0.8,   25, 0.5, 0.8, 1.8, 2.0 },  /* 회피·생존 */
    /* VULTURE   */ { 3.0, 1.0, 0.3,  4.0, 0.3,   40, 1.0, 1.3, 1.2, 1.2 },  /* 싸움 밖에서 대기 → 떨어진 열쇠 회수 */
    /* NEXTKEY   */ { 2.5, 0.8, 0.5,  6.0, 0.2,   40, 0.5, 1.0, 1.0, 1.0 },  /* 탈출 후 다시 생길 열쇠 자리 선점 */
};

typedef struct P6Analysis {
    double hit1[P6_CELLS], hit2[P6_CELLS];
    unsigned char choke[P6_CELLS], occ[P6_CELLS], block[P6_CELLS];
    int crowd[P6_CELLS];
    double patt[PLAYER_COUNT], stay[PLAYER_COUNT], importance[PLAYER_COUNT];
    Position pred[PLAYER_COUNT];
    int blocker, hunt, can_intercept;
    double util[P6_STYLES], mix[P6_STYLES];
    int style;
    double bonus[COMMAND_COUNT], risk_mult;
    int reset, carrier_move, force_cmd;
    double dist[P6_STYLES][P6_CELLS];
} P6Analysis;

static P6Analysis p6a;

/* 관측된 성향 → 기존 예측 모델의 성격 번호
   0 열쇠 직행 / 1 예측 요격 / 2 사냥 / 3 길목·출구 방어 / 4 기회주의(약자 공격) */
static void p6_assign_styles(const Snapshot* s, const P5Memory* memory, int memory_valid)
{
    int j;
    p6_me = s->self;
    for (j = 0; j < PLAYER_COUNT; ++j) {
        const P6Profile* f = &memory->brain.prof[j];
        p6_id_style[j] = j;
        if (j == s->self || !memory_valid || !memory->brain.initialized || f->samples < 6) continue;
        if (f->guarding > 0.5f || (f->camping > 0.6f && f->aggression > 0.5f)) p6_id_style[j] = 3;
        else if (f->hunting > 0.55f && f->aggression > 0.5f) p6_id_style[j] = 2;
        else if (f->aggression > 0.65f) p6_id_style[j] = 4;
        else if (f->keylust > 0.6f) p6_id_style[j] = 0;
        else p6_id_style[j] = 1;
    }
}

static double p6_clamp(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }
static int p6_cheb(Position a, Position b) { int dx = abs(a.x - b.x), dy = abs(a.y - b.y); return dx > dy ? dx : dy; }
static int p6_alive(const Snapshot* s, int i) { return s->players[i].hp > 0 && s->players[i].rank == 0; }
static int p6_walk(const Snapshot* s, Position p, int carrying)
{
    if (!p5_inside(s, p) || s->terrain[p.y][p.x] == '#') return 0;
    if (s->terrain[p.y][p.x] == 'E' && !carrying) return 0;
    return 1;
}

static void p6_brain_init(P6Brain* b)
{
    int j;
    memset(b, 0, sizeof(*b));
    for (j = 0; j < PLAYER_COUNT; ++j) {
        b->prof[j].aggression = 0.5f; b->prof[j].camping = 0.3f;
        b->prof[j].keylust = 0.5f; b->prof[j].hunting = 0.3f; b->prof[j].guarding = 0.0f;
    }
    b->style = P6_RUNNER; b->initialized = 1; b->drop_target = -1; b->rush_mode = -1;
}

static void p6_brain_sanitize(P6Brain* b)
{
    int j, k, bad = !b->initialized || b->style < 0 || b->style >= P6_STYLES || b->style_turns < 0;
    for (j = 0; j < PLAYER_COUNT && !bad; ++j) {
        float v[5] = { b->prof[j].aggression, b->prof[j].camping, b->prof[j].keylust, b->prof[j].hunting, b->prof[j].guarding };
        for (k = 0; k < 5; ++k) if (!(v[k] >= 0.0f && v[k] <= 1.0f)) bad = 1;
    }
    for (k = 0; k < P6_STYLES && !bad; ++k) if (b->style_fail[k] < 0 || b->style_fail[k] > 100) bad = 1;
    if (b->rush_mode < -1 || b->rush_mode > 1 || b->pick_wait < 0 || b->pick_wait > 100 || b->drop_turn < 0 || b->drop_target < -1 || b->drop_target >= PLAYER_COUNT || b->drop_target_hp < 0 || b->drop_target_hp > MAX_HP) bad = 1;
    if (bad) p6_brain_init(b);
}

/* ---- 1) 관측: 지난 턴 스냅샷과 비교해 상대별 행동을 추론 ---- */
static void p6_observe(P5Map* map, const Snapshot* now, const Snapshot* prev, int prev_action, int consecutive, P6Brain* b)
{
    int j, k, me = now->self, enemy_lost = 0;
    if (!consecutive) { b->idle_attacks = 0; return; }
    for (j = 0; j < PLAYER_COUNT; ++j) {
        const PlayerState* a = &prev->players[j]; const PlayerState* c = &now->players[j];
        P6Profile* f = &b->prof[j];
        int moved, attacked, engaged = 0;
        if (j == me) continue;
        if (a->hp > 0 && (c->hp < a->hp || c->deaths != a->deaths)) enemy_lost = 1;
        if (a->hp <= 0 || c->hp <= 0 || a->rank || c->rank || c->deaths != a->deaths) continue;
        moved = !p5_same(a->pos, c->pos);
        attacked = c->attack_charge < a->attack_charge;           /* 충전 감소 = 허용된 공격 */
        for (k = 0; k < PLAYER_COUNT; ++k)
            if (k != j && prev->players[k].hp > 0 && p6_cheb(prev->players[k].pos, a->pos) <= 2) engaged = 1;
        if (engaged && prev->key_owner != j) f->aggression = 0.75f * f->aggression + 0.25f * (float)attacked;
        f->camping = 0.8f * f->camping + 0.2f * (float)!moved;
        if (prev->key_owner < 0) {
            int d0 = p5_pickup_steps(map, prev, a->pos), d1 = p5_pickup_steps(map, prev, c->pos);
            f->keylust = 0.8f * f->keylust + 0.2f * (float)(d1 < d0);
        }
        {
            Position tgt; int has = 0;
            if (prev->key_owner >= 0 && prev->key_owner != j && prev->players[prev->key_owner].hp > 0) { tgt = prev->players[prev->key_owner].pos; has = 1; }
            else if (prev->players[me].hp > 0) { tgt = prev->players[me].pos; has = 1; }
            if (has) {
                int d0 = p5_steps(map, a->pos, tgt, 0), d1 = p5_steps(map, c->pos, tgt, 0);
                f->hunting = 0.8f * f->hunting + 0.2f * (float)(d1 < d0);
            }
        }
        if (prev->key_owner != j)
            f->guarding = 0.85f * f->guarding + 0.15f * (float)(p5_steps(map, c->pos, now->exit, 1) <= 3);
        if (now->players[me].hp < prev->players[me].hp && now->players[me].deaths == prev->players[me].deaths &&
            attacked && p6_cheb(a->pos, now->players[me].pos) <= 1) f->hits_on_me++;
        if (f->samples < 100000) f->samples++;
    }
    if (prev_action >= 4 && prev_action < 8) {
        if (enemy_lost) { b->idle_attacks = 0; b->my_hits++; }
        else if (b->idle_attacks < 1000) b->idle_attacks++;
    }
    else b->idle_attacks = 0;
}

/* 셀 진입 가중치: 성향마다 위험·길목·길막을 다르게 본다 */
static double p6_cell_weight(const P6Analysis* A, const P6Style* st, int idx, double hm)
{
    double w = 1.0 + hm * st->k_hit * A->hit1[idx] + hm * st->k_hit2 * A->hit2[idx] +
        st->k_choke * (A->choke[idx] && A->crowd[idx] > 0) + st->k_block * A->block[idx] +
        st->k_crowd * A->crowd[idx] + (A->occ[idx] ? 3.0 : 0.0);
    return w < 0.3 ? 0.3 : w;
}

static void p6_dijkstra(const Snapshot* s, const P6Analysis* A, const P6Style* st, double hm, int carrying,
                        int ns, const Position* src, const double* init, double* out)
{
    int n = s->size, cells = n * n, i, d;
    unsigned char used[P6_CELLS];
    memset(used, 0, sizeof(used));
    for (i = 0; i < cells; ++i) out[i] = P6_FAR;
    for (i = 0; i < ns; ++i) {
        int idx = src[i].y * n + src[i].x;
        if (p5_inside(s, src[i]) && init[i] < out[idx]) out[idx] = init[i];
    }
    for (;;) {
        int at = -1; double best = P6_FAR;
        for (i = 0; i < cells; ++i) if (!used[i] && out[i] < best) { best = out[i]; at = i; }
        if (at < 0) break;
        used[at] = 1;
        for (d = 0; d < 4; ++d) {
            Position q = { at % n + p5_dx[d], at / n + p5_dy[d] }; int qi; double w;
            if (!p6_walk(s, q, carrying)) continue;
            qi = q.y * n + q.x; w = p6_cell_weight(A, st, qi, hm);
            if (best + w < out[qi]) out[qi] = best + w;
        }
    }
}

/* 체비셰프 1 이웃 칸(공격 위치)들을 목표로 추가 */
static int p6_ring(const Snapshot* s, Position c, Position* src, double* init, int ns, double base)
{
    int dx, dy, j;
    for (dy = -1; dy <= 1; ++dy) for (dx = -1; dx <= 1; ++dx) {
        Position q = { c.x + dx, c.y + dy }; int taken = 0;
        if ((!dx && !dy) || !p6_walk(s, q, 0)) continue;
        for (j = 0; j < PLAYER_COUNT; ++j) if (j != s->self && p6_alive(s, j) && p5_same(s->players[j].pos, q)) taken = 1;
        if (taken) continue;
        src[ns] = q; init[ns++] = base + ((dx && dy) ? 0.5 : 0.0);
    }
    return ns;
}

/* [P7] 줍기~탈출 묶음 평가: from 칸에서 t0턴에 출발해 출구 최단 경로를 갈 때,
   경로 위 어느 칸이든 내가 지나기 전에 닿을 수 있는 적(=한 번 이상 칠 수 있는 적) 수 → 탈출 확률 */
static double p6_escape_odds(P5Map* map, const Snapshot* s, Position from, int t0, int hp)
{
    const int* dexit = p5_distances(map, s->exit, 1);
    int n = s->size, j, step, k = 0, cnt[PLAYER_COUNT] = { 0 };
    Position p = from;
    for (step = 0; step < n * n; ++step) {
        int d, bd = -1, bv = dexit[p.y * n + p.x];
        for (j = 0; j < PLAYER_COUNT; ++j) {
            if (j == s->self || s->players[j].hp <= 0 || s->players[j].rank || j == s->key_owner) continue;
            if (p5_steps(map, s->players[j].pos, p, 0) <= t0 + step) cnt[j] = 1; /* 그 턴 전에 옆에 설 수 있음 */
        }
        if (bv == 0) break;
        for (d = 0; d < 4; ++d) {
            Position q = { p.x + p5_dx[d], p.y + p5_dy[d] };
            if (p5_inside(s, q) && s->terrain[q.y][q.x] != '#' && dexit[q.y * n + q.x] < bv) { bv = dexit[q.y * n + q.x]; bd = d; }
        }
        if (bd < 0) break;
        p.x += p5_dx[bd]; p.y += p5_dy[bd];
    }
    for (j = 0; j < PLAYER_COUNT; ++j) k += cnt[j];
    if (hp >= 2) return k == 0 ? 0.9 : k == 1 ? 0.6 : k == 2 ? 0.35 : 0.15;
    return k == 0 ? 0.8 : k == 1 ? 0.3 : 0.1;
}

/* ---- 메인: 분석 → 판단 → 명령별 보너스 ---- */
static void p6_think(P5Map* map, const Snapshot* s, P5Memory* memory, int memory_valid, const double weights[P5_MODELS],
                     unsigned int blockers, P6Analysis* A)
{
    P6Brain* b = &memory->brain;
    const PlayerState* me = &s->players[s->self];
    int n = s->size, cells = n * n, i, j, d, st_i, carrying = s->key_owner == s->self;
    int key_floor = s->key_owner < 0, enemy_carrier = s->key_owner >= 0 && !carrying;
    int consecutive = memory_valid && memory->observed.turn + 1 == s->turn;
    int my_pick, rival_pick = 1000, rival = -1, best_model = 0, stag = memory->stagnation, finished = 0;
    double escape_p = 0.5;
    int me_idx = me->pos.y * n + me->pos.x;
    double next_rest = 1.0, hm = me->hp <= 1 ? 2.0 : 1.0;
    int ns[P6_STYLES] = { 0 };
    Command fc[PLAYER_COUNT];
    static Position s_src[P6_STYLES][P6_CELLS * 3]; static double s_init[P6_STYLES][P6_CELLS * 3]; /* 최단+우회 경로를 모두 넣어도 넘치지 않게 */

    if (!memory_valid || !b->initialized) p6_brain_init(b);
    p6_brain_sanitize(b);
    p6_observe(map, s, &memory->observed, memory->action, consecutive, b);
    for (i = 0; i < me->deaths && i < 10; ++i) next_rest *= 2;

    memset(A, 0, sizeof(*A));
    A->blocker = -1; A->hunt = -1; A->carrier_move = -1; A->force_cmd = -1; A->risk_mult = 1.0;

    /* ---- 2) 플레이어 가중치: 공격확률 / 다음 위치 예측 ---- */
    for (i = 1; i < P5_MODELS; ++i) if (weights[i] > weights[best_model]) best_model = i;
    p5_hypothesis(map, s, best_model, fc);
    for (j = 0; j < PLAYER_COUNT; ++j) {
        const P6Profile* f = &b->prof[j];
        A->pred[j] = s->players[j].pos;
        if (j == s->self || !p6_alive(s, j)) continue;
        if (s->key_owner != j && s->players[j].attack_charge > 0)
            A->patt[j] = p6_clamp(0.15 + 0.8 * f->aggression + (f->hits_on_me ? 0.1 : 0.0), 0.1, 0.95);
        if (fc[j] < 4) {
            Position q = { s->players[j].pos.x + p5_dx[fc[j]], s->players[j].pos.y + p5_dy[fc[j]] };
            if (p6_walk(s, q, s->key_owner == j)) A->pred[j] = q;
        }
        A->stay[j] = 0.5 * (fc[j] >= 4 ? 0.7 : 0.25) + 0.5 * f->camping;
    }

    /* ---- 3) 셀 데이터 ---- */
    for (i = 0; i < cells; ++i) {
        Position c = { i % n, i / n }; double not_hit = 1.0;
        if (s->terrain[c.y][c.x] == '#') continue;
        A->choke[i] = p5x_floor_neighbors(s, c) <= 2;
        for (j = 0; j < PLAYER_COUNT; ++j) {
            int ch;
            if (j == s->self || !p6_alive(s, j)) continue;
            ch = p6_cheb(c, s->players[j].pos);
            if (ch == 0) {
                A->occ[i] = 1;
                if (s->key_owner != j && (b->prof[j].camping >= 0.5f || memory->stationary[j] >= 2)) A->block[i] = 1;
            }
            else if (ch == 1) not_hit *= 1.0 - A->patt[j];
            else if (ch == 2 && s->key_owner != j) A->hit2[i] += 0.6 * p6_clamp(0.15 + 0.8 * b->prof[j].aggression, 0.1, 0.95);
            if (ch <= 3) A->crowd[i]++;
        }
        A->hit1[i] = 1.0 - not_hit;
    }

    /* ---- 길막 탐지: 내 목표까지의 최단경로를 따라가다 처음 만나는 상대 ---- */
    my_pick = p5_pickup_steps(map, s, me->pos);
    for (j = 0; j < PLAYER_COUNT; ++j) if (j != s->self && p6_alive(s, j)) {
        int pk = p5_pickup_steps(map, s, s->players[j].pos);
        if (pk < rival_pick) { rival_pick = pk; rival = j; }
    }
    /* [P10] 경기 초반 한 번만: 열쇠 경쟁에서 앞서는 스폰이면 직행 모드, 아니면 신중 모드 */
    if (b->rush_mode < 0) b->rush_mode = (key_floor && my_pick <= rival_pick + 3) ? 1 : 0; /* 가장 가까운 상대보다 3칸 이내로만 늦어도 직행 */
    /* [P7] 줍기~탈출 묶음: 열쇠를 주운 칸에서 출구까지 갈 때 탈출 확률 */
    finished = 0;
    for (j = 0; j < PLAYER_COUNT; ++j) if (j != s->self && s->players[j].rank) ++finished;
    escape_p = 0.5; p6_pick_scale = 1.0;
    if (key_floor && !carrying) {
        Position pc = s->key; int bestv = 100000;
        for (d = 0; d < 4; ++d) {
            Position q = { s->key.x + p5_dx[d], s->key.y + p5_dy[d] }; int v;
            if (!p6_walk(s, q, 0)) continue;
            v = p5_steps(map, me->pos, q, 0); if (v < bestv) { bestv = v; pc = q; }
        }
        escape_p = p6_escape_odds(map, s, pc, my_pick + 1, me->hp);
        p6_pick_scale = 0.4 + 1.2 * escape_p;   /* 0.4~1.5 */
    }
    {
        Position p = me->pos, goal = s->exit; int step, unlocked = carrying, use_pick = 0, bestv = 100000;
        if (key_floor) {
            for (d = 0; d < 4; ++d) {
                Position q = { s->key.x + p5_dx[d], s->key.y + p5_dy[d] }; int v;
                if (!p6_walk(s, q, 0)) continue;
                v = p5_steps(map, me->pos, q, 0); if (v < bestv) { bestv = v; goal = q; use_pick = 1; }
            }
        }
        else if (enemy_carrier) goal = s->players[s->key_owner].pos;
        (void)use_pick;
        for (step = 0; step < 24 && !p5_same(p, goal); ++step) {
            const int* dist = p5_distances(map, goal, unlocked); int bd = -1, bv = dist[p.y * n + p.x];
            for (d = 0; d < 4; ++d) {
                Position q = { p.x + p5_dx[d], p.y + p5_dy[d] };
                if (p5_inside(s, q) && dist[q.y * n + q.x] < bv) { bv = dist[q.y * n + q.x]; bd = d; }
            }
            if (bd < 0) break;
            p.x += p5_dx[bd]; p.y += p5_dy[bd];
            for (j = 0; j < PLAYER_COUNT; ++j)
                if (j != s->self && j != s->key_owner && p6_alive(s, j) && p5_same(s->players[j].pos, p) &&
                    (A->block[p.y * n + p.x] || A->choke[p.y * n + p.x])) { A->blocker = j; break; }
            if (A->blocker >= 0) break;
        }
        if (A->blocker < 0 && blockers) for (j = 0; j < PLAYER_COUNT; ++j) if (blockers & (1u << j)) { A->blocker = j; break; }
        if (A->blocker < 0 && carrying)        /* 출구지기 */
            for (j = 0; j < PLAYER_COUNT; ++j)
                if (j != s->self && p6_alive(s, j) && b->prof[j].guarding > 0.5f && p5_steps(map, s->players[j].pos, s->exit, 1) <= 3) { A->blocker = j; break; }
    }

    /* ---- 상대 중요도와 사냥 대상 ---- */
    {
        double best_h = -1;
        for (j = 0; j < PLAYER_COUNT; ++j) {
            double imp = 1.0, h; int pk;
            if (j == s->self || !p6_alive(s, j)) continue;
            pk = p5_pickup_steps(map, s, s->players[j].pos);
            if (s->key_owner == j) imp += 3.0;
            if (key_floor && pk <= my_pick + 1 && pk <= 5) imp += 1.5;
            if (j == A->blocker) imp += 1.5;
            if (b->prof[j].guarding > 0.5f && p5_steps(map, s->players[j].pos, s->exit, 1) <= 4) imp += 1.0;
            if (b->prof[j].hits_on_me) imp += 0.3;
            A->importance[j] = imp;
            h = imp * (s->players[j].hp == 1 ? 1.6 : 1.0) * (s->players[j].attack_charge == 0 ? 1.4 : 1.0) /
                (1.0 + p5_steps(map, me->pos, s->players[j].pos, 0) / 5.0);
            if (h > best_h) { best_h = h; A->hunt = j; }
        }
    }

    /* ---- 성향별 목표 칸 ---- */
    {
        Position (*S)[P6_CELLS * 3] = s_src; double (*I)[P6_CELLS * 3] = s_init;
        /* RUNNER / SURVIVOR: 본래 목표 */
        if (carrying) { S[P6_RUNNER][0] = s->exit; I[P6_RUNNER][0] = 0; ns[P6_RUNNER] = 1; }
        else if (key_floor) {
            for (d = 0; d < 4; ++d) {
                Position q = { s->key.x + p5_dx[d], s->key.y + p5_dy[d] };
                if (p6_walk(s, q, 0)) { S[P6_RUNNER][ns[P6_RUNNER]] = q; I[P6_RUNNER][ns[P6_RUNNER]++] = 0; }
            }
        }
        /* INTERCEPT: 소유자(또는 경쟁 승자)의 출구 경로 중 내가 먼저 닿는 칸, 길목 우대 */
        if (!carrying) {
            Position o = s->key; int delay = 0, step;
            const int* dexit = p5_distances(map, s->exit, 1);
            if (enemy_carrier) o = s->players[s->key_owner].pos;
            else if (rival >= 0) delay = rival_pick + 1;
            for (step = 1; step < cells; ++step) {
                int bd = -1, bv = dexit[o.y * n + o.x], mine;
                for (d = 0; d < 4; ++d) {
                    Position q = { o.x + p5_dx[d], o.y + p5_dy[d] };
                    if (p6_walk(s, q, 1) && dexit[q.y * n + q.x] < bv) { bv = dexit[q.y * n + q.x]; bd = d; }
                }
                if (bd < 0) break;
                o.x += p5_dx[bd]; o.y += p5_dy[bd];
                if (p5_same(o, s->exit)) break;
                mine = p5_steps(map, me->pos, o, 0);
                if (mine + 1 <= delay + step) {
                    S[P6_INTERCEPT][ns[P6_INTERCEPT]] = o;
                    I[P6_INTERCEPT][ns[P6_INTERCEPT]++] = (A->choke[o.y * n + o.x] ? 0.0 : 1.5) + 0.35 * p5_steps(map, o, s->exit, 1); /* [P11] 출구 가까운 칸 우대 */
                    A->can_intercept = 1;
                }
            }
            for (d = 0; d < 4; ++d) {
                Position q = { s->exit.x + p5_dx[d], s->exit.y + p5_dy[d] };
                if (p6_walk(s, q, 0)) { S[P6_INTERCEPT][ns[P6_INTERCEPT]] = q; I[P6_INTERCEPT][ns[P6_INTERCEPT]++] = 0.5; }
            }
            /* [P7] 소유자가 위험을 피해 우회할 경우의 경로도 예측: 두 경로에 모두 있는 칸은 우선,
               출구 진입 칸(경로의 마지막 칸)을 소유자보다 먼저 점유할 수 있으면 최우선 (서 있으면 막힌다) */
            if (enemy_carrier) {
                static double safe_d[P6_CELLS]; Position ex1 = s->exit, c = s->players[s->key_owner].pos, last = c;
                double in0 = 0; int st2, onshort[P6_CELLS]; int cstep = 0;
                memset(onshort, 0, sizeof(onshort));
                for (i = 0; i < ns[P6_INTERCEPT]; ++i) onshort[S[P6_INTERCEPT][i].y * n + S[P6_INTERCEPT][i].x] = 1;
                p6_dijkstra(s, A, &p6_styles[P6_SURVIVOR], 1.0, 1, 1, &ex1, &in0, safe_d);
                for (st2 = 1; st2 < cells; ++st2) {
                    int bd = -1; double bv = safe_d[c.y * n + c.x];
                    for (d = 0; d < 4; ++d) {
                        Position q = { c.x + p5_dx[d], c.y + p5_dy[d] };
                        if (p6_walk(s, q, 1) && safe_d[q.y * n + q.x] < bv) { bv = safe_d[q.y * n + q.x]; bd = d; }
                    }
                    if (bd < 0) break;
                    c.x += p5_dx[bd]; c.y += p5_dy[bd]; ++cstep;
                    if (p5_same(c, s->exit)) break;
                    last = c;
                    if (p5_steps(map, me->pos, c, 0) + 1 <= cstep) {
                        S[P6_INTERCEPT][ns[P6_INTERCEPT]] = c;
                        I[P6_INTERCEPT][ns[P6_INTERCEPT]++] = onshort[c.y * n + c.x] ? -1.0 : (A->choke[c.y * n + c.x] ? 0.5 : 2.0);
                        A->can_intercept = 1;
                    }
                }
                {   /* 출구 진입 칸 선점 (최단 경로 기준) */
                    Position o2 = s->players[s->key_owner].pos, prev = o2; int k2;
                    for (k2 = 0; k2 < cells; ++k2) {
                        int bd = -1, bv = dexit[o2.y * n + o2.x];
                        for (d = 0; d < 4; ++d) {
                            Position q = { o2.x + p5_dx[d], o2.y + p5_dy[d] };
                            if (p6_walk(s, q, 1) && dexit[q.y * n + q.x] < bv) { bv = dexit[q.y * n + q.x]; bd = d; }
                        }
                        if (bd < 0) break;
                        prev = o2; o2.x += p5_dx[bd]; o2.y += p5_dy[bd];
                        if (p5_same(o2, s->exit)) break;
                    }
                    if (!p5_same(prev, s->players[s->key_owner].pos) &&
                        p5_steps(map, me->pos, prev, 0) + 1 <= p5_steps(map, s->players[s->key_owner].pos, prev, 1)) {
                        S[P6_INTERCEPT][ns[P6_INTERCEPT]] = prev; I[P6_INTERCEPT][ns[P6_INTERCEPT]++] = -2.0;
                        A->can_intercept = 1;
                    }
                    (void)last;
                }
            }
            if (enemy_carrier && !ns[P6_RUNNER]) {
                for (i = 0; i < ns[P6_INTERCEPT]; ++i) { S[P6_RUNNER][i] = S[P6_INTERCEPT][i]; I[P6_RUNNER][i] = I[P6_INTERCEPT][i]; }
                ns[P6_RUNNER] = ns[P6_INTERCEPT];
            }
        }
        else { memcpy(S[P6_INTERCEPT], S[P6_RUNNER], sizeof(Position)); I[P6_INTERCEPT][0] = 0; ns[P6_INTERCEPT] = 1; }
        /* HUNTER: 사냥 대상의 예상 위치 주변 */
        if (!carrying && A->hunt >= 0) ns[P6_HUNTER] = p6_ring(s, A->pred[A->hunt], S[P6_HUNTER], I[P6_HUNTER], 0, 0.0);
        /* BREAKER: 길막 상대 주변 (없으면 사냥 대상) */
        if (!carrying) {
            int t = A->blocker >= 0 ? A->blocker : A->hunt;
            if (t >= 0) ns[P6_BREAKER] = p6_ring(s, s->players[t].pos, S[P6_BREAKER], I[P6_BREAKER], 0, 0.0);
        }
        /* VULTURE: 소유자가 죽으면 열쇠가 그 자리에 떨어진다 → 바로 집을 수 있는 상하좌우 칸에서 대기 */
        if (enemy_carrier) {
            Position c = A->pred[s->key_owner];
            for (d = 0; d < 4; ++d) {
                Position q = { c.x + p5_dx[d], c.y + p5_dy[d] }; int taken = 0;
                if (!p6_walk(s, q, 0)) continue;
                for (j = 0; j < PLAYER_COUNT; ++j) if (j != s->self && p6_alive(s, j) && p5_same(s->players[j].pos, q)) taken = 1;
                if (!taken) { S[P6_VULTURE][ns[P6_VULTURE]] = q; I[P6_VULTURE][ns[P6_VULTURE]++] = 0; }
            }
            if (p5_steps(map, s->players[s->key_owner].pos, s->exit, 1) <= 8)   /* [P11] 출구 앞에서 떨어질 열쇠 */
                for (d = 0; d < 4; ++d) {
                    Position q = { s->exit.x + p5_dx[d], s->exit.y + p5_dy[d] };
                    if (p6_walk(s, q, 0) && !A->occ[q.y * n + q.x]) { S[P6_VULTURE][ns[P6_VULTURE]] = q; I[P6_VULTURE][ns[P6_VULTURE]++] = 0.0; }
                }
        }
        /* [P7] NEXTKEY: 열쇠 시작 자리(탈출 후 재생성 위치)의 집기 칸 */
        if (!carrying) for (d = 0; d < 4; ++d) {
            Position q = { s->key_start.x + p5_dx[d], s->key_start.y + p5_dy[d] };
            if (p6_walk(s, q, 0)) { S[P6_NEXTKEY][ns[P6_NEXTKEY]] = q; I[P6_NEXTKEY][ns[P6_NEXTKEY]++] = 0; }
        }
        for (st_i = 0; st_i < P6_STYLES; ++st_i) if (!ns[st_i]) {
            for (i = 0; i < ns[P6_RUNNER]; ++i) { S[st_i][i] = S[P6_RUNNER][i]; I[st_i][i] = I[P6_RUNNER][i]; }
            ns[st_i] = ns[P6_RUNNER];
        }
        for (st_i = 0; st_i < P6_STYLES; ++st_i)
            p6_dijkstra(s, A, &p6_styles[st_i], st_i == P6_BREAKER ? 1.0 : hm, carrying, ns[st_i], S[st_i], I[st_i], A->dist[st_i]);
    }

    /* ---- 5) 판단: 상황별 성향 효용 ---- */
    {
        double *u = A->util, mx = -1e30, sum = 0; int weak_near = 0;
        for (j = 0; j < PLAYER_COUNT; ++j)
            if (j != s->self && p6_alive(s, j) && p5_steps(map, me->pos, s->players[j].pos, 0) <= 3 &&
                (s->players[j].hp == 1 || s->players[j].attack_charge == 0)) weak_near = 1;
        u[P6_RUNNER] = carrying ? 100 : key_floor ? (my_pick <= rival_pick ? 70 + 40 * escape_p : my_pick <= rival_pick + 2 ? 50 + 30 * escape_p : 30) : 25;
        u[P6_INTERCEPT] = carrying ? 0 : enemy_carrier ? (A->can_intercept ? 85 : 40) : (my_pick > rival_pick + 2 ? 75 : 35);
        if (key_floor && !carrying && p5_steps(map, s->key, s->exit, 1) <= 5) u[P6_RUNNER] = 105; /* [P11] 출구 앞 열쇠 */
        u[P6_HUNTER] = carrying ? 0 : enemy_carrier ?
            (p5_steps(map, me->pos, s->players[s->key_owner].pos, 0) <= 4 ? 90 : 50) :
            30 + 25 * weak_near + ((rival >= 0 && my_pick > rival_pick && p6_cheb(me->pos, s->players[rival].pos) <= 2) ? 20 : 0);
        u[P6_BREAKER] = (A->blocker >= 0 ? (carrying ? 40 : 60) + 3 * (stag < 10 ? stag : 10) : 0) +
            ((!carrying && me->hp == 1 && me->deaths <= 2) ? 20 : 0);
        u[P6_SURVIVOR] = (me->hp == 1 ? 30 + 12 * (me->deaths < 5 ? me->deaths : 5) : 0) - (carrying ? 30 : 0);
        {   /* VULTURE: 소유자가 곧 죽을 것 같을 때(빈사 또는 공격자에게 둘러싸임) */
            int attackers = 0, fighters = 0;
            if (enemy_carrier) {
                for (j = 0; j < PLAYER_COUNT; ++j)
                    if (j != s->self && j != s->key_owner && p6_alive(s, j) && s->players[j].attack_charge > 0 &&
                        p6_cheb(s->players[j].pos, s->players[s->key_owner].pos) <= 2) ++attackers;
                u[P6_VULTURE] = (s->players[s->key_owner].hp == 1 ? 55 : 25) + 20 * (attackers > 2 ? 2 : attackers);
                if (p5_steps(map, me->pos, s->players[s->key_owner].pos, 0) > 8) u[P6_VULTURE] -= 30;
                if (p5_steps(map, s->players[s->key_owner].pos, s->exit, 1) <= 8 && p5_steps(map, me->pos, s->exit, 1) <= 8) u[P6_VULTURE] += 35; /* [P11] */
            }
            else if (key_floor && !carrying) {
                for (j = 0; j < PLAYER_COUNT; ++j)
                    if (j != s->self && p6_alive(s, j) && p5_pickup_steps(map, s, s->players[j].pos) <= 2) ++fighters;
                u[P6_VULTURE] = (fighters >= 2 && my_pick > rival_pick && my_pick <= rival_pick + 5) ? 70 : 0;
            }
            else u[P6_VULTURE] = 0;
        }
        {   /* [P7] NEXTKEY: 요격이 어렵거나 운반자 탈출이 임박하면 다음 열쇠 자리를 먼저 차지 */
            int at_start = p5_same(s->key, s->key_start);
            u[P6_NEXTKEY] = 0;
            if (enemy_carrier) {
                int left = p5_steps(map, s->players[s->key_owner].pos, s->exit, 1);
                if (!A->can_intercept && left <= 8) u[P6_NEXTKEY] = 85;
                else if (s->players[s->key_owner].hp >= 2 && left <= 3) u[P6_NEXTKEY] = 70;
                else if (!A->can_intercept) u[P6_NEXTKEY] = 45;
            }
            else if (key_floor && !carrying && !at_start && my_pick > rival_pick + 4) u[P6_NEXTKEY] = 40;
            if (finished >= 2 && !carrying) {        /* 2명 탈출 이후: 3위 확보에 집중, 교전 비용 상승 */
                u[P6_NEXTKEY] += 15; u[P6_RUNNER] += 10; u[P6_HUNTER] -= 20; u[P6_BREAKER] -= 15;
            }
        }
        if (b->idle_attacks >= 4) { u[P6_INTERCEPT] -= 20; u[P6_HUNTER] += 10; }
        for (st_i = 0; st_i < P6_STYLES; ++st_i) u[st_i] -= 15.0 * b->style_fail[st_i];
        if (b->style_turns < 5) u[b->style] += 12;                  /* 몇 턴은 결정을 유지 */
        if (b->style_turns >= 6 && stag >= 6) {                      /* 반복만 하고 진척이 없으면 교체 */
            u[b->style] -= 45;
        }
        A->style = 0;
        for (st_i = 0; st_i < P6_STYLES; ++st_i) if (u[st_i] > u[A->style]) A->style = st_i;
        if (A->style != b->style) {
            if (b->style_turns >= 6 && stag >= 6 && b->style_fail[b->style] < 100) b->style_fail[b->style]++;
            b->style = A->style; b->style_turns = 0;
        }
        else if (b->style_turns < 10000) b->style_turns++;
        if (stag == 0) for (st_i = 0; st_i < P6_STYLES; ++st_i) if (b->style_fail[st_i] > 0 && s->turn % 10 == 0) b->style_fail[st_i]--;
        for (st_i = 0; st_i < P6_STYLES; ++st_i) if (u[st_i] > mx) mx = u[st_i];
        for (st_i = 0; st_i < P6_STYLES; ++st_i) { A->mix[st_i] = exp((u[st_i] - mx) / 12.0); sum += A->mix[st_i]; }
        for (st_i = 0; st_i < P6_STYLES; ++st_i) A->mix[st_i] /= sum;
    }

    /* ---- 4) 성향별 명령 점수 → 혼합 ---- */
    {
        int a;
        for (a = 0; a < COMMAND_COUNT; ++a) A->bonus[a] = 0;
        A->risk_mult = 0;
        for (st_i = 0; st_i < P6_STYLES; ++st_i) {
            const P6Style* st = &p6_styles[st_i]; const double* D = A->dist[st_i];
            double hit_cost = me->hp >= 2 ? (carrying ? 80 : 55) :
                (120 + 12 * (next_rest < 32 ? next_rest : 32)) * st->death_scale + (carrying ? 250 : 0);
            double w = A->mix[st_i];
            A->risk_mult += w * (0.4 + 0.6 * st->k_risk);
            if (w < 1e-4) continue;
            for (a = 0; a < 12; ++a) {
                Position e = me->pos; double v = 0;
                if (a < 4) {
                    double prog;
                    e.x += p5_dx[a]; e.y += p5_dy[a];
                    if (!p6_walk(s, e, carrying)) { A->bonus[a] = -1e4; continue; }
                    if (D[me_idx] >= P6_FAR && D[e.y * n + e.x] >= P6_FAR) prog = 0;
                    else if (D[me_idx] >= P6_FAR) prog = 1;
                    else prog = p6_clamp(D[me_idx] - D[e.y * n + e.x], -3, 3);
                    v = st->k_prog * prog;
                    if (me->attack_charge < 3) v += me->attack_charge == 0 ? 12 : 4;
                    if (A->occ[e.y * n + e.x]) v -= 25;
                }
                else if (a < 8) {
                    double ev = 0;
                    if (carrying || me->attack_charge <= 0) { A->bonus[a] = -1e4; continue; }
                    for (j = 0; j < PLAYER_COUNT; ++j) {
                        double p = 0, val;
                        if (j == s->self || !p6_alive(s, j)) continue;
                        if (p5_fan_covers(me->pos, (Command)a, s->players[j].pos)) p += A->stay[j];
                        if (p5_fan_covers(me->pos, (Command)a, A->pred[j])) p += 1.0 - A->stay[j];
                        if (p <= 0) continue;
                        val = (22 + 38 * (s->players[j].hp == 1)) * A->importance[j] + (s->players[j].attack_charge == 0 ? 12 : 0);
                        if (j == s->key_owner) {             /* [P7] 명중 후 이득: 탈출을 막는가, 열쇠를 내가 회수하는가 */
                            int left = p5_steps(map, s->players[j].pos, s->exit, 1);
                            if (s->players[j].hp >= 2 && left <= 1) val *= 0.2;   /* 맞아도 그대로 탈출 */
                            else if (s->players[j].hp == 1) {
                                Position dc = A->pred[j]; int k3, mine = 1000, other = 1000;
                                for (k3 = 0; k3 < 4; ++k3) {
                                    Position r = { dc.x + p5_dx[k3], dc.y + p5_dy[k3] }; int e2, j2;
                                    if (!p6_walk(s, r, 0)) continue;
                                    e2 = p5_steps(map, me->pos, r, 0); if (e2 < mine) mine = e2;
                                    for (j2 = 0; j2 < PLAYER_COUNT; ++j2)
                                        if (j2 != s->self && j2 != j && p6_alive(s, j2)) {
                                            e2 = p5_steps(map, s->players[j2].pos, r, 0); if (e2 < other) other = e2;
                                        }
                                }
                                val *= mine <= other ? 1.0 : 0.55;
                            }
                        }
                        ev += p6_clamp(p, 0, 1) * val;
                    }
                    v = st->k_attack * ev - (me->attack_charge == 1 ? 10 : 3);
                    if (ev < 1 && (st_i == P6_RUNNER || st_i == P6_HUNTER)) v -= 6;
                    if (b->idle_attacks >= 3) v -= 15.0 * (b->idle_attacks - 2);
                }
                else {
                    if (!key_floor || carrying || me->pos.x + p5_dx[a - 8] != s->key.x || me->pos.y + p5_dy[a - 8] != s->key.y) { A->bonus[a] = -1e4; continue; }
                    v = st->k_pick * 150 * p6_pick_scale;
                    {   /* [P7] 획득 후 퇴로: 줍고 나면 다음 턴 반드시 움직여야 한다 */
                        int k4, safe_exit = 0;
                        for (k4 = 0; k4 < 4; ++k4) {
                            Position r = { me->pos.x + p5_dx[k4], me->pos.y + p5_dy[k4] };
                            if (p6_walk(s, r, 0) && !A->occ[r.y * n + r.x] && (A->hit1[r.y * n + r.x] < 0.3 || me->hp >= 2)) safe_exit = 1;
                        }
                        if (!safe_exit) v *= 0.4;
                    }
                }
                v -= st->k_risk * A->hit1[e.y * n + e.x] * hit_cost;
                if (A->bonus[a] > -1e3) A->bonus[a] += w * v;
            }
        }
        A->reset = !carrying && me->hp == 1 && me->deaths <= 3 && (A->mix[P6_BREAKER] + A->mix[P6_HUNTER]) > 0.55;

        /* ---- 열쇠 경합 해소: 둘 다 열쇠 옆에서 눈치만 보면 교착 → 혼합 전략 ---- */
        if (key_floor && !carrying && my_pick == 0) {
            int dk = -1, contenders = 0, weak_hit = -1, any_hit = -1;
            unsigned int coin = ((unsigned int)s->turn * 2654435761u ^ (unsigned int)(s->self + 1) * 40503u) >> 7;
            for (d = 0; d < 4; ++d) if (me->pos.x + p5_dx[d] == s->key.x && me->pos.y + p5_dy[d] == s->key.y) dk = d;
            for (j = 0; j < PLAYER_COUNT; ++j)
                if (j != s->self && p6_alive(s, j) && p5_pickup_steps(map, s, s->players[j].pos) == 0) {
                    ++contenders;
                    for (a = 4; a < 8; ++a) if (me->attack_charge > 0 && p5_fan_covers(me->pos, (Command)a, s->players[j].pos)) {
                        any_hit = a; if (s->players[j].hp == 1) weak_hit = a;
                    }
                }
            if (dk >= 0) {
                if (!contenders) A->bonus[8 + dk] += 300;                              /* 경쟁자 없음: 즉시 집기 */
                else if (weak_hit >= 0) A->bonus[weak_hit] += 260;                     /* 빈사 경쟁자 처치 */
                else if ((me->hp == 2 && ((coin & 1u) || stag >= 3)) || p5_steps(map, s->key, s->exit, 1) <= 5) A->bonus[8 + dk] += 350; /* [P11] 출구 앞 열쇠는 HP1도 */
                else if (any_hit >= 0) A->bonus[any_hit] += 160;                       /* 상대가 집으면 바로 소유자를 때린다 */
                else A->bonus[8 + dk] += 200;
            }
            /* [P9] 줍는 타이밍 고르기: 경쟁자는 없지만 충전된 적 2명 이상이 2칸 안이면 최대 2턴 미룬다 */
            if (dk >= 0 && !contenders && p5_steps(map, s->key, s->exit, 1) > 5 && b->rush_mode == 0) { /* [P10] 신중 모드만 */
                int threats = 0, a3, best_a = -1; double best_ev = -1;
                for (j = 0; j < PLAYER_COUNT; ++j)
                    if (j != s->self && p6_alive(s, j) && s->players[j].attack_charge > 0 && p6_cheb(s->players[j].pos, me->pos) <= 2) ++threats;
                if (threats >= 2 && b->pick_wait < 2 && me->attack_charge > 0) {
                    for (a3 = 4; a3 < 8; ++a3) {          /* 칠 수 있는 적이 있으면 치고, 없으면 제자리 대기 */
                        double ev = 0;
                        for (j = 0; j < PLAYER_COUNT; ++j)
                            if (j != s->self && p6_alive(s, j) &&
                                (p5_fan_covers(me->pos, (Command)a3, s->players[j].pos) || p5_fan_covers(me->pos, (Command)a3, A->pred[j])))
                                ev += s->players[j].hp == 1 ? 2.0 : 1.0;
                        if (ev > best_ev) { best_ev = ev; best_a = a3; }
                    }
                    if (best_a >= 0) { A->force_cmd = best_a; b->pick_wait++; }
                }
                else if (threats < 2) b->pick_wait = 0;
            }
            else b->pick_wait = 0;
        }
        else b->pick_wait = 0;
    }

    /* ---- 변칙: 열쇠를 든 채 길막에 갇히면 열쇠를 안전한 옆 칸에 내려놓고 길막을 친다 ----
       열쇠 소유 중에는 공격할 수 없으므로, 버티고 선 길막은 내려놓아야만 치울 수 있다. */
    if (carrying && A->blocker >= 0 && stag >= (me->hp == 1 ? 20 : 30) &&
        p6_cheb(me->pos, s->players[A->blocker].pos) <= 2 && p5_steps(map, me->pos, s->exit, 1) >= 3) {
        int bd = -1, k; double bv = -1e18;
        for (d = 0; d < 4; ++d) {
            Position q = { me->pos.x + p5_dx[d], me->pos.y + p5_dy[d] }; int eta = 1000; double v;
            if (!p6_walk(s, q, 0) || A->occ[q.y * n + q.x]) continue;
            for (j = 0; j < PLAYER_COUNT; ++j) {
                if (j == s->self || !p6_alive(s, j)) continue;
                for (k = 0; k < 4; ++k) {
                    Position r = { q.x + p5_dx[k], q.y + p5_dy[k] }; int e;
                    if (!p6_walk(s, r, 0)) continue;
                    e = p5_steps(map, s->players[j].pos, r, 0);
                    if (e < eta) eta = e;
                }
            }
            if (eta < 2) continue;                       /* 적이 다음 턴에 주울 수 있는 칸은 안 된다 */
            v = 10.0 * (eta > 6 ? 6 : eta) - p5_steps(map, q, s->exit, 1);
            if (v > bv) { bv = v; bd = d; }
        }
        if (bd >= 0) {
            A->force_cmd = 12 + bd;
            b->drop_turn = s->turn; b->drop_target = A->blocker; b->drop_target_hp = s->players[A->blocker].hp;
        }
    }
    /* 내려놓은 직후(6턴): 경쟁자가 열쇠 옆에 오지 않았고 길막이 아직 멀쩡하면 먼저 길막을 친다 */
    if (!carrying && key_floor && b->drop_turn > 0 && s->turn - b->drop_turn <= 6 && me->attack_charge > 0) {
        int t = b->drop_target, a2, rival_at_key = 0;
        for (j = 0; j < PLAYER_COUNT; ++j)
            if (j != s->self && p6_alive(s, j) && p5_pickup_steps(map, s, s->players[j].pos) == 0) rival_at_key = 1;
        if (!rival_at_key && t >= 0 && p6_alive(s, t) && s->players[t].hp >= b->drop_target_hp)
            for (a2 = 4; a2 < 8 && A->force_cmd < 0; ++a2)
                if (p5_fan_covers(me->pos, (Command)a2, s->players[t].pos) ||
                    p5_fan_covers(me->pos, (Command)a2, A->pred[t])) A->force_cmd = a2;
    }

    /* ---- 소유자 이동: 고른 성향의 가중 경로로 출구까지 ---- */
    if (carrying) {
        int sty = A->style == P6_BREAKER || A->style == P6_SURVIVOR ? A->style : P6_RUNNER;
        if (sty == P6_RUNNER && b->rush_mode == 0 && p5_steps(map, me->pos, s->exit, 1) > 8) sty = P6_SURVIVOR; /* [P9/P10] 신중 모드에서 출구가 멀면 안전 경로 */
        /* [P7] 출구 4칸 이내 HP2: 남은 경로에서 맞을 수 있는 턴 수를 센다. 게이지 0인 적은 이번 턴만 못 치고
           다음 턴부터는 회복한다고 본다. 두 번 맞는 경로(=사망)면 한 번 이하로 맞는 칸을 고른다. */
        if (me->hp >= 2 && p5_steps(map, me->pos, s->exit, 1) <= 4) {
            const int* dexit = p5_distances(map, s->exit, 1);
            int hits_of[4], bestd = -1, besth = 99, bestlen = 99;
            for (d = 0; d < 4; ++d) {
                Position q = { me->pos.x + p5_dx[d], me->pos.y + p5_dy[d] }, c = q; int t = 1, h = 0, len = 0;
                hits_of[d] = 99;
                if (!p6_walk(s, q, 1) || A->occ[q.y * n + q.x]) continue;
                for (;;) {
                    int k5, hit = 0, bd = -1, bv;
                    for (j = 0; j < PLAYER_COUNT; ++j) {
                        if (j == s->self || !p6_alive(s, j)) continue;
                        if (t == 1) { if (s->players[j].attack_charge > 0 && p6_cheb(s->players[j].pos, c) <= 1) hit = 1; }
                        else if (p6_cheb(s->players[j].pos, c) <= t) hit = 1;
                    }
                    h += hit; ++len;
                    if (p5_same(c, s->exit) || len > 5) break;
                    bv = dexit[c.y * n + c.x];
                    for (k5 = 0; k5 < 4; ++k5) {
                        Position r = { c.x + p5_dx[k5], c.y + p5_dy[k5] };
                        if (p6_walk(s, r, 1) && dexit[r.y * n + r.x] < bv) { bv = dexit[r.y * n + r.x]; bd = k5; }
                    }
                    if (bd < 0) break;
                    c.x += p5_dx[bd]; c.y += p5_dy[bd]; ++t;
                }
                hits_of[d] = h;
                if (h < besth || (h == besth && len < bestlen)) { besth = h; bestlen = len; bestd = d; }
            }
            if (bestd >= 0 && besth <= 1) { A->carrier_move = bestd; goto p7_carrier_done; }
        }
        double best = P6_FAR;
        for (d = 0; d < 4; ++d) {
            Position q = { me->pos.x + p5_dx[d], me->pos.y + p5_dy[d] }; double v;
            if (!p6_walk(s, q, 1) || A->occ[q.y * n + q.x]) continue;
            if (p5_same(q, s->exit)) { A->carrier_move = d; break; }
            v = A->dist[sty][q.y * n + q.x];
            if (v < best) { best = v; A->carrier_move = d; }
        }
    }
p7_carrier_done:;
#ifdef P6_DEBUG
    fprintf(stderr, "T%d P%d hp%d ch%d style=%s blk=%d hunt=%d mix=[%.2f %.2f %.2f %.2f %.2f %.2f %.2f] esc=%.2f fin=%d stag=%d idle=%d\n",
        s->turn, s->self, me->hp, me->attack_charge, p6_style_name[A->style], A->blocker, A->hunt,
        A->mix[0], A->mix[1], A->mix[2], A->mix[3], A->mix[4], A->mix[5], A->mix[6], escape_p, finished, stag, b->idle_attacks);
#else
    (void)p6_style_name;
#endif
}

/* ======================================================================
 * [P11] 추격 판단 / 열쇠 소지 전진 (시뮬레이션 분석 후 추가)
 * - 상대가 열쇠를 들었을 때: 내가 앞질러 막을 칸이 있으면 그쪽으로,
 *   나는 못 막지만 막아 줄 다른 플레이어가 있으면 충돌 지점 근처로 따라가 어부지리,
 *   아무도 못 막으면 추격을 포기하고 열쇠 시작점 옆에서 다음 열쇠를 기다린다.
 * - 열쇠를 들고 HP 1이면 왕복하지 않고 출구 최단경로로 계속 전진한다.
 * ====================================================================== */
static int p5x_walkable(const Snapshot* s, Position p)
{
    return p5_inside(s, p) && s->terrain[p.y][p.x] != '#' && s->terrain[p.y][p.x] != 'E';
}

/* 이번 턴에 p를 공격할 수 있는(체비셰프 1, 충전>0, 비소유자) 상대 수 */
static int p5x_threat(const Snapshot* s, Position p, int ignore)
{
    int i, n = 0;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        const PlayerState* q = &s->players[i];
        if (i == s->self || i == ignore || q->hp <= 0 || q->rank || i == s->key_owner || q->attack_charge <= 0) continue;
        if (abs(q->pos.x - p.x) <= 2 && abs(q->pos.y - p.y) <= 2) n += (abs(q->pos.x - p.x) <= 1 && abs(q->pos.y - p.y) <= 1) ? 3 : 1;
    }
    return n;
}

/* who가 소유자 carrier의 출구 최단경로를 먼저 막을 수 있는가.
   X: 소유자 경로 위 칸, Y: X 또는 X 옆(공격 위치). who가 Y에 X 도착 1턴 전까지 가면 성공. */
static int p5x_intercept(P5Map* map, const Snapshot* s, int who, int carrier, Position* outY, Position* outX)
{
    const int* dc = p5_distances(map, s->players[carrier].pos, 1);
    const int* de = p5_distances(map, s->exit, 1);
    const int* dw = p5_distances(map, s->players[who].pos, 0);
    int total = dc[s->exit.y * s->size + s->exit.x], x, y, d, best_t = 100000, best_slack = -1, found = 0;
    if (total >= P5_INF) return 0;
    for (y = 0; y < s->size; ++y) for (x = 0; x < s->size; ++x) {
        int idx = y * s->size + x, tx;
        Position X = { x, y };
        if (!p5x_walkable(s, X) || dc[idx] >= P5_INF || de[idx] >= P5_INF || dc[idx] + de[idx] != total || dc[idx] < 1) continue;
        tx = dc[idx];
        for (d = -1; d < 4; ++d) {
            Position Y = X; int t, slack;
            if (d >= 0) { Y.x += p5_dx[d]; Y.y += p5_dy[d]; }
            if (!p5x_walkable(s, Y)) continue;
            t = dw[Y.y * s->size + Y.x]; if (t >= P5_INF) continue;
            slack = tx - 1 - t;
            if (slack < 0) continue;
            if (t < best_t || (t == best_t && slack > best_slack)) { best_t = t; best_slack = slack; *outY = Y; *outX = X; found = 1; }
        }
    }
    return found;
}

/* target으로 한 걸음. 이미 도착이면 -2, 갈 수 없으면 -1 */
static int p5x_step_toward(P5Map* map, const Snapshot* s, Position target)
{
    Position me = s->players[s->self].pos; int d, best = -1, bt = 1000000;
    const int* dt = p5_distances(map, target, 0);
    int here = dt[me.y * s->size + me.x];
    if (p5_same(me, target)) return -2;
    for (d = 0; d < 4; ++d) {
        Position n = { me.x + p5_dx[d], me.y + p5_dy[d] }; int v;
        if (!p5x_walkable(s, n) || p5x_occupied(s, n)) continue;
        if (dt[n.y * s->size + n.x] >= here) continue;
        v = p5x_threat(s, n, -1);
        if (v < bt) { bt = v; best = d; }
    }
    return best;
}

/* 상대 소유 중 추격 판단. 강제 명령 또는 -1(기존 탐색에 맡김) */
static int p5x_chase(P5Map* map, const Snapshot* s, const P5Memory* memory, int memory_valid, int* mode)
{
    const int self = s->self, carrier = s->key_owner;
    Position me = s->players[self].pos, Y, X, bestX = { 0, 0 }, bestY = { 0, 0 };
    const int* dc; int i, d, best_clash = 100000, has_blocker = 0, r;
    *mode = 0;
    if (carrier < 0 || carrier == self || s->players[self].hp <= 0) return -1;
    /* 이미 붙어 있으면 기존 탐색(공격 판단)에 맡긴다 */
    if (abs(me.x - s->players[carrier].pos.x) + abs(me.y - s->players[carrier].pos.y) <= 2) return -1;
    /* 1) 내가 앞질러 막을 수 있으면 막을 칸으로 */
    if (p5x_intercept(map, s, self, carrier, &Y, &X)) {
        *mode = 1;
        r = p5x_step_toward(map, s, Y);
        return r >= 0 ? r : -1; /* 도착했으면 탐색이 공격 타이밍을 고른다 */
    }
    /* 2) 막아 줄 다른 플레이어가 있으면 충돌 지점 근처로 따라간다(어부지리) */
    dc = p5_distances(map, s->players[carrier].pos, 1);
    for (i = 0; i < PLAYER_COUNT; ++i) {
        const PlayerState* b = &s->players[i];
        Position by, bx;
        if (i == self || i == carrier || b->hp <= 0 || b->rank) continue;
        if (memory_valid && memory->brain.initialized && memory->brain.prof[i].samples >= 6 &&
            memory->brain.prof[i].aggression < 0.35f) continue; /* 싸움을 피하는 성향은 막아 주지 않는다 */
        if (!p5x_intercept(map, s, i, carrier, &by, &bx)) continue;
        if (dc[bx.y * s->size + bx.x] < best_clash) { best_clash = dc[bx.y * s->size + bx.x]; bestX = bx; bestY = by; has_blocker = 1; }
    }
    if (has_blocker) {
        const int* dw = p5_distances(map, me, 0); Position goal = me; int gbest = 100000;
        *mode = 2;
        for (d = 0; d < 4; ++d) { /* 열쇠가 떨어질 칸(X) 옆, 막는 쪽 공격 범위 밖 */
            Position z = { bestX.x + p5_dx[d], bestX.y + p5_dy[d] }; int t;
            if (!p5x_walkable(s, z) || p5_same(z, bestY)) continue;
            if (abs(z.x - bestY.x) <= 1 && abs(z.y - bestY.y) <= 1) continue;
            t = dw[z.y * s->size + z.x];
            if (t < gbest) { gbest = t; goal = z; }
        }
        if (gbest >= 100000) goal = bestX;
        r = p5x_step_toward(map, s, goal);
        return r >= 0 ? r : -1;
    }
    /* 3) 아무도 못 막으면 추격 포기: 열쇠 시작점 옆에서 다음 열쇠를 기다린다 */
    {
        const int* dw = p5_distances(map, me, 0); Position goal = me; int gbest = 100000, at_post = 0;
        *mode = 3;
        for (d = 0; d < 4; ++d) {
            Position z = { s->key_start.x + p5_dx[d], s->key_start.y + p5_dy[d] }; int t;
            if (!p5x_walkable(s, z)) continue;
            if (p5_same(z, me)) at_post = 1;
            t = dw[z.y * s->size + z.x];
            if (t < gbest) { gbest = t; goal = z; }
        }
        if (at_post) { /* 자리 유지: 시작점 옆 다른 빈칸으로 오가며 충전 */
            for (d = 0; d < 4; ++d) {
                Position n = { me.x + p5_dx[d], me.y + p5_dy[d] };
                if (!p5x_walkable(s, n) || p5x_occupied(s, n)) continue;
                if (abs(n.x - s->key_start.x) + abs(n.y - s->key_start.y) == 1 && p5x_threat(s, n, -1) == 0) return d;
            }
            return -1;
        }
        r = p5x_step_toward(map, s, goal);
        return r >= 0 ? r : -1;
    }
}

/* 열쇠를 들고 HP 1: 출구까지 최단경로로 계속 전진(같은 거리면 위협이 적은 칸) */
static int p5x_carrier_commit(P5Map* map, const Snapshot* s)
{
    Position me = s->players[s->self].pos; int d, best = -1, bt = 1000000;
    int here = p5_steps(map, me, s->exit, 1);
    for (d = 0; d < 4; ++d) {
        Position n = { me.x + p5_dx[d], me.y + p5_dy[d] }; int v;
        if (!p5_inside(s, n) || s->terrain[n.y][n.x] == '#' || p5x_occupied(s, n)) continue;
        if (p5_same(n, s->exit)) return d;
        if (p5_steps(map, n, s->exit, 1) >= here) continue;
        v = p5x_threat(s, n, -1);
        if (v < bt) { bt = v; best = d; }
    }
    return best;
}

Command player5_choose_command(const char* state_path)
{
    Snapshot root; P5Map map; P5Node* beams, * next, * swap; P5Memory memory;
    FILE* file = fopen(state_path, "r"); clock_t started = clock();
    int ok, model, depth, i, j, action, n, at, cancelled, counts[P5_MODELS];
    double risk[COMMAND_COUNT], values[P5_MODELS][COMMAND_COUNT], weights[P5_MODELS], loop_cost[COMMAND_COUNT] = { 0 }, plan_bonus[COMMAND_COUNT] = { 0 };
    int fatal[COMMAND_COUNT], reset, memory_valid, defending = 0; unsigned int blockers;
    char memory_path[1024];
    Command result = COMMAND_ATTACK_UP, opening_hint = COMMAND_COUNT;
    int p5x_forced = -1; /* 규칙이 행동을 확정하면 0 이상: 탐색을 건너뛴다 */
    if (!file)return result; ok = snapshot_read(file, &root); fclose(file);
    if (!ok || root.turn < 0 || !p5_inside(&root, root.key) || !p5_inside(&root, root.key_start) || !p5_inside(&root, root.exit))return result;
    //snapshot_forecast_expiring_key(&root);
    /* This is the only guaranteed immediate escape shortcut. HP1 exits still
       undergo every model and joint alternative check. */
    if (root.key_owner == root.self && root.players[root.self].hp == 2) {
        for (i = 0; i < 4; ++i) {
            Position p = { root.players[root.self].pos.x + p5_dx[i],root.players[root.self].pos.y + p5_dy[i] };
            if (p5_same(p, root.exit))return (Command)i;
        }
    }
    result = p5_model(&root); opening_hint = result;
    memset(&map, 0, sizeof(map)); map.terrain = &root; map.cells = root.size * root.size;
    map.distance = (int*)malloc((size_t)2 * map.cells * map.cells * sizeof(int));
    beams = (P5Node*)calloc(P5_MODELS * P5_WIDTH, sizeof(*beams)); next = (P5Node*)calloc(P5_MODELS * P5_WIDTH, sizeof(*next));
    if (!map.distance || !beams || !next) { free(map.distance); free(beams); free(next); return result; }
    memory_path[0] = '\0';
    if (strlen(state_path) < sizeof(memory_path) - 32)snprintf(memory_path, sizeof(memory_path), "%s.p5-%d-memory", state_path, root.self);
    memory_valid = p5_memory_load(memory_path, &root, &memory);
    if (memory_valid && memory.observed.turn == root.turn) {
        result = (Command)memory.action;
        free(map.distance); free(beams); free(next); return result;
    }
    p6_assign_styles(&root, &memory, memory_valid); /* [P6] 번호 대신 관측 성향으로 상대 예측 */
    blockers = p5_blockers(&root); p5_model_weights(&map, &root, blockers, weights);
    p5_observe(&map, &root, &memory, memory_valid, weights);
    p5_escape_routes(&map, &root, &memory);
    p5_update_plan(&map, &root, weights, &memory);
    p6_think(&map, &root, &memory, memory_valid, weights, blockers, &p6a); /* [P6] 분석·성향 판단 */
    if (p6a.force_cmd >= 0) p5x_forced = p6a.force_cmd; /* [P6] 교착 돌파(열쇠 내려놓기/길막 공격) */
    /* The tournament version already changes its fallback from a lost key race
       to route interception.  In the first 20 turns, give that original choice
       only a small tie-breaking bonus when another player is three pickup turns
       ahead; the full six-model search remains free to reject it. */
    if (root.turn <= 20 && root.key_owner < 0 && opening_hint >= 0 && opening_hint < 12) {
        int mine = p5_pickup_steps(&map, &root, root.players[root.self].pos), fastest = 1000;
        for (i = 0; i < PLAYER_COUNT; ++i)if (i != root.self && root.players[i].hp > 0) {
            int eta = p5_pickup_steps(&map, &root, root.players[i].pos);
            if (eta < fastest)fastest = eta;
        }
        if (mine >= fastest + 3)plan_bonus[opening_hint] += 18;
    }
    if (p5x_forced < 0 && root.key_owner == root.self && root.players[root.self].hp == 2 && p6a.carrier_move >= 0) {
        /* [P6] HP 2 소유자: 위험·길막을 반영한 가중 경로로 출구까지 전진 (한 번 맞아도 생존) */
        p5x_forced = p6a.carrier_move;
    }
    {
        /* 과제 규칙: 턴 제한이 없어서, 상대를 기다리며 같은 칸을 오가면 경기가 끝나지 않을 수 있다.
           남은 상대가 1명 이하인데 18턴, 또는 상대 수와 무관하게 60턴 동안 열쇠/출구 쪽 진척이 없으면
           교착으로 보고, 위험을 감수하고 최단경로로 열쇠(소지 중이면 출구)로 간다.
           한 번 시작하면 죽거나 누가 탈출할 때까지 유지한다. 소지 중에는 절대 공격하지 않는다. */
        Position me = root.players[root.self].pos; int left = 0, left_before = 0, d, here, bd = -1, bv = 1000, bt = 100, blocked = -1;
        for (i = 0; i < PLAYER_COUNT; ++i)if (i != root.self && root.players[i].rank == 0)++left;
        for (i = 0; i < PLAYER_COUNT; ++i)if (i != root.self && memory.observed.players[i].rank == 0)++left_before;
        if (!memory_valid || memory.observed.turn + 1 != root.turn || left != left_before ||
            memory.observed.players[root.self].deaths != root.players[root.self].deaths)memory.breaker = 0;
        if ((left <= 1 && memory.stagnation >= P5X_STALL_TURNS) || memory.stagnation >= P5X_STALL_LONG)memory.breaker = 1;
        if (p5x_forced < 0 && memory.breaker && root.key_owner < 0) {
            here = p5_pickup_steps(&map, &root, me);
            for (d = 0; d < 4; ++d) {
                Position n = { me.x + p5_dx[d],me.y + p5_dy[d] }; int v, t;
                if (here == 0) { if (p5_same(n, root.key))bd = 8 + d; continue; } /* 열쇠 옆이면 바로 집는다 */
                if (!p5_inside(&root, n) || root.terrain[n.y][n.x] == '#' || root.terrain[n.y][n.x] == 'E')continue;
                v = p5_pickup_steps(&map, &root, n); if (v >= here)continue;
                if (p5x_occupied(&root, n)) { if (blocked < 0)blocked = 4 + d; continue; } /* 길을 막은 상대는 때린다(비소지) */
                t = p5x_enemies_near(&root, n, 1);
                if (v < bv || (v == bv && t < bt)) { bv = v; bt = t; bd = d; }
            }
            if (bd < 0)bd = blocked;
        }
        else if (p5x_forced < 0 && memory.breaker && root.key_owner == root.self) {
            here = p5_steps(&map, me, root.exit, 1);
            for (d = 0; d < 4; ++d) {
                Position n = { me.x + p5_dx[d],me.y + p5_dy[d] }; int v, t;
                if (!p5_inside(&root, n) || root.terrain[n.y][n.x] == '#' || p5x_occupied(&root, n))continue;
                v = p5_steps(&map, n, root.exit, 1); if (v >= here)continue;
                t = p5x_enemies_near(&root, n, 1);
                if (v < bv || (v == bv && t < bt)) { bv = v; bt = t; bd = d; }
            }
        }
        if (bd >= 0)p5x_forced = bd;
    }
    p5_root_uncertainty(&map, &root, weights, risk, fatal);
    /* Emergency key banking for the official 30-turn floor rule.  It is viable
       only when the next exponential rest and enemy arrival both leave enough
       time to reclaim a spawn-adjacent key. */
    if (p5x_forced < 0 && root.key_owner == root.self && root.players[root.self].hp == 1 &&
        root.players[root.self].deaths < 5 && p5_steps(&map, root.players[root.self].pos, root.exit, 1)>2) {
        Position me = root.players[root.self].pos, spawn = root.players[root.self].spawn;
        int dangerous = 0, d, best_dir = -1, best_enemy = 0;
        uint64_t reclaim_rest = UINT64_C(1) << root.players[root.self].deaths;
        for (d = 0; d < 4; ++d)if (fatal[d] || risk[d] >= 900)++dangerous;
        if (dangerous == 4) {
            for (d = 0; d < 4; ++d) {
                Position drop = { me.x + p5_dx[d],me.y + p5_dy[d] }; int i, nearest = 1000;
                if (!p5_inside(&root, drop) || root.terrain[drop.y][drop.x] != ' ' ||
                    p5x_occupied(&root, drop) || abs(drop.x - spawn.x) + abs(drop.y - spawn.y) != 1)continue;
                for (i = 0; i < PLAYER_COUNT; ++i) {
                    int eta;
                    if (i == root.self || root.players[i].hp <= 0)continue;
                    eta = p5_steps(&map, root.players[i].pos, drop, 0);
                    if (eta < nearest)nearest = eta;
                }
                if ((uint64_t)nearest >= reclaim_rest + 3 && nearest > best_enemy) { best_enemy = nearest; best_dir = d; }
            }
            if (best_dir >= 0)p5x_forced = COMMAND_DROP_UP + best_dir;
        }
    }
    if (p5x_forced < 0 && root.key_owner == root.self && root.players[root.self].hp == 1) {
        int c = p5x_carrier_commit(&map, &root); /* [P11] HP1 소유자는 왕복 대신 전진 */
        if (c >= 0) p5x_forced = c;
    }
    if (p5x_forced < 0 && root.key_owner >= 0 && root.key_owner != root.self) {
        int chase_mode, c = p5x_chase(&map, &root, &memory, memory_valid, &chase_mode); /* [P11] 추격 판단 */
        if (c >= 0) p5x_forced = c;
    }
    for (action = 4; action < 8; ++action)if (p5_holding_attack(&map, &root, &memory, (Command)action))defending = 1;
    if (p5_plan_relevant(&map, &root, &memory)) {
        int before = p5_steps(&map, root.players[root.self].pos, memory.waypoint, 0);
        for (action = 0; action < 12; ++action) {
            if (action < 4) {
                Position p = { root.players[root.self].pos.x + p5_dx[action],root.players[root.self].pos.y + p5_dy[action] };
                if (p5_inside(&root, p))plan_bonus[action] = 40 * (before - p5_steps(&map, p, memory.waypoint, 0));
            }
            else if (action < 8) {
                if (p5_holding_attack(&map, &root, &memory, (Command)action))plan_bonus[action] += 35;
                if (memory.tactic == P5_PLAN_SKIRMISH)for (i = 0; i < PLAYER_COUNT; ++i)
                    if (i != root.self && root.players[i].hp > 0 && p5_steps(&map, root.players[i].pos, root.key, 0) <= 3 &&
                        p5_fan_covers(root.players[root.self].pos, (Command)action, root.players[i].pos))
                        plan_bonus[action] += root.players[i].hp == 1 ? 25 : 15;
            }
            else plan_bonus[action] = 50;
        }
    }
    reset = root.key_owner < 0 && root.players[root.self].hp == 1 && root.players[root.self].deaths < 3 &&
        !defending && ((blockers && root.turn >= 16) || memory.stagnation >= 10);
    if (p6a.reset) reset = 1; /* [P6] 돌파/사냥 성향 + HP1: 맞교환 허용 */
    if (memory.stagnation >= 4) {
        for (action = 0; action < 8; ++action) {
            Position destination = root.players[root.self].pos; int visits = 0;
            if (action < 4) { destination.x += p5_dx[action]; destination.y += p5_dy[action]; }
            for (i = 0; i < memory.trail_count; ++i)if (p5_same(destination, memory.trail[i]))++visits;
            loop_cost[action] = 20 * visits;
            if (action >= 4)loop_cost[action] += 20 + 3 * (memory.stagnation > 30 ? 30 : memory.stagnation);
            if (p5_holding_attack(&map, &root, &memory, (Command)action))loop_cost[action] = 0;
            else if (action < 4 && p5_plan_relevant(&map, &root, &memory) &&
                p5_inside(&root, destination) && p5_steps(&map, destination, memory.waypoint, 0) <
                p5_steps(&map, root.players[root.self].pos, memory.waypoint, 0))loop_cost[action] = 0;
        }
    }
    for (model = 0; model < P5_MODELS; ++model) {
        counts[model] = 1; beams[model * P5_WIDTH].state = root; beams[model * P5_WIDTH].winner = -1;
        beams[model * P5_WIDTH].last = beams[model * P5_WIDTH].previous = root.players[root.self].pos;
        beams[model * P5_WIDTH].travel_history = 1;
    }
    for (depth = 0; depth < P5_DEPTH && p5x_forced < 0; ++depth) { /* 규칙이 행동을 확정했으면 탐색 생략 */
        int complete = 1, next_counts[P5_MODELS];
        for (model = 0; model < P5_MODELS && complete; ++model) {
            int offset = model * P5_WIDTH; n = 0;
            for (action = 0; action < COMMAND_COUNT; ++action)values[model][action] = -1e30;
            for (i = 0; i < counts[model]; ++i) {
                P5Node* parent = &beams[offset + i]; Snapshot start = parent->state; Command commands[PLAYER_COUNT];
                if (depth && (double)(clock() - started) / CLOCKS_PER_SEC > P5_TIME_LIMIT) { complete = 0; break; }
                if (depth && parent->winner < 0)p5_next_turn(&start);
                p5_hypothesis(&map, &start, model, commands);
                for (action = 0; action < (parent->winner < 0 ? COMMAND_COUNT : 1); ++action) {
                    P5Node candidate = *parent; int moved = 0, hits = 0;
                    if (action >= 12)continue; /* 열쇠를 스스로 버리는 명령은 탐색하지 않는다 */
                    if (action >= 4 && action < 8 && start.key_owner == start.self)continue; /* 과제 규칙: 열쇠 소유 중 공격은 취소+피해이므로 탐색하지 않는다 */
                    candidate.state = start; commands[start.self] = (Command)action;
                    if (parent->winner < 0) {
                        candidate.winner = p5_simulate(&candidate.state, commands, &cancelled);
                        if (start.players[start.self].hp > 0 && cancelled)continue;
                        candidate.cost += 7;
                        if (action >= 12) { candidate.cost += 160; candidate.released = 1; }
                        for (j = 0; j < PLAYER_COUNT; ++j)if (j != start.self && candidate.state.players[j].hp < start.players[j].hp)hits = 1;
                        if (action >= 4 && action < 8 && !hits && !p5_holding_attack(&map, &start, &memory, (Command)action))candidate.cost += 20;
                        moved = !p5_same(candidate.state.players[start.self].pos, start.players[start.self].pos);
                        if (moved && parent->travel_history >= 2 && p5_same(candidate.state.players[start.self].pos, parent->previous) &&
                            candidate.state.key_owner == start.key_owner && !hits &&
                            !(p5_plan_relevant(&map, &start, &memory) &&
                                p5_steps(&map, candidate.state.players[start.self].pos, memory.waypoint, 0) <
                                p5_steps(&map, start.players[start.self].pos, memory.waypoint, 0)))candidate.cost += 80;
                        if (candidate.state.players[start.self].hp > 0) {
                            candidate.previous = parent->last; candidate.last = candidate.state.players[start.self].pos;
                            candidate.travel_history = parent->travel_history + 1;
                        }
                        else candidate.travel_history = 0;
                        if (candidate.state.key_owner == start.self)candidate.cost += 2 * p5_steps(&map, candidate.state.players[start.self].pos, start.exit, 1);
                        else if (candidate.state.key_owner < 0)candidate.cost += 2 * p5_pickup_steps(&map, &candidate.state, candidate.state.players[start.self].pos);
                    }
                    if (!depth)candidate.first = action;
                    candidate.score = p5_evaluate(&map, &candidate, &root, blockers, reset);
                    if (candidate.winner < 0)candidate.score += p5_escape_value(&map, &candidate.state, &root);
                    if (candidate.winner < 0)candidate.score += p5_plan_value(&map, &candidate.state, &root, &memory);
                    {
                        int same_first = 0, worst = -1;
                        for (j = 0; j < n; ++j)if (next[offset + j].first == candidate.first) { ++same_first; worst = j; }
                        if (same_first >= 3) { /* 첫 행동당 노드 상한 */
                            if (next[offset + worst].score >= candidate.score)continue;
                            for (j = worst; j + 1 < n; ++j)next[offset + j] = next[offset + j + 1]; --n;
                        }
                    }
                    for (j = 0; j < n; ++j)if (next[offset + j].first == candidate.first && next[offset + j].winner == candidate.winner &&
                        !memcmp(&next[offset + j].state, &candidate.state, sizeof(Snapshot)))break;
                    if (j < n) {
                        if (next[offset + j].score >= candidate.score)continue;
                        for (at = j; at + 1 < n; ++at)next[offset + at] = next[offset + at + 1]; --n;
                    }
                    at = n; while (at > 0 && candidate.score > next[offset + at - 1].score)--at;
                    if (at >= P5_WIDTH)continue; if (n < P5_WIDTH)++n;
                    for (j = n - 1; j > at; --j)next[offset + j] = next[offset + j - 1]; next[offset + at] = candidate;
                }
            }
            next_counts[model] = n;
            for (i = 0; i < n; ++i)if (next[offset + i].score > values[model][next[offset + i].first])values[model][next[offset + i].first] = next[offset + i].score;
        }
        if (!complete)break;
        {
            double best = -1e30;
            for (action = 0; action < COMMAND_COUNT; ++action) {
                double mean = 0, worst = 1e30, total = 0, value, ordered[P5_MODELS], mass[P5_MODELS], cumulative = 0; int viable = 0;
                for (model = 0; model < P5_MODELS; ++model) {
                    double v = values[model][action]; int index = model;
                    if (v < -1e20)v = -10000; else ++viable;
                    mean += weights[model] * v; total += weights[model];
                    while (index > 0 && v < ordered[index - 1]) { ordered[index] = ordered[index - 1]; mass[index] = mass[index - 1]; --index; }
                    ordered[index] = v; mass[index] = weights[model];
                }
                if (!viable)continue;
                for (model = 0; model < P5_MODELS; ++model) { cumulative += mass[model]; worst = ordered[model]; if (cumulative >= total * 0.2)break; }
                if (!reset && fatal[action] && root.players[root.self].hp == 1 && worst > -6500)worst = -6500;
                {
                    double worst_weight = root.players[root.self].hp <= 1 ? 0.35 : 0.18;
                    double risk_scale = reset ? 0.12 : (root.players[root.self].hp <= 1 ? 1.0 : 0.55);
                    /* HP 2의 집기는 한 번 피해를 받아도 생존하므로 우승 기회를
                       위해 추가 위험을 허용한다. */
                    if (action >= 8 && action < 12 && root.players[root.self].hp == MAX_HP)
                        risk_scale *= 0.65;
                    value = (1.0 - worst_weight) * (mean / total) + worst_weight * worst -
                        risk[action] * risk_scale * p6a.risk_mult - loop_cost[action] + plan_bonus[action] + p6a.bonus[action];
                }
                if (value > best) { best = value; result = (Command)action; }
            }
        }
        swap = beams; beams = next; next = swap;
        for (model = 0; model < P5_MODELS; ++model)counts[model] = next_counts[model];
    }
    if (p5x_forced >= 0)result = (Command)p5x_forced;
    if (root.key_owner == root.self && result >= 4 && result < 8) { /* 과제 규칙: 열쇠 소유 중에는 공격 대신 출구에 가까워지는 빈 칸으로 */
        int d, best = 100000; Position me = root.players[root.self].pos;
        for (d = 0; d < 4; ++d) {
            Position n = { me.x + p5_dx[d],me.y + p5_dy[d] }; int v;
            if (!p5_inside(&root, n) || root.terrain[n.y][n.x] == '#' || p5x_occupied(&root, n))continue;
            v = p5_steps(&map, n, root.exit, 1); if (v < best) { best = v; result = (Command)d; }
        }
    }
    if (result >= 4 && result < 8 && root.players[root.self].attack_charge <= 0) {
        /* FinalExam02: 충전 0 공격은 취소+피해 1이므로 빈 칸으로 이동해 충전한다 */
        int d, bestv = 1000000; Position me = root.players[root.self].pos;
        for (d = 0; d < 4; ++d) {
            Position q = { me.x + p5_dx[d],me.y + p5_dy[d] }; int v;
            if (!p5_inside(&root, q) || root.terrain[q.y][q.x] == '#' || p5x_occupied(&root, q)) continue;
            if (root.terrain[q.y][q.x] == 'E' && root.key_owner != root.self) continue;
            v = 10 * p5x_enemies_near(&root, q, 1) + (root.key_owner < 0 ? p5_pickup_steps(&map, &root, q) : 0);
            if (v < bestv) { bestv = v; result = (Command)d; }
        }
    }
    p5_memory_save(memory_path, &root, result, &memory);
    free(map.distance); free(beams); free(next); return result;
}

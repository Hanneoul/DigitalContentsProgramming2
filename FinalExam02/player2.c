#include "player_api.h"

/* 화면에 표시할 팀 이름 (UTF-8) */
char player2_name[PLAYER_NAME_BYTES] = u8"세얼간이";

#define P2_INF        100000000
#define P2_BASE_COST  100
#define P2_MEM_MAGIC  0x50324645u
#define P2_SAFE_T     96
#define P2_HIST_LEN   10

static const int P2_DX[4] = { 0, 0, -1, 1 };
static const int P2_DY[4] = { -1, 1, 0, 0 };

/* ======================================================================
   1. 성향(Persona) 및 다중 가중치 프로파일
   ====================================================================== */
typedef enum {
    PERSONA_RUSH = 0, /* 고속 돌파형: HP 2 열쇠 운반·선점 시 출구 직진 */
    PERSONA_SURVIVAL = 1, /* 생존 기동형: HP 1 위기 시 안전한 우회·이탈 */
    PERSONA_HUNTER = 2, /* 능동 추격형: 소지자 경로 추격 및 고이득 교전 */
    PERSONA_BREAKER = 3  /* 교착 타파형: 반복/외길 봉쇄 시 돌파 */
} P2Persona;

typedef struct {
    double wSafety, wWin, wCombat, wCharge;
    int    astarRisk;
} P2WeightProfile;

static const P2WeightProfile P2_PROFILES[4] = {
    /* wSafety, wWin, wCombat, wCharge, astarRisk */
    { 0.90, 1.65, 0.90, 0.80,  4 }, /* PERSONA_RUSH     */
    { 2.00, 1.00, 0.65, 1.05, 14 }, /* PERSONA_SURVIVAL */
    { 1.00, 1.35, 1.65, 0.85,  6 }, /* PERSONA_HUNTER   */
    { 0.50, 1.90, 1.25, 0.70,  2 }  /* PERSONA_BREAKER  */
};

typedef struct { int x, y, f, g, h, r; } P2HeapNode;

typedef struct {
    int count;
    Position pos[5];
    int moveProb[5];
    int atkDirProb[4];
    Command nomCmd;
} P2EnemyModel;

typedef struct {
    int guaranteedWin, selfCancelled;
    int dmgPermille, deathPermille, cancelPermille, enemyWinPermille;
} P2SimOutcome;

typedef struct {
    unsigned int magic, mapHash, myDeaths;
    int turn, self, size, leftEnemies;
    Position mySpawn, exitPos, keyStart;

    int lastOwner, stallTurns, bestMetric;
    unsigned char lastPhase;

    int siegeTarget, siegeUntil, dropCooldown;
    Position siegeKeyPos;

    int enemyDropBy, enemyDropTurn;
    Position enemyDropPos;

    int histCount;
    Position histPos[P2_HIST_LEN];
    int histCmd[P2_HIST_LEN];
    unsigned char histDanger[P2_HIST_LEN];
    unsigned char histPhase[P2_HIST_LEN];

    Position prevPos[PLAYER_COUNT];
    unsigned char prevAlive[PLAYER_COUNT];
    int stationary[PLAYER_COUNT];
} P2Memory;

typedef struct {
    Snapshot s;
    P2Memory mem;
    char memPath[1024];
    int memReady;

    int n, me, mx, my, myHp, myCharge, myDeaths, owner, keyMoved;
    int aliveEnemies, finishedCount, minEnemyKeyDist;
    int safeEscapeDir, safeEscapeTurns, committedRushDir;
    unsigned int frontierBlockers;

    int myWinScore, topEnemyWinScore;
    int enemyWinScore[PLAYER_COUNT], killValue[PLAYER_COUNT];
    P2EnemyModel emod[PLAYER_COUNT];

    P2Persona persona;
    P2WeightProfile weights;
    unsigned int bannedCmdMask;
    int loopDeadlock;

    int occ[MAP_MAX][MAP_MAX], goal[MAP_MAX][MAP_MAX];
    int distExit[MAP_MAX][MAP_MAX], distKey[MAP_MAX][MAP_MAX];
    int distMe[MAP_MAX][MAP_MAX], distMeExitAllow[MAP_MAX][MAP_MAX];
    int distCarrier[MAP_MAX][MAP_MAX], distPure[MAP_MAX][MAP_MAX];
    int distSafe[MAP_MAX][MAP_MAX];

    int armedAdj[MAP_MAX][MAP_MAX];
    int hitProb[MAP_MAX][MAP_MAX], collideProb[MAP_MAX][MAP_MAX];
    int respawnWarn[MAP_MAX][MAP_MAX];
    int corridorIntercept[MAP_MAX][MAP_MAX];
    int loopPenalty[MAP_MAX][MAP_MAX];
    int reach[PLAYER_COUNT][MAP_MAX][MAP_MAX];
    unsigned char isCorridor[MAP_MAX][MAP_MAX];

    P2HeapNode heap[MAP_MAX * MAP_MAX];
    int heapPos[MAP_MAX][MAP_MAX];
    unsigned char closed[MAP_MAX][MAP_MAX];
    Position bfsQ[MAP_MAX * MAP_MAX];
    int tmpDist[MAP_MAX][MAP_MAX], tmpSrc[MAP_MAX][MAP_MAX];
} P2Ctx;

/* ======================================================================
   2. 기본 유틸리티 & 이진 최소 힙 (Min-Heap)
   ====================================================================== */
static int in_bounds(int n, int x, int y) { return x >= 0 && y >= 0 && x < n && y < n; }

static int can_pass(const Snapshot* s, int x, int y, int allowExit)
{
    return in_bounds(s->size, x, y) && s->terrain[y][x] != '#' &&
        (allowExit || s->terrain[y][x] != 'E');
}

static int is_enemy(const Snapshot* s, int i)
{
    return i != s->self && s->players[i].hp > 0 && s->players[i].rank == 0;
}

static int enemy_can_atk(const Snapshot* s, int i)
{
    return is_enemy(s, i) && i != s->key_owner && s->players[i].attack_charge > 0;
}

static int cheb(int x1, int y1, int x2, int y2)
{
    int dx = abs(x1 - x2), dy = abs(y1 - y2);
    return dx > dy ? dx : dy;
}

static int in_fan(int mx, int my, int dir, int tx, int ty)
{
    int fx = mx + P2_DX[dir], fy = my + P2_DY[dir];
    return (dir < 2) ? (ty == fy && abs(tx - fx) <= 1)
        : (tx == fx && abs(ty - fy) <= 1);
}

static int count_exits(const Snapshot* s, int x, int y)
{
    int d, cnt = 0;
    for (d = 0; d < 4; ++d)
        if (in_bounds(s->size, x + P2_DX[d], y + P2_DY[d]) &&
            s->terrain[y + P2_DY[d]][x + P2_DX[d]] != '#') ++cnt;
    return cnt;
}

static int norm_dist(int n, int d)
{
    if (d >= P2_INF) return 100;
    return (n <= 17) ? d : (d * 17 + n / 2) / n;
}

static int combine_prob(int a, int b)
{
    if (b <= 0) return a;
    if (a >= 1000 || b >= 1000) return 1000;
    return 1000 - ((1000 - a) * (1000 - b) + 500) / 1000;
}

static unsigned int terrain_hash(const Snapshot* s)
{
    unsigned int h = 2166136261u;
    int x, y;
    h = (h ^ (unsigned int)s->size) * 16777619u;
    for (y = 0; y < s->size; ++y)
        for (x = 0; x < s->size; ++x)
            h = (h ^ (unsigned char)s->terrain[y][x]) * 16777619u;
    return h;
}

static unsigned char get_phase(const Snapshot* s)
{
    return (s->key_owner == s->self) ? 2 : (s->key_owner < 0 ? 0 : 1);
}

static int heap_less(const P2HeapNode* a, const P2HeapNode* b)
{
    if (a->f != b->f) return a->f < b->f;
    if (a->r != b->r) return a->r < b->r;
    return a->h < b->h;
}

static void heap_swap(P2HeapNode h[], int pos[MAP_MAX][MAP_MAX], int i, int j)
{
    P2HeapNode t = h[i]; h[i] = h[j]; h[j] = t;
    pos[h[i].y][h[i].x] = i; pos[h[j].y][h[j].x] = j;
}

static void heap_push_dec(P2HeapNode h[], int pos[MAP_MAX][MAP_MAX],
    int* sz, int x, int y, int g, int hv, int r)
{
    int idx = pos[y][x], f = g + hv;
    if (idx < 0) { idx = (*sz)++; h[idx].x = x; h[idx].y = y; pos[y][x] = idx; }
    h[idx].f = f; h[idx].g = g; h[idx].h = hv; h[idx].r = r;
    while (idx > 0 && heap_less(&h[idx], &h[(idx - 1) / 2])) {
        heap_swap(h, pos, idx, (idx - 1) / 2);
        idx = (idx - 1) / 2;
    }
}

static P2HeapNode heap_pop(P2HeapNode h[], int pos[MAP_MAX][MAP_MAX], int* sz)
{
    P2HeapNode top = h[0];
    int idx = 0;
    pos[top.y][top.x] = -1;
    if (--(*sz) > 0) {
        h[0] = h[*sz]; pos[h[0].y][h[0].x] = 0;
        for (;;) {
            int l = idx * 2 + 1, r = l + 1, m = idx;
            if (l < *sz && heap_less(&h[l], &h[m])) m = l;
            if (r < *sz && heap_less(&h[r], &h[m])) m = r;
            if (m == idx) break;
            heap_swap(h, pos, idx, m);
            idx = m;
        }
    }
    return top;
}

/* ======================================================================
   3. BFS, 도달 턴표(reach), 부활 0턴 경고 & 길막 적(Blocker) 탐지
   ====================================================================== */
static void run_bfs(P2Ctx* c, const int src[MAP_MAX][MAP_MAX], int allowExit,
    int dist[MAP_MAX][MAP_MAX])
{
    int n = c->n, head = 0, tail = 0, x, y, d;
    for (y = 0; y < MAP_MAX; ++y)
        for (x = 0; x < MAP_MAX; ++x) dist[y][x] = P2_INF;

    for (y = 0; y < n; ++y) {
        for (x = 0; x < n; ++x) {
            if (!src[y][x] || !can_pass(&c->s, x, y, allowExit)) continue;
            dist[y][x] = 0; c->bfsQ[tail].x = x; c->bfsQ[tail].y = y; ++tail;
        }
    }
    while (head < tail) {
        Position p = c->bfsQ[head++];
        for (d = 0; d < 4; ++d) {
            x = p.x + P2_DX[d]; y = p.y + P2_DY[d];
            if (!can_pass(&c->s, x, y, allowExit) || dist[y][x] != P2_INF) continue;
            dist[y][x] = dist[p.y][p.x] + 1;
            c->bfsQ[tail].x = x; c->bfsQ[tail].y = y; ++tail;
        }
    }
}

static void bfs_pt(P2Ctx* c, int sx, int sy, int allowExit, int dist[MAP_MAX][MAP_MAX])
{
    int x, y;
    for (y = 0; y < c->n; ++y)
        for (x = 0; x < c->n; ++x) c->tmpSrc[y][x] = 0;
    if (in_bounds(c->n, sx, sy)) c->tmpSrc[sy][sx] = 1;
    run_bfs(c, c->tmpSrc, allowExit, dist);
}

static void bfs_adj(P2Ctx* c, Position center, int dist[MAP_MAX][MAP_MAX])
{
    int x, y, d;
    for (y = 0; y < c->n; ++y)
        for (x = 0; x < c->n; ++x) c->tmpSrc[y][x] = 0;
    for (d = 0; d < 4; ++d) {
        int nx = center.x + P2_DX[d], ny = center.y + P2_DY[d];
        if (can_pass(&c->s, nx, ny, 0)) c->tmpSrc[ny][nx] = 1;
    }
    run_bfs(c, c->tmpSrc, 0, dist);
}

static void compute_reach_and_corridors(P2Ctx* c)
{
    const Snapshot* s = &c->s;
    int e, x, y, ox, oy;

    for (y = 0; y < c->n; ++y) {
        for (x = 0; x < c->n; ++x) {
            c->isCorridor[y][x] = (unsigned char)(s->terrain[y][x] != '#' && count_exits(s, x, y) <= 2);
            c->corridorIntercept[y][x] = 0;
            c->respawnWarn[y][x] = 0;
        }
    }

    for (e = 0; e < PLAYER_COUNT; ++e) {
        int delay = 0, noCharge = 0;
        Position sp;
        for (y = 0; y < MAP_MAX; ++y)
            for (x = 0; x < MAP_MAX; ++x) c->reach[e][y][x] = P2_INF;
        if (e == c->me || s->players[e].rank != 0 || e == c->owner) continue;

        if (s->players[e].hp > 0) {
            sp = s->players[e].pos;
            noCharge = (s->players[e].attack_charge <= 0);
        }
        else {
            if (!in_bounds(c->n, s->players[e].spawn.x, s->players[e].spawn.y)) continue;
            sp = s->players[e].spawn;
            delay = (s->players[e].rest > 60ULL ? 60 : (int)s->players[e].rest) + 1;
            if (s->players[e].rest == 0ULL) {
                for (oy = -1; oy <= 1; ++oy)
                    for (ox = -1; ox <= 1; ++ox)
                        if (in_bounds(c->n, sp.x + ox, sp.y + oy) && s->terrain[sp.y + oy][sp.x + ox] != '#')
                            c->respawnWarn[sp.y + oy][sp.x + ox] += 180;
            }
        }

        bfs_pt(c, sp.x, sp.y, 0, c->tmpDist);
        for (y = 0; y < c->n; ++y) {
            for (x = 0; x < c->n; ++x) {
                int best = P2_INF;
                if (s->terrain[y][x] == '#') continue;
                for (oy = -1; oy <= 1; ++oy)
                    for (ox = -1; ox <= 1; ++ox)
                        if ((ox || oy) && in_bounds(c->n, x + ox, y + oy) && c->tmpDist[y + oy][x + ox] < best)
                            best = c->tmpDist[y + oy][x + ox];
                if (best < P2_INF) { best += delay; if (noCharge && best == 0) best = 1; }
                c->reach[e][y][x] = best;
            }
        }
    }

    for (y = 0; y < c->n; ++y) {
        for (x = 0; x < c->n; ++x) {
            int myT = c->distMeExitAllow[y][x], pen = 0;
            if (myT >= P2_INF || (!c->isCorridor[y][x] && c->distExit[y][x] > 2)) continue;
            for (e = 0; e < PLAYER_COUNT; ++e) {
                int r = c->reach[e][y][x];
                if (!is_enemy(s, e) || e == c->owner) continue;
                if (s->players[e].pos.x == x && s->players[e].pos.y == y && c->isCorridor[y][x] && myT <= 14) pen += 380;
                else if (myT <= 10 && r <= 4 && r + 1 <= myT) pen += (r <= 1) ? 180 : 90;
            }
            c->corridorIntercept[y][x] = pen;
        }
    }
}

static int reachable_ignoring(const P2Ctx* c, int sx, int sy, const int target[MAP_MAX][MAP_MAX],
    int allowExit, int ignoreEnemy, unsigned int* outFront)
{
    unsigned char vis[MAP_MAX][MAP_MAX];
    Position q[MAP_MAX * MAP_MAX];
    int head = 0, tail = 0, d;
    unsigned int front = 0;
    if (!in_bounds(c->n, sx, sy)) return 0;
    memset(vis, 0, sizeof(vis));
    vis[sy][sx] = 1; q[tail].x = sx; q[tail].y = sy; ++tail;
    while (head < tail) {
        Position p = q[head++];
        if (target[p.y][p.x]) { if (outFront) *outFront = front; return 1; }
        for (d = 0; d < 4; ++d) {
            int nx = p.x + P2_DX[d], ny = p.y + P2_DY[d], id;
            if (!can_pass(&c->s, nx, ny, allowExit) || vis[ny][nx]) continue;
            id = c->occ[ny][nx];
            if (id != -1 && id != c->me && id != ignoreEnemy) { front |= (1u << id); continue; }
            vis[ny][nx] = 1; q[tail].x = nx; q[tail].y = ny; ++tail;
        }
    }
    if (outFront) *outFront = front;
    return 0;
}

static unsigned int find_blockers(const P2Ctx* c, const int target[MAP_MAX][MAP_MAX], int allowExit)
{
    unsigned int front = 0, useful = 0;
    int i;
    if (reachable_ignoring(c, c->mx, c->my, target, allowExit, -1, &front)) return 0;
    for (i = 0; i < PLAYER_COUNT; ++i)
        if ((front & (1u << i)) &&
            reachable_ignoring(c, c->s.players[i].pos.x, c->s.players[i].pos.y, target, allowExit, i, NULL))
            useful |= (1u << i);
    return useful ? useful : front;
}

static int is_bait_siege_active(const P2Ctx* c)
{
    const Snapshot* s = &c->s;
    int i, nearT = 0;
    if (c->owner != -1 || c->myCharge <= 0) return 0;
    if (c->mem.siegeTarget < 0 || c->mem.siegeUntil < s->turn || !is_enemy(s, c->mem.siegeTarget)) return 0;
    if (s->key.x != c->mem.siegeKeyPos.x || s->key.y != c->mem.siegeKeyPos.y) return 0;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        int kd;
        if (!is_enemy(s, i)) continue;
        kd = abs(s->players[i].pos.x - s->key.x) + abs(s->players[i].pos.y - s->key.y);
        if (kd <= 1 && cheb(c->mx, c->my, s->players[i].pos.x, s->players[i].pos.y) > 2) return 0;
        if (kd <= 4) nearT = 1;
    }
    return nearT;
}

static int is_enemy_key_trap(const P2Ctx* c)
{
    const Snapshot* s = &c->s;
    int i, recentDrop;
    if (c->owner != -1) return 0;
    recentDrop = (c->mem.enemyDropBy >= 0 && s->turn - c->mem.enemyDropTurn <= 5 &&
        s->key.x == c->mem.enemyDropPos.x && s->key.y == c->mem.enemyDropPos.y &&
        is_enemy(s, c->mem.enemyDropBy));
    for (i = 0; i < PLAYER_COUNT; ++i) {
        int ex, ey, kd;
        if (!enemy_can_atk(s, i)) continue;
        ex = s->players[i].pos.x; ey = s->players[i].pos.y;
        kd = abs(ex - s->key.x) + abs(ey - s->key.y);
        if (kd <= 2 && cheb(ex, ey, c->mx, c->my) == 1 && (recentDrop || kd == 1))
            return 1;
    }
    return 0;
}

/* ======================================================================
   4. 턴 간 영속 메모리 & 10턴 버퍼
   ====================================================================== */
static P2Memory g_stMem;
static int g_stValid = 0;

static void load_memory(P2Ctx* c, const char* state_path)
{
    P2Memory prev, * m = &c->mem;
    const Snapshot* s = &c->s;
    FILE* fp = NULL;
    int i, loaded = 0, consec = 0, leftNow = 0, metric;
    unsigned int mHash = terrain_hash(s);
    unsigned char phase = get_phase(s);
    Position sp = s->players[c->me].spawn;

    memset(m, 0, sizeof(*m)); memset(&prev, 0, sizeof(prev));
    m->bestMetric = P2_INF; m->lastOwner = -1; m->siegeTarget = -1; m->enemyDropBy = -1;
    for (i = 0; i < PLAYER_COUNT; ++i)
        if (i != c->me && s->players[i].rank == 0) ++leftNow;

    metric = (c->owner == c->me) ? c->distExit[c->my][c->mx]
        : (c->owner < 0 ? c->distKey[c->my][c->mx] : c->distCarrier[c->my][c->mx]);

    c->memPath[0] = '\0';
    if (state_path && state_path[0]) {
        const char* p1 = strrchr(state_path, '/'), * p2 = strrchr(state_path, '\\');
        const char* sep = (p2 && (!p1 || p2 > p1)) ? p2 : p1;
        size_t dlen = sep ? (size_t)(sep - state_path + 1) : 0;
        if (dlen + 28 < sizeof(c->memPath))
            snprintf(c->memPath, sizeof(c->memPath), "%.*sp2v15_%d.mem", (int)dlen, state_path, c->me);
    }

    if (c->memPath[0] && s->turn > 1 && fopen_s(&fp, c->memPath, "rb") == 0 && fp) {
        if (fread(&prev, sizeof(prev), 1, fp) == 1 && prev.magic == P2_MEM_MAGIC &&
            prev.self == c->me && prev.size == s->size && prev.mapHash == mHash &&
            prev.mySpawn.x == sp.x && prev.mySpawn.y == sp.y &&
            prev.exitPos.x == s->exit.x && prev.exitPos.y == s->exit.y &&
            prev.keyStart.x == s->key_start.x && prev.keyStart.y == s->key_start.y &&
            prev.turn >= 0 && prev.turn <= s->turn) loaded = 1;
        fclose(fp);
    }
    if (!loaded && g_stValid && g_stMem.self == c->me && g_stMem.size == s->size &&
        g_stMem.mapHash == mHash && g_stMem.mySpawn.x == sp.x && g_stMem.mySpawn.y == sp.y &&
        g_stMem.turn <= s->turn) {
        prev = g_stMem; loaded = 1;
    }

    if (loaded && prev.turn == s->turn) { *m = prev; c->memReady = 1; return; }
    consec = (loaded && prev.turn + 1 == s->turn);

    if (consec) {
        *m = prev;
        for (i = 0; i < PLAYER_COUNT; ++i) {
            int alive = (s->players[i].hp > 0 && s->players[i].rank == 0);
            if (alive && prev.prevAlive[i] && s->players[i].pos.x == prev.prevPos[i].x &&
                s->players[i].pos.y == prev.prevPos[i].y) {
                if (m->stationary[i] < 1000) ++m->stationary[i];
            }
            else m->stationary[i] = 0;
        }
        if (prev.lastOwner >= 0 && prev.lastOwner != c->me && c->owner == -1 &&
            s->players[prev.lastOwner].hp > 0 && s->players[prev.lastOwner].rank == 0) {
            m->enemyDropBy = prev.lastOwner; m->enemyDropTurn = s->turn; m->enemyDropPos = s->key;
        }
        else if (c->owner != -1 || s->key.x != m->enemyDropPos.x || s->key.y != m->enemyDropPos.y) {
            m->enemyDropBy = -1;
        }
        if (prev.myDeaths != s->players[c->me].deaths || prev.leftEnemies != leftNow) {
            m->stallTurns = 0; m->bestMetric = metric; m->histCount = 0;
            m->siegeTarget = -1; m->siegeUntil = 0;
        }
        else if (prev.lastPhase != phase || prev.lastOwner != c->owner) {
            m->stallTurns = 0; m->bestMetric = metric;
        }
        else if (metric < m->bestMetric) {
            m->bestMetric = metric; m->stallTurns = 0;
        }
        else if (m->stallTurns < 1000) ++m->stallTurns;
    }
    else m->bestMetric = metric;

    if (m->siegeUntil < s->turn || c->owner != -1 || m->siegeTarget < 0 ||
        !is_enemy(s, m->siegeTarget) || c->myHp <= 0 ||
        s->key.x != m->siegeKeyPos.x || s->key.y != m->siegeKeyPos.y) {
        m->siegeTarget = -1; m->siegeUntil = 0;
    }

    m->lastPhase = phase; m->lastOwner = c->owner; m->mapHash = mHash;
    if (m->histCount < 0 || m->histCount > P2_HIST_LEN) m->histCount = 0;
    c->memReady = 1;
}

static void save_memory(P2Ctx* c, Command cmd)
{
    P2Memory* m = &c->mem;
    const Snapshot* s = &c->s;
    FILE* fp = NULL;
    int i;
    if (!c->memReady) return;

    if ((int)cmd >= COMMAND_DROP_UP && (int)cmd <= COMMAND_DROP_RIGHT && c->owner == c->me) {
        int dir = (int)cmd - COMMAND_DROP_UP, bestB = -1, bestD = P2_INF;
        m->dropCooldown = s->turn + 8;
        for (i = 0; i < PLAYER_COUNT; ++i)
            if ((c->frontierBlockers & (1u << i)) && is_enemy(s, i) &&
                c->distMe[s->players[i].pos.y][s->players[i].pos.x] < bestD) {
                bestD = c->distMe[s->players[i].pos.y][s->players[i].pos.x]; bestB = i;
            }
        if (bestB < 0)
            for (i = 0; i < PLAYER_COUNT; ++i)
                if (is_enemy(s, i) && c->distMe[s->players[i].pos.y][s->players[i].pos.x] < bestD &&
                    c->distMe[s->players[i].pos.y][s->players[i].pos.x] <= 4) {
                    bestD = c->distMe[s->players[i].pos.y][s->players[i].pos.x]; bestB = i;
                }
        if (bestB >= 0) {
            m->siegeTarget = bestB;
            m->siegeUntil = s->turn + (c->frontierBlockers ? 6 : 4);
            m->siegeKeyPos.x = c->mx + P2_DX[dir]; m->siegeKeyPos.y = c->my + P2_DY[dir];
        }
    }

    if (m->turn != s->turn) {
        if (m->histCount >= P2_HIST_LEN) {
            for (i = 1; i < P2_HIST_LEN; ++i) {
                m->histPos[i - 1] = m->histPos[i]; m->histCmd[i - 1] = m->histCmd[i];
                m->histDanger[i - 1] = m->histDanger[i]; m->histPhase[i - 1] = m->histPhase[i];
            }
            m->histCount = P2_HIST_LEN - 1;
        }
        m->histPos[m->histCount] = s->players[c->me].pos;
        m->histCmd[m->histCount] = (int)cmd;
        m->histDanger[m->histCount] = (unsigned char)(c->armedAdj[c->my][c->mx] > 0);
        m->histPhase[m->histCount] = get_phase(s);
        ++m->histCount;
    }

    m->magic = P2_MEM_MAGIC; m->turn = s->turn; m->self = c->me; m->size = c->n;
    m->mySpawn = s->players[c->me].spawn; m->exitPos = s->exit; m->keyStart = s->key_start;
    m->myDeaths = s->players[c->me].deaths; m->leftEnemies = 0;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        if (i != c->me && s->players[i].rank == 0) ++m->leftEnemies;
        m->prevPos[i] = s->players[i].pos;
        m->prevAlive[i] = (unsigned char)(s->players[i].hp > 0 && s->players[i].rank == 0);
    }
    g_stMem = *m; g_stValid = 1;
    if (c->memPath[0] && fopen_s(&fp, c->memPath, "wb") == 0 && fp) { fwrite(m, sizeof(*m), 1, fp); fclose(fp); }
}

/* ======================================================================
   5. 적 행동 확률 모델 + 무장 사정권(armedAdj) + 1수 정밀 시뮬레이터
   ====================================================================== */
static void build_enemy_models_and_risk(P2Ctx* c)
{
    const Snapshot* s = &c->s;
    int i, j, d, k, x, y, ox, oy;

    for (y = 0; y < MAP_MAX; ++y)
        for (x = 0; x < MAP_MAX; ++x) {
            c->armedAdj[y][x] = 0;
            c->hitProb[y][x] = 0;
            c->collideProb[y][x] = 0;
        }

    for (i = 0; i < PLAYER_COUNT; ++i) {
        P2EnemyModel* em = &c->emod[i];
        int ex, ey, canAtk, keyAdj, stayW = 20, moveW[4] = { 0, 0, 0, 0 };
        int dirAtkScore[4] = { 0, 0, 0, 0 }, bestAtkSc = 0, bestAtkDir = 0;
        int bestGoalD = P2_INF, curGoalD = P2_INF, sumW = 0, bestMoveD = -1, bestMoveW = 0;

        memset(em, 0, sizeof(*em)); em->nomCmd = COMMAND_UP;
        if (!is_enemy(s, i)) continue;
        ex = s->players[i].pos.x; ey = s->players[i].pos.y;
        em->pos[0].x = ex; em->pos[0].y = ey; em->count = 1;

        canAtk = enemy_can_atk(s, i);
        keyAdj = (c->owner == -1 && abs(ex - s->key.x) + abs(ey - s->key.y) == 1);
        curGoalD = (i == c->owner) ? c->distExit[ey][ex] : (c->owner < 0 ? c->distKey[ey][ex] : c->distCarrier[ey][ex]);

        for (d = 0; d < 4; ++d) {
            int nx = ex + P2_DX[d], ny = ey + P2_DY[d], gd;
            if (!can_pass(s, nx, ny, i == c->owner) || (c->occ[ny][nx] != -1 && c->occ[ny][nx] != i)) continue;
            gd = (i == c->owner) ? c->distExit[ny][nx] : (c->owner < 0 ? c->distKey[ny][nx] : c->distCarrier[ny][nx]);
            if (gd < bestGoalD) bestGoalD = gd;
        }

        if (canAtk) {
            for (oy = -1; oy <= 1; ++oy)
                for (ox = -1; ox <= 1; ++ox)
                    if ((ox || oy) && in_bounds(c->n, ex + ox, ey + oy) && s->terrain[ey + oy][ex + ox] != '#')
                        ++c->armedAdj[ey + oy][ex + ox];

            for (d = 0; d < 4; ++d) {
                int sc = 0;
                for (j = 0; j < PLAYER_COUNT; ++j) {
                    int jx, jy;
                    if (j == i || s->players[j].hp <= 0 || s->players[j].rank != 0) continue;
                    jx = s->players[j].pos.x; jy = s->players[j].pos.y;
                    if (in_fan(ex, ey, d, jx, jy)) {
                        sc += 45 + (j == c->owner ? 90 : 0) + (s->players[j].hp == 1 ? 45 : 0);
                        if (c->owner == -1 && abs(jx - s->key.x) + abs(jy - s->key.y) == 1) sc += 55;
                    }
                    else if (cheb(ex, ey, jx, jy) <= 2) {
                        int m;
                        for (m = 0; m < 4; ++m)
                            if (can_pass(s, jx + P2_DX[m], jy + P2_DY[m], j == c->owner) &&
                                in_fan(ex, ey, d, jx + P2_DX[m], jy + P2_DY[m])) {
                                sc += (j == c->owner) ? 40 : 16; break;
                            }
                    }
                }
                dirAtkScore[d] = sc;
                if (sc > bestAtkSc) { bestAtkSc = sc; bestAtkDir = d; }
            }
        }

        if (keyAdj) stayW = (bestAtkSc >= 90 && canAtk) ? 75 : 85;
        else if (i == c->owner) stayW = 5;
        else if (canAtk) {
            stayW = 18 + bestAtkSc / 2 + (c->mem.stationary[i] >= 2 ? 180 : c->mem.stationary[i] * 65);
            if (s->players[i].attack_charge == 1 && bestAtkSc < 60 && c->mem.stationary[i] == 0) stayW /= 2;
        }
        else stayW = 5;

        sumW = stayW;
        for (d = 0; d < 4; ++d) {
            int nx = ex + P2_DX[d], ny = ey + P2_DY[d], gd, w;
            if (!can_pass(s, nx, ny, i == c->owner) || (c->occ[ny][nx] != -1 && c->occ[ny][nx] != i)) continue;
            gd = (i == c->owner) ? c->distExit[ny][nx] : (c->owner < 0 ? c->distKey[ny][nx] : c->distCarrier[ny][nx]);
            if (i == c->owner && nx == s->exit.x && ny == s->exit.y) w = 180;
            else if (gd == bestGoalD && gd < P2_INF) w = (gd < curGoalD) ? 65 : 28;
            else w = (gd == bestGoalD + 1) ? 18 : 8;
            moveW[d] = w; sumW += w;
            if (w > bestMoveW) { bestMoveW = w; bestMoveD = d; }
        }

        em->moveProb[0] = (stayW * 1000) / (sumW > 0 ? sumW : 1);
        for (d = 0; d < 4; ++d) {
            if (moveW[d] <= 0) continue;
            em->pos[em->count].x = ex + P2_DX[d]; em->pos[em->count].y = ey + P2_DY[d];
            em->moveProb[em->count] = (moveW[d] * 1000) / sumW;
            c->collideProb[em->pos[em->count].y][em->pos[em->count].x] =
                combine_prob(c->collideProb[em->pos[em->count].y][em->pos[em->count].x], em->moveProb[em->count]);
            ++em->count;
        }

        if (keyAdj && (!canAtk || bestAtkSc < 95)) {
            for (d = 0; d < 4; ++d)
                if (ex + P2_DX[d] == s->key.x && ey + P2_DY[d] == s->key.y) em->nomCmd = (Command)(COMMAND_PICK_UP + d);
        }
        else if (canAtk && (stayW >= bestMoveW || bestMoveD < 0) && bestAtkSc > 0) {
            em->nomCmd = (Command)(COMMAND_ATTACK_UP + bestAtkDir);
        }
        else if (bestMoveD >= 0) em->nomCmd = (Command)(COMMAND_UP + bestMoveD);
        else if (canAtk) em->nomCmd = (Command)(COMMAND_ATTACK_UP + bestAtkDir);

        if (canAtk) {
            int atkBudget = keyAdj ? (bestAtkSc >= 80 ? 350 : 120) : em->moveProb[0], scoreSum = 0;
            if (atkBudget < 160 && !keyAdj) atkBudget = 160;
            for (d = 0; d < 4; ++d) scoreSum += (dirAtkScore[d] + 12);
            for (d = 0; d < 4; ++d) {
                int pDir = (atkBudget * (dirAtkScore[d] + 12)) / scoreSum;
                em->atkDirProb[d] = pDir;
                if (pDir <= 0) continue;
                for (k = -1; k <= 1; ++k) {
                    int hx = ex + P2_DX[d] + (d < 2 ? k : 0), hy = ey + P2_DY[d] + (d < 2 ? 0 : k);
                    if (in_bounds(c->n, hx, hy) && s->terrain[hy][hx] != '#')
                        c->hitProb[hy][hx] = combine_prob(c->hitProb[hy][hx], pDir);
                }
            }
        }
    }
}

static int p2_simulate(Snapshot* s, const Command cmds[PLAYER_COUNT], int* outCancel, int* outDmg)
{
    Position st[PLAYER_COUNT], tg[PLAYER_COUNT];
    int act[PLAYER_COUNT], kind[PLAYER_COUNT], ok[PLAYER_COUNT], dup[PLAYER_COUNT], dmg[PLAYER_COUNT];
    int i, j, k, ch;
    *outCancel = 0; *outDmg = 0;

    for (i = 0; i < PLAYER_COUNT; ++i) {
        int cmd = (int)cmds[i];
        st[i] = tg[i] = s->players[i].pos;
        act[i] = (s->players[i].hp > 0 && s->players[i].rank == 0);
        ok[i] = act[i]; kind[i] = -1; dup[i] = 0; dmg[i] = 0;
        if (!act[i]) continue;
        if (cmd < 0 || cmd >= COMMAND_COUNT) { ok[i] = 0; continue; }
        kind[i] = cmd / 4;
        if (kind[i] != 1 && s->players[i].attack_charge < MAX_ATTACK_CHARGE) ++s->players[i].attack_charge;
        if (kind[i] == 1) {
            if (s->key_owner == i || s->players[i].attack_charge <= 0) { ok[i] = 0; continue; }
            --s->players[i].attack_charge;
        }
        tg[i].x += P2_DX[cmd % 4]; tg[i].y += P2_DY[cmd % 4];
        if (kind[i] == 1) continue;
        if (!in_bounds(s->size, tg[i].x, tg[i].y) || s->terrain[tg[i].y][tg[i].x] == '#') ok[i] = 0;
        else if (kind[i] == 0 && tg[i].x == s->exit.x && tg[i].y == s->exit.y && s->key_owner != i) ok[i] = 0;
        else if (kind[i] == 2 && (s->key_owner != -1 || tg[i].x != s->key.x || tg[i].y != s->key.y)) ok[i] = 0;
        else if (kind[i] == 3 && (s->key_owner != i || (tg[i].x == s->exit.x && tg[i].y == s->exit.y))) ok[i] = 0;
    }

    for (i = 0; i < PLAYER_COUNT; ++i)
        for (j = i + 1; j < PLAYER_COUNT; ++j)
            if (ok[i] && ok[j] && tg[i].x == tg[j].x && tg[i].y == tg[j].y &&
                (((kind[i] == 0 || kind[i] == 3) && (kind[j] == 0 || kind[j] == 3)) || (kind[i] == 2 && kind[j] == 2)))
                dup[i] = dup[j] = 1;
    for (i = 0; i < PLAYER_COUNT; ++i) if (dup[i]) ok[i] = 0;

    do {
        ch = 0;
        for (i = 0; i < PLAYER_COUNT; ++i) {
            if (!ok[i] || (kind[i] != 0 && kind[i] != 3)) continue;
            for (j = 0; j < PLAYER_COUNT; ++j)
                if (i != j && act[j] && tg[i].x == st[j].x && tg[i].y == st[j].y && !(ok[j] && kind[j] == 0)) {
                    ok[i] = 0; ch = 1; break;
                }
        }
    } while (ch);

    for (i = 0; i < PLAYER_COUNT; ++i) {
        if (!act[i]) continue;
        if (!ok[i]) { dmg[i] = 1; if (i == s->self) *outCancel = 1; continue; }
        if (kind[i] == 0) s->players[i].pos = tg[i];
        else if (kind[i] == 2) s->key_owner = i;
        else if (kind[i] == 3) { s->key_owner = -1; s->key = tg[i]; }
    }

    for (i = 0; i < PLAYER_COUNT; ++i) {
        if (!ok[i] || kind[i] != 1) continue;
        for (k = -1; k <= 1; ++k) {
            int hx = tg[i].x + (((int)cmds[i] % 4) < 2 ? k : 0);
            int hy = tg[i].y + (((int)cmds[i] % 4) < 2 ? 0 : k);
            if (!in_bounds(s->size, hx, hy) || s->terrain[hy][hx] == '#') continue;
            for (j = 0; j < PLAYER_COUNT; ++j)
                if (i != j && act[j] && s->players[j].pos.x == hx && s->players[j].pos.y == hy) dmg[j] = 1;
        }
    }

    if (dmg[s->self]) *outDmg = 1;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        PlayerState* p = &s->players[i];
        if (!act[i] || !dmg[i] || --p->hp > 0) continue;
        p->attack_charge = 0; ++p->deaths;
        if (s->key_owner == i) {
            s->key_owner = -1;
            s->key = (p->pos.x == s->exit.x && p->pos.y == s->exit.y) ? s->key_start : p->pos;
        }
    }
    if (s->key_owner >= 0 && s->players[s->key_owner].hp > 0 &&
        s->players[s->key_owner].pos.x == s->exit.x && s->players[s->key_owner].pos.y == s->exit.y)
        return s->key_owner;
    return -1;
}

static void simulate_1ply(const P2Ctx* c, Command cmd, P2SimOutcome* out)
{
    Command base[PLAYER_COUNT], rep[2][3];
    int repW[2][3] = { { 100, 0, 0 }, { 100, 0, 0 } }, ene[2] = { -1, -1 }, rcnt[2] = { 1, 1 }, ne = 0;
    int candSc[PLAYER_COUNT], i, j, k, d, totW = 0, dmgW = 0, deadW = 0, canW = 0, ewW = 0, allWin = 1, any = 0;
    int dx = c->mx + ((int)cmd < 4 ? P2_DX[(int)cmd] : 0);
    int dy = c->my + ((int)cmd < 4 ? P2_DY[(int)cmd] : 0);

    memset(out, 0, sizeof(*out));
    for (i = 0; i < PLAYER_COUNT; ++i) {
        base[i] = c->emod[i].nomCmd; candSc[i] = -1;
        if (!is_enemy(&c->s, i)) continue;
        {
            int ex = c->s.players[i].pos.x, ey = c->s.players[i].pos.y, md = abs(ex - dx) + abs(ey - dy), sc = 0;
            if (cheb(ex, ey, dx, dy) == 1 && enemy_can_atk(&c->s, i)) sc += 1000;
            if (md == 1) sc += 750;
            if ((int)cmd >= 8 && (int)cmd < 12 && abs(ex - c->s.key.x) + abs(ey - c->s.key.y) == 1) sc += 900;
            if (i == c->owner && c->distExit[ey][ex] <= 2) sc += 650;
            if (md <= 3) sc += (4 - md) * 80;
            if (sc > 0) candSc[i] = sc + c->enemyWinScore[i];
        }
    }
    base[c->me] = cmd;

    for (k = 0; k < 2; ++k) {
        int bi = -1, bs = 0;
        for (i = 0; i < PLAYER_COUNT; ++i) if (candSc[i] > bs) { bs = candSc[i]; bi = i; }
        if (bi < 0) break;
        candSc[bi] = -1; ene[ne] = bi; rep[ne][0] = base[bi]; repW[ne][0] = 60; rcnt[ne] = 1;
        {
            int ex = c->s.players[bi].pos.x, ey = c->s.players[bi].pos.y;
            if (enemy_can_atk(&c->s, bi)) {
                for (d = 0; d < 4 && rcnt[ne] < 3; ++d)
                    if (in_fan(ex, ey, d, dx, dy) && (Command)(COMMAND_ATTACK_UP + d) != base[bi]) {
                        int p = c->emod[bi].atkDirProb[d] / 10;
                        int minW = (c->myHp == 1) ? 35 : 22;
                        rep[ne][rcnt[ne]] = (Command)(COMMAND_ATTACK_UP + d);
                        repW[ne][rcnt[ne]++] = (p < minW) ? minW : (p > 48 ? 48 : p);
                        break;
                    }
            }
            for (d = 0; d < 4 && rcnt[ne] < 3; ++d) {
                int qx = ex + P2_DX[d], qy = ey + P2_DY[d];
                if ((int)cmd < 4 && qx == dx && qy == dy && can_pass(&c->s, qx, qy, bi == c->owner) && (Command)d != base[bi]) {
                    rep[ne][rcnt[ne]] = (Command)d; repW[ne][rcnt[ne]++] = 20; break;
                }
                if ((int)cmd >= 8 && (int)cmd < 12 && c->owner == -1 && qx == c->s.key.x && qy == c->s.key.y &&
                    (Command)(COMMAND_PICK_UP + d) != base[bi]) {
                    rep[ne][rcnt[ne]] = (Command)(COMMAND_PICK_UP + d); repW[ne][rcnt[ne]++] = 32; break;
                }
            }
        }
        ++ne;
    }

    for (j = 0; j < rcnt[0]; ++j) {
        for (k = 0; k < rcnt[1]; ++k) {
            Snapshot af = c->s;
            Command tcmd[PLAYER_COUNT];
            int can = 0, dmg = 0, w, wt = repW[0][j] * repW[1][k];
            memcpy(tcmd, base, sizeof(tcmd));
            if (ne > 0) tcmd[ene[0]] = rep[0][j];
            if (ne > 1) tcmd[ene[1]] = rep[1][k];
            w = p2_simulate(&af, tcmd, &can, &dmg);
            any = 1; totW += wt;
            if (j == 0 && k == 0 && can) out->selfCancelled = 1;
            if (w != c->me) allWin = 0;
            if (w >= 0 && w != c->me) ewW += wt;
            if (can) canW += wt;
            if (dmg) dmgW += wt;
            if (af.players[c->me].hp <= 0) { deadW += wt; allWin = 0; }
        }
    }
    if (totW > 0) {
        out->dmgPermille = (dmgW * 1000) / totW; out->deathPermille = (deadW * 1000) / totW;
        out->cancelPermille = (canW * 1000) / totW; out->enemyWinPermille = (ewW * 1000) / totW;
    }
    out->guaranteedWin = (any && allWin);
}

/* ======================================================================
   6. 96턴 생존 경로 + 2단계(1차 벽 우회 / 2차 폴백) 돌격 커밋 & 역방향 A*
   ====================================================================== */
static int find_survivable_escape(const P2Ctx* c, int* outTurns)
{
    unsigned char seen[2][MAP_MAX][MAP_MAX][2];
    signed char first[2][MAP_MAX][MAP_MAX][2];
    int t, x, y, h, d, e, cur = 0, budget = c->myHp - 1;
    int maxT = (c->n * 3 > P2_SAFE_T) ? P2_SAFE_T : (c->n * 3 < 48 ? 48 : c->n * 3);
    *outTurns = P2_INF;
    if (budget < 0 || c->owner != c->me) return -1;

    memset(seen, 0, sizeof(seen));
    seen[0][c->my][c->mx][0] = 1; first[0][c->my][c->mx][0] = -1;

    for (t = 1; t <= maxT; ++t) {
        int nxt = cur ^ 1, bestDir = -1, bestHits = 99, bestRisk = P2_INF, any = 0;
        memset(seen[nxt], 0, sizeof(seen[nxt]));

        for (h = 0; h <= budget; ++h) {
            for (y = 0; y < c->n; ++y) {
                for (x = 0; x < c->n; ++x) {
                    if (!seen[cur][y][x][h]) continue;
                    for (d = 0; d < 4; ++d) {
                        int dir = (t == 1) ? ((d + c->s.turn + c->me) % 4) : d;
                        int nx = x + P2_DX[dir], ny = y + P2_DY[dir], hit = 0, nh, id;
                        int fDir = (t == 1) ? dir : first[cur][y][x][h];

                        if (!can_pass(&c->s, nx, ny, 1)) continue;
                        id = c->occ[ny][nx];
                        if (t == 1 && id != -1 && id != c->me) continue;
                        if (t <= 10 && id != -1 && id != c->me &&
                            c->isCorridor[ny][nx] && c->mem.stationary[id] >= 2) continue;

                        if (t == 1) {
                            if (c->armedAdj[ny][nx] > 0 || c->collideProb[ny][nx] >= 280) hit = 1;
                        }
                        else {
                            for (e = 0; e < PLAYER_COUNT; ++e) {
                                int r = c->reach[e][ny][nx];
                                if (r <= t - 1 && (t <= 4 || (t <= 8 && c->isCorridor[ny][nx] && r <= 3) ||
                                    (c->mem.stationary[e] >= 2 && r == 0))) {
                                    hit = 1; break;
                                }
                            }
                        }

                        nh = h + hit;
                        if (nh > budget) continue;

                        if (c->s.terrain[ny][nx] == 'E') {
                            int fx = c->mx + P2_DX[fDir], fy = c->my + P2_DY[fDir];
                            int rsk = c->armedAdj[fy][fx] * 300 + c->hitProb[fy][fx] + c->collideProb[fy][fx] + c->loopPenalty[fy][fx];
                            if (nh < bestHits || (nh == bestHits && rsk < bestRisk)) {
                                bestHits = nh; bestRisk = rsk; bestDir = fDir;
                            }
                            continue;
                        }
                        if (seen[nxt][ny][nx][nh]) continue;
                        seen[nxt][ny][nx][nh] = 1; first[nxt][ny][nx][nh] = (signed char)fDir; any = 1;
                    }
                }
            }
        }
        if (bestDir >= 0) { *outTurns = t; return bestDir; }
        if (!any) return -1;
        cur = nxt;
    }
    return -1;
}

/* HP 2 전용 사전식 돌격 커밋: strictBlock=1(점유 칸 벽 처리) 우선, 전 경로 봉쇄 시 0(페널티) 폴백 */
static int find_committed_escape_core(P2Ctx* c, int strictBlock)
{
    signed char first[MAP_MAX][MAP_MAX];
    int x, y, d, heapSz = 0;
    int gx = c->s.exit.x, gy = c->s.exit.y;
    if (c->owner != c->me || c->myHp < MAX_HP) return -1;

    for (y = 0; y < MAP_MAX; ++y)
        for (x = 0; x < MAP_MAX; ++x) {
            c->tmpDist[y][x] = P2_INF; c->distSafe[y][x] = P2_INF;
            c->heapPos[y][x] = -1; c->closed[y][x] = 0; first[y][x] = -1;
        }

    c->tmpDist[c->my][c->mx] = 0; c->distSafe[c->my][c->mx] = 0;
    heap_push_dec(c->heap, c->heapPos, &heapSz, c->mx, c->my, 0, abs(c->mx - gx) + abs(c->my - gy), 0);

    while (heapSz > 0) {
        P2HeapNode cur = heap_pop(c->heap, c->heapPos, &heapSz);
        int bx = cur.x, by = cur.y;
        if (c->closed[by][bx]) continue;
        c->closed[by][bx] = 1;
        if (bx == gx && by == gy) return (int)first[by][bx];

        for (d = 0; d < 4; ++d) {
            int dir = (bx == c->mx && by == c->my) ? ((d + c->s.turn + c->me) % 4) : d;
            int nx = bx + P2_DX[dir], ny = by + P2_DY[dir], nd, nr, id;
            if (!can_pass(&c->s, nx, ny, 1) || c->closed[ny][nx]) continue;
            id = c->occ[ny][nx];
            if (id != -1 && id != c->me && (strictBlock || (bx == c->mx && by == c->my))) continue;

            nd = cur.g + 1 + ((id != -1 && id != c->me) ? 3 : 0);
            nr = cur.r + c->armedAdj[ny][nx] * 220 + c->hitProb[ny][nx] + c->corridorIntercept[ny][nx] + c->loopPenalty[ny][nx] / 2;
            if (nd < c->tmpDist[ny][nx] || (nd == c->tmpDist[ny][nx] && nr < c->distSafe[ny][nx])) {
                c->tmpDist[ny][nx] = nd; c->distSafe[ny][nx] = nr;
                first[ny][nx] = (bx == c->mx && by == c->my) ? (signed char)dir : first[by][bx];
                heap_push_dec(c->heap, c->heapPos, &heapSz, nx, ny, nd, abs(nx - gx) + abs(ny - gy), nr);
            }
        }
    }
    return -1;
}

static int find_committed_escape(P2Ctx* c)
{
    int dir = find_committed_escape_core(c, 1);
    return (dir >= 0) ? dir : find_committed_escape_core(c, 0);
}

/* 역방향 A*: carrying=1 시 1차로 점유 칸을 벽으로 두고 빈 통로 탐색, 전부 막혔을 때만 페널티 폴백 */
static int run_astar_core(P2Ctx* c, int carrying, int strictBlock)
{
    const Snapshot* s = &c->s;
    int n = c->n, mx = c->mx, my = c->my, heapSz = 0, bestDir = -1, x, y, i;
    int riskMul = c->weights.astarRisk;

    for (y = 0; y < MAP_MAX; ++y)
        for (x = 0; x < MAP_MAX; ++x) { c->distSafe[y][x] = P2_INF; c->heapPos[y][x] = -1; c->closed[y][x] = 0; }

    for (y = 0; y < n; ++y) {
        for (x = 0; x < n; ++x) {
            int g0;
            if (!c->goal[y][x] || !can_pass(s, x, y, carrying)) continue;
            if (carrying && c->occ[y][x] != -1 && c->occ[y][x] != c->me) continue;
            g0 = (c->hitProb[y][x] * riskMul) / 10 + c->respawnWarn[y][x];
            if (!carrying && c->occ[y][x] != -1 && c->occ[y][x] != c->me) g0 += 320;
            c->distSafe[y][x] = g0;
            heap_push_dec(c->heap, c->heapPos, &heapSz, x, y, g0, P2_BASE_COST * (abs(x - mx) + abs(y - my)), 0);
        }
    }

    while (heapSz > 0) {
        P2HeapNode cur = heap_pop(c->heap, c->heapPos, &heapSz);
        int bx = cur.x, by = cur.y, bg = cur.g;
        if (c->closed[by][bx]) continue;
        c->closed[by][bx] = 1;
        if (bx == mx && by == my) break;

        for (i = 0; i < 4; ++i) {
            int d = (i + s->turn + c->me) % 4;
            int nx = bx + P2_DX[d], ny = by + P2_DY[d], distMe, step = P2_BASE_COST, ng, id;
            if (!can_pass(s, nx, ny, carrying) || c->closed[ny][nx]) continue;
            distMe = abs(nx - mx) + abs(ny - my);

            if (distMe == 0) {
                int moveDir = d ^ 1;
                if (c->occ[by][bx] != -1 && c->occ[by][bx] != c->me) continue;
                if (c->myHp == 1 && c->armedAdj[by][bx] > 0) step += c->armedAdj[by][bx] * 650;
                else if (c->armedAdj[by][bx] >= 2) step += 280;
                step += (c->collideProb[by][bx] * (c->myHp < MAX_HP ? 45 : 22)) / 100;
                step += (c->hitProb[by][bx] * riskMul) / 10 + c->respawnWarn[by][bx] + c->loopPenalty[by][bx];
                if (carrying) step += c->corridorIntercept[by][bx];
                if (c->bannedCmdMask & (1u << moveDir)) step += 460;
                ng = bg + step;
                if (ng < c->distSafe[my][mx]) {
                    c->distSafe[my][mx] = ng; bestDir = moveDir;
                    heap_push_dec(c->heap, c->heapPos, &heapSz, mx, my, ng, 0, 0);
                }
                continue;
            }

            id = c->occ[ny][nx];
            if (id != -1 && id != c->me) {
                if (carrying) {
                    if (strictBlock) continue; /* 1차: 적 점유 칸을 완전한 벽으로 두고 빈 통로로 우회 */
                    step += (c->mem.stationary[id] >= 2) ? 450 : 260;
                }
                else {
                    step += (c->frontierBlockers & (1u << id)) ? 80 : 480;
                }
            }
            if (c->myHp == 1 && c->armedAdj[ny][nx] > 0) step += c->armedAdj[ny][nx] * 420;
            else if (c->armedAdj[ny][nx] >= 2) step += 220;
            step += (c->hitProb[ny][nx] * riskMul) / 10 + c->respawnWarn[ny][nx] / 2;
            if (carrying) step += c->corridorIntercept[ny][nx];
            if (distMe == 1) step += (c->collideProb[ny][nx] * 20) / 100;
            step += c->loopPenalty[ny][nx] / 2;

            ng = bg + step;
            if (ng < c->distSafe[ny][nx]) {
                c->distSafe[ny][nx] = ng;
                heap_push_dec(c->heap, c->heapPos, &heapSz, nx, ny, ng, P2_BASE_COST * distMe, 0);
            }
        }
    }
    return bestDir;
}

static int run_astar(P2Ctx* c, int carrying)
{
    if (carrying) {
        int dir = run_astar_core(c, 1, 1);
        return (dir >= 0) ? dir : run_astar_core(c, 1, 0);
    }
    return run_astar_core(c, 0, 0);
}

/* ======================================================================
   7. 목표 설정 & 다중 레이어 분석 + 성향 선택
   ====================================================================== */
static void setup_goals_and_persona(P2Ctx* c)
{
    const Snapshot* s = &c->s;
    int i, j, d, x, y, anyGoal = 0, uniqCnt = 0;
    int maxSteps = (c->n >= 24) ? 20 : 8;
    int rep[COMMAND_COUNT];
    Position uniq[P2_HIST_LEN];

    for (y = 0; y < MAP_MAX; ++y)
        for (x = 0; x < MAP_MAX; ++x) c->goal[y][x] = 0;

    if (c->owner == c->me) {
        c->goal[s->exit.y][s->exit.x] = 1;
        c->frontierBlockers = find_blockers(c, c->goal, 1);
    }
    else if (c->owner < 0) {
        if (is_bait_siege_active(c)) {
            Position bp = s->players[c->mem.siegeTarget].pos;
            for (d = 0; d < 4; ++d)
                if (can_pass(s, bp.x + P2_DX[d], bp.y + P2_DY[d], 0)) { c->goal[bp.y + P2_DY[d]][bp.x + P2_DX[d]] = 1; anyGoal = 1; }
        }
        if (!anyGoal && c->aliveEnemies == 1 && c->myHp >= MAX_HP && c->myCharge >= 1) {
            for (i = 0; i < PLAYER_COUNT; ++i)
                if (is_enemy(s, i) && s->players[i].hp == 1)
                    for (d = 0; d < 4; ++d)
                        if (can_pass(s, s->players[i].pos.x + P2_DX[d], s->players[i].pos.y + P2_DY[d], 0)) {
                            c->goal[s->players[i].pos.y + P2_DY[d]][s->players[i].pos.x + P2_DX[d]] = 1; anyGoal = 1;
                        }
        }
        if (!anyGoal) {
            int goRespawn = (c->keyMoved && s->key_respawn_remaining > 0 &&
                c->distKey[c->my][c->mx] >= s->key_respawn_remaining &&
                c->minEnemyKeyDist >= s->key_respawn_remaining);
            Position tk = goRespawn ? s->key_start : s->key;

            if (!goRespawn && abs(c->mx - tk.x) + abs(c->my - tk.y) == 1 && c->myCharge > 0) {
                for (i = 0; i < PLAYER_COUNT && !anyGoal; ++i)
                    if (is_enemy(s, i) && abs(s->players[i].pos.x - tk.x) + abs(s->players[i].pos.y - tk.y) == 1 &&
                        cheb(c->mx, c->my, s->players[i].pos.x, s->players[i].pos.y) > 1)
                        for (d = 0; d < 4; ++d) {
                            int nx = tk.x + P2_DX[d], ny = tk.y + P2_DY[d];
                            if ((nx != c->mx || ny != c->my) && can_pass(s, nx, ny, 0) && c->occ[ny][nx] == -1 &&
                                cheb(nx, ny, s->players[i].pos.x, s->players[i].pos.y) == 1) {
                                c->goal[ny][nx] = 1; anyGoal = 1;
                            }
                        }
            }
            if (!anyGoal && !goRespawn && c->minEnemyKeyDist <= 1 && c->distKey[c->my][c->mx] >= 5) {
                Position cur = tk;
                int step;
                for (step = 0; step < maxSteps; ++step) {
                    int bd = -1, be = c->distExit[cur.y][cur.x];
                    for (d = 0; d < 4; ++d) {
                        int nx = cur.x + P2_DX[d], ny = cur.y + P2_DY[d];
                        if (can_pass(s, nx, ny, 1) && c->distExit[ny][nx] < be) { be = c->distExit[ny][nx]; bd = d; }
                    }
                    if (bd < 0) break;
                    cur.x += P2_DX[bd]; cur.y += P2_DY[bd];
                    if (step >= 2 && c->distExit[cur.y][cur.x] >= 3 && (cur.x != c->mx || cur.y != c->my) &&
                        can_pass(s, cur.x, cur.y, 0)) {
                        c->goal[cur.y][cur.x] = 1; anyGoal = 1;
                    }
                }
            }
            if (!anyGoal)
                for (d = 0; d < 4; ++d)
                    if (can_pass(s, tk.x + P2_DX[d], tk.y + P2_DY[d], 0)) c->goal[tk.y + P2_DY[d]][tk.x + P2_DX[d]] = 1;
        }
        c->frontierBlockers = find_blockers(c, c->goal, 0);
    }
    else {
        Position cp = s->players[c->owner].pos, cur = cp;
        int cHp = s->players[c->owner].hp, cExD = c->distExit[cp.y][cp.x], step;

        if (cHp >= MAX_HP && cExD <= 1) {
            for (d = 0; d < 4; ++d)
                if (can_pass(s, s->key_start.x + P2_DX[d], s->key_start.y + P2_DY[d], 0))
                    c->goal[s->key_start.y + P2_DY[d]][s->key_start.x + P2_DX[d]] = 1;
        }
        else if (cHp == 1 && cheb(c->mx, c->my, cp.x, cp.y) > 2 && c->armedAdj[cp.y][cp.x] > 0) {
            Position dp = (cExD <= 1) ? s->key_start : cp;
            for (d = 0; d < 4; ++d)
                if (can_pass(s, dp.x + P2_DX[d], dp.y + P2_DY[d], 0)) { c->goal[dp.y + P2_DY[d]][dp.x + P2_DX[d]] = 1; anyGoal = 1; }
        }
        else {
            for (step = 0; step <= maxSteps; ++step) {
                int myEta = c->distMe[cur.y][cur.x];
                if (cur.x != s->exit.x || cur.y != s->exit.y) {
                    if (step <= 1 || (myEta <= step + 1 && (cur.x != c->mx || cur.y != c->my))) {
                        for (d = 0; d < 4; ++d) {
                            int nx = cur.x + P2_DX[d], ny = cur.y + P2_DY[d];
                            if (can_pass(s, nx, ny, 0) && (nx != c->mx || ny != c->my)) { c->goal[ny][nx] = 1; anyGoal = 1; }
                        }
                        if (step >= 2 && anyGoal) break;
                    }
                }
                {
                    int bd = -1, be = c->distExit[cur.y][cur.x];
                    for (d = 0; d < 4; ++d) {
                        int nx = cur.x + P2_DX[d], ny = cur.y + P2_DY[d];
                        if (can_pass(s, nx, ny, 1) && c->distExit[ny][nx] < be) { be = c->distExit[ny][nx]; bd = d; }
                    }
                    if (bd < 0) break;
                    cur.x += P2_DX[bd]; cur.y += P2_DY[bd];
                }
            }
            if (!anyGoal) {
                Position fb = (cExD <= 3) ? s->key_start : cp;
                for (d = 0; d < 4; ++d)
                    if (can_pass(s, fb.x + P2_DX[d], fb.y + P2_DY[d], 0)) c->goal[fb.y + P2_DY[d]][fb.x + P2_DX[d]] = 1;
            }
        }
        c->frontierBlockers = find_blockers(c, c->goal, 0);
    }

    c->safeEscapeDir = (c->owner == c->me) ? find_survivable_escape(c, &c->safeEscapeTurns) : -1;
    c->committedRushDir = (c->owner == c->me) ? find_committed_escape(c) : -1;

    {
        int myExD = norm_dist(c->n, c->distExit[c->my][c->mx]);
        int myKeyD = norm_dist(c->n, c->distKey[c->my][c->mx]);
        int keyExD = norm_dist(c->n, c->distExit[s->key.y][s->key.x]);
        if (c->owner == c->me) {
            int sc = 92 - myExD * 3 + (c->myHp >= MAX_HP ? 14 : -6) + (c->safeEscapeDir >= 0 ? 22 : 5);
            c->myWinScore = (sc < 10) ? 10 : (sc > 100 ? 100 : sc);
        }
        else if (c->owner < 0) {
            int lead = (c->minEnemyKeyDist < P2_INF && c->distKey[c->my][c->mx] < P2_INF)
                ? (norm_dist(c->n, c->minEnemyKeyDist) - myKeyD) : 0;
            int sc = 52 + lead * 11 - (myKeyD + keyExD / 2) * 2 + (c->myHp >= MAX_HP ? 8 : -8);
            c->myWinScore = (sc < 0) ? 0 : (sc > 95 ? 95 : sc);
        }
        else {
            int cd = norm_dist(c->n, c->distExit[s->players[c->owner].pos.y][s->players[c->owner].pos.x]);
            int sc = 28 - (cd <= 3 ? 14 : 0) + (norm_dist(c->n, c->distCarrier[c->my][c->mx]) <= cd ? 14 : -6);
            c->myWinScore = (sc < 0) ? 0 : (sc > 80 ? 80 : sc);
        }

        c->topEnemyWinScore = 0;
        for (i = 0; i < PLAYER_COUNT; ++i) {
            int ex, ey, ws = 0, kv = 0;
            c->enemyWinScore[i] = 0; c->killValue[i] = 0;
            if (!is_enemy(s, i)) continue;
            ex = s->players[i].pos.x; ey = s->players[i].pos.y;
            if (i == c->owner) ws = 95 - norm_dist(c->n, c->distExit[ey][ex]) * 4 + (s->players[i].hp >= MAX_HP ? 12 : -12);
            else if (c->owner < 0) ws = 56 - norm_dist(c->n, c->distKey[ey][ex]) * 6 - keyExD / 2 + (s->players[i].hp >= MAX_HP ? 6 : -6);
            else ws = 20 - norm_dist(c->n, c->distCarrier[ey][ex]) * 2;
            ws = (ws < 0) ? 0 : (ws > 100 ? 100 : ws);
            c->enemyWinScore[i] = ws;
            if (ws > c->topEnemyWinScore) c->topEnemyWinScore = ws;

            if (c->owner < 0 && !(c->frontierBlockers & (1u << i)) && i != c->mem.siegeTarget &&
                c->distKey[ey][ex] >= 2 && c->distKey[c->my][c->mx] >= 2 &&
                !(c->aliveEnemies == 1 && s->players[i].hp == 1)) {
                kv = (s->players[i].hp == 1) ? 26 : 9;
            }
            else {
                kv = 24 + ws / 2 + norm_dist(c->n, abs(s->players[i].spawn.x - ex) + abs(s->players[i].spawn.y - ey)) * 2;
                if (i == c->owner) kv += 155;
                if (s->players[i].hp == 1) kv += 75;
                kv += (s->players[i].deaths >= 3) ? 55 : (int)s->players[i].deaths * 16;
                if (c->frontierBlockers & (1u << i)) kv += 170;
                else if (c->mem.stationary[i] >= 2 && c->isCorridor[ey][ex]) kv += 45;
                if (i == c->mem.siegeTarget) kv += 210;
                if (s->players[i].attack_charge == 0) kv += (s->players[i].hp == 1 ? 35 : 15);
            }
            c->killValue[i] = kv;
        }
    }

    memset(rep, 0, sizeof(rep)); c->bannedCmdMask = 0; c->loopDeadlock = 0;
    for (i = 0; i < c->mem.histCount; ++i) {
        Position hp = c->mem.histPos[i];
        int hc = c->mem.histCmd[i], seen = 0;
        if (in_bounds(c->n, hp.x, hp.y) && c->mem.stallTurns >= 2)
            c->loopPenalty[hp.y][hp.x] += c->isCorridor[hp.y][hp.x] ? 380 : 220;
        for (j = 0; j < uniqCnt; ++j) if (uniq[j].x == hp.x && uniq[j].y == hp.y) { seen = 1; break; }
        if (!seen && uniqCnt < P2_HIST_LEN) uniq[uniqCnt++] = hp;
        if (hp.x == c->mx && hp.y == c->my && c->mem.histDanger[i] == (unsigned char)(c->armedAdj[c->my][c->mx] > 0) &&
            c->mem.histPhase[i] == get_phase(s) && hc >= 0 && hc < COMMAND_COUNT) ++rep[hc];
    }
    if (c->mem.histCount >= 4) {
        for (i = 0; i < COMMAND_COUNT; ++i) if (rep[i] >= 2) c->bannedCmdMask |= (1u << i);
        if (c->mem.histCount >= 6 && uniqCnt <= 3 && c->mem.stallTurns >= 3) c->loopDeadlock = 1;
    }

    if (c->loopDeadlock || c->mem.stallTurns >= ((c->owner == c->me ? 6 : 8) + (c->n >= 24 ? 3 : 0)) ||
        (c->frontierBlockers != 0 && c->mem.stallTurns >= 3)) {
        c->persona = PERSONA_BREAKER;
    }
    else if (c->owner == c->me) {
        c->persona = (c->myHp >= MAX_HP || c->safeEscapeDir >= 0) ? PERSONA_RUSH : PERSONA_SURVIVAL;
    }
    else if (c->myHp < MAX_HP && c->armedAdj[c->my][c->mx] > 0) {
        c->persona = PERSONA_SURVIVAL;
    }
    else if (c->myWinScore >= 62) {
        c->persona = PERSONA_RUSH;
    }
    else {
        c->persona = PERSONA_HUNTER;
    }

    c->weights = P2_PROFILES[c->persona];

    if (c->owner != c->me && c->persona != PERSONA_BREAKER) {
        if (c->myDeaths >= 6) {
            c->weights.wSafety *= 1.55; c->weights.wCombat *= 0.55; c->weights.astarRisk += 6;
        }
        else if (c->myDeaths >= 4) {
            c->weights.wSafety *= 1.25; c->weights.wCombat *= 0.85; c->weights.astarRisk += 2;
        }
    }

    if (c->finishedCount == 0 && c->myHp >= MAX_HP && s->turn >= 220) {
        double urg = (s->turn >= 450) ? 1.45 : 1.20;
        c->weights.wWin *= urg;
        c->weights.wSafety *= (s->turn >= 450 ? 0.65 : 0.85);
    }

    c->weights.wWin *= (0.85 + 0.35 * (c->myWinScore / 100.0));
    if (c->owner >= 0 && c->owner != c->me)
        c->weights.wCombat *= (0.95 + 0.40 * (c->topEnemyWinScore / 100.0));
}

/* ======================================================================
   8. 16명령 통합 평가기 (왕복 핑퐁 제거 + HP 2 돌격 / HP 1 생존 분리)
   ====================================================================== */
static int is_legal_cmd(const P2Ctx* c, Command cmd)
{
    int kind = (int)cmd / 4, d = (int)cmd % 4;
    int nx = c->mx + P2_DX[d], ny = c->my + P2_DY[d];
    if (kind == 1) return (c->owner != c->me && c->myCharge > 0);
    if (!in_bounds(c->n, nx, ny) || c->s.terrain[ny][nx] == '#') return 0;
    if (kind == 0) return !(c->s.terrain[ny][nx] == 'E' && c->owner != c->me) && (c->occ[ny][nx] == -1 || c->occ[ny][nx] == c->me);
    if (kind == 2) return (c->owner == -1 && nx == c->s.key.x && ny == c->s.key.y);
    return (c->owner == c->me && c->s.terrain[ny][nx] == ' ' && c->occ[ny][nx] == -1);
}

static int allow_tactical_drop(const P2Ctx* c, int dir)
{
    const Snapshot* s = &c->s;
    int nx = c->mx + P2_DX[dir], ny = c->my + P2_DY[dir], i;
    if (c->owner != c->me || c->safeEscapeDir >= 0 || c->myHp < MAX_HP || c->myCharge < 1) return 0;
    if (s->turn < c->mem.dropCooldown) return 0;

    for (i = 0; i < PLAYER_COUNT; ++i) {
        int ed, md;
        if (!is_enemy(s, i)) continue;
        ed = abs(nx - s->players[i].pos.x) + abs(ny - s->players[i].pos.y);
        md = abs(c->mx - s->players[i].pos.x) + abs(c->my - s->players[i].pos.y);
        if (ed <= 1 || (ed == 2 && md != 1)) return 0;
    }
    if (c->frontierBlockers != 0 && c->mem.stallTurns >= 2) return 1;
    if (c->aliveEnemies == 1)
        for (i = 0; i < PLAYER_COUNT; ++i)
            if (is_enemy(s, i) && s->players[i].hp == 1 && c->distExit[s->players[i].pos.y][s->players[i].pos.x] <= 3) return 1;
    return 0;
}

static double eval_fan_attack(const P2Ctx* c, int dir, int* outAny)
{
    const Snapshot* s = &c->s;
    int i, m, baitOn = is_bait_siege_active(c);
    double score = 0.0;
    *outAny = 0;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        const P2EnemyModel* em = &c->emod[i];
        int hitNow, cov = 0, exitBlk = 0, baitKill = 0;
        if (!is_enemy(s, i) || cheb(c->mx, c->my, s->players[i].pos.x, s->players[i].pos.y) > 2) continue;
        hitNow = in_fan(c->mx, c->my, dir, s->players[i].pos.x, s->players[i].pos.y);
        if (!hitNow && c->mem.stationary[i] >= 1) continue;
        for (m = 0; m < em->count; ++m) {
            if (in_fan(c->mx, c->my, dir, em->pos[m].x, em->pos[m].y)) {
                cov += em->moveProb[m];
                if (i == c->owner && em->pos[m].x == s->exit.x && em->pos[m].y == s->exit.y) exitBlk = 1;
                if (baitOn && abs(em->pos[m].x - s->key.x) + abs(em->pos[m].y - s->key.y) == 1) baitKill = 1;
            }
        }
        if (hitNow ? (cov < 180) : (cov < 380)) continue;
        *outAny = 1;
        score += (double)c->killValue[i] * ((double)cov / 100.0) + (baitKill ? 480.0 : 0.0) + (exitBlk ? 1500.0 : 0.0);
    }
    return score;
}

static Command evaluate_all_commands(P2Ctx* c, int astarDir)
{
    const Snapshot* s = &c->s;
    int a, i, contested = 0, rivalInFan = 0, siegeOn = is_bait_siege_active(c), trapKey = is_enemy_key_trap(c);
    int hasSafeMove = 0, hasSafeNonExit = 0, found = 0;
    int respawnSoon = (c->keyMoved && s->key_respawn_remaining > 0 && s->key_respawn_remaining <= 2);
    int hasPrevStep = (c->mem.histCount >= 1 && c->mem.histPhase[c->mem.histCount - 1] == get_phase(s));
    Position prevStep = hasPrevStep ? c->mem.histPos[c->mem.histCount - 1] : s->players[c->me].pos;
    double bestTotal = -1e18;
    Command bestCmd = COMMAND_UP;

    for (a = 0; a < 4; ++a) {
        int nx = c->mx + P2_DX[a], ny = c->my + P2_DY[a];
        if (!is_legal_cmd(c, (Command)a)) continue;
        if (c->armedAdj[ny][nx] == 0) {
            hasSafeMove = 1;
            if (!(nx == s->exit.x && ny == s->exit.y)) hasSafeNonExit = 1;
        }
    }
    if (c->owner == -1) {
        for (i = 0; i < PLAYER_COUNT; ++i)
            if (is_enemy(s, i) && abs(s->players[i].pos.x - s->key.x) + abs(s->players[i].pos.y - s->key.y) == 1) {
                ++contested;
                if (cheb(c->mx, c->my, s->players[i].pos.x, s->players[i].pos.y) == 1) rivalInFan = 1;
            }
    }

    for (a = 0; a < COMMAND_COUNT; ++a) {
        Command cmd = (Command)a;
        int kind = a / 4, d = a % 4;
        int nx = c->mx + (kind == 0 ? P2_DX[d] : 0), ny = c->my + (kind == 0 ? P2_DY[d] : 0);
        P2SimOutcome sim;
        double sSafety = 0.0, sWin = 0.0, sCombat = 0.0, sCharge = 0.0, total;

        if (!is_legal_cmd(c, cmd)) continue;

        /* 출구 인접 즉시 판단: HP 2는 무조건 골인, HP 1은 출구 감시 무장 적 0명일 때 즉시 골인 */
        if (c->owner == c->me && kind == 0 && nx == s->exit.x && ny == s->exit.y) {
            if (c->myHp >= MAX_HP || c->armedAdj[ny][nx] == 0) return cmd;
            if (hasSafeNonExit && c->mem.stallTurns < 6) continue;
        }
        if (kind == 2 && (siegeOn || (trapKey && c->myHp == 1 && !respawnSoon))) continue;
        if (kind == 3 && !allow_tactical_drop(c, d)) continue;

        simulate_1ply(c, cmd, &sim);
        if (sim.guaranteedWin) return cmd;

        /* [1] 안전(Safety) — HP 2는 시원하게 돌파, HP 1은 무장 적 사정권 확실히 회피 */
        if (sim.selfCancelled) sSafety -= 3800.0;
        sSafety -= (double)sim.deathPermille * 5.6;
        sSafety -= (double)sim.cancelPermille * 2.4;
        sSafety -= (double)sim.dmgPermille * (c->owner == c->me ? 0.55 : 0.40);
        sSafety -= (double)c->hitProb[ny][nx] * (c->owner == c->me ? 0.45 : 0.28);
        sSafety -= (double)c->respawnWarn[ny][nx] * 0.9;

        if (c->myHp == 1 && c->armedAdj[ny][nx] > 0 && hasSafeMove && c->persona != PERSONA_BREAKER) {
            sSafety -= (c->armedAdj[ny][nx] >= 2) ? 3800.0 : 1600.0;
        }
        else if (c->myHp >= MAX_HP && c->armedAdj[ny][nx] >= 2 && c->owner == c->me) {
            sSafety -= 280.0;
        }

        if (kind == 0) {
            int ex = count_exits(s, nx, ny);
            sSafety += (ex <= 1 && !(c->owner == c->me && s->terrain[ny][nx] == 'E')) ? -110.0 : (double)ex * 18.0;
        }

        /* [2] 승리 가능성(Win-Chance) — astarDir 우회 결정을 raw distExit가 덮어쓰지 못하게 정렬 */
        sWin -= (double)sim.enemyWinPermille * 4.8;
        if (kind == 0) {
            int curD = (c->owner == c->me) ? c->distExit[c->my][c->mx] : c->distPure[c->my][c->mx];
            int nxtD = (c->owner == c->me) ? c->distExit[ny][nx] : c->distPure[ny][nx];

            if (c->owner == c->me && d == c->safeEscapeDir) sWin += 1200.0;
            else if (c->owner == c->me && c->safeEscapeDir < 0 && d == c->committedRushDir) sWin += 680.0;

            if (d == astarDir) sWin += (c->owner == c->me ? 950.0 : 700.0);
            if (curD < P2_INF && nxtD < P2_INF) sWin += (double)(curD - nxtD) * 120.0;

            if (hasPrevStep && nx == prevStep.x && ny == prevStep.y &&
                !(c->myHp == 1 && c->armedAdj[c->my][c->mx] > 0)) {
                sWin -= 300.0;
            }
            sWin -= (double)c->loopPenalty[ny][nx] * 0.80;
        }
        else if (kind == 2) {
            int dEx = norm_dist(c->n, c->distExit[c->my][c->mx]);
            sWin += 1550.0 + c->myWinScore * 9.0 + (dEx < 20 ? (20 - dEx) * 30.0 : 0.0) + (respawnSoon ? 700.0 : 0.0);
            if (contested > 0) {
                if (c->myCharge > 0 && rivalInFan) sWin -= (c->myHp < MAX_HP ? 1750.0 : 850.0);
                else if (c->myHp < MAX_HP) sWin -= 1200.0;
            }
        }
        else if (kind == 3) {
            sWin += 720.0;
        }
        if (c->bannedCmdMask & (1u << a)) sWin -= (c->persona == PERSONA_BREAKER ? 780.0 : 380.0);

        /* [3] 교전(Combat) & [4] 충전(Charge) */
        if (kind == 1) {
            int anyT = 0;
            sCombat += eval_fan_attack(c, d, &anyT);
            if (!anyT) continue;
            sCharge -= (c->myCharge == 1) ? 230.0 : (c->myCharge == 2 ? 55.0 : 15.0);
        }
        else if (c->myCharge < MAX_ATTACK_CHARGE) {
            sCharge += (c->myCharge == 0) ? 280.0 : (c->myCharge == 1 ? 125.0 : 35.0);
        }
        found = 1;

        total = c->weights.wSafety * sSafety + c->weights.wWin * sWin +
            c->weights.wCombat * sCombat + c->weights.wCharge * sCharge;
        if (d == ((s->turn + c->me) & 3)) total += 0.5;
        if (total > bestTotal) { bestTotal = total; bestCmd = cmd; }
    }

    if (found) return bestCmd;
    for (a = 0; a < 4; ++a) if (is_legal_cmd(c, (Command)((a + s->turn + c->me) % 4))) return (Command)((a + s->turn + c->me) % 4);
    for (a = 0; a < 4; ++a) {
        int d = (a + s->turn + c->me) % 4;
        if (can_pass(s, c->mx + P2_DX[d], c->my + P2_DY[d], c->owner == c->me)) return (Command)d;
    }
    return COMMAND_UP;
}

/* ======================================================================
   9. 메인 파이프라인 및 공식 진입점
   ====================================================================== */
static Command player2_decide(P2Ctx* c, const char* state_path)
{
    Snapshot* s = &c->s;
    FILE* fp = NULL;
    int i, x, y, astarDir;

    if (!state_path || fopen_s(&fp, state_path, "r") != 0 || !fp) return COMMAND_UP;
    i = snapshot_read(fp, s); fclose(fp);
    if (!i || s->size < 3 || s->size > MAP_MAX || s->self < 0 || s->self >= PLAYER_COUNT) return COMMAND_UP;

    c->n = s->size; c->me = s->self;
    c->mx = s->players[c->me].pos.x; c->my = s->players[c->me].pos.y;
    if (!in_bounds(c->n, c->mx, c->my)) return COMMAND_UP;
    c->myHp = s->players[c->me].hp; c->myCharge = s->players[c->me].attack_charge;
    c->myDeaths = (s->players[c->me].deaths > 1000u) ? 1000 : (int)s->players[c->me].deaths;
    c->owner = s->key_owner; c->keyMoved = (s->key.x != s->key_start.x || s->key.y != s->key_start.y);

    c->aliveEnemies = 0; c->finishedCount = 0; c->minEnemyKeyDist = P2_INF;
    for (y = 0; y < MAP_MAX; ++y)
        for (x = 0; x < MAP_MAX; ++x) { c->occ[y][x] = -1; c->loopPenalty[y][x] = 0; }
    for (i = 0; i < PLAYER_COUNT; ++i) {
        if (s->players[i].rank > 0) ++c->finishedCount;
        if (s->players[i].rank != 0 || s->players[i].hp <= 0) continue;
        if (in_bounds(c->n, s->players[i].pos.x, s->players[i].pos.y))
            c->occ[s->players[i].pos.y][s->players[i].pos.x] = i;
        if (is_enemy(s, i)) ++c->aliveEnemies;
    }

    bfs_pt(c, s->exit.x, s->exit.y, 1, c->distExit);
    bfs_pt(c, c->mx, c->my, 0, c->distMe);
    bfs_pt(c, c->mx, c->my, 1, c->distMeExitAllow);
    bfs_adj(c, (c->owner < 0) ? s->key : s->key_start, c->distKey);
    if (c->owner >= 0 && s->players[c->owner].hp > 0)
        bfs_pt(c, s->players[c->owner].pos.x, s->players[c->owner].pos.y, 0, c->distCarrier);
    else
        bfs_pt(c, s->key.x, s->key.y, 0, c->distCarrier);

    load_memory(c, state_path);
    compute_reach_and_corridors(c);

    for (i = 0; i < PLAYER_COUNT; ++i) {
        int dk = P2_INF;
        if (i == c->me || s->players[i].rank != 0) continue;
        if (s->players[i].hp > 0) dk = c->distKey[s->players[i].pos.y][s->players[i].pos.x];
        else if (in_bounds(c->n, s->players[i].spawn.x, s->players[i].spawn.y) &&
            c->distKey[s->players[i].spawn.y][s->players[i].spawn.x] < P2_INF)
            dk = (s->players[i].rest > 50ULL ? 50 : (int)s->players[i].rest) + 1 + c->distKey[s->players[i].spawn.y][s->players[i].spawn.x];
        if (dk < c->minEnemyKeyDist) c->minEnemyKeyDist = dk;
    }

    build_enemy_models_and_risk(c);
    setup_goals_and_persona(c);

    if (c->owner == c->me) memcpy(c->distPure, c->distExit, sizeof(c->distPure));
    else run_bfs(c, c->goal, 0, c->distPure);
    c->goal[c->my][c->mx] = 0;
    astarDir = run_astar(c, c->owner == c->me);

    return evaluate_all_commands(c, astarDir);
}

Command player2_choose_command(const char* state_path)
{
    P2Ctx* ctx = (P2Ctx*)calloc(1, sizeof(P2Ctx));
    Command res;
    if (!ctx) return COMMAND_UP;
    res = player2_decide(ctx, state_path);
    if (ctx->memReady) save_memory(ctx, res);
    free(ctx);
    return res;
}
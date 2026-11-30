#include "player_api.h"

/* 화면에 표시할 팀 이름 (UTF-8) */
char player2_name[PLAYER_NAME_BYTES] = u8"3TEAM_AI";

#define P2_INF        100000000
#define P2_BASE_COST  100
#define P2_MEM_MAGIC  0x50324637u
#define P2_SAFE_T     48
#define P2_HIST_LEN   10

static const int P2_DX[4] = { 0, 0, -1, 1 };
static const int P2_DY[4] = { -1, 1, 0, 0 };

/* ======================================================================
   1. 성향(Persona) 및 다중 가중치 프로파일 (안전 vs 승리 가능성 분리)
   ====================================================================== */
typedef enum {
    PERSONA_RUSH = 0,     /* 고속 돌파형: 열쇠 운반·선점 시 승리 가능성 최우선 */
    PERSONA_SURVIVAL = 1, /* 생존 기동형: HP 1 위기 및 비확정 경로에서 안전 가중치 강화 */
    PERSONA_HUNTER = 2,   /* 능동 추격형: 매복 없이 소지자 경로 추격 및 고이득 교전 */
    PERSONA_BREAKER = 3   /* 교착 타파형: 10턴 반복/외길 봉쇄 시 우회 통로 전환·개척 */
} P2Persona;

typedef struct {
    double wSafety;     /* 안전(피격 확률·충돌 확률·사망 위험 회피) 가중치 */
    double wWin;        /* 승리 가능성(탈출·열쇠 획득·목표 전진) 가중치 */
    double wCombat;     /* 교전(플레이어별 처치 이득·길막 돌파) 가중치 */
    double wCharge;     /* 공격 충전량(attack_charge) 보존·회복 가중치 */
    int    astarRisk;   /* 역방향 A* 위험 확률(permille) 반영 배율 */
} P2WeightProfile;

static const P2WeightProfile P2_PROFILES[4] = {
    /* wSafety, wWin, wCombat, wCharge, astarRisk */
    { 0.95, 1.60, 0.90, 0.80,  4 }, /* PERSONA_RUSH     */
    { 2.15, 0.95, 0.65, 1.05, 16 }, /* PERSONA_SURVIVAL */
    { 1.00, 1.35, 1.60, 0.85,  6 }, /* PERSONA_HUNTER   */
    { 0.55, 1.85, 1.25, 0.70,  2 }  /* PERSONA_BREAKER  */
};

typedef struct {
    int x, y, f, g, h;
} P2HeapNode;

/* 적 1명의 다중 행동 확률 분포 (특정 팀 코드에 의존하지 않는 범용 합리성 모델) */
typedef struct {
    int count;
    Position pos[5];        /* [0]: 제자리(공격/집기), [1..4]: 상하좌우 이동 후보 */
    int moveProb[5];        /* 각 최종 좌표 도달 확률 (permille, 합계 1000) */
    int atkDirProb[4];      /* 방향별 공격 확률 (permille, attack_charge==0 이면 0) */
    Command nomCmd;         /* 대표 예측 명령 */
} P2EnemyModel;

/* 1수 동시 판정 확률·위험 시뮬레이션 결과 */
typedef struct {
    int guaranteedWin;      /* 모든 적 응수에서도 생존 탈출 확정 시 1 */
    int selfCancelled;      /* 대표 시나리오에서 내 명령 취소 시 1 */
    int dmgPermille;        /* 이번 턴 피격 확률 (0..1000) */
    int deathPermille;      /* 이번 턴 사망 확률 (0..1000) */
    int cancelPermille;     /* 동시 이동/집기 충돌 등으로 취소될 확률 (0..1000) */
    int enemyWinPermille;   /* 이번 턴 적 탈출 허용 확률 (0..1000) */
} P2SimOutcome;

/* 턴 간 영속 메모리 (맵/스폰 변경 자동 감지 + 10턴 행동 버퍼 + 외길 개척 상태) */
typedef struct {
    unsigned int magic, mapHash, myDeaths;
    int turn, self, size, leftEnemies;
    Position mySpawn, exitPos, keyStart;

    int lastOwner, stallTurns, bestMetric;
    unsigned char lastPhase;
    unsigned char rushCommit;

    /* 외길 완전 봉쇄 시 전술 드롭 후 길막 적 제거(Siege) 상태 */
    int siegeTarget;
    int siegeUntil;
    Position siegeKeyPos;

    /* 최근 10턴 내 행동·위험도 버퍼 */
    int histCount;
    Position histPos[P2_HIST_LEN];
    int histCmd[P2_HIST_LEN];
    unsigned char histDanger[P2_HIST_LEN];
    unsigned char histPhase[P2_HIST_LEN];

    Position prevPos[PLAYER_COUNT];
    unsigned char prevAlive[PLAYER_COUNT];
    int stationary[PLAYER_COUNT];
} P2Memory;

/* 힙 단일 할당 컨텍스트 (스택 오버플로 방지 및 메모리 누수 0B 보장) */
typedef struct {
    Snapshot s;
    P2Memory mem;
    char memPath[1024];
    int memReady;

    int n, me, mx, my, myHp, myCharge, owner, keyMoved;
    int aliveEnemies, minEnemyKeyDist;
    int safeEscapeDir, safeEscapeTurns, committedRushDir;
    unsigned int frontierBlockers;

    /* [레이어 1: 승리 가능성 & 플레이어별 가중치] */
    int myWinScore;
    int enemyWinScore[PLAYER_COUNT];
    int topEnemyIdx;
    int topEnemyWinScore;
    int killValue[PLAYER_COUNT];
    P2EnemyModel emod[PLAYER_COUNT];

    /* [레이어 2: 성향 & 10턴 교착 버퍼] */
    P2Persona persona;
    P2WeightProfile weights;
    unsigned int bannedCmdMask;
    int loopDeadlock;

    /* [레이어 3: 지형·확률 위험도·경로 테이블] */
    int occ[MAP_MAX][MAP_MAX];
    int goal[MAP_MAX][MAP_MAX];
    int distExit[MAP_MAX][MAP_MAX];
    int distKey[MAP_MAX][MAP_MAX];
    int distKeyStart[MAP_MAX][MAP_MAX];
    int distMe[MAP_MAX][MAP_MAX];
    int distMeExitAllow[MAP_MAX][MAP_MAX];
    int distCarrier[MAP_MAX][MAP_MAX];
    int distPure[MAP_MAX][MAP_MAX];
    int distSafe[MAP_MAX][MAP_MAX];

    /* 1턴 최대 피해 1 규칙을 반영한 포화 피격 확률 & 충돌 확률 (0..1000 permille) */
    int hitProb[MAP_MAX][MAP_MAX];
    int collideProb[MAP_MAX][MAP_MAX];
    int corridorIntercept[MAP_MAX][MAP_MAX];
    int loopPenalty[MAP_MAX][MAP_MAX];
    int reach[PLAYER_COUNT][MAP_MAX][MAP_MAX];
    unsigned char isCorridor[MAP_MAX][MAP_MAX];

    /* 공용 작업 버퍼 */
    P2HeapNode heap[MAP_MAX * MAP_MAX];
    int heapPos[MAP_MAX][MAP_MAX];
    unsigned char closed[MAP_MAX][MAP_MAX];
    Position bfsQ[MAP_MAX * MAP_MAX];
    int tmpDist[MAP_MAX][MAP_MAX];
    int tmpSrc[MAP_MAX][MAP_MAX];
} P2Ctx;

/* ======================================================================
   2. 기본 유틸리티 & 이진 최소 힙 (Min-Heap)
   ====================================================================== */
static int in_bounds(int n, int x, int y)
{
    return x >= 0 && y >= 0 && x < n && y < n;
}

static int can_pass(const Snapshot* s, int x, int y, int allowExit)
{
    if (!in_bounds(s->size, x, y)) return 0;
    if (s->terrain[y][x] == '#') return 0;
    if (s->terrain[y][x] == 'E' && !allowExit) return 0;
    return 1;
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
    for (d = 0; d < 4; ++d) {
        int nx = x + P2_DX[d], ny = y + P2_DY[d];
        if (in_bounds(s->size, nx, ny) && s->terrain[ny][nx] != '#') ++cnt;
    }
    return cnt;
}

/* 독립 사건 A, B의 합집합 확률: 1 - (1 - pA)(1 - pB) (단위: permille 0..1000)
   여러 공격에 동시에 맞아도 피해는 최대 1이므로 선형 합산 대신 확률 결합을 사용한다. */
static int combine_prob(int pA, int pB)
{
    int rem;
    if (pB <= 0) return pA;
    if (pA >= 1000 || pB >= 1000) return 1000;
    rem = ((1000 - pA) * (1000 - pB) + 500) / 1000;
    return 1000 - rem;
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
    if (s->key_owner == s->self) return 2;
    return (s->key_owner < 0) ? 0 : 1;
}

static int heap_less(const P2HeapNode* a, const P2HeapNode* b)
{
    return (a->f != b->f) ? (a->f < b->f) : (a->h < b->h);
}

static void heap_swap(P2HeapNode heap[], int pos[MAP_MAX][MAP_MAX], int i, int j)
{
    P2HeapNode t = heap[i];
    heap[i] = heap[j]; heap[j] = t;
    pos[heap[i].y][heap[i].x] = i;
    pos[heap[j].y][heap[j].x] = j;
}

static void heap_push_dec(P2HeapNode heap[], int pos[MAP_MAX][MAP_MAX],
    int* sz, int x, int y, int g, int h)
{
    int idx = pos[y][x], f = g + h;
    if (idx < 0) {
        idx = (*sz)++;
        heap[idx].x = x; heap[idx].y = y;
        pos[y][x] = idx;
    }
    heap[idx].f = f; heap[idx].g = g; heap[idx].h = h;
    while (idx > 0) {
        int p = (idx - 1) / 2;
        if (!heap_less(&heap[idx], &heap[p])) break;
        heap_swap(heap, pos, idx, p);
        idx = p;
    }
}

static P2HeapNode heap_pop(P2HeapNode heap[], int pos[MAP_MAX][MAP_MAX], int* sz)
{
    P2HeapNode top = heap[0];
    int idx = 0;
    pos[top.y][top.x] = -1;
    if (--(*sz) > 0) {
        heap[0] = heap[*sz];
        pos[heap[0].y][heap[0].x] = 0;
        for (;;) {
            int l = idx * 2 + 1, r = l + 1, m = idx;
            if (l < *sz && heap_less(&heap[l], &heap[m])) m = l;
            if (r < *sz && heap_less(&heap[r], &heap[m])) m = r;
            if (m == idx) break;
            heap_swap(heap, pos, idx, m);
            idx = m;
        }
    }
    return top;
}

/* ======================================================================
   3. 지형 기반 BFS, 부활 포함 도달 턴표(reach), 외길 길막 적(Blocker) 탐지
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
            dist[y][x] = 0;
            c->bfsQ[tail].x = x; c->bfsQ[tail].y = y; ++tail;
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

static void run_bfs_pt(P2Ctx* c, int sx, int sy, int allowExit, int dist[MAP_MAX][MAP_MAX])
{
    int x, y;
    for (y = 0; y < c->n; ++y)
        for (x = 0; x < c->n; ++x) c->tmpSrc[y][x] = 0;
    if (in_bounds(c->n, sx, sy)) c->tmpSrc[sy][sx] = 1;
    run_bfs(c, c->tmpSrc, allowExit, dist);
}

static void run_bfs_adj(P2Ctx* c, Position center, int allowExit, int dist[MAP_MAX][MAP_MAX])
{
    int x, y, d;
    for (y = 0; y < c->n; ++y)
        for (x = 0; x < c->n; ++x) c->tmpSrc[y][x] = 0;
    for (d = 0; d < 4; ++d) {
        int nx = center.x + P2_DX[d], ny = center.y + P2_DY[d];
        if (can_pass(&c->s, nx, ny, allowExit))
            c->tmpSrc[ny][nx] = 1;
    }
    run_bfs(c, c->tmpSrc, allowExit, dist);
}

/* 각 적(생존 적 + 곧 부활할 적)이 (x, y)를 타격할 수 있는 최소 턴 수 계산 */
static void compute_reach_and_corridors(P2Ctx* c)
{
    const Snapshot* s = &c->s;
    int e, x, y, ox, oy;

    for (y = 0; y < c->n; ++y) {
        for (x = 0; x < c->n; ++x) {
            c->isCorridor[y][x] = (unsigned char)(s->terrain[y][x] != '#' && count_exits(s, x, y) <= 2);
            c->corridorIntercept[y][x] = 0;
        }
    }

    for (e = 0; e < PLAYER_COUNT; ++e) {
        int delay = 0, noCharge = 0;
        Position startPos;
        for (y = 0; y < MAP_MAX; ++y)
            for (x = 0; x < MAP_MAX; ++x) c->reach[e][y][x] = P2_INF;

        if (e == c->me || s->players[e].rank != 0 || e == c->owner) continue;

        if (s->players[e].hp > 0) {
            startPos = s->players[e].pos;
            noCharge = (s->players[e].attack_charge <= 0);
        }
        else {
            /* 사망 중인 적도 rest 종료 후 스폰에서 충전 3으로 부활하므로 기습 위험에 반영 */
            if (!in_bounds(c->n, s->players[e].spawn.x, s->players[e].spawn.y)) continue;
            startPos = s->players[e].spawn;
            delay = (s->players[e].rest > 60ULL ? 60 : (int)s->players[e].rest) + 1;
        }

        run_bfs_pt(c, startPos.x, startPos.y, 0, c->tmpDist);
        for (y = 0; y < c->n; ++y) {
            for (x = 0; x < c->n; ++x) {
                int best = P2_INF;
                if (s->terrain[y][x] == '#') continue;
                for (oy = -1; oy <= 1; ++oy) {
                    for (ox = -1; ox <= 1; ++ox) {
                        int ax = x + ox, ay = y + oy;
                        if ((ox || oy) && in_bounds(c->n, ax, ay) && c->tmpDist[ay][ax] < best)
                            best = c->tmpDist[ay][ax];
                    }
                }
                if (best < P2_INF) {
                    best += delay;
                    if (noCharge && best == 0) best = 1; /* 0충전 적은 이번 턴 공격 불가 */
                }
                c->reach[e][y][x] = best;
            }
        }
    }

    /* 3갈래 외길(Dungeon01 등) 대응: 내가 통로 칸 (x,y)에 도달하기 전에 적이 먼저 막을 수 있는지 산출 */
    for (y = 0; y < c->n; ++y) {
        for (x = 0; x < c->n; ++x) {
            int myT = c->distMeExitAllow[y][x], pen = 0;
            if (myT >= P2_INF || (!c->isCorridor[y][x] && c->distExit[y][x] > 2)) continue;
            for (e = 0; e < PLAYER_COUNT; ++e) {
                int r = c->reach[e][y][x];
                if (!is_enemy(s, e) || e == c->owner) continue;
                if (s->players[e].pos.x == x && s->players[e].pos.y == y && c->isCorridor[y][x]) {
                    pen += 420; /* 현재 해당 1칸 통로 안에 서 있는 적 */
                }
                else if (r <= 6 && r + 1 <= myT) {
                    pen += (r <= 2) ? 260 : 140; /* 통로 반대편/입구 근처에서 먼저 선점 가능한 적 */
                }
            }
            c->corridorIntercept[y][x] = pen;
        }
    }
}

/* 점유 중인 적들을 장애물로 보았을 때 목표 도달 가능 여부 확인 및 핵심 길막 적(Blocker) 식별 */
static int reachable_ignoring(P2Ctx* c, int sx, int sy, const int target[MAP_MAX][MAP_MAX],
    int allowExit, int ignoreEnemy, unsigned int* outFrontier)
{
    unsigned char vis[MAP_MAX][MAP_MAX];
    int head = 0, tail = 0, d;
    unsigned int frontier = 0;
    if (!in_bounds(c->n, sx, sy)) return 0;

    memset(vis, 0, sizeof(vis));
    vis[sy][sx] = 1;
    c->bfsQ[tail].x = sx; c->bfsQ[tail].y = sy; ++tail;

    while (head < tail) {
        Position p = c->bfsQ[head++];
        if (target[p.y][p.x]) {
            if (outFrontier) *outFrontier = frontier;
            return 1;
        }
        for (d = 0; d < 4; ++d) {
            int nx = p.x + P2_DX[d], ny = p.y + P2_DY[d], occId;
            if (!can_pass(&c->s, nx, ny, allowExit) || vis[ny][nx]) continue;
            occId = c->occ[ny][nx];
            if (occId != -1 && occId != c->me && occId != ignoreEnemy) {
                frontier |= (1u << occId);
                continue;
            }
            vis[ny][nx] = 1;
            c->bfsQ[tail].x = nx; c->bfsQ[tail].y = ny; ++tail;
        }
    }
    if (outFrontier) *outFrontier = frontier;
    return 0;
}

static unsigned int find_frontier_blockers(P2Ctx* c, const int target[MAP_MAX][MAP_MAX], int allowExit)
{
    unsigned int frontier = 0, useful = 0;
    int i;
    if (reachable_ignoring(c, c->mx, c->my, target, allowExit, -1, &frontier))
        return 0; /* 우회 통로가 열려 있으면 길막 교착 아님 */
    for (i = 0; i < PLAYER_COUNT; ++i) {
        if (frontier & (1u << i)) {
            if (reachable_ignoring(c, c->s.players[i].pos.x, c->s.players[i].pos.y, target, allowExit, i, NULL))
                useful |= (1u << i);
        }
    }
    return useful ? useful : frontier;
}

/* ======================================================================
   4. 턴 간 영속 메모리 & 10턴 행동·위험도 버퍼 관리 (보안 CRT fopen_s 준수)
   ====================================================================== */
static P2Memory g_stMem;
static int g_stValid = 0;

static void load_memory(P2Ctx* c, const char* state_path)
{
    P2Memory prev;
    P2Memory* m = &c->mem;
    const Snapshot* s = &c->s;
    FILE* fp = NULL;
    int i, loaded = 0, consec = 0, leftNow = 0, metric;
    unsigned int mHash = terrain_hash(s);
    unsigned char phase = get_phase(s);
    Position sp = s->players[c->me].spawn;

    memset(m, 0, sizeof(*m));
    memset(&prev, 0, sizeof(prev));
    m->bestMetric = P2_INF;
    m->lastOwner = -1;
    m->siegeTarget = -1;

    for (i = 0; i < PLAYER_COUNT; ++i)
        if (i != c->me && s->players[i].rank == 0) ++leftNow;

    if (c->owner == c->me) metric = c->distExit[c->my][c->mx];
    else if (c->owner < 0) metric = c->distKey[c->my][c->mx];
    else metric = c->distCarrier[c->my][c->mx];

    c->memPath[0] = '\0';
    if (state_path && state_path[0]) {
        const char* p1 = strrchr(state_path, '/');
        const char* p2 = strrchr(state_path, '\\');
        const char* sep = (p2 && (!p1 || p2 > p1)) ? p2 : p1;
        size_t dlen = sep ? (size_t)(sep - state_path + 1) : 0;
        if (dlen + 28 < sizeof(c->memPath))
            snprintf(c->memPath, sizeof(c->memPath), "%.*sp2v7_%d.mem", (int)dlen, state_path, c->me);
    }

    if (c->memPath[0] && s->turn > 1) {
        if (fopen_s(&fp, c->memPath, "rb") == 0 && fp != NULL) {
            if (fread(&prev, sizeof(prev), 1, fp) == 1 && prev.magic == P2_MEM_MAGIC &&
                prev.self == c->me && prev.size == s->size && prev.mapHash == mHash &&
                prev.mySpawn.x == sp.x && prev.mySpawn.y == sp.y &&
                prev.exitPos.x == s->exit.x && prev.exitPos.y == s->exit.y &&
                prev.keyStart.x == s->key_start.x && prev.keyStart.y == s->key_start.y &&
                prev.turn >= 0 && prev.turn <= s->turn) {
                loaded = 1;
            }
            fclose(fp);
        }
    }
    if (!loaded && g_stValid && g_stMem.self == c->me && g_stMem.size == s->size &&
        g_stMem.mapHash == mHash && g_stMem.mySpawn.x == sp.x && g_stMem.mySpawn.y == sp.y &&
        g_stMem.turn <= s->turn) {
        prev = g_stMem;
        loaded = 1;
    }

    if (loaded && prev.turn == s->turn) { *m = prev; c->memReady = 1; return; }
    consec = (loaded && prev.turn + 1 == s->turn);

    if (consec) {
        *m = prev;
        for (i = 0; i < PLAYER_COUNT; ++i) {
            int alive = (s->players[i].hp > 0 && s->players[i].rank == 0);
            if (alive && prev.prevAlive[i] &&
                s->players[i].pos.x == prev.prevPos[i].x &&
                s->players[i].pos.y == prev.prevPos[i].y) {
                if (m->stationary[i] < 1000) ++m->stationary[i];
            }
            else m->stationary[i] = 0;
        }
        if (prev.myDeaths != s->players[c->me].deaths || prev.leftEnemies != leftNow) {
            m->stallTurns = 0;
            m->bestMetric = metric;
            m->histCount = 0;
            m->rushCommit = 0;
            m->siegeTarget = -1;
            m->siegeUntil = 0;
        }
        else if (prev.lastPhase != phase || prev.lastOwner != c->owner) {
            m->stallTurns = 0;
            m->bestMetric = metric;
            if (c->owner != c->me) m->rushCommit = 0;
        }
        else if (metric < m->bestMetric) {
            m->bestMetric = metric;
            m->stallTurns = 0;
        }
        else if (m->stallTurns < 1000) {
            ++m->stallTurns;
        }
    }
    else {
        m->bestMetric = metric;
    }

    /* 열쇠+HP2에서 시작한 돌파 커밋 유지 (첫 피격 후 HP1이 되어도 패닉 후퇴 방지) */
    if (c->owner != c->me || c->myHp <= 0) m->rushCommit = 0;
    else if (c->myHp >= MAX_HP) m->rushCommit = 1;

    /* 외길 개척(Siege) 유효성 갱신 */
    if (m->siegeUntil < s->turn || c->owner != -1 || m->siegeTarget < 0 ||
        !is_enemy(s, m->siegeTarget) || c->myHp <= 0 ||
        s->key.x != m->siegeKeyPos.x || s->key.y != m->siegeKeyPos.y) {
        m->siegeTarget = -1;
        m->siegeUntil = 0;
    }

    m->lastPhase = phase;
    m->lastOwner = c->owner;
    m->mapHash = mHash;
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

    /* 전술 드롭 실행 시 제거 대상 길막 적을 메모리에 기록하여 다음 턴 즉시 재습득 루프 차단 */
    if ((int)cmd >= COMMAND_DROP_UP && (int)cmd <= COMMAND_DROP_RIGHT && c->owner == c->me) {
        int dir = (int)cmd - COMMAND_DROP_UP;
        int bestB = -1, bestD = P2_INF;
        for (i = 0; i < PLAYER_COUNT; ++i) {
            if ((c->frontierBlockers & (1u << i)) && is_enemy(s, i)) {
                int d = c->distMe[s->players[i].pos.y][s->players[i].pos.x];
                if (d < bestD) { bestD = d; bestB = i; }
            }
        }
        if (bestB < 0) {
            for (i = 0; i < PLAYER_COUNT; ++i) {
                if (is_enemy(s, i)) {
                    int d = c->distMe[s->players[i].pos.y][s->players[i].pos.x];
                    if (d < bestD) { bestD = d; bestB = i; }
                }
            }
        }
        if (bestB >= 0) {
            m->siegeTarget = bestB;
            m->siegeUntil = s->turn + 6;
            m->siegeKeyPos.x = c->mx + P2_DX[dir];
            m->siegeKeyPos.y = c->my + P2_DY[dir];
        }
    }

    if (m->turn != s->turn) {
        if (m->histCount >= P2_HIST_LEN) {
            for (i = 1; i < P2_HIST_LEN; ++i) {
                m->histPos[i - 1] = m->histPos[i];
                m->histCmd[i - 1] = m->histCmd[i];
                m->histDanger[i - 1] = m->histDanger[i];
                m->histPhase[i - 1] = m->histPhase[i];
            }
            m->histCount = P2_HIST_LEN - 1;
        }
        m->histPos[m->histCount] = s->players[c->me].pos;
        m->histCmd[m->histCount] = (int)cmd;
        m->histDanger[m->histCount] = (unsigned char)(c->hitProb[c->my][c->mx] >= 180);
        m->histPhase[m->histCount] = get_phase(s);
        ++m->histCount;
    }

    m->magic = P2_MEM_MAGIC;
    m->turn = s->turn;
    m->self = c->me;
    m->size = c->n;
    m->mySpawn = s->players[c->me].spawn;
    m->exitPos = s->exit;
    m->keyStart = s->key_start;
    m->myDeaths = s->players[c->me].deaths;
    m->leftEnemies = 0;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        if (i != c->me && s->players[i].rank == 0) ++m->leftEnemies;
        m->prevPos[i] = s->players[i].pos;
        m->prevAlive[i] = (unsigned char)(s->players[i].hp > 0 && s->players[i].rank == 0);
    }

    g_stMem = *m;
    g_stValid = 1;

    if (c->memPath[0]) {
        if (fopen_s(&fp, c->memPath, "wb") == 0 && fp != NULL) {
            fwrite(m, sizeof(*m), 1, fp);
            fclose(fp);
        }
    }
}

/* ======================================================================
   5. 범용 합리성 기반 적 행동 확률 분포 모델 (특정 팀 코드 비의존)
   ====================================================================== */
static void build_enemy_models_and_risk(P2Ctx* c)
{
    const Snapshot* s = &c->s;
    int i, j, d, k, x, y;

    for (y = 0; y < MAP_MAX; ++y)
        for (x = 0; x < MAP_MAX; ++x) {
            c->hitProb[y][x] = 0;
            c->collideProb[y][x] = 0;
        }

    for (i = 0; i < PLAYER_COUNT; ++i) {
        P2EnemyModel* em = &c->emod[i];
        int ex, ey, canAtk, keyAdj, stayW = 20, moveW[4] = { 0, 0, 0, 0 };
        int dirAtkScore[4] = { 0, 0, 0, 0 }, bestAtkScore = 0, bestAtkDir = 0;
        int bestGoalD = P2_INF, curGoalD = P2_INF, sumW = 0, bestMoveD = -1, bestMoveW = 0;

        memset(em, 0, sizeof(*em));
        em->nomCmd = COMMAND_UP;
        if (!is_enemy(s, i)) continue;

        ex = s->players[i].pos.x; ey = s->players[i].pos.y;
        em->pos[0].x = ex; em->pos[0].y = ey;
        em->count = 1;

        canAtk = enemy_can_atk(s, i);
        keyAdj = (c->owner == -1 && abs(ex - s->key.x) + abs(ey - s->key.y) == 1);

        /* (1) 적 기준 지형 최단거리 목표 산출 (맨해튼 거리 대신 실제 지형 BFS 사용) */
        if (i == c->owner) curGoalD = c->distExit[ey][ex];
        else if (c->owner < 0) curGoalD = c->distKey[ey][ex];
        else curGoalD = c->distCarrier[ey][ex];

        for (d = 0; d < 4; ++d) {
            int nx = ex + P2_DX[d], ny = ey + P2_DY[d], gd;
            if (!can_pass(s, nx, ny, i == c->owner)) continue;
            if (c->occ[ny][nx] != -1 && c->occ[ny][nx] != i) continue;
            if (i == c->owner) gd = c->distExit[ny][nx];
            else if (c->owner < 0) gd = c->distKey[ny][nx];
            else gd = c->distCarrier[ny][nx];
            if (gd < bestGoalD) bestGoalD = gd;
        }

        /* (2) 적의 공격 가능 방향별 가치 평가 (attack_charge > 0 인 경우만) */
        if (canAtk) {
            for (d = 0; d < 4; ++d) {
                int sc = 0;
                for (j = 0; j < PLAYER_COUNT; ++j) {
                    int jx, jy;
                    if (j == i || s->players[j].hp <= 0 || s->players[j].rank != 0) continue;
                    jx = s->players[j].pos.x; jy = s->players[j].pos.y;
                    if (in_fan(ex, ey, d, jx, jy)) {
                        sc += 45 + (j == c->owner ? 85 : 0) + (s->players[j].hp == 1 ? 45 : 0);
                        if (c->owner == -1 && abs(jx - s->key.x) + abs(jy - s->key.y) == 1) sc += 55;
                    }
                    else if (cheb(ex, ey, jx, jy) <= 2) {
                        /* 1칸 이동으로 부채꼴에 진입할 인접 적 견제 가능성 */
                        int m;
                        for (m = 0; m < 4; ++m) {
                            int tx = jx + P2_DX[m], ty = jy + P2_DY[m];
                            if (can_pass(s, tx, ty, j == c->owner) && in_fan(ex, ey, d, tx, ty)) {
                                sc += (j == c->owner) ? 35 : 14;
                                break;
                            }
                        }
                    }
                }
                dirAtkScore[d] = sc;
                if (sc > bestAtkScore) { bestAtkScore = sc; bestAtkDir = d; }
            }
        }

        /* (3) 제자리(집기/공격) vs 4방향 이동 가중치 구성 */
        if (keyAdj) {
            stayW = (bestAtkScore >= 90 && canAtk) ? 75 : 85;
        }
        else if (i == c->owner) {
            stayW = 5; /* 열쇠 소지자는 공격 불가이므로 이동 집중 */
        }
        else if (canAtk) {
            stayW = 18 + bestAtkScore / 2 + (c->mem.stationary[i] >= 2 ? 180 : (c->mem.stationary[i] == 1 ? 65 : 0));
            if (s->players[i].attack_charge == 1 && bestAtkScore < 60 && c->mem.stationary[i] == 0) stayW /= 2;
        }
        else {
            stayW = 5; /* 0충전 비소지자는 제자리 공격 시 자해이므로 거의 반드시 이동 */
        }

        sumW = stayW;
        for (d = 0; d < 4; ++d) {
            int nx = ex + P2_DX[d], ny = ey + P2_DY[d], gd, w = 0;
            if (!can_pass(s, nx, ny, i == c->owner)) continue;
            if (c->occ[ny][nx] != -1 && c->occ[ny][nx] != i) continue;

            if (i == c->owner) gd = c->distExit[ny][nx];
            else if (c->owner < 0) gd = c->distKey[ny][nx];
            else gd = c->distCarrier[ny][nx];

            if (i == c->owner && nx == s->exit.x && ny == s->exit.y) w = 160;
            else if (gd == bestGoalD && gd < P2_INF) w = (gd < curGoalD) ? 60 : 28;
            else if (gd == bestGoalD + 1) w = 18;
            else w = 8;

            moveW[d] = w;
            sumW += w;
            if (w > bestMoveW) { bestMoveW = w; bestMoveD = d; }
        }

        if (sumW <= 0) sumW = 1;
        em->moveProb[0] = (stayW * 1000) / sumW;
        for (d = 0; d < 4; ++d) {
            if (moveW[d] <= 0) continue;
            em->pos[em->count].x = ex + P2_DX[d];
            em->pos[em->count].y = ey + P2_DY[d];
            em->moveProb[em->count] = (moveW[d] * 1000) / sumW;
            c->collideProb[em->pos[em->count].y][em->pos[em->count].x] =
                combine_prob(c->collideProb[em->pos[em->count].y][em->pos[em->count].x],
                    em->moveProb[em->count]);
            ++em->count;
        }

        /* 대표 예측 명령 설정 */
        if (keyAdj && (!canAtk || bestAtkScore < 95)) {
            for (d = 0; d < 4; ++d)
                if (ex + P2_DX[d] == s->key.x && ey + P2_DY[d] == s->key.y)
                    em->nomCmd = (Command)(COMMAND_PICK_UP + d);
        }
        else if (canAtk && (stayW >= bestMoveW || bestMoveD < 0) && bestAtkScore > 0) {
            em->nomCmd = (Command)(COMMAND_ATTACK_UP + bestAtkDir);
        }
        else if (bestMoveD >= 0) {
            em->nomCmd = (Command)(COMMAND_UP + bestMoveD);
        }
        else if (canAtk) {
            em->nomCmd = (Command)(COMMAND_ATTACK_UP + bestAtkDir);
        }

        /* (4) 방향별 공격 확률을 타일별 피격 확률(hitProb)로 투영 (포화 결합) */
        if (canAtk) {
            int atkBudgetProb = keyAdj ? (bestAtkScore >= 80 ? 350 : 120) : em->moveProb[0];
            int scoreSum = 0;
            if (atkBudgetProb < 140 && !keyAdj) atkBudgetProb = 140; /* 기습 공격 최소 확률 하한 */
            for (d = 0; d < 4; ++d) scoreSum += (dirAtkScore[d] + 12);

            for (d = 0; d < 4; ++d) {
                int pDir = (atkBudgetProb * (dirAtkScore[d] + 12)) / scoreSum;
                em->atkDirProb[d] = pDir;
                if (pDir <= 0) continue;
                for (k = -1; k <= 1; ++k) {
                    int hx = ex + P2_DX[d] + (d < 2 ? k : 0);
                    int hy = ey + P2_DY[d] + (d < 2 ? 0 : k);
                    if (in_bounds(c->n, hx, hy) && s->terrain[hy][hx] != '#') {
                        c->hitProb[hy][hx] = combine_prob(c->hitProb[hy][hx], pDir);
                    }
                }
            }
        }
    }
}

/* ======================================================================
   6. FinalExam02 정밀 동시 턴 시뮬레이터 & 최근접 위협 우선 1수 확률 검증
   ====================================================================== */
static int p2_simulate(Snapshot* s, const Command cmds[PLAYER_COUNT],
    int* outCancel, int* outDmg)
{
    Position st[PLAYER_COUNT], tg[PLAYER_COUNT];
    int act[PLAYER_COUNT], kind[PLAYER_COUNT], ok[PLAYER_COUNT];
    int dup[PLAYER_COUNT], dmg[PLAYER_COUNT];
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
        if (kind[i] != 1 && s->players[i].attack_charge < MAX_ATTACK_CHARGE)
            ++s->players[i].attack_charge;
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

    for (i = 0; i < PLAYER_COUNT; ++i) {
        for (j = i + 1; j < PLAYER_COUNT; ++j) {
            if (!ok[i] || !ok[j] || tg[i].x != tg[j].x || tg[i].y != tg[j].y) continue;
            if (((kind[i] == 0 || kind[i] == 3) && (kind[j] == 0 || kind[j] == 3)) ||
                (kind[i] == 2 && kind[j] == 2)) dup[i] = dup[j] = 1;
        }
    }
    for (i = 0; i < PLAYER_COUNT; ++i) if (dup[i]) ok[i] = 0;

    do {
        ch = 0;
        for (i = 0; i < PLAYER_COUNT; ++i) {
            if (!ok[i] || (kind[i] != 0 && kind[i] != 3)) continue;
            for (j = 0; j < PLAYER_COUNT; ++j) {
                if (i != j && act[j] && tg[i].x == st[j].x && tg[i].y == st[j].y &&
                    !(ok[j] && kind[j] == 0)) {
                    ok[i] = 0; ch = 1; break;
                }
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
                if (i != j && act[j] && s->players[j].pos.x == hx && s->players[j].pos.y == hy)
                    dmg[j] = 1;
        }
    }

    if (dmg[s->self]) *outDmg = 1;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        PlayerState* p = &s->players[i];
        if (!act[i] || !dmg[i]) continue;
        if (--p->hp > 0) continue;
        p->attack_charge = 0; ++p->deaths;
        if (s->key_owner == i) {
            s->key_owner = -1;
            s->key = (p->pos.x == s->exit.x && p->pos.y == s->exit.y) ? s->key_start : p->pos;
        }
    }

    if (s->key_owner >= 0 && s->players[s->key_owner].hp > 0 &&
        s->players[s->key_owner].pos.x == s->exit.x &&
        s->players[s->key_owner].pos.y == s->exit.y)
        return s->key_owner;
    return -1;
}

/* 플레이어 번호 편향 없이 목적지 기준 가장 위협적인 적 2명을 정렬 선택하여 결합 확률 검증 */
static void simulate_1ply_prob(const P2Ctx* c, Command cmd, P2SimOutcome* out)
{
    Command base[PLAYER_COUNT], rep[2][3];
    int repW[2][3] = { { 100, 0, 0 }, { 100, 0, 0 } };
    int ene[2] = { -1, -1 }, rcnt[2] = { 1, 1 }, ne = 0;
    int candScore[PLAYER_COUNT];
    int i, j, k, d, totalW = 0, dmgW = 0, deadW = 0, canW = 0, ewinW = 0, allWin = 1, anySim = 0;
    int dx = c->mx + ((int)cmd < 4 ? P2_DX[(int)cmd] : 0);
    int dy = c->my + ((int)cmd < 4 ? P2_DY[(int)cmd] : 0);

    memset(out, 0, sizeof(*out));
    for (i = 0; i < PLAYER_COUNT; ++i) {
        base[i] = c->emod[i].nomCmd;
        candScore[i] = -1;
        if (!is_enemy(&c->s, i)) continue;
        {
            int ex = c->s.players[i].pos.x, ey = c->s.players[i].pos.y;
            int md = abs(ex - dx) + abs(ey - dy), sc = 0;
            if (cheb(ex, ey, dx, dy) == 1 && enemy_can_atk(&c->s, i)) sc += 1000;
            if (md == 1) sc += 750;
            if ((int)cmd >= 8 && (int)cmd < 12 && abs(ex - c->s.key.x) + abs(ey - c->s.key.y) == 1) sc += 900;
            if (i == c->owner && c->distExit[ey][ex] <= 2) sc += 650;
            if (md <= 3) sc += (4 - md) * 80;
            if (sc > 0) candScore[i] = sc + c->enemyWinScore[i];
        }
    }
    base[c->me] = cmd;

    /* 위협 점수 상위 2명 추출 (플레이어 번호 0..5 순서 무관) */
    for (k = 0; k < 2; ++k) {
        int bestIdx = -1, bestSc = 0;
        for (i = 0; i < PLAYER_COUNT; ++i) {
            if (candScore[i] > bestSc) { bestSc = candScore[i]; bestIdx = i; }
        }
        if (bestIdx < 0) break;
        candScore[bestIdx] = -1;
        ene[ne] = bestIdx;
        rep[ne][0] = base[bestIdx];
        repW[ne][0] = 62;
        rcnt[ne] = 1;

        {
            int ex = c->s.players[bestIdx].pos.x, ey = c->s.players[bestIdx].pos.y;
            if (enemy_can_atk(&c->s, bestIdx)) {
                for (d = 0; d < 4 && rcnt[ne] < 3; ++d) {
                    Command atk = (Command)(COMMAND_ATTACK_UP + d);
                    if (in_fan(ex, ey, d, dx, dy) && atk != base[bestIdx]) {
                        int p = c->emod[bestIdx].atkDirProb[d] / 10;
                        rep[ne][rcnt[ne]] = atk;
                        repW[ne][rcnt[ne]] = (p < 18) ? 18 : (p > 45 ? 45 : p);
                        ++rcnt[ne];
                        break;
                    }
                }
            }
            for (d = 0; d < 4 && rcnt[ne] < 3; ++d) {
                int qx = ex + P2_DX[d], qy = ey + P2_DY[d];
                if ((int)cmd < 4 && qx == dx && qy == dy &&
                    can_pass(&c->s, qx, qy, bestIdx == c->owner) && (Command)d != base[bestIdx]) {
                    rep[ne][rcnt[ne]] = (Command)d;
                    repW[ne][rcnt[ne]] = 20;
                    ++rcnt[ne];
                    break;
                }
                if ((int)cmd >= 8 && (int)cmd < 12 && c->owner == -1 &&
                    qx == c->s.key.x && qy == c->s.key.y &&
                    (Command)(COMMAND_PICK_UP + d) != base[bestIdx]) {
                    rep[ne][rcnt[ne]] = (Command)(COMMAND_PICK_UP + d);
                    repW[ne][rcnt[ne]] = 32;
                    ++rcnt[ne];
                    break;
                }
            }
        }
        ++ne;
    }

    for (j = 0; j < rcnt[0]; ++j) {
        for (k = 0; k < rcnt[1]; ++k) {
            Snapshot af = c->s;
            Command tcmd[PLAYER_COUNT];
            int can = 0, dmg = 0, w, weight = repW[0][j] * repW[1][k];
            memcpy(tcmd, base, sizeof(tcmd));
            if (ne > 0) tcmd[ene[0]] = rep[0][j];
            if (ne > 1) tcmd[ene[1]] = rep[1][k];
            w = p2_simulate(&af, tcmd, &can, &dmg);
            anySim = 1;
            totalW += weight;
            if (j == 0 && k == 0 && can) out->selfCancelled = 1;
            if (w != c->me) allWin = 0;
            if (w >= 0 && w != c->me) ewinW += weight;
            if (can) canW += weight;
            if (dmg) dmgW += weight;
            if (af.players[c->me].hp <= 0) { deadW += weight; allWin = 0; }
        }
    }

    if (totalW > 0) {
        out->dmgPermille = (dmgW * 1000) / totalW;
        out->deathPermille = (deadW * 1000) / totalW;
        out->cancelPermille = (canW * 1000) / totalW;
        out->enemyWinPermille = (ewinW * 1000) / totalW;
    }
    out->guaranteedWin = (anySim && allWin);
}

/* ======================================================================
   7. 생존 보장 다중 통로 탐색 & 커밋 돌파 경로 & 역방향 A*
   ====================================================================== */
/* 시간 확장 생존 탈출 경로 탐색 (3갈래 외길 원거리 차단 및 점유 적 충돌 모두 반영) */
static int find_survivable_escape(const P2Ctx* c, int* outTurns)
{
    unsigned char seen[2][MAP_MAX][MAP_MAX][2];
    signed char first[2][MAP_MAX][MAP_MAX][2];
    int t, x, y, h, d, e, cur = 0, budget = c->myHp - 1;
    *outTurns = P2_INF;
    if (budget < 0 || c->owner != c->me) return -1;

    memset(seen, 0, sizeof(seen));
    seen[0][c->my][c->mx][0] = 1;
    first[0][c->my][c->mx][0] = -1;

    for (t = 1; t <= P2_SAFE_T; ++t) {
        int nxt = cur ^ 1, bestDir = -1, bestHits = 99, bestStepRisk = P2_INF, any = 0;
        memset(seen[nxt], 0, sizeof(seen[nxt]));

        for (h = 0; h <= budget; ++h) {
            for (y = 0; y < c->n; ++y) {
                for (x = 0; x < c->n; ++x) {
                    if (!seen[cur][y][x][h]) continue;
                    for (d = 0; d < 4; ++d) {
                        int dir = (t == 1) ? ((d + c->s.turn + c->me) % 4) : d;
                        int nx = x + P2_DX[dir], ny = y + P2_DY[dir], hit = 0, nh, occId;
                        int fDir = (t == 1) ? dir : first[cur][y][x][h];

                        if (!can_pass(&c->s, nx, ny, 1)) continue;
                        occId = c->occ[ny][nx];
                        if (t == 1 && occId != -1 && occId != c->me) continue;
                        /* 1칸 통로 안에 서 있는 적을 유령처럼 통과하는 착시 차단 */
                        if (t <= 14 && occId != -1 && occId != c->me &&
                            c->isCorridor[ny][nx] && c->mem.stationary[occId] >= 1)
                            continue;

                        if (t == 1) {
                            if (c->hitProb[ny][nx] >= 220 || c->collideProb[ny][nx] >= 280)
                                hit = 1;
                        }
                        else {
                            for (e = 0; e < PLAYER_COUNT; ++e) {
                                int r = c->reach[e][ny][nx];
                                if (r <= t - 1 && (t <= 4 || (c->isCorridor[ny][nx] && r <= 6) ||
                                    (c->distExit[ny][nx] <= 2 && r <= 6))) {
                                    hit = 1; break;
                                }
                            }
                        }

                        nh = h + hit;
                        if (nh > budget) continue;

                        if (c->s.terrain[ny][nx] == 'E') {
                            int fx = c->mx + P2_DX[fDir], fy = c->my + P2_DY[fDir];
                            int sRisk = c->hitProb[fy][fx] + c->collideProb[fy][fx] + c->loopPenalty[fy][fx];
                            if (nh < bestHits || (nh == bestHits && sRisk < bestStepRisk)) {
                                bestHits = nh; bestStepRisk = sRisk; bestDir = fDir;
                            }
                            continue;
                        }
                        if (seen[nxt][ny][nx][nh]) continue;
                        seen[nxt][ny][nx][nh] = 1;
                        first[nxt][ny][nx][nh] = (signed char)fDir;
                        any = 1;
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

/* 사전식(Lexicographic) 커밋 돌파 경로: 최단 턴 우선 + 동일 거리 내 최소 위험 선택 (HP1 패닉 역주행 방지) */
static int find_committed_escape(const P2Ctx* c)
{
    int dist[MAP_MAX][MAP_MAX], risk[MAP_MAX][MAP_MAX], first[MAP_MAX][MAP_MAX];
    unsigned char used[MAP_MAX][MAP_MAX];
    int x, y, step, d;
    if (c->owner != c->me) return -1;

    for (y = 0; y < MAP_MAX; ++y)
        for (x = 0; x < MAP_MAX; ++x) {
            dist[y][x] = P2_INF; risk[y][x] = P2_INF; first[y][x] = -1; used[y][x] = 0;
        }

    dist[c->my][c->mx] = 0;
    risk[c->my][c->mx] = 0;

    for (step = 0; step < c->n * c->n; ++step) {
        int bx = -1, by = -1, bestF = P2_INF, bestR = P2_INF;
        for (y = 0; y < c->n; ++y) {
            for (x = 0; x < c->n; ++x) {
                int h, f;
                if (used[y][x] || dist[y][x] >= P2_INF) continue;
                h = abs(x - c->s.exit.x) + abs(y - c->s.exit.y);
                f = dist[y][x] + h;
                if (f < bestF || (f == bestF && risk[y][x] < bestR)) {
                    bestF = f; bestR = risk[y][x]; bx = x; by = y;
                }
            }
        }
        if (bx < 0) break;
        if (bx == c->s.exit.x && by == c->s.exit.y) return first[by][bx];
        used[by][bx] = 1;

        for (d = 0; d < 4; ++d) {
            int dir = (bx == c->mx && by == c->my) ? ((d + c->s.turn + c->me) % 4) : d;
            int nx = bx + P2_DX[dir], ny = by + P2_DY[dir], nd, nr;
            if (!can_pass(&c->s, nx, ny, 1) || used[ny][nx]) continue;
            if (c->occ[ny][nx] != -1 && c->occ[ny][nx] != c->me) {
                /* HP 2 소지자가 출구 바로 앞이면 적이 비울 가능성을 노려 진입 허용 */
                if (!(c->myHp >= MAX_HP && nx == c->s.exit.x && ny == c->s.exit.y)) continue;
            }
            nd = dist[by][bx] + 1;
            nr = risk[by][bx] + c->hitProb[ny][nx] + c->corridorIntercept[ny][nx] + c->loopPenalty[ny][nx] / 2;
            if (nd < dist[ny][nx] || (nd == dist[ny][nx] && nr < risk[ny][nx])) {
                dist[ny][nx] = nd;
                risk[ny][nx] = nr;
                first[ny][nx] = (bx == c->mx && by == c->my) ? dir : first[by][bx];
            }
        }
    }
    return -1;
}

static int run_astar(P2Ctx* c, int carrying)
{
    const Snapshot* s = &c->s;
    int n = c->n, mx = c->mx, my = c->my, heapSz = 0, bestDir = -1, x, y, i;
    int riskMul = c->weights.astarRisk;

    for (y = 0; y < MAP_MAX; ++y)
        for (x = 0; x < MAP_MAX; ++x) {
            c->distSafe[y][x] = P2_INF; c->heapPos[y][x] = -1; c->closed[y][x] = 0;
        }

    for (y = 0; y < n; ++y) {
        for (x = 0; x < n; ++x) {
            int g0;
            if (!c->goal[y][x] || !can_pass(s, x, y, carrying)) continue;
            if (carrying && c->occ[y][x] != -1 && c->occ[y][x] != c->me) continue;
            g0 = (c->hitProb[y][x] * riskMul) / 10;
            if (!carrying && c->occ[y][x] != -1 && c->occ[y][x] != c->me) g0 += 320;
            c->distSafe[y][x] = g0;
            heap_push_dec(c->heap, c->heapPos, &heapSz, x, y, g0,
                P2_BASE_COST * (abs(x - mx) + abs(y - my)));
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
            int nx = bx + P2_DX[d], ny = by + P2_DY[d], distMe, step = P2_BASE_COST, ng;
            if (!can_pass(s, nx, ny, carrying) || c->closed[ny][nx]) continue;
            distMe = abs(nx - mx) + abs(ny - my);

            if (distMe == 0) {
                int moveDir = d ^ 1;
                if (c->occ[by][bx] != -1 && c->occ[by][bx] != c->me) continue;
                step += (c->collideProb[by][bx] * (c->myHp < MAX_HP ? 45 : 22)) / 100;
                step += (c->hitProb[by][bx] * riskMul) / 10;
                step += c->loopPenalty[by][bx];
                if (carrying) step += c->corridorIntercept[by][bx];
                if (c->bannedCmdMask & (1u << moveDir)) step += 460;
                ng = bg + step;
                if (ng < c->distSafe[my][mx]) {
                    c->distSafe[my][mx] = ng;
                    bestDir = moveDir;
                    heap_push_dec(c->heap, c->heapPos, &heapSz, mx, my, ng, 0);
                }
                continue;
            }

            if (carrying && c->occ[ny][nx] != -1 && c->occ[ny][nx] != c->me) continue;
            if (!carrying && c->occ[ny][nx] != -1 && c->occ[ny][nx] != c->me) {
                /* 길막 적 개척 중이 아니면 점유 칸 우회 선호 */
                int occId = c->occ[ny][nx];
                step += (c->frontierBlockers & (1u << occId)) ? 80 : 480;
            }

            step += (c->hitProb[ny][nx] * riskMul) / 10;
            if (carrying) step += c->corridorIntercept[ny][nx];
            if (distMe == 1) step += (c->collideProb[ny][nx] * 20) / 100;
            step += c->loopPenalty[ny][nx] / 2;

            ng = bg + step;
            if (ng < c->distSafe[ny][nx]) {
                c->distSafe[ny][nx] = ng;
                heap_push_dec(c->heap, c->heapPos, &heapSz, nx, ny, ng, P2_BASE_COST * distMe);
            }
        }
    }
    return bestDir;
}

/* ======================================================================
   8. 다중 레이어 데이터 수치화 (승리 가능성 / 처치 이득 / 10턴 버퍼 / 성향 전환)
   ====================================================================== */
static void analyze_metrics_and_persona(P2Ctx* c)
{
    const Snapshot* s = &c->s;
    int i, j;
    int myExitD = c->distExit[c->my][c->mx];
    int myKeyD = c->distKey[c->my][c->mx];
    int keyExitD = c->distExit[s->key.y][s->key.x];
    int curDanger = (c->hitProb[c->my][c->mx] >= 180);
    unsigned char curPhase = get_phase(s);
    int rep[COMMAND_COUNT];
    Position uniq[P2_HIST_LEN];
    int uniqCnt = 0;

    c->safeEscapeDir = (c->owner == c->me) ? find_survivable_escape(c, &c->safeEscapeTurns) : -1;
    c->committedRushDir = (c->owner == c->me) ? find_committed_escape(c) : -1;

    /* (1) 내 승리 가능성 점수 (myWinScore: 0..100, 위험도와 독립 계산) */
    if (c->owner == c->me) {
        int sc = 92 - myExitD * 3 + (c->myHp >= MAX_HP ? 12 : -6);
        if (c->safeEscapeDir >= 0) sc += 25 - (c->safeEscapeTurns > 16 ? 8 : 0);
        else if (c->committedRushDir >= 0) sc += 5;
        else sc -= 20;
        c->myWinScore = (sc < 5) ? 5 : (sc > 100 ? 100 : sc);
    }
    else if (c->owner < 0) {
        int lead = (c->minEnemyKeyDist < P2_INF && myKeyD < P2_INF) ? (c->minEnemyKeyDist - myKeyD) : 0;
        int sc = 52 + lead * 11 - (myKeyD + keyExitD / 2) * 2 + (c->myHp >= MAX_HP ? 8 : -8);
        c->myWinScore = (sc < 0) ? 0 : (sc > 95 ? 95 : sc);
    }
    else {
        int cd = c->distExit[s->players[c->owner].pos.y][s->players[c->owner].pos.x];
        int chaseD = c->distCarrier[c->my][c->mx];
        int sc = 28 - (cd <= 3 ? 14 : 0) + (chaseD <= cd ? 14 : -6) + (c->myCharge >= 2 ? 8 : 0);
        c->myWinScore = (sc < 0) ? 0 : (sc > 80 ? 80 : sc);
    }

    /* (2) 플레이어별 승리 가능성(enemyWinScore) & 처치 이득(killValue) 수치화 */
    c->topEnemyWinScore = 0;
    c->topEnemyIdx = -1;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        int ex, ey, ws = 0, kv = 0, spawnWin = 0;
        c->enemyWinScore[i] = 0; c->killValue[i] = 0;
        if (!is_enemy(s, i)) continue;
        ex = s->players[i].pos.x; ey = s->players[i].pos.y;

        if (i == c->owner) {
            ws = 95 - c->distExit[ey][ex] * 4 + (s->players[i].hp >= MAX_HP ? 12 : -12);
        }
        else if (c->owner < 0) {
            ws = 56 - c->distKey[ey][ex] * 6 - keyExitD / 2 + (s->players[i].hp >= MAX_HP ? 6 : -6);
        }
        else {
            ws = 20 - c->distCarrier[ey][ex] * 2;
        }
        ws = (ws < 0) ? 0 : (ws > 100 ? 100 : ws);
        c->enemyWinScore[i] = ws;
        if (ws > c->topEnemyWinScore) { c->topEnemyWinScore = ws; c->topEnemyIdx = i; }

        /* 처치 시 부활 지연 이득 및 외길 개통 레버리지 (목표와 무관한 스폰 난타전 손실 방지) */
        if (c->owner < 0 && !(c->frontierBlockers & (1u << i)) && i != c->mem.siegeTarget &&
            c->distKey[ey][ex] >= 2 && myKeyD >= 2 &&
            !(c->aliveEnemies == 1 && s->players[i].hp == 1)) {
            /* 열쇠와 멀고 길도 막지 않는 비소지 적과의 무의미한 난전 억제 */
            kv = (s->players[i].hp == 1) ? 26 : 9;
        }
        else {
            spawnWin = abs(s->players[i].spawn.x - ex) + abs(s->players[i].spawn.y - ey);
            kv = 24 + ws / 2 + spawnWin * 2;
            if (i == c->owner) kv += 145;
            if (s->players[i].hp == 1) kv += 70;
            kv += (s->players[i].deaths >= 3) ? 55 : (int)s->players[i].deaths * 16;
            if (c->frontierBlockers & (1u << i)) kv += 160; /* 내 유일한 경로를 막고 있는 핵심 적 */
            else if (c->mem.stationary[i] >= 2 && c->isCorridor[ey][ex]) kv += 45;
            if (i == c->mem.siegeTarget) kv += 180;
            if (s->players[i].attack_charge == 0) kv += (s->players[i].hp == 1 ? 35 : 15);
        }
        c->killValue[i] = kv;
    }

    /* (3) 10턴 행동·위험도 버퍼 -> 동일 패턴 및 왕복 진동 감지·차단 */
    memset(rep, 0, sizeof(rep));
    c->bannedCmdMask = 0;
    c->loopDeadlock = 0;
    for (i = 0; i < c->mem.histCount; ++i) {
        Position hp = c->mem.histPos[i];
        int hc = c->mem.histCmd[i], seen = 0;
        if (in_bounds(c->n, hp.x, hp.y) && c->mem.stallTurns >= 3) {
            c->loopPenalty[hp.y][hp.x] += c->isCorridor[hp.y][hp.x] ? 380 : 210;
        }
        for (j = 0; j < uniqCnt; ++j)
            if (uniq[j].x == hp.x && uniq[j].y == hp.y) { seen = 1; break; }
        if (!seen && uniqCnt < P2_HIST_LEN) uniq[uniqCnt++] = hp;

        if (hp.x == c->mx && hp.y == c->my &&
            c->mem.histDanger[i] == (unsigned char)curDanger &&
            c->mem.histPhase[i] == curPhase && hc >= 0 && hc < COMMAND_COUNT) {
            ++rep[hc];
        }
    }
    if (c->mem.histCount >= 6) {
        for (i = 0; i < COMMAND_COUNT; ++i)
            if (rep[i] >= 2) c->bannedCmdMask |= (1u << i);
        if (c->mem.histCount >= 8 && uniqCnt <= 3 && c->mem.stallTurns >= 4)
            c->loopDeadlock = 1;
    }

    /* (4) 상황별 4대 성향(Persona) 자동 전환 및 연속 가중치 혼합 */
    if (c->loopDeadlock || c->mem.stallTurns >= (c->owner == c->me ? 6 : 8) ||
        (c->frontierBlockers != 0 && c->mem.stallTurns >= 3)) {
        c->persona = PERSONA_BREAKER;
    }
    else if (c->owner == c->me) {
        if (c->safeEscapeDir >= 0 || c->mem.rushCommit) c->persona = PERSONA_RUSH;
        else c->persona = PERSONA_SURVIVAL;
    }
    else if (c->myHp < MAX_HP && c->hitProb[c->my][c->mx] >= 250 && c->myWinScore < 55) {
        c->persona = PERSONA_SURVIVAL;
    }
    else if (c->myWinScore >= 62) {
        c->persona = PERSONA_RUSH;
    }
    else {
        c->persona = PERSONA_HUNTER;
    }

    c->weights = P2_PROFILES[c->persona];
    c->weights.wWin *= (0.85 + 0.35 * (c->myWinScore / 100.0));
    if (c->owner >= 0 && c->owner != c->me)
        c->weights.wCombat *= (0.95 + 0.40 * (c->topEnemyWinScore / 100.0));
}

/* ======================================================================
   9. 능동 목표(Goal) 설정 — 출구·입구 매복 완전 제거!
   ====================================================================== */
static void setup_active_goals(P2Ctx* c)
{
    const Snapshot* s = &c->s;
    int i, d, x, y, anyGoal = 0;

    for (y = 0; y < MAP_MAX; ++y)
        for (x = 0; x < MAP_MAX; ++x) c->goal[y][x] = 0;

    /* [A] 내가 열쇠 소지자 -> 오직 출구로 능동 돌파 */
    if (c->owner == c->me) {
        c->goal[s->exit.y][s->exit.x] = 1;
        c->frontierBlockers = find_frontier_blockers(c, c->goal, 1);
        return;
    }

    /* [B] 열쇠가 바닥에 있음 (owner == -1) */
    if (c->owner < 0) {
        /* (B-1) 방금 전술 드롭으로 외길 길막 적(siegeTarget)을 제거하러 가는 중인지 확인 */
        if (c->mem.siegeTarget >= 0 && c->mem.siegeUntil >= s->turn &&
            is_enemy(s, c->mem.siegeTarget) && c->myCharge > 0) {
            int enemyCloseToDropped = 0;
            for (i = 0; i < PLAYER_COUNT; ++i) {
                if (is_enemy(s, i)) {
                    int kd = abs(s->players[i].pos.x - s->key.x) + abs(s->players[i].pos.y - s->key.y);
                    int md = abs(s->players[i].pos.x - c->mx) + abs(s->players[i].pos.y - c->my);
                    if (kd <= 1 || (kd == 2 && md >= kd)) { enemyCloseToDropped = 1; break; }
                }
            }
            if (!enemyCloseToDropped) {
                Position bp = s->players[c->mem.siegeTarget].pos;
                for (d = 0; d < 4; ++d) {
                    int nx = bp.x + P2_DX[d], ny = bp.y + P2_DY[d];
                    if (can_pass(s, nx, ny, 0)) { c->goal[ny][nx] = 1; anyGoal = 1; }
                }
                if (anyGoal) {
                    c->frontierBlockers = find_frontier_blockers(c, c->goal, 0);
                    return;
                }
            }
        }

        /* (B-2) 1대1 결판에서 적이 HP 1이고 내가 HP 2 & 충전 보유 시 적부터 마무리 */
        if (c->aliveEnemies == 1 && c->myHp >= MAX_HP && c->myCharge >= 1) {
            for (i = 0; i < PLAYER_COUNT; ++i) {
                if (is_enemy(s, i) && s->players[i].hp == 1) {
                    for (d = 0; d < 4; ++d) {
                        int nx = s->players[i].pos.x + P2_DX[d], ny = s->players[i].pos.y + P2_DY[d];
                        if (can_pass(s, nx, ny, 0)) { c->goal[ny][nx] = 1; anyGoal = 1; }
                    }
                }
            }
            if (anyGoal) {
                c->frontierBlockers = find_frontier_blockers(c, c->goal, 0);
                return;
            }
        }

        /* (B-3) 30턴 자동 복귀 임박 시 최초 열쇠 위치로 직행 */
        {
            int goRespawn = (c->keyMoved && s->key_respawn_remaining > 0 &&
                c->distKey[c->my][c->mx] >= s->key_respawn_remaining);
            Position tk = goRespawn ? s->key_start : s->key;

            /* 열쇠 바로 옆에서 반대편(거리 2) 적과 대치 중이고 충전이 있으면 대각 포위 칸(열쇠 인접 유지+타격 각) 우선 */
            if (!goRespawn && abs(c->mx - tk.x) + abs(c->my - tk.y) == 1 && c->myCharge > 0) {
                int oppRival = -1;
                for (i = 0; i < PLAYER_COUNT; ++i) {
                    if (!is_enemy(s, i)) continue;
                    if (abs(s->players[i].pos.x - tk.x) + abs(s->players[i].pos.y - tk.y) == 1 &&
                        cheb(c->mx, c->my, s->players[i].pos.x, s->players[i].pos.y) > 1) {
                        oppRival = i; break;
                    }
                }
                if (oppRival >= 0) {
                    for (d = 0; d < 4; ++d) {
                        int nx = tk.x + P2_DX[d], ny = tk.y + P2_DY[d];
                        if ((nx != c->mx || ny != c->my) && can_pass(s, nx, ny, 0) && c->occ[ny][nx] == -1 &&
                            cheb(nx, ny, s->players[oppRival].pos.x, s->players[oppRival].pos.y) == 1) {
                            c->goal[ny][nx] = 1; anyGoal = 1;
                        }
                    }
                }
            }

            /* 막다른 깊은 열쇠굴에 적이 이미 코앞(<=1)이고 내가 많이 늦었으면 굴 입구 밖에서 마주치도록 전진(출구 매복 금지) */
            if (!anyGoal && !goRespawn && c->minEnemyKeyDist <= 1 && c->distKey[c->my][c->mx] >= 5) {
                Position cur = tk;
                int step;
                for (step = 0; step < 6; ++step) {
                    int bestD = -1, bestEx = c->distExit[cur.y][cur.x];
                    for (d = 0; d < 4; ++d) {
                        int nx = cur.x + P2_DX[d], ny = cur.y + P2_DY[d];
                        if (can_pass(s, nx, ny, 1) && c->distExit[ny][nx] < bestEx) {
                            bestEx = c->distExit[ny][nx]; bestD = d;
                        }
                    }
                    if (bestD < 0) break;
                    cur.x += P2_DX[bestD]; cur.y += P2_DY[bestD];
                    /* 출구 근처 매복을 막기 위해 출구로부터 최소 4칸 이상 떨어진 진행선만 허용 */
                    if (step >= 2 && c->distExit[cur.y][cur.x] >= 4 &&
                        (cur.x != c->mx || cur.y != c->my) && can_pass(s, cur.x, cur.y, 0)) {
                        c->goal[cur.y][cur.x] = 1; anyGoal = 1;
                    }
                }
            }

            if (!anyGoal) {
                for (d = 0; d < 4; ++d) {
                    int nx = tk.x + P2_DX[d], ny = tk.y + P2_DY[d];
                    if (can_pass(s, nx, ny, 0)) { c->goal[ny][nx] = 1; anyGoal = 1; }
                }
            }
        }
        c->frontierBlockers = find_frontier_blockers(c, c->goal, 0);
        return;
    }

    /* [C] 적이 열쇠를 소지 중 (owner >= 0 && owner != me) -> 출구 매복 없이 능동 추격! */
    {
        Position cp = s->players[c->owner].pos;
        int cHp = s->players[c->owner].hp;
        int cExitD = c->distExit[cp.y][cp.x];

        /* (C-1) HP 2 소지자가 출구 1칸 앞이면 이번 턴 탈출 확정 -> 즉시 key_start 선발 이동 */
        if (cHp >= MAX_HP && cExitD <= 1) {
            for (d = 0; d < 4; ++d) {
                int nx = s->key_start.x + P2_DX[d], ny = s->key_start.y + P2_DY[d];
                if (can_pass(s, nx, ny, 0)) c->goal[ny][nx] = 1;
            }
            c->frontierBlockers = find_frontier_blockers(c, c->goal, 0);
            return;
        }

        /* (C-2) HP 1 소지자가 내 사거리 밖에서 다른 적의 공격을 받아 사망·드롭할 확률이 높으면 드롭 지점 선점 */
        if (cHp == 1 && cheb(c->mx, c->my, cp.x, cp.y) > 2 && c->hitProb[cp.y][cp.x] >= 350) {
            Position dropPos = (cExitD <= 1) ? s->key_start : cp;
            for (d = 0; d < 4; ++d) {
                int nx = dropPos.x + P2_DX[d], ny = dropPos.y + P2_DY[d];
                if (can_pass(s, nx, ny, 0)) { c->goal[ny][nx] = 1; anyGoal = 1; }
            }
            if (anyGoal) {
                c->frontierBlockers = find_frontier_blockers(c, c->goal, 0);
                return;
            }
        }

        /* (C-3) 소지자 예상 이동선 위 가장 빠른 교차 지점으로 능동 추격 (제자리 대기/매복 절대 없음) */
        {
            Position cur = cp;
            int step;
            for (step = 0; step <= 6; ++step) {
                int myEta = c->distMe[cur.y][cur.x];
                if (cur.x != s->exit.x || cur.y != s->exit.y) {
                    if (step <= 1 || (myEta <= step + 1 && (cur.x != c->mx || cur.y != c->my))) {
                        for (d = 0; d < 4; ++d) {
                            int nx = cur.x + P2_DX[d], ny = cur.y + P2_DY[d];
                            if (can_pass(s, nx, ny, 0) && (nx != c->mx || ny != c->my)) {
                                c->goal[ny][nx] = 1; anyGoal = 1;
                            }
                        }
                    }
                }
                {
                    int bestD = -1, bestEx = c->distExit[cur.y][cur.x];
                    for (d = 0; d < 4; ++d) {
                        int nx = cur.x + P2_DX[d], ny = cur.y + P2_DY[d];
                        if (can_pass(s, nx, ny, 1) && c->distExit[ny][nx] < bestEx) {
                            bestEx = c->distExit[ny][nx]; bestD = d;
                        }
                    }
                    if (bestD < 0) break;
                    cur.x += P2_DX[bestD]; cur.y += P2_DY[bestD];
                }
            }
            if (!anyGoal) {
                for (d = 0; d < 4; ++d) {
                    int nx = cp.x + P2_DX[d], ny = cp.y + P2_DY[d];
                    if (can_pass(s, nx, ny, 0)) c->goal[ny][nx] = 1;
                }
            }
        }
        c->frontierBlockers = find_frontier_blockers(c, c->goal, 0);
    }
}

/* ======================================================================
   10. 합법 명령 판정, 외길 개척 드롭 조건 & 16명령 다중 가중치 통합 평가기
   ====================================================================== */
static int is_legal_cmd(const P2Ctx* c, Command cmd)
{
    int kind = (int)cmd / 4, d = (int)cmd % 4;
    int nx = c->mx + P2_DX[d], ny = c->my + P2_DY[d];
    if (kind == 1) return (c->owner != c->me && c->myCharge > 0);
    if (!in_bounds(c->n, nx, ny) || c->s.terrain[ny][nx] == '#') return 0;
    if (kind == 0) {
        if (c->s.terrain[ny][nx] == 'E' && c->owner != c->me) return 0;
        if (c->occ[ny][nx] != -1 && c->occ[ny][nx] != c->me) {
            /* HP 2 소지자가 출구 바로 앞이면 적이 비울 가능성을 고려해 후보에 포함 */
            if (!(c->owner == c->me && c->myHp >= MAX_HP && c->s.terrain[ny][nx] == 'E'))
                return 0;
        }
        return 1;
    }
    if (kind == 2) return (c->owner == -1 && nx == c->s.key.x && ny == c->s.key.y);
    return (c->owner == c->me && c->s.terrain[ny][nx] == ' ' && c->occ[ny][nx] == -1);
}

static int allow_tactical_drop(const P2Ctx* c, int dir)
{
    const Snapshot* s = &c->s;
    int nx = c->mx + P2_DX[dir], ny = c->my + P2_DY[dir], i;
    if (c->owner != c->me || c->safeEscapeDir >= 0 || c->myHp < MAX_HP || c->myCharge < 1)
        return 0;

    for (i = 0; i < PLAYER_COUNT; ++i) {
        int ed, md;
        if (!is_enemy(s, i)) continue;
        ed = abs(nx - s->players[i].pos.x) + abs(ny - s->players[i].pos.y);
        md = abs(c->mx - s->players[i].pos.x) + abs(c->my - s->players[i].pos.y);
        /* 적 바로 옆(ed<=1) 드롭 금지; ed==2이면 내 몸이 적과 드롭 열쇠 사이를 막고 있을 때(md==1)만 허용 */
        if (ed <= 1 || (ed == 2 && md != 1)) return 0;
    }

    /* (1) 모든 우회로가 점유 적에 의해 물리적으로 막힌 외길 교착 상태 */
    if (c->frontierBlockers != 0 && c->mem.stallTurns >= 2) return 1;

    /* (2) 1대1 결판에서 HP 1 적이 출구 길목을 막고 있는 경우 */
    if (c->aliveEnemies == 1) {
        for (i = 0; i < PLAYER_COUNT; ++i)
            if (is_enemy(s, i) && s->players[i].hp == 1 &&
                c->distExit[s->players[i].pos.y][s->players[i].pos.x] <= 3) return 1;
    }
    return 0;
}

/* 부채꼴 공격의 확률 가중 기대 타격 가치 계산 (정지 캠퍼에 대한 사거리 밖 헛스윙 방지 포함) */
static double evaluate_fan_attack(const P2Ctx* c, int dir, int* outAnyTarget)
{
    const Snapshot* s = &c->s;
    int i, m;
    double score = 0.0;
    *outAnyTarget = 0;

    for (i = 0; i < PLAYER_COUNT; ++i) {
        const P2EnemyModel* em = &c->emod[i];
        int hitNow = 0, covPermille = 0, exitBlock = 0;
        if (!is_enemy(s, i) || cheb(c->mx, c->my, s->players[i].pos.x, s->players[i].pos.y) > 2)
            continue;

        hitNow = in_fan(c->mx, c->my, dir, s->players[i].pos.x, s->players[i].pos.y);
        /* 이미 멈춰 있는 적(stationary>=1)에게 사거리 밖(거리 2)에서 들어오길 기다리는 헛스윙 차단 */
        if (!hitNow && c->mem.stationary[i] >= 1) continue;

        for (m = 0; m < em->count; ++m) {
            if (in_fan(c->mx, c->my, dir, em->pos[m].x, em->pos[m].y)) {
                covPermille += em->moveProb[m];
                if (i == c->owner && em->pos[m].x == s->exit.x && em->pos[m].y == s->exit.y)
                    exitBlock = 1;
            }
        }
        if (covPermille <= 0) continue;

        /* 현재 부채꼴 안에 있거나(>=18%), 이동 중인 적의 진입 확률이 높을 때(>=38%)만 유효 타격 인정 */
        if (hitNow ? (covPermille >= 180) : (covPermille >= 380))
            *outAnyTarget = 1;
        else
            continue;

        score += (double)c->killValue[i] * ((double)covPermille / 100.0);
        if (exitBlock) score += 1350.0;
    }
    return score;
}

static Command evaluate_all_commands(P2Ctx* c, int astarDir)
{
    const Snapshot* s = &c->s;
    int a, i, contestedKey = 0, directKeyRivalInFan = 0, siegeActive = 0, found = 0;
    int respawnSoon = (c->keyMoved && s->key_respawn_remaining > 0 && s->key_respawn_remaining <= 2);
    double bestTotal = -1e18;
    Command bestCmd = COMMAND_UP;

    if (c->owner == -1) {
        if (c->mem.siegeTarget >= 0 && c->mem.siegeUntil >= s->turn &&
            is_enemy(s, c->mem.siegeTarget) && c->myCharge > 0) {
            int safeKey = 1;
            for (i = 0; i < PLAYER_COUNT; ++i) {
                if (is_enemy(s, i)) {
                    int kd = abs(s->players[i].pos.x - s->key.x) + abs(s->players[i].pos.y - s->key.y);
                    int md = abs(s->players[i].pos.x - c->mx) + abs(s->players[i].pos.y - c->my);
                    if (kd <= 1 || (kd == 2 && md >= kd)) safeKey = 0;
                }
            }
            siegeActive = safeKey;
        }
        for (i = 0; i < PLAYER_COUNT; ++i) {
            if (is_enemy(s, i) &&
                abs(s->players[i].pos.x - s->key.x) + abs(s->players[i].pos.y - s->key.y) == 1) {
                ++contestedKey;
                if (cheb(c->mx, c->my, s->players[i].pos.x, s->players[i].pos.y) == 1)
                    directKeyRivalInFan = 1;
            }
        }
    }

    for (a = 0; a < COMMAND_COUNT; ++a) {
        Command cmd = (Command)a;
        int kind = a / 4, d = a % 4;
        int nx = c->mx + (kind == 0 ? P2_DX[d] : 0);
        int ny = c->my + (kind == 0 ? P2_DY[d] : 0);
        P2SimOutcome sim;
        double sSafety = 0.0, sWin = 0.0, sCombat = 0.0, sCharge = 0.0, total;

        if (!is_legal_cmd(c, cmd)) continue;
        if (kind == 3 && !allow_tactical_drop(c, d)) continue;

        simulate_1ply_prob(c, cmd, &sim);
        if (sim.guaranteedWin) return cmd; /* 모든 적 응수에 대해 생존 탈출 확정 시 즉시 실행 */

        /* [1] 안전(Safety) 레이어 점수: 연속 확률 기반 평가로 패닉 경직 해소 */
        if (sim.selfCancelled) sSafety -= 3800.0;
        sSafety -= (double)sim.deathPermille * 5.6;
        sSafety -= (double)sim.cancelPermille * 2.4;
        sSafety -= (double)sim.dmgPermille * (c->owner == c->me ? 0.65 : 0.42);
        sSafety -= (double)c->hitProb[ny][nx] * (c->owner == c->me ? 0.55 : 0.30);
        if (kind == 0) {
            int ex = count_exits(s, nx, ny);
            sSafety += (ex <= 1 && !(c->owner == c->me && s->terrain[ny][nx] == 'E')) ? -110.0 : (double)ex * 22.0;
        }

        /* [2] 승리 가능성(Win-Chance) 레이어 점수 */
        sWin -= (double)sim.enemyWinPermille * 4.8;
        if (kind == 0) {
            int curD = (c->owner == c->me) ? c->distExit[c->my][c->mx] : c->distPure[c->my][c->mx];
            int nxtD = (c->owner == c->me) ? c->distExit[ny][nx] : c->distPure[ny][nx];

            if (c->owner == c->me && nx == s->exit.x && ny == s->exit.y) {
                /* 출구 진입: 생존 확률이 높으면 최우선 골인, 사망 확률이 높으면 1턴 회피 유도 */
                sWin += (sim.deathPermille <= 200) ? 4500.0 : 1100.0;
            }
            if (c->owner == c->me && d == c->safeEscapeDir) sWin += 980.0;
            else if (c->owner == c->me && c->safeEscapeDir < 0 && d == c->committedRushDir) sWin += 520.0;

            if (d == astarDir) sWin += 440.0;
            if (curD < P2_INF && nxtD < P2_INF) sWin += (double)(curD - nxtD) * 250.0;
            if (c->owner == c->me) sWin -= (double)c->corridorIntercept[ny][nx] * 0.85;
            sWin -= (double)c->loopPenalty[ny][nx] * 0.80;
        }
        else if (kind == 2) { /* 열쇠 집기 */
            if (siegeActive) {
                /* 방금 외길 개척용으로 내려놓은 열쇠는 길막 적 제거 전까지 즉시 재습득 억제 */
                sWin -= 1800.0;
            }
            else {
                int dEx = c->distExit[c->my][c->mx];
                sWin += 1550.0 + c->myWinScore * 9.0 + (dEx < 20 ? (20 - dEx) * 30.0 : 0.0);
                if (respawnSoon) sWin += 700.0;
                if (contestedKey > 0) {
                    if (c->myCharge > 0 && directKeyRivalInFan)
                        sWin -= (c->myHp < MAX_HP ? 1750.0 : 850.0); /* 인접 경쟁자 선제 타격 유도 */
                    else if (c->myHp < MAX_HP)
                        sWin -= 1200.0;
                }
            }
        }
        else if (kind == 3) { /* 외길 완전 봉쇄 타파용 전술 드롭 */
            sWin += 680.0;
        }

        if (c->bannedCmdMask & (1u << a))
            sWin -= (c->persona == PERSONA_BREAKER ? 780.0 : 350.0);

        /* [3] 교전(Combat) 레이어 점수: 적 없는 허공 대기/매복 스윙 원천 배제 */
        if (kind == 1) {
            int anyTarget = 0;
            sCombat += evaluate_fan_attack(c, d, &anyTarget);
            if (!anyTarget) continue;
        }
        found = 1;

        /* [4] 공격 충전(Charge) 레이어 점수 */
        if (kind != 1 && c->myCharge < MAX_ATTACK_CHARGE) {
            sCharge += (c->myCharge == 0) ? 280.0 : (c->myCharge == 1 ? 125.0 : 35.0);
        }
        else if (kind == 1) {
            sCharge -= (c->myCharge == 1) ? 230.0 : (c->myCharge == 2 ? 55.0 : 15.0);
        }

        total = c->weights.wSafety * sSafety
            + c->weights.wWin * sWin
            + c->weights.wCombat * sCombat
            + c->weights.wCharge * sCharge;

        /* 스폰·번호 무관 결정론적 회전 타이브레이커 */
        if (d == ((s->turn + c->me) & 3)) total += 0.5;

        if (total > bestTotal) {
            bestTotal = total;
            bestCmd = cmd;
        }
    }

    if (found) return bestCmd;

    /* 모든 인접 칸이 점유된 극단적 포위 상황: 합법 지형 방향으로 이동 시도(+1 충전 확보) */
    for (a = 0; a < 4; ++a) {
        int d = (a + s->turn + c->me) % 4;
        if (can_pass(s, c->mx + P2_DX[d], c->my + P2_DY[d], c->owner == c->me))
            return (Command)(COMMAND_UP + d);
    }
    return COMMAND_UP;
}

/* ======================================================================
   11. 메인 의사결정 파이프라인
   ====================================================================== */
static Command player2_decide(P2Ctx* c, const char* state_path)
{
    Snapshot* s = &c->s;
    FILE* fp = NULL;
    int i, x, y, astarDir;

    if (!state_path) return COMMAND_UP;
    if (fopen_s(&fp, state_path, "r") != 0 || !fp) return COMMAND_UP;
    i = snapshot_read(fp, s);
    fclose(fp);
    if (!i || s->size < 3 || s->size > MAP_MAX || s->self < 0 || s->self >= PLAYER_COUNT)
        return COMMAND_UP;

    c->n = s->size; c->me = s->self;
    c->mx = s->players[c->me].pos.x; c->my = s->players[c->me].pos.y;
    if (!in_bounds(c->n, c->mx, c->my)) return COMMAND_UP;
    c->myHp = s->players[c->me].hp;
    c->myCharge = s->players[c->me].attack_charge;
    c->owner = s->key_owner;
    c->keyMoved = (s->key.x != s->key_start.x || s->key.y != s->key_start.y);

    /* 1) 생존 플레이어 점유 맵 초기화 */
    c->aliveEnemies = 0;
    c->minEnemyKeyDist = P2_INF;
    for (y = 0; y < MAP_MAX; ++y)
        for (x = 0; x < MAP_MAX; ++x) {
            c->occ[y][x] = -1;
            c->loopPenalty[y][x] = 0;
        }

    for (i = 0; i < PLAYER_COUNT; ++i) {
        if (s->players[i].rank != 0 || s->players[i].hp <= 0) continue;
        if (in_bounds(c->n, s->players[i].pos.x, s->players[i].pos.y))
            c->occ[s->players[i].pos.y][s->players[i].pos.x] = i;
        if (is_enemy(s, i)) ++c->aliveEnemies;
    }

    /* 2) 지형 기반 다각도 BFS 거리표 구축 */
    run_bfs_pt(c, s->exit.x, s->exit.y, 1, c->distExit);
    run_bfs_pt(c, c->mx, c->my, 0, c->distMe);
    run_bfs_pt(c, c->mx, c->my, 1, c->distMeExitAllow);
    run_bfs_adj(c, (c->owner < 0) ? s->key : s->key_start, 0, c->distKey);
    run_bfs_adj(c, s->key_start, 0, c->distKeyStart);
    if (c->owner >= 0 && s->players[c->owner].hp > 0)
        run_bfs_pt(c, s->players[c->owner].pos.x, s->players[c->owner].pos.y, 0, c->distCarrier);
    else
        run_bfs_pt(c, s->key.x, s->key.y, 0, c->distCarrier);

    /* 3) 적 도달 턴표(부활 포함) + 메모리/10턴 버퍼 로드 */
    compute_reach_and_corridors(c);
    load_memory(c, state_path);

    for (i = 0; i < PLAYER_COUNT; ++i) {
        int dk = P2_INF;
        if (i == c->me || s->players[i].rank != 0) continue;
        if (s->players[i].hp > 0) dk = c->distKey[s->players[i].pos.y][s->players[i].pos.x];
        else if (in_bounds(c->n, s->players[i].spawn.x, s->players[i].spawn.y)) {
            int spD = c->distKey[s->players[i].spawn.y][s->players[i].spawn.x];
            if (spD < P2_INF) dk = (s->players[i].rest > 50ULL ? 50 : (int)s->players[i].rest) + 1 + spD;
        }
        if (dk < c->minEnemyKeyDist) c->minEnemyKeyDist = dk;
    }

    /* 4) 범용 적 행동 확률 분포 & 포화 피격 확률 지도 구축 */
    build_enemy_models_and_risk(c);

    /* 5) 무매복 능동 목표 설정 -> 다중 레이어 분석 & 성향 선택 -> 역방향 A* -> 16명령 평가 */
    setup_active_goals(c);
    analyze_metrics_and_persona(c);

    run_bfs(c, c->goal, (c->owner == c->me), c->distPure);
    c->goal[c->my][c->mx] = 0; /* 제자리 정체 원천 차단 */
    astarDir = run_astar(c, (c->owner == c->me));

    return evaluate_all_commands(c, astarDir);
}

/* ===================== 공식 진입점 ===================== */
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

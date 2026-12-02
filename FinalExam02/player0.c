/* 제출본 player0.c — 팀 "3인분" (교수님 FinalExam02: 공격 충전 규칙)
 *
 * ── 전체 흐름: 매 턴 새 프로세스로 player0_choose_command 가 한 번 불린다 ─────────
 *   1. 상태 읽기    상태 파일 → Snapshot, 모두의 공격 충전 기록                  [9. 진입점]
 *   2. 고착 감지    메모 파일로 '진척 없는 턴 수'를 세어 고착 단계를 정한다        [8. 고착 해결]
 *   3. 페르소나     평소 / 청소(적 먼저) / 1대1 결판 / 고착 깨기 / 직행 중 고른다  [8, 9]
 *   4. 위험 지도    이번 턴 맞을 수 있는 칸, k턴 뒤 맞을 수 있는 칸                [5. 위험]
 *   5. 맵 분석      열쇠·나·출구 기준 BFS 거리표 → 이번 턴 목표 칸(경비·요격)     [4, 9]
 *   6. A* 경로      지금 칸과 이웃 4칸에서 목표까지 위험 가중 비용                [4. 맵·경로]
 *                   (열쇠를 들었으면 먼저 생존 보장 경로를 찾고, 있으면 그대로 간다)
 *   7. 미니맥스     가까운 적 2명 + 열쇠 소유자의 최악 응수를 깊이 4까지 반드시,
 *                   남는 시간에 반복 심화로 8까지 본다                            [6. 평가, 7. 탐색]
 *   8. 명령 선택    점수표 1등. 단 미니맥스 최선보다 MM_SLACK 넘게 나쁜 수는 거른다
 *
 * ── 교수님 피드백 용어 ↔ 코드 이름 (발표 자료와 같은 말) ──────────────────────────
 *   위험 가중치       RISK_PENALTY_*, CROWD_PENALTY_*, ASTAR_DANGER_*   (맞을 수 있는 칸 감점)
 *   안전 가중치       SAFE_PATH_*  (최악 가정에서도 살아서 출구에 들어가는 경로)
 *   열쇠 거리 가중치  MOVE_STEP_SCORE, GOAL_DIST_WEIGHT, EXIT_DIST_WEIGHT
 *   N턴 안 승리       EVAL_WIN: 탐색 지평(4~8턴) 안의 탈출은 무엇보다 크게, 빠를수록 크게
 *   페르소나 전환     decide_clean_persona, lone_duel, 고착 단계(STALL_BREAK/STALL_DIRECT)
 *
 * ── 제출 규약 ──────────────────────────────────────────────────────────────────────
 *   한 파일, player0_choose_command / player0_name, UTF-8 BOM, 보안 CRT(fopen_s 등).
 *   static 값은 턴 사이에 남지 않는다. 턴 사이 기억은 '상태 파일 경로 + .p0_3inbun_stall.txt'
 *   메모 파일(한 줄, 300바이트 안팎)뿐이고, 못 열거나 못 쓰면 고착 해결사만 꺼진 것과 같다.
 *   판정(이동 충돌, 공격 부채꼴, 피해, 사망, 열쇠 떨어짐, 탈출)은 Rule.txt 대로 직접 구현했다.
 */
#include "player_api.h"
#include <windows.h>

/* =============================== 1. 상수 =============================== */

enum Direction { DIR_UP, DIR_DOWN, DIR_LEFT, DIR_RIGHT, DIR_COUNT };
/* 명령 번호 = 종류 * DIR_COUNT + 방향 (player_api.h 의 Command 순서) */
enum ActionKind { KIND_MOVE, KIND_ATTACK, KIND_PICK, KIND_DROP };
#define ACTION_COUNT 12 /* 이동·공격·줍기 × 4방향. 버리기는 1대1 결판에서만 직접 낸다 */

static const int DX[DIR_COUNT] = {0, 0, -1, 1};
static const int DY[DIR_COUNT] = {-1, 1, 0, 0};

#define UNREACHABLE 1000000                  /* 거리표의 '못 감'. 미니맥스 점수 범위의 단위이기도 하다 */
#define SEARCH_MAX_SCORE (UNREACHABLE * 10)
#define SEARCH_MIN_SCORE (-UNREACHABLE * 10)
#define NO_SCORE (-1000000000)               /* 점수표에서 낼 수 없는 행동 */
#define REPLY_IDLE (-2)                      /* 적 응수 '제자리'. 우리에게 안 닿는 빈 공격으로 바꿔 넣는다 */

/* --- 시간 (교수님 공지: 한 턴 500ms) --- */
#define SEARCH_TIME_MS 330   /* 반복 심화 상한. 380→330: 500ms 기준 여유(큰 지도 최악 357ms), 4지도×60판 짝 비교 차이 없음 */
#ifndef MAX_SEARCH_DEPTH
#define MAX_SEARCH_DEPTH 8   /* 반복 심화 최대 깊이(턴). 시뮬 빠른 모드는 /DMAX_SEARCH_DEPTH=4(시간 무관, 결정적) */
#endif
#define DEPTH_TIME_GROWTH 3  /* 다음 깊이는 직전 깊이 시간의 3배가 남았을 때만 연다(끝내지 못할 깊이를 시작하지 않게) */
#define TIME_CHECK_MASK 255  /* 노드 256개마다 시계를 본다(시계 읽기 비용을 줄이려고) */

/* --- 공격 충전(Rule.txt '공격 충전 규칙'): 시작·부활 3, 최대 3. 이동·줍기·버리기는 성공/취소와 무관하게 +1.
       허용된 공격은 빗나가도 1 소모. 0에서 공격 = 취소 + HP-1. 열쇠 소유자 공격 = 취소 + HP-1, 소모 없음 --- */
#define CHARGE_MAX MAX_ATTACK_CHARGE
#define ATTACK_COST 1
#define CHARGE_GAIN 1
/* 충전 가치표: 공격 1번의 손해 = 가치 차이. 90/150/180 은 SPSA 15반복(840판)에서 기울기가 0과 구분되지 않아 유지 */
static const int CHARGE_VALUE[CHARGE_MAX + 1] = {0, 90, 150, 180};

/* --- 위험 가중치 (점수표). 1 = 내 HP 1, 2 = 내 HP 2 --- */
#define RISK_PENALTY_HP1 706   /* 맞을 수 있는 칸으로 갈 때 감점. 17x17 재튜닝 SPSA 값 */
#define RISK_PENALTY_HP2 433   /* 같은 감점(HP 2). SPSA 487→433, 1000부터는 너무 소극적이라 진다 */
#define RISK_PENALTY_STEP 50   /* 그 칸을 칠 수 있는 적이 1명 늘 때마다 추가 감점 */
#define CARRY_RISK_FACTOR 2    /* 열쇠를 든 동안은 맞으면 열쇠까지 잃으므로 감점 2배 */
#define CROWD_PENALTY_HP1 244  /* 이동할 칸 옆(맨해튼 1)에 다른 사람이 있으면 같은 칸 충돌 위험 감점. SPSA 값 */
#define CROWD_PENALTY_HP2 173  /* 같은 감점(HP 2). SPSA 값, 300으로 바꿔도 잡음 안 */

/* --- A* 칸 비용 = 1 + 위험. k턴째 들어가는 칸의 위험을 k가 클수록 줄여 센다(먼 미래일수록 적이 다른 데로 간다) --- */
#define ASTAR_DANGER_NOW 2     /* 1턴째: 지금 그 칸을 칠 수 있는 적 1명당. 8은 짝 비교에서 더 나빴다 */
#define ASTAR_DANGER_AHEAD 2   /* k턴째(2~4): k-1턴 안에 그 칸을 칠 수 있는 적 1명당 2*2/k (2턴째 2, 4턴째 1) */
#define ASTAR_LOOKAHEAD 4      /* 위험을 내다보는 턴 수. 5턴째부터는 세지 않는다 */

/* --- 안전 가중치: 생존 보장 경로(열쇠를 든 채) --- */
#define SAFE_PATH_HORIZON 3    /* 적이 3턴 안에 칠 수 있는 칸만 위험으로 센다(더 먼 위협까지 세면 길이 거의 안 나온다) */
#define SAFE_PATH_MAX_TURNS 40 /* 이 턴 수 안에 출구에 못 들어가면 포기 */

/* --- 열쇠 거리 가중치 --- */
#define MOVE_STEP_SCORE 40     /* 점수표: 목표에 A* 비용 1만큼 가까워질 때 이동 점수 */
#define LATE_TURNS_PER_MARGIN 77 /* 이 턴 수마다 열쇠 경쟁 여유를 1칸 늘린다(무승부 줄이기). SPSA 58→77 */

/* --- 열쇠 줍기·공격 점수표 --- */
#define PICK_SCORE 2000        /* 경쟁 없는 열쇠 줍기: 다른 무엇보다 먼저 */
#define PICK_CONTESTED_SCORE 823 /* 열쇠 옆에 상대가 있을 때 줍기. 0이면 교수님 --self-test(경쟁 줍기)를 통과 못 함. SPSA 648→823 */
#define HIT_VALUE_HP2 80       /* HP 2인 적을 칠 때 기본 가치 */
#define HIT_VALUE_HP1 250      /* HP 1인 적: 쓰러뜨리면 부활까지 경쟁에서 빠진다 */
#define KEY_OWNER_HIT_MULT 4   /* 열쇠 소유자를 치는 가치 배율(8도 잡음 안) */
#define ATTACK_CONSIDER_RANGE 3 /* 가로·세로 3칸 넘게 떨어진 적은 이번 공격 가치 계산에서 뺀다 */
#define OWNER_EXIT_WEIGHT 3    /* 열쇠 소유자는 출구 칸으로 갈 확률이 높다고 보고 그 위치에 가중치 3 */
#define CHASE_HP1_BONUS 2      /* 쫓을 적 고를 때 HP 1인 적은 2칸 가까운 것으로 친다 */

/* --- 페르소나 전환: 청소(교착을 끝내려고 적을 먼저 친다). 원본 풀 250판 사망 1.54→1.42 --- */
#define CLEAN_START_TURN 240   /* 이 턴부터 열쇠가 바닥에 있으면 청소. SPSA 값 */
#define HUNT_START_TURN 458    /* 남이 열쇠를 든 채 이 턴이 넘으면 소유자를 직접 쫓는다. SPSA 523→458 */
#define CLEAN_MAX_ENEMIES 3    /* 살아 있는 적이 3명 이하가 되면 청소를 멈추고 평소처럼 줍는다 */
#define CLEAN_KEY_SAFE_DIST 3  /* 청소 중 열쇠 주변 3칸 안에 적이 있으면 줍지 않는다 */
#define CLEAN_MOVE_MULT 9      /* 청소 중 적에게 다가가는 이동 점수 배수 */
#define DUEL_EXIT_RANGE 4      /* 1대1 결판: 남은 적이 출구에서 4칸 안이면 출구 접근 칸이 막혔는지 본다 */

/* --- 미니맥스 --- */
#define MM_MIN_DEPTH 4         /* 항상 끝내는 깊이. 깊이 비교에서 4가 최선(원본 풀 1위 30.6%, 300판) */
#define MM_REPLY_ENEMIES 2     /* 응수를 따지는 가까운 적 수(열쇠 소유자는 따로 항상 포함) */
#define MM_REPLY_RANGE 4       /* 체비셰프 거리 4 이상인 적은 응수를 따지지 않는다(노드 수 제한) */
#define MM_ATTACK_NEARBY 2     /* 이 거리 안에 적이 없으면 공격 후보는 '제자리'용 하나만 */
#define MM_SLACK 574           /* 최선 미니맥스 값보다 이만큼까지 나쁜 수는 허용, 그중 점수표로 고름. SPSA 400→574 */
#define MM_NODE_CAP 300000     /* 깊이 4의 노드 상한: 넘으면 그 자리에서 평가해 시간이 일정하다 */

/* --- 평가 함수(우리 기준, 루트와 비교한 변화만) --- */
#define EVAL_WIN 1000000       /* N턴 안 승리: 탐색 안에서 우리가 탈출 */
#define EVAL_WIN_PER_TURN_LEFT 1000 /* 남은 깊이 1당 가산 = 빨리 나갈수록 좋다 */
#define EVAL_OTHER_ESCAPED 200000 /* 남이 탈출 */
#define EVAL_DEATH 6000        /* 우리가 죽음 */
#define EVAL_HP_LOSS 900       /* HP 1 잃음 */
#define EVAL_CARRY_BONUS 3000  /* 열쇠를 들고 있음 */
#define EXIT_DIST_WEIGHT 50    /* 열쇠를 들었을 때 출구까지 한 칸당 */
#define GOAL_DIST_WEIGHT 40    /* 열쇠 없을 때 이번 턴 목표(대개 열쇠)까지 한 칸당 */
#define EVAL_FAR_DIST 60       /* 목표에 못 가는 칸은 거리 60으로 친다 */
#define EVAL_HIT_OWNER 1500    /* 열쇠 소유자 HP 1당 */
#define EVAL_OWNER_DROPPED 2500 /* 소유자가 열쇠를 떨어뜨림(탈출 말고) */
#define EVAL_HIT_OTHER 120     /* 다른 적 HP 1당 */
#define EVAL_ADJ_HP1 500       /* 끝 자리에서 적과 붙어 있음(다음 턴 맞을 수 있음), 내 HP 1 */
#define EVAL_ADJ_HP2 200       /* 같은 상황, 내 HP 2 */

/* --- 고착 해결사(메모 파일). 진척 = 누가 탈출함 또는 열쇠가 다른 사람 손으로 넘어감 --- */
#define STALL_BREAK_COUNT 120  /* 진척 없는 턴(장면 반복이면 +1) 수가 이 이상 = 깨기 */
#define STALL_DIRECT_COUNT 320 /* 이 이상 = 직행(목표까지 최단 이동만) */
#define STALL_COUNT_CAP 1000000
#define STALL_BREAK_SLACK 1600 /* 깨기 중 HP 2면: HP 1 손해(900 + 인접 500)는 허용, 사망(-6000)은 계속 거른다 */
#define STALL_REVISIT_PENALTY 60 /* 깨기 중 최근에 섰던 칸으로 가면 칸당 감점(다른 진입로로) */
#define STALL_SCENE_HISTORY 16 /* 장면 반복을 보는 최근 턴 수 */
#define STALL_POS_HISTORY 12   /* '최근에 섰던 칸'으로 보는 턴 수 */
#define STALL_DIRECT_DIST_MULT 16 /* 직행: 거리 1 차이가 재방문 횟수(최대 12)보다 항상 크게 */
/* 순위 손실 줄이기 스위치(HARMLESS 만 기본 1, 나머지 기본 0) */
#ifndef DRAW_RUSH
#define DRAW_RUSH 0            /* 1000턴 무승부 직전 총력: 무승부는 모두 3.5위라 잃을 것이 적다 */
#endif
#define DRAW_TURN 1000         /* 이 턴까지 아무도 못 나가면 무승부(코어 game_check_no_escape) */
#define DRAW_RUSH_MARGIN 40    /* 직행 시작 = DRAW_TURN - (2*목표 거리 + 이 값) */
#ifndef KEYROOM_BREAK
#define KEYROOM_BREAK 0        /* 열쇠 방 교착 돌파: 막는 적이 못 칠 때 열쇠를 반대쪽에 버리고 치고 다시 줍기 */
#endif
#ifndef CLOCK_ESC
#define CLOCK_ESC 0            /* 시계 기반 위험 허용: 아무도 못 나간 채 턴이 지나면 단계적으로 과감하게(열쇠가 손을 바꿔 고착 계수가 리셋돼도 켜진다) */
#endif
#define CLOCK_RISK_TURN 300    /* 이 턴부터 HP 2면 미니맥스 여유 = 고착 깨기 값, 위험 감점 절반 */
#define CLOCK_BREAK_TURN 700   /* 이 턴부터 고착 깨기 단계 */
#define CLOCK_DIRECT_TURN 850  /* 이 턴부터 직행 */
#ifndef SAFE_HUNT
#define SAFE_HUNT 0            /* 안전한 처치: 출구 입구가 좁은 지도에서 맞받아치지 못하는 적만 확실히 친다 */
#endif
#define SH_MAX_ENTRIES 2       /* 출구 바닥 이웃이 이 수 이하인 지도에서만 켠다(D02 = 2, D00·D01b = 4) */
#define SH_KEY_LEAD 3          /* 바닥 열쇠 경쟁에서 이만큼 앞서면 사냥 대신 열쇠 */
#ifndef CARRIER_APPROACH
#define CARRIER_APPROACH 0     /* 막힌 소유자 다가가기: 몸으로 막힌 출구 길을 여는 한 사람 B 에게 체비쇼프 2까지 다가가 기다린다 */
#endif
#ifndef HARMLESS
#define HARMLESS 1             /* (제출본 켬) 공격 기회가 많았는데 한 번도 안 친 적은 위험 판단에서 뺀다(충전이 한 번 줄면 해제) */
#endif
/* 장면 루프(02_sim/scene_tests) 스위치. 제출본(12/1) = A·B·D·F·H 켬, C·E·G 끔(실제 상대 30짝 비교: 고착 20.0→18.9%, 무탈출 무승부 12.2→7.8%,
   열쇠 든 채 죽음 139→96). SL_ALL=0 이면 이전 제출본(1bf5f07)과 같은 수 */
#ifndef SL_ALL
#define SL_ALL 1
#endif
#ifndef SL_AMBUSH
#define SL_AMBUSH SL_ALL       /* A 외길 매복: 남이 든 열쇠가 지나야 하는 출구 옆 1칸 길목을 먼저 차지한다 */
#endif
#ifndef SL_GUARD_CLEAR
#define SL_GUARD_CLEAR SL_ALL  /* B 출구 지킴이 치우기: 출구를 칠 수 있는 칸에 오래 선 적은 충전이 우리보다 낮을 때만 쫓아 친다 */
#endif
#ifndef SL_LATE_CLEAR
#define SL_LATE_CLEAR SL_ALL   /* H: 700턴 넘도록 아무도 못 나갔으면 지킴이 충전이 우리와 같아도 붙는다(SL_GUARD_CLEAR 필요) */
#endif
#define LATE_CLEAR_TURN 700
#define GUARD_LONG_TURNS 20   /* 이 턴 수 이상 출구 옆(체비쇼프 1)에 연속으로 서 있으면 지킴이 */
#define GD_TAG " GD"           /* 지킴이 기록: 메모 줄 꼬리 ' GD turn s0..s5'(연속으로 선 턴 수) */
#ifndef SL_KEY_HOLD
#define SL_KEY_HOLD 0          /* (제출본 끔: 고착 늘림) C 열쇠 줍기 보류: 막다른 열쇠 칸에서 나가는 길에 무장 적이 2명 이상이면 줍지 않고 길 밖에서 기다린다 */
#endif
#ifndef SL_EXIT_WAIT
#define SL_EXIT_WAIT SL_ALL    /* D HP1 출구 진입: 출구 칸을 칠 수 있는 무장 적이 있으면 들어가지 않는다(충전 0이 되거나 비킬 때까지) */
#endif
#ifndef SL_SAT2
#define SL_SAT2 0              /* E 미니맥스 포화: 모든 수가 사망이면 '도착 칸을 칠 수 있거나 부딪힐 수 있는 적 수'가 적은 수, 같으면 점수표.
                                  SL_ALL 로 켜지 않음: 실제 상대 9짝에서 열쇠 든 채 죽음 11(끔)→23(켬), E만 끄면 12(results_sceneloop.md 아이템 72) */
#endif
#ifndef SL_NO_DIRECT_HP1
#define SL_NO_DIRECT_HP1 SL_ALL /* F 고착 직행: HP 1이면 직행(위험 무시) 대신 깨기 단계에 머문다 */
#endif
#ifndef SL_CARRY_ROUTE
#define SL_CARRY_ROUTE 0       /* (제출본 끔: 고착 늘림) G 운반 경로: 열쇠를 든 동안 출구에 바로 붙은 긴 1칸 외길(양쪽 벽)은 피한다(두 길목에서 모두 맞는 끝 칸) */
#endif
#ifndef SL_LOG
#define SL_LOG 0               /* 측정용: 턴마다 <상태 파일>.sl 에 "T 턴 ms 시간 f 발동비트"(A=1 B=2 C=4 D=8 E=16 F=32 G=64 H=128). 기본 끔 */
#endif
#if SL_LOG
static unsigned g_slf;
#define SLF(b) (g_slf |= (b))
#else
#define SLF(b) ((void)0)
#endif
#define CARRY_CORRIDOR_MIN 3   /* 이 길이 이상인 외길만 */
#define CARRY_CORRIDOR_COST 1  /* A* 칸 비용 가산(12칸 외길 = +12, owner_1130b 에서 다른 길과 차이 최대 10) */
#define HOLD_PATH_STEPS 6  /* 열쇠에서 출구 쪽으로 이 칸 수까지를 '나가는 길'로 본다 */
#define HOLD_MIN_ENEMIES 2
#define AMBUSH_MIN_CHARGE 2    /* HP 2 소유자를 두 번 칠 충전 */
#define AMBUSH_GUARD_RANGE 2   /* 길목 체비쇼프 2 안에 무장한 다른 적이 있으면 안 한다 */
#define CA_BLOCKED_TURNS 15   /* 사람을 벽으로 본 출구 길이 이만큼 연속 없을 때 */
#define CA_MIN_DIST 3          /* B 와 체비쇼프 거리가 이 이상일 때 시작 */
#define CA_STAND_DIST 2        /* B 와 이 체비쇼프 거리 칸에 선다(무장해도 못 친다) */
#define CA_MAX_TURNS 20        /* 다가가기·기다리기 최대 턴 */
#define HL_MIN_CHANCES 8       /* 무해 판정에 필요한 공격 기회 수 */
#define AB_TAG " AB"           /* 다가가기·무해 판정 기록: 메모 줄 꼬리(둘 중 하나라도 켰을 때만). 메모 파일은 하나만 쓴다 */
#define AB_FIELDS (3 + 3 * PLAYER_COUNT)
#define KB_STALL_COUNT 60      /* 이 고착 계수 이상에서만 */
#define KB_GUARD_RANGE 2       /* 버릴 칸에서 이 거리 안 다른 무장 적이 있으면 안 버린다 */
#define KB_SUFFIX ".p0_3inbun_kb.txt" /* 버린 턴 기록(돌파 켰을 때만 쓴다) */
#define MEMO_SUFFIX ".p0_3inbun_stall.txt" /* 우리 전용 이름(판마다 새 run 폴더) */
#define MEMO_TAG "GS1 "
#define MEMO_HEADER_FIELDS 6
#define MEMO_FIELDS (MEMO_HEADER_FIELDS + STALL_SCENE_HISTORY + STALL_POS_HISTORY)
#define POS_PACK 64            /* 칸을 x*64+y 한 수로 적는다(MAP_MAX 32 < 64) */
#define SCENE_ABSENT 4095      /* 장면 해시에서 '판에 없는 사람' */
#define SCENE_OWNER_STRIDE 4096
#define FNV_OFFSET 2166136261u
#define FNV_PRIME 16777619u

enum StallLevel { STALL_NONE, STALL_BREAK, STALL_DIRECT };

/* ============================== 2. 자료구조 ============================== */

/* 진입점이 채우는 이번 턴 전역 값(한 턴 = 한 프로세스) */
static int g_charge[PLAYER_COUNT]; /* 모두의 공격 충전(상태 파일 ATTACK_STATUS) */
static int g_stall_level;          /* enum StallLevel */
static int g_slack;                /* 미니맥스 허용 폭(평소 MM_SLACK) */
static int g_stall_count;          /* 진척 없는 턴 수(고착 계수) */
static int g_harmless[PLAYER_COUNT]; /* HARMLESS: 공격 안 하는 적(위험 판단에서 뺌) */
static int g_clock_risk;           /* CLOCK_ESC: 위험 감점 절반 */
static unsigned char g_recent_visits[MAP_MAX][MAP_MAX]; /* 최근 STALL_POS_HISTORY 턴에 그 칸에 선 횟수 */

/* 메모 파일 한 줄: GS1 turn last_owner ranked no_progress scene_next pos_next scene*16 pos*12 */
typedef struct {
    int turn, last_owner, ranked, no_progress, scene_next, pos_next;
    unsigned scenes[STALL_SCENE_HISTORY];
    int positions[STALL_POS_HISTORY];
} StallMemo;
static StallMemo g_memo;           /* 이번 턴 메모(판단 뒤 한 번에 저장) */
static char g_memo_path[1024];     /* 비었으면 저장하지 않는다 */

#if CARRIER_APPROACH || HARMLESS
/* 메모 꼬리: AB turn blocked_streak approach_turns, 적마다 (지난 충전, 기회, 공격) */
typedef struct { int turn, streak, approach, charge[PLAYER_COUNT], chances[PLAYER_COUNT], attacks[PLAYER_COUNT]; } AbMemo;
static AbMemo g_ab;
static int g_ab_loaded;            /* 꼬리를 읽었으면 1(없거나 깨졌으면 0 = 새로 시작) */
#endif
#if SL_GUARD_CLEAR
static int g_gd_turn = -1, g_gd[PLAYER_COUNT]; /* 지난 턴 기록(memo_load 가 채운다), 이번 턴 연속 턴 수 */
#endif

/* 미니맥스용 축약 상태. charge: 충전(나는 확실한 값, 적은 위협을 놓치지 않는 값 — 실제 코어는 둘이 같다) */
typedef struct {
    signed char x[PLAYER_COUNT], y[PLAYER_COUNT], hp[PLAYER_COUNT], alive[PLAYER_COUNT], charge[PLAYER_COUNT];
    signed char owner, key_x, key_y;
    signed char escaped;  /* 이번 수에서 탈출한 사람(-1 없음) */
    signed char lost_key; /* 우리가 든 열쇠를 떨어뜨렸나 */
} SimState;

typedef struct {
    const Snapshot *s;
    int me, nodes, cap, timed, stop;
    int dist_goal[MAP_MAX][MAP_MAX], dist_exit[MAP_MAX][MAP_MAX]; /* 루트 목표까지, 출구까지 BFS 거리(위험 없음) */
} SearchCtx;

/* 한 판정 안에서 각자의 의도와 결과 */
typedef struct {
    int from_x[PLAYER_COUNT], from_y[PLAYER_COUNT], to_x[PLAYER_COUNT], to_y[PLAYER_COUNT];
    int kind[PLAYER_COUNT], ok[PLAYER_COUNT], hit[PLAYER_COUNT];
} Intents;

/* 명령 선택 한 턴의 분석 결과 */
typedef struct {
    const Snapshot *s;
    int me, hp, carrier;
    Position pos;
    int danger[MAP_MAX][MAP_MAX];    /* 이번 턴 그 칸을 칠 수 있는 적 수 */
    int dist_key[MAP_MAX][MAP_MAX];  /* 열쇠 기준점(들었으면 출구, 바닥이면 열쇠, 남이 들었으면 소유자)에서 */
    int dist_me[MAP_MAX][MAP_MAX];
    int dist_exit[MAP_MAX][MAP_MAX];
    int cost[MAP_MAX][MAP_MAX];      /* 목표까지 A* 비용(나와 이웃 4칸만 채운다) */
    int alive_enemies;
    int clean;                       /* 청소 페르소나 */
    int chase_target;                /* 청소 중 쫓는 적(-1 없음) */
    int finish;                      /* 1대1 결판: 쓰러뜨리기 전에는 열쇠를 줍지 않는다 */
    int guard_clear;                 /* SL_GUARD_CLEAR: 청소 대상이 출구 지킴이 */
    int hold;                        /* SL_KEY_HOLD: 열쇠 줍기 보류 중 */
    int tx, ty;                      /* 이번 턴 목표 칸 */
} Turn;

/* --- 작은 공용 도우미 --- */
static inline int kind_of(int action) { return action / DIR_COUNT; }
static inline int dir_of(int action) { return action % DIR_COUNT; }
static inline int manhattan(int ax, int ay, int bx, int by) { return abs(ax - bx) + abs(ay - by); }
static inline int in_map(const Snapshot *s, int x, int y) { return x >= 0 && y >= 0 && x < s->size && y < s->size; }
static inline int not_wall(const Snapshot *s, int x, int y) { return in_map(s, x, y) && s->terrain[y][x] != '#'; }
/* 지나갈 수 있는 칸. 잠긴 출구는 열쇠 소유자만(exit_open) */
static inline int walkable(const Snapshot *s, int x, int y, int exit_open)
{
    return not_wall(s, x, y) && (exit_open || s->terrain[y][x] != 'E');
}
static inline int is_floor(const Snapshot *s, int x, int y) { return walkable(s, x, y, 0); }
/* 판 위에 살아 있는 사람. 상태 파일 검사상 순위가 정해진 사람은 HP 0 이다 */
static inline int is_active(const Snapshot *s, int i) { return s->players[i].hp > 0 && !s->players[i].rank; }

static int other_player_at(const Snapshot *s, int me, int x, int y)
{
    int j;
    for (j = 0; j < PLAYER_COUNT; ++j)
        if (j != me && is_active(s, j) && s->players[j].pos.x == x && s->players[j].pos.y == y) return 1;
    return 0;
}

/* (ax,ay)에서 dir 방향 공격이 (tx,ty)에 닿나: 앞 칸과 그 양옆 3칸 부채꼴 */
static inline int in_attack_fan(int ax, int ay, int dir, int tx, int ty)
{
    const int fx = tx - (ax + DX[dir]), fy = ty - (ay + DY[dir]);
    return dir < 2 ? (fy == 0 && abs(fx) <= 1) : (fx == 0 && abs(fy) <= 1);
}

/* --- 충전 규칙 --- */
static inline int can_attack(int charge) { return charge >= 1; }
static inline int is_armed(int player) { return can_attack(g_charge[player]) && !g_harmless[player]; }

/* 명령 뒤 충전. was_owner: 턴 시작에 열쇠를 들고 있었나(공격 금지, 소모 없음) */
static inline int charge_after(int charge, int kind, int was_owner)
{
    if (kind == KIND_ATTACK) return !was_owner && can_attack(charge) ? charge - ATTACK_COST : charge;
    if (kind >= 0) { charge += CHARGE_GAIN; if (charge > CHARGE_MAX) charge = CHARGE_MAX; }
    return charge;
}
static int attack_charge_cost(int charge) { return can_attack(charge) ? CHARGE_VALUE[charge] - CHARGE_VALUE[charge - ATTACK_COST] : 0; }
static int move_charge_gain(int charge) { return CHARGE_VALUE[charge_after(charge, KIND_MOVE, 1)] - CHARGE_VALUE[charge]; }

/* =============================== 3. 입출력 =============================== */

/* 시간: 진입점이 시작 시각을 적는다 */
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

static int memo_field_is_scene(int i) { return i >= MEMO_HEADER_FIELDS && i < MEMO_HEADER_FIELDS + STALL_SCENE_HISTORY; }

/* 메모 파일 읽기. fscanf 는 교수님 /sdl 빌드에서 C4996 오류라 strtol 로 읽는다. 없거나 깨졌으면 0 */
#if CARRIER_APPROACH || HARMLESS
static int ab_parse(const char *cursor, AbMemo *m)
{
    long v[AB_FIELDS];
    char *end;
    int i;
    if (strncmp(cursor, AB_TAG, sizeof(AB_TAG) - 1)) return 0;
    for (cursor += sizeof(AB_TAG) - 1, i = 0; i < AB_FIELDS; ++i, cursor = end) {
        v[i] = strtol(cursor, &end, 10);
        if (end == cursor) return 0;
    }
    m->turn = (int)v[0]; m->streak = (int)v[1]; m->approach = (int)v[2];
    for (i = 0; i < PLAYER_COUNT; ++i) { m->charge[i] = (int)v[3 + 3 * i]; m->chances[i] = (int)v[4 + 3 * i]; m->attacks[i] = (int)v[5 + 3 * i]; }
    return 1;
}
#endif

static int memo_load(const char *path, StallMemo *m)
{
    FILE *file;
    char line[1024], *cursor, *end;
    long v[MEMO_FIELDS];
    int i, ok;
    if (fopen_s(&file, path, "r") != 0) return 0;
    ok = fgets(line, sizeof(line), file) && !strncmp(line, MEMO_TAG, 4);
    for (cursor = line + 4, i = 0; ok && i < MEMO_FIELDS; ++i, cursor = end) {
        v[i] = memo_field_is_scene(i) ? (long)strtoul(cursor, &end, 10) : strtol(cursor, &end, 10);
        if (end == cursor) ok = 0;
    }
    fclose(file);
    if (!ok) return 0;
#if CARRIER_APPROACH || HARMLESS
    g_ab_loaded = ab_parse(cursor, &g_ab);
#endif
#if SL_GUARD_CLEAR
    if ((cursor = strstr(cursor, GD_TAG)) != NULL) {
        cursor += sizeof(GD_TAG) - 1;
        g_gd_turn = (int)strtol(cursor, &end, 10);
        for (i = 0; i < PLAYER_COUNT && end != cursor; ++i) g_gd[i] = (int)strtol(cursor = end, &end, 10);
        if (end == cursor) g_gd_turn = -1;
    }
#endif
    m->turn = (int)v[0]; m->last_owner = (int)v[1]; m->ranked = (int)v[2];
    m->no_progress = (int)v[3]; m->scene_next = (int)v[4]; m->pos_next = (int)v[5];
    for (i = 0; i < STALL_SCENE_HISTORY; ++i) m->scenes[i] = (unsigned)v[MEMO_HEADER_FIELDS + i];
    for (i = 0; i < STALL_POS_HISTORY; ++i) m->positions[i] = (int)v[MEMO_HEADER_FIELDS + STALL_SCENE_HISTORY + i];
    return 1;
}

/* 못 쓰면 다음 턴이 첫 턴처럼 시작할 뿐이라 오류를 무시한다 */
static void memo_save(const char *path, const StallMemo *m)
{
    FILE *file;
    int i;
    if (fopen_s(&file, path, "w") != 0) return;
    fprintf(file, "GS1 %d %d %d %d %d %d", m->turn, m->last_owner, m->ranked, m->no_progress, m->scene_next, m->pos_next);
    for (i = 0; i < STALL_SCENE_HISTORY; ++i) fprintf(file, " %u", m->scenes[i]);
    for (i = 0; i < STALL_POS_HISTORY; ++i) fprintf(file, " %d", m->positions[i]);
#if CARRIER_APPROACH || HARMLESS
    fprintf(file, AB_TAG " %d %d %d", g_ab.turn, g_ab.streak, g_ab.approach);
    for (i = 0; i < PLAYER_COUNT; ++i) fprintf(file, " %d %d %d", g_ab.charge[i], g_ab.chances[i], g_ab.attacks[i]);
#endif
#if SL_GUARD_CLEAR
    fprintf(file, GD_TAG " %d", m->turn);
    for (i = 0; i < PLAYER_COUNT; ++i) fprintf(file, " %d", g_gd[i]);
#endif
    fputc('\n', file);
    fclose(file);
}

/* ============================== 4. 맵·경로 ============================== */

#if SL_CARRY_ROUTE
static unsigned char g_exit_corridor[MAP_MAX][MAP_MAX]; /* 출구에 붙은 긴 1칸 외길 칸(진입점이 채운다) */

/* 바닥 칸이 1칸 외길인가: 지날 수 있는 이웃이 마주 보는 2개뿐. 그 두 방향을 a, b 에 */
static int corridor_cell(const Snapshot *s, int x, int y, int *a, int *b)
{
    int d, n = 0, dirs[DIR_COUNT];
    if (!is_floor(s, x, y)) return 0;
    for (d = 0; d < DIR_COUNT; ++d) if (walkable(s, x + DX[d], y + DY[d], 1)) dirs[n++] = d;
    if (n != 2 || dirs[0] / 2 != dirs[1] / 2) return 0; /* 위아래(0,1) 또는 좌우(2,3) */
    *a = dirs[0]; *b = dirs[1];
    return 1;
}

static void mark_exit_corridors(const Snapshot *s)
{
    int d, k, len, x, y, a, b, from, cx[MAP_MAX * MAP_MAX], cy[MAP_MAX * MAP_MAX];
    memset(g_exit_corridor, 0, sizeof(g_exit_corridor));
    for (d = 0; d < DIR_COUNT; ++d) {
        x = s->exit.x + DX[d]; y = s->exit.y + DY[d];
        from = d ^ 1; /* 출구 쪽 방향 */
        for (len = 0; len < MAP_MAX * MAP_MAX && corridor_cell(s, x, y, &a, &b); ++len) {
            const int next = a == from ? b : a;
            cx[len] = x; cy[len] = y;
            x += DX[next]; y += DY[next]; from = next ^ 1;
        }
        if (len >= CARRY_CORRIDOR_MIN) for (k = 0; k < len; ++k) g_exit_corridor[cy[k]][cx[k]] = 1;
    }
}
#endif

/* 너비 우선 거리표. 벽은 못 지나고, 잠긴 출구는 exit_open 일 때만 지난다 */
static void bfs_fill(const Snapshot *s, int sx, int sy, int exit_open, int dist[MAP_MAX][MAP_MAX])
{
    int qx[MAP_MAX * MAP_MAX], qy[MAP_MAX * MAP_MAX], head = 0, tail = 0, x, y, d;
    for (y = 0; y < MAP_MAX; ++y) for (x = 0; x < MAP_MAX; ++x) dist[y][x] = UNREACHABLE;
    dist[sy][sx] = 0; qx[tail] = sx; qy[tail++] = sy;
    while (head < tail) {
        const int cx = qx[head], cy = qy[head++];
        for (d = 0; d < DIR_COUNT; ++d) {
            const int nx = cx + DX[d], ny = cy + DY[d];
            if (!walkable(s, nx, ny, exit_open) || dist[ny][nx] != UNREACHABLE) continue;
            dist[ny][nx] = dist[cy][cx] + 1; qx[tail] = nx; qy[tail++] = ny;
        }
    }
}

/* A*: (sx,sy)에 first_turn 턴째 서 있을 때 목표까지 위험 가중 비용. 휴리스틱 = 맨해튼(칸 비용 ≥ 1 이라 과대평가 없음).
   칸에 k턴째 들어갈 때 비용 = 1 + DANGER_NOW*지금 위험(k==1) 또는 DANGER_AHEAD*(k-1턴 안에 칠 수 있는 적 수)*2/k */
static int astar_cost(const Snapshot *s, int sx, int sy, int first_turn, int gx, int gy, int carrier,
                      const int danger[MAP_MAX][MAP_MAX], const int reach[PLAYER_COUNT][MAP_MAX][MAP_MAX])
{
    int g[MAP_MAX][MAP_MAX], step[MAP_MAX][MAP_MAX];
    unsigned char closed[MAP_MAX][MAP_MAX], open[MAP_MAX][MAP_MAX];
    const int n = s->size;
    int x, y, d, e;
    if (sx == gx && sy == gy) return 0;
    for (y = 0; y < n; ++y) for (x = 0; x < n; ++x) { g[y][x] = UNREACHABLE; closed[y][x] = open[y][x] = 0; }
    g[sy][sx] = 0; step[sy][sx] = first_turn; open[sy][sx] = 1;
    for (;;) {
        int bx = -1, by = -1, best_f = UNREACHABLE;
        /* 칸이 300개 안팎이라 열린 칸을 그냥 훑는 편이 힙보다 짧고 빠르다 */
        for (y = 0; y < n; ++y) for (x = 0; x < n; ++x)
            if (open[y][x]) { const int f = g[y][x] + manhattan(x, y, gx, gy); if (f < best_f) { best_f = f; bx = x; by = y; } }
        if (bx < 0) return UNREACHABLE;
        if (bx == gx && by == gy) return g[by][bx];
        open[by][bx] = 0; closed[by][bx] = 1;
        for (d = 0; d < DIR_COUNT; ++d) {
            const int nx = bx + DX[d], ny = by + DY[d], k = step[by][bx] + 1;
            int c = 1;
            if (!walkable(s, nx, ny, carrier) || closed[ny][nx]) continue;
#if SL_CARRY_ROUTE
            if (carrier && g_exit_corridor[ny][nx]) { c += CARRY_CORRIDOR_COST; SLF(64); }
#endif
            if (k == 1) c += ASTAR_DANGER_NOW * danger[ny][nx];
            else if (k <= ASTAR_LOOKAHEAD) {
                int threats = 0;
                for (e = 0; e < PLAYER_COUNT; ++e) if (reach[e][ny][nx] <= k - 1) ++threats;
                c += ASTAR_DANGER_AHEAD * threats * 2 / k;
            }
            if (g[by][bx] + c < g[ny][nx]) { g[ny][nx] = g[by][bx] + c; step[ny][nx] = k; open[ny][nx] = 1; }
        }
    }
}

/* ================================ 5. 위험 ================================ */

/* 이번 턴 위험 지도: 공격은 공격자의 턴 시작 위치 기준 8방향 이웃만 닿는다 */
static void add_threat_area(const Snapshot *s, int px, int py, int delta, int danger[MAP_MAX][MAP_MAX])
{
    int ox, oy;
    for (oy = -1; oy <= 1; ++oy) for (ox = -1; ox <= 1; ++ox) {
        const int cx = px + ox, cy = py + oy;
        if ((!ox && !oy) || !not_wall(s, cx, cy)) continue;
        if (delta < 0 && danger[cy][cx] <= 0) continue;
        danger[cy][cx] += delta;
    }
}

static void build_danger_map(Turn *t)
{
    const Snapshot *s = t->s;
    int i;
    memset(t->danger, 0, sizeof(t->danger));
    for (i = 0; i < PLAYER_COUNT; ++i) {
        if (i == t->me || s->players[i].hp <= 0 || !is_armed(i)) continue; /* 충전 0인 적은 이번 턴 못 친다 */
        if (g_stall_level != STALL_NONE && i == s->key_owner) continue;   /* 고착 깨기: 소유자는 못 친다 */
        add_threat_area(s, s->players[i].pos.x, s->players[i].pos.y, +1, t->danger);
    }
}

/* 적마다 "그 칸을 칠 수 있는 자리(8방향 이웃)에 가장 빨리 서는 턴" reach[e][y][x]. 이동만 센다 */
static void enemy_reach(const Snapshot *s, int me, int reach[PLAYER_COUNT][MAP_MAX][MAP_MAX])
{
    int dist[MAP_MAX][MAP_MAX], e, x, y, ax, ay;
    for (e = 0; e < PLAYER_COUNT; ++e) {
        for (y = 0; y < MAP_MAX; ++y) for (x = 0; x < MAP_MAX; ++x) reach[e][y][x] = UNREACHABLE;
        if (e == me || !is_active(s, e) || s->key_owner == e || g_harmless[e]) continue; /* 소유자는 공격할 수 없다 */
        bfs_fill(s, s->players[e].pos.x, s->players[e].pos.y, 0, dist);
        for (y = 0; y < s->size; ++y) for (x = 0; x < s->size; ++x) {
            int best = UNREACHABLE;
            if (s->terrain[y][x] == '#') continue;
            for (ay = y - 1; ay <= y + 1; ++ay) for (ax = x - 1; ax <= x + 1; ++ax)
                if ((ax != x || ay != y) && in_map(s, ax, ay) && dist[ay][ax] < best) best = dist[ay][ax];
            if (best == 0 && !is_armed(e)) best = 1; /* 충전 0인 적은 한 번 움직여 채운 뒤에야 친다 */
            reach[e][y][x] = best;
        }
    }
}

/* 생존 보장 경로: 열쇠를 든 채 (칸, 턴, 맞은 횟수)를 턴 단위로 펼쳐 출구에 살아서 들어가는 가장 이른 경로의 첫 걸음.
   k턴째 칸이 위험 = 어떤 적이 k-1턴(SAFE_PATH_HORIZON 이하) 안에 그 칸의 8방향 이웃에 설 수 있음(최악 가정, 충돌 포함).
   맞은 횟수 합(출구로 들어가는 턴 포함)이 HP-1 이하인 경로만. 소유자는 멈출 수 없어 매 턴 이동한다. 없으면 -1 */
static int safe_path_first_step(const Snapshot *s, int me, const int reach[PLAYER_COUNT][MAP_MAX][MAP_MAX])
{
    unsigned char seen[2][MAP_MAX][MAP_MAX][2]; /* [턴 짝홀][y][x][맞은 횟수] */
    signed char first[2][MAP_MAX][MAP_MAX][2];
    const int budget = s->players[me].hp - 1;
    const Position start = s->players[me].pos;
    int turn, x, y, h, d, e, cur = 0;
    if (budget < 0) return -1;
    memset(seen, 0, sizeof(seen));
    seen[0][start.y][start.x][0] = 1;
    first[0][start.y][start.x][0] = -1;
    for (turn = 1; turn <= SAFE_PATH_MAX_TURNS; ++turn) {
        const int nxt = cur ^ 1;
        int goal_dir = -1, any = 0;
        memset(seen[nxt], 0, sizeof(seen[nxt]));
        for (y = 0; y < s->size; ++y) for (x = 0; x < s->size; ++x) for (h = 0; h <= budget; ++h) {
            if (!seen[cur][y][x][h]) continue;
            for (d = 0; d < DIR_COUNT; ++d) {
                const int nx = x + DX[d], ny = y + DY[d];
                int hits = h;
                if (!not_wall(s, nx, ny)) continue;
#if SL_CARRY_ROUTE
                if (g_exit_corridor[ny][nx]) { SLF(64); continue; } /* 출구 외길로는 생존 보장을 하지 않는다(A* 로 넘긴다) */
#endif
                if (turn == 1 && other_player_at(s, me, nx, ny)) continue;
                for (e = 0; e < PLAYER_COUNT; ++e)
                    if (reach[e][ny][nx] <= turn - 1 && reach[e][ny][nx] <= (budget == MAX_HP - 1 && manhattan(start.x, start.y, s->exit.x, s->exit.y) <= 3 ? 0 : SAFE_PATH_HORIZON)) { ++hits; break; }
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

/* ================================ 6. 평가 ================================ */

static int evaluate(const SearchCtx *c, const SimState *st, const SimState *root, int depth_left)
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

/* ================================ 7. 탐색 ================================ */

/* --- 판정기: Rule.txt 3~6절 순서. 유효성 → 같은 목적지 취소 → 멈춘 사람 칸 취소(연쇄) → 이동/줍기 → 공격 → 피해/사망 → 탈출 --- */

/* 유효성과 충전. FinalExam02: 이동·줍기·버리기는 취소돼도 +1, 허용된 공격만 1 소모 */
static inline void read_intents(const Snapshot *s, SimState *st, const int cmd[PLAYER_COUNT], int owner0, Intents *in)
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

/* 같은 칸으로 가는 이동끼리, 같은 열쇠를 줍는 줍기끼리는 모두 취소 */
static inline void cancel_same_destination(Intents *in)
{
    int cancel[PLAYER_COUNT] = {0}, i, j;
    for (i = 0; i < PLAYER_COUNT; ++i) for (j = i + 1; j < PLAYER_COUNT; ++j)
        if (in->ok[i] && in->ok[j] && in->to_x[i] == in->to_x[j] && in->to_y[i] == in->to_y[j] && in->kind[i] == in->kind[j] &&
            (in->kind[i] == KIND_MOVE || in->kind[i] == KIND_PICK))
            cancel[i] = cancel[j] = 1;
    for (i = 0; i < PLAYER_COUNT; ++i) if (cancel[i]) in->ok[i] = 0;
}

/* 움직이지 않는 사람의 칸으로 가는 이동은 취소. 취소가 또 다른 취소를 부르므로 바뀌지 않을 때까지 */
static inline void cancel_blocked_moves(const SimState *st, Intents *in)
{
    int changed, i, j;
    do {
        changed = 0;
        for (i = 0; i < PLAYER_COUNT; ++i) {
            if (!in->ok[i] || in->kind[i] != KIND_MOVE) continue;
            for (j = 0; j < PLAYER_COUNT; ++j)
                if (i != j && st->alive[j] && in->to_x[i] == in->from_x[j] && in->to_y[i] == in->from_y[j] &&
                    !(in->ok[j] && in->kind[j] == KIND_MOVE)) { in->ok[i] = 0; changed = 1; break; }
        }
    } while (changed);
}

/* 취소된 명령은 피해 1, 성공한 이동·줍기를 반영 */
static inline void apply_moves_and_picks(SimState *st, Intents *in)
{
    int i;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        if (!st->alive[i]) continue;
        if (!in->ok[i]) { in->hit[i] = 1; continue; }
        if (in->kind[i] == KIND_MOVE) { st->x[i] = (signed char)in->to_x[i]; st->y[i] = (signed char)in->to_y[i]; }
        else if (in->kind[i] == KIND_PICK) st->owner = (signed char)i;
    }
}

/* 공격: 앞 칸과 그 양옆, 이동이 끝난 뒤의 위치 기준 */
static inline void apply_attacks(const Snapshot *s, const SimState *st, const int cmd[PLAYER_COUNT], Intents *in)
{
    int i, j, k;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        int spread_x;
        if (!st->alive[i] || !in->ok[i] || in->kind[i] != KIND_ATTACK) continue;
        spread_x = dir_of(cmd[i]) < 2; /* 위·아래 공격은 좌우로, 좌·우 공격은 위아래로 퍼진다 */
        for (k = -1; k <= 1; ++k) {
            const int hx = in->to_x[i] + (spread_x ? k : 0), hy = in->to_y[i] + (spread_x ? 0 : k);
            if (!not_wall(s, hx, hy)) continue;
            for (j = 0; j < PLAYER_COUNT; ++j) if (j != i && st->alive[j] && st->x[j] == hx && st->y[j] == hy) in->hit[j] = 1;
        }
    }
}

/* 피해와 사망. 죽은 소유자의 열쇠는 그 자리에(출구 칸이면 처음 자리에) 떨어진다 */
static inline void apply_damage(const SearchCtx *c, SimState *st, const Intents *in)
{
    const Snapshot *s = c->s;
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

static inline void apply_escape(const Snapshot *s, SimState *st)
{
    if (st->owner < 0 || !st->alive[st->owner] || s->terrain[st->y[st->owner]][st->x[st->owner]] != 'E') return;
    st->escaped = st->owner; st->alive[st->owner] = 0; st->owner = -1;
    st->key_x = (signed char)s->key_start.x; st->key_y = (signed char)s->key_start.y;
}

static void resolve_turn(const SearchCtx *c, SimState *st, const int cmd[PLAYER_COUNT])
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

/* --- 후보 수 --- */

/* 적 e의 응수 후보: 우리를 칠 수 있는 공격, 우리 쪽 한 걸음, 자기 목표(열쇠/출구) 쪽 한 걸음, 줍기, 제자리. 소유자는 출구 쪽 이동만 */
static int enemy_options(const SearchCtx *c, const SimState *st, int e, int out[8])
{
    const Snapshot *s = c->s;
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
    for (d = 0; d < DIR_COUNT && !g_harmless[e]; ++d) { /* 우리가 이동할 수 있는 5곳 중 하나라도 닿는 공격 방향 */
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

static int my_options(const SearchCtx *c, const SimState *st, int out[ACTION_COUNT])
{
    const Snapshot *s = c->s;
    const int me = c->me;
    int n = 0, d, i, enemy_near = 0;
    for (d = 0; d < DIR_COUNT; ++d)
        if (walkable(s, st->x[me] + DX[d], st->y[me] + DY[d], st->owner == me)) out[n++] = d;
    for (i = 0; i < PLAYER_COUNT; ++i)
        if (i != me && st->alive[i] && abs(st->x[i] - st->x[me]) <= MM_ATTACK_NEARBY && abs(st->y[i] - st->y[me]) <= MM_ATTACK_NEARBY) enemy_near = 1;
    if (st->owner != me && can_attack(st->charge[me]))
        for (d = 0; d < DIR_COUNT; ++d) if (enemy_near || d == DIR_UP) out[n++] = KIND_ATTACK * DIR_COUNT + d;
    if (st->owner < 0)
        for (d = 0; d < DIR_COUNT; ++d)
            if (st->x[me] + DX[d] == st->key_x && st->y[me] + DY[d] == st->key_y) out[n++] = KIND_PICK * DIR_COUNT + d;
    return n;
}

/* 응수를 따질 적: 열쇠 소유자 + 가까운 적 MM_REPLY_ENEMIES 명 */
static int pick_reply_set(const SearchCtx *c, const SimState *st, int set[3])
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

/* '제자리' 응수: 우리 쪽이 아닌 방향의 빈 공격(소유자는 공격할 수 없으니 위로 이동) */
static inline int idle_reply(const SearchCtx *c, const SimState *st, int e)
{
    int d;
    if (st->owner == e) return KIND_MOVE * DIR_COUNT + DIR_UP;
    for (d = 0; d < DIR_COUNT; ++d) {
        const int fx = st->x[e] + DX[d], fy = st->y[e] + DY[d];
        if (abs(fx - st->x[c->me]) > 2 || abs(fy - st->y[c->me]) > 2) return KIND_ATTACK * DIR_COUNT + d;
    }
    return KIND_ATTACK * DIR_COUNT + DIR_UP;
}

/* 이번 수의 모두의 명령. 따지지 않는 적은 제자리(빈 공격) */
static inline void build_joint_command(const SearchCtx *c, const SimState *st, const int set[3], int set_count,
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

/* 응수 조합 하나 넘기기(자릿수 올림). 다 돌았으면 0 */
static inline int next_combination(int idx[3], const int count[3], int set_count)
{
    int j;
    for (j = 0; j < set_count; ++j) { if (++idx[j] < count[j]) return 1; idx[j] = 0; }
    return 0;
}

static int search_max(SearchCtx *c, const SimState *st, const SimState *root, int depth, int alpha, int beta, int first_cmd, int *vals);

/* 내 수 my_cmd 에 대한 적들의 최악 응수 값(최소화). floor 이하로 떨어지면 이 수는 이미 다른 수보다 나빠 끊는다 */
static int min_over_replies(SearchCtx *c, const SimState *st, const SimState *root, int depth, int floor, int beta, int my_cmd)
{
    int set[3], options[3][8], count[3], idx[3] = {0, 0, 0}, j, worst = SEARCH_MAX_SCORE, b = beta;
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

/* 우리 차례(최대화). first_cmd >= 0 이면 그 수 하나만, vals 가 있으면 수마다 값을 적는다(루트) */
static int search_max(SearchCtx *c, const SimState *st, const SimState *root, int depth, int alpha, int beta, int first_cmd, int *vals)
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

/* --- 루트 --- */

static void init_root_state(const Snapshot *s, SimState *root)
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

static int root_action_legal(const Snapshot *s, int me, int action)
{
    const int nx = s->players[me].pos.x + DX[dir_of(action)], ny = s->players[me].pos.y + DY[dir_of(action)];
    switch (kind_of(action)) {
    case KIND_ATTACK: return s->key_owner != me && can_attack(g_charge[me]);
    case KIND_PICK: return s->key_owner == -1 && nx == s->key.x && ny == s->key.y;
    default: return not_wall(s, nx, ny);
    }
}

/* 직전 깊이 값이 높은 순으로 루트 행동 순서를 바꾼다(앞 수가 좋을수록 뒤 수가 일찍 끊긴다) */
static void order_by_previous(int order[ACTION_COUNT], const int prev[ACTION_COUNT])
{
    int n, j;
    for (n = 0; n < ACTION_COUNT; ++n)
        for (j = n + 1; j < ACTION_COUNT; ++j)
            if (prev[order[j]] > prev[order[n]]) { const int swap = order[n]; order[n] = order[j]; order[j] = swap; }
}

/* 반복 심화: 깊이 MM_MIN_DEPTH 는 노드 상한으로 항상 끝내고, 더 깊은 깊이는 시간 안에 끝난 것만 쓴다.
   이미 vmax - slack 이하로 확정된 행동은 창을 좁혀 일찍 끊는다(어차피 거를 행동) */
static void iterative_deepening(SearchCtx *c, const SimState *root, int out[ACTION_COUNT])
{
    int depth, order[ACTION_COUNT], vals[ACTION_COUNT], prev[ACTION_COUNT], last_ms = 0, n, k;
    for (k = 0; k < ACTION_COUNT; ++k) { order[k] = k; prev[k] = 0; }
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

/* 행동 0~11 마다 미니맥스 값. 낼 수 없는 행동은 SEARCH_MIN_SCORE */
static void search_root(const Snapshot *s, int me, int tx, int ty, int out[ACTION_COUNT])
{
    SearchCtx c;
    SimState root;
    c.s = s; c.me = me; c.nodes = 0; c.cap = MM_NODE_CAP; c.timed = 0; c.stop = 0;
    bfs_fill(s, tx, ty, 0, c.dist_goal);
    bfs_fill(s, s->exit.x, s->exit.y, 0, c.dist_exit);
    init_root_state(s, &root);
    iterative_deepening(&c, &root, out);
}

/* ============================== 8. 고착 해결 ============================== */
/* 진척 없는 턴마다 1, 지금 장면(모두의 위치·열쇠)이 최근 16턴 안에 또 나왔으면 1 더 센다.
   STALL_BREAK  = 깨기: 남이 든 열쇠는 HP와 상관없이 쫓고(소유자는 못 친다 → 위험 지도에서 뺌), 바닥 열쇠는 경비 대신 줍기,
                  HP 2면 미니맥스 허용 폭을 HP 1 잃는 수까지 넓히고 위험 감점 1/4, 최근 12턴에 섰던 칸은 감점.
   STALL_DIRECT = 직행: 목표(출구/열쇠/소유자)까지 최단 이동만. 소유자가 부채꼴 안이면 친다. 서기는 안 한다(충전 소모). */

static unsigned scene_hash(const Snapshot *s)
{
    unsigned h = FNV_OFFSET;
    int i;
    for (i = 0; i < PLAYER_COUNT; ++i) {
        const int cell = is_active(s, i) ? s->players[i].pos.x * POS_PACK + s->players[i].pos.y : SCENE_ABSENT;
        h = (h ^ (unsigned)cell) * FNV_PRIME;
    }
    h = (h ^ (unsigned)((s->key_owner + 1) * SCENE_OWNER_STRIDE + s->key.x * POS_PACK + s->key.y)) * FNV_PRIME;
    return h ? h : 1; /* 0은 '빈 기록'이라 피한다 */
}

static void memo_reset(StallMemo *m, const Snapshot *s, int ranked)
{
    int i;
    m->turn = s->turn; m->last_owner = s->key_owner; m->ranked = ranked;
    m->no_progress = 0; m->scene_next = m->pos_next = 0;
    for (i = 0; i < STALL_SCENE_HISTORY; ++i) m->scenes[i] = 0;
    for (i = 0; i < STALL_POS_HISTORY; ++i) m->positions[i] = -1;
}

/* 첫 턴·깨진 파일·지난 판 파일이면 새로 시작 */
static int memo_usable(const StallMemo *m, const Snapshot *s)
{
    return m->turn < s->turn && m->scene_next >= 0 && m->scene_next < STALL_SCENE_HISTORY &&
           m->pos_next >= 0 && m->pos_next < STALL_POS_HISTORY && m->no_progress >= 0;
}

static void rebuild_recent_visits(const StallMemo *m)
{
    int i;
    memset(g_recent_visits, 0, sizeof(g_recent_visits));
    for (i = 0; i < STALL_POS_HISTORY; ++i) {
        const int packed = m->positions[i];
        if (packed >= 0 && packed / POS_PACK < MAP_MAX && packed % POS_PACK < MAP_MAX) ++g_recent_visits[packed % POS_PACK][packed / POS_PACK];
    }
}

static void stall_update(const Snapshot *s, const char *state_path)
{
    StallMemo memo;
    unsigned scene;
    int ranked = 0, repeated = 0, i;
    const Position mine = s->players[s->self].pos;
#if CARRIER_APPROACH || HARMLESS
    g_ab_loaded = 0;
#endif
#if SL_GUARD_CLEAR
    g_gd_turn = -1;
#endif
    if (_snprintf_s(g_memo_path, sizeof(g_memo_path), _TRUNCATE, "%s" MEMO_SUFFIX, state_path) < 0) {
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
        memo.no_progress += s->turn - memo.turn + repeated;
        if (memo.no_progress > STALL_COUNT_CAP) memo.no_progress = STALL_COUNT_CAP;
    }
    if (s->key_owner >= 0) memo.last_owner = s->key_owner;
    memo.scenes[memo.scene_next] = scene; memo.scene_next = (memo.scene_next + 1) % STALL_SCENE_HISTORY;
    memo.positions[memo.pos_next] = mine.x * POS_PACK + mine.y; memo.pos_next = (memo.pos_next + 1) % STALL_POS_HISTORY;
    rebuild_recent_visits(&memo);

    g_stall_count = memo.no_progress;
    g_stall_level = memo.no_progress >= STALL_DIRECT_COUNT ? STALL_DIRECT : memo.no_progress >= STALL_BREAK_COUNT ? STALL_BREAK : STALL_NONE;
#if CLOCK_ESC
    if (!ranked) {
        if (s->turn >= CLOCK_DIRECT_TURN) g_stall_level = STALL_DIRECT;
        else if (s->turn >= CLOCK_BREAK_TURN && g_stall_level == STALL_NONE) g_stall_level = STALL_BREAK;
        g_clock_risk = s->turn >= CLOCK_RISK_TURN;
    }
#endif
#if SL_NO_DIRECT_HP1
    if (g_stall_level == STALL_DIRECT && s->players[s->self].hp == 1) { g_stall_level = STALL_BREAK; SLF(32); }
#endif
    g_slack = (g_stall_level != STALL_NONE || g_clock_risk) && s->players[s->self].hp == MAX_HP ? STALL_BREAK_SLACK : MM_SLACK;
    memo.turn = s->turn; memo.ranked = ranked;
    g_memo = memo; /* 저장은 진입점이 판단 뒤에(다가가기 기록 g_ab 가 판단 중에 바뀐다) */
}

/* 직행: 목표까지 BFS 최단 이동(남이 서 있는 칸 제외, 같은 거리면 최근에 덜 선 칸). 못 정하면 -1 = 평소 판단 */
static int stall_direct_move(const Snapshot *s)
{
    int dist[MAP_MAX][MAP_MAX], d, tx, ty, best = -1, best_value = 1000000000;
    const int me = s->self, carrier = s->key_owner == me;
    const Position p = s->players[me].pos;
    if (carrier) { tx = s->exit.x; ty = s->exit.y; }
    else if (s->key_owner < 0) {
        tx = s->key.x; ty = s->key.y;
        for (d = 0; d < DIR_COUNT; ++d) if (p.x + DX[d] == tx && p.y + DY[d] == ty) return COMMAND_PICK_UP + d;
    } else {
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

#if DRAW_RUSH
/* 아무도 안 나갔고 무승부까지 남은 턴이 목표 거리 왕복 + 여유보다 적으면 직행(위험 감점 없음, 버리기 없음) */
static int draw_rush_due(const Snapshot *s)
{
    int dist[MAP_MAX][MAP_MAX], i, d;
    const int me = s->self, carrier = s->key_owner == me;
    Position goal;
    for (i = 0; i < PLAYER_COUNT; ++i) if (s->players[i].rank) return 0;
    goal = carrier ? s->exit : s->key_owner < 0 ? s->key : s->players[s->key_owner].pos;
    bfs_fill(s, goal.x, goal.y, carrier, dist);
    d = dist[s->players[me].pos.y][s->players[me].pos.x];
    if (d > MAP_MAX * 2) d = MAP_MAX * 2; /* 못 가는 목표: 여유를 크게 잡는다 */
    return s->turn >= DRAW_TURN - (2 * d + DRAW_RUSH_MARGIN);
}
#endif

#if SAFE_HUNT
/* 우리 HP 2·열쇠 없음, 출구 입구 ≤ 2 지도. 이번 턴 갈 수 있는 모든 칸이 한 부채꼴 안인 인접 적 중
   못 치거나(충전 0) HP 1인 적(HP 2면 우리 충전 ≥ 2), 그리고 그 대상 말고 지금 우리 칸을 칠 수 있는 무장 적이 없을 때만 친다.
   대상은 HP 1 우선, 그다음 죽은 횟수가 많은 적(쉬는 턴 2^deaths). 그 밖에는 -1 */
static int safe_hunt(const Snapshot *s)
{
    int dist[MAP_MAX][MAP_MAX], d, j, k, best = -1, best_value = -1, entries = 0, enemy_key = UNREACHABLE;
    const int me = s->self;
    const Position p = s->players[me].pos;
    if (s->key_owner == me || s->players[me].hp != MAX_HP || !can_attack(g_charge[me])) return -1;
    for (d = 0; d < DIR_COUNT; ++d) entries += is_floor(s, s->exit.x + DX[d], s->exit.y + DY[d]);
    if (entries > SH_MAX_ENTRIES) return -1;
    if (s->key_owner < 0) { /* 열쇠 경쟁에서 크게 앞서면 줍기가 먼저 */
        bfs_fill(s, s->key.x, s->key.y, 0, dist);
        for (j = 0; j < PLAYER_COUNT; ++j)
            if (j != me && is_active(s, j) && dist[s->players[j].pos.y][s->players[j].pos.x] < enemy_key) enemy_key = dist[s->players[j].pos.y][s->players[j].pos.x];
        if (dist[p.y][p.x] + SH_KEY_LEAD <= enemy_key) return -1;
    }
    for (j = 0; j < PLAYER_COUNT; ++j) {
        const Position e = s->players[j].pos;
        if (j == me || !is_active(s, j) || abs(e.x - p.x) > 1 || abs(e.y - p.y) > 1) continue;
        if (g_charge[j] > 0 && s->players[j].hp > 1) continue;
        if (s->players[j].hp > 1 && g_charge[me] < 2) continue;
        for (k = 0; k < PLAYER_COUNT; ++k) { /* 대상 말고 우리 칸을 칠 수 있는 무장 적 */
            int q;
            if (k == me || k == j || !is_active(s, k) || !is_armed(k) || s->key_owner == k) continue;
            for (q = 0; q < DIR_COUNT; ++q) if (in_attack_fan(s->players[k].pos.x, s->players[k].pos.y, q, p.x, p.y)) return -1;
        }
        for (d = 0; d < DIR_COUNT; ++d) {
            int q, sure = in_attack_fan(p.x, p.y, d, e.x, e.y), value;
            for (q = 0; q < DIR_COUNT && sure; ++q) {
                const int nx = e.x + DX[q], ny = e.y + DY[q];
                if (!walkable(s, nx, ny, s->key_owner == j) || (nx == p.x && ny == p.y)) continue;
                if (!in_attack_fan(p.x, p.y, d, nx, ny)) sure = 0;
            }
            if (!sure) continue;
            value = (s->players[j].hp == 1 ? 1000 : 0) + (int)(s->players[j].deaths < 9 ? s->players[j].deaths : 9);
            if (value > best_value) { best_value = value; best = d; }
        }
    }
    return best >= 0 ? COMMAND_ATTACK_UP + best : -1;
}
#endif

#if CARRIER_APPROACH || HARMLESS
/* 메모 꼬리(g_ab)를 이번 턴으로 갱신 */
static void ab_update(const Snapshot *s)
{
    int i, j, ok = g_ab_loaded;
    AbMemo m = g_ab;
    if (!ok || m.turn >= s->turn) { memset(&m, 0, sizeof(m)); m.turn = -1; for (i = 0; i < PLAYER_COUNT; ++i) m.charge[i] = -1; }
    for (i = 0; i < PLAYER_COUNT; ++i) {
        int crowded = 0;
        if (i == s->self) continue;
        if (!is_active(s, i)) { m.charge[i] = -1; continue; }
        /* 바로 지난 턴과 비교: 충전이 줄었다 = 공격(이동·줍기·버리기는 +1, 부활은 3으로 채움) */
        if (m.turn == s->turn - 1 && m.charge[i] >= 0 && g_charge[i] < m.charge[i]) ++m.attacks[i];
        for (j = 0; j < PLAYER_COUNT; ++j)
            if (j != i && is_active(s, j) && abs(s->players[j].pos.x - s->players[i].pos.x) <= 1 && abs(s->players[j].pos.y - s->players[i].pos.y) <= 1) crowded = 1;
        if (crowded && can_attack(g_charge[i])) ++m.chances[i];
        m.charge[i] = g_charge[i];
#if HARMLESS
        g_harmless[i] = m.attacks[i] == 0 && m.chances[i] >= HL_MIN_CHANCES;
#endif
    }
    m.turn = s->turn;
    g_ab = m;
}
#endif

#if CARRIER_APPROACH
/* 다른 사람이 선 칸(skip 제외)을 벽으로 본 BFS. 출구는 열려 있다(소유자) */
static void bfs_people_block(const Snapshot *s, int sx, int sy, int skip, int dist[MAP_MAX][MAP_MAX])
{
    int qx[MAP_MAX * MAP_MAX], qy[MAP_MAX * MAP_MAX], head = 0, tail = 0, x, y, d;
    for (y = 0; y < MAP_MAX; ++y) for (x = 0; x < MAP_MAX; ++x) dist[y][x] = UNREACHABLE;
    dist[sy][sx] = 0; qx[tail] = sx; qy[tail++] = sy;
    while (head < tail) {
        const int cx = qx[head], cy = qy[head++];
        for (d = 0; d < DIR_COUNT; ++d) {
            const int nx = cx + DX[d], ny = cy + DY[d];
            int j, taken = 0;
            if (!walkable(s, nx, ny, 1) || dist[ny][nx] != UNREACHABLE) continue;
            for (j = 0; j < PLAYER_COUNT; ++j)
                if (j != s->self && j != skip && is_active(s, j) && s->players[j].pos.x == nx && s->players[j].pos.y == ny) taken = 1;
            if (taken) continue;
            dist[ny][nx] = dist[cy][cx] + 1; qx[tail] = nx; qy[tail++] = ny;
        }
    }
}

static inline int chebyshev(int ax, int ay, int bx, int by) { return abs(ax - bx) > abs(ay - by) ? abs(ax - bx) : abs(ay - by); }

/* 우리 소유·무탈출·사람 때문에 출구 길이 CA_BLOCKED_TURNS 연속 없음 → 길을 여는 한 사람 B 와 체비쇼프 2 칸으로 가서 기다린다.
   최대 CA_MAX_TURNS 턴. B 와 거리가 처음부터 3 미만이면 켜지 않는다(바로 옆은 교착 돌파 몫). 그 밖에는 -1 */
static int carrier_approach(const Snapshot *s)
{
    int dist[MAP_MAX][MAP_MAX], j, b = -1, x, y, d, best = -1, best_value = UNREACHABLE, ranked = 0;
    const int me = s->self;
    const Position p = s->players[me].pos;
    for (j = 0; j < PLAYER_COUNT; ++j) if (s->players[j].rank) ranked = 1;
    if (s->key_owner != me || ranked) { g_ab.streak = g_ab.approach = 0; return -1; }
    bfs_people_block(s, s->exit.x, s->exit.y, -1, dist);
    if (dist[p.y][p.x] < UNREACHABLE) { g_ab.streak = g_ab.approach = 0; return -1; }
    ++g_ab.streak;
    if (g_ab.streak < CA_BLOCKED_TURNS || g_ab.approach >= CA_MAX_TURNS) return -1;
    for (j = 0; j < PLAYER_COUNT && b < 0; ++j) { /* 그 사람만 비키면 길이 생기는 B */
        if (j == me || !is_active(s, j)) continue;
        bfs_people_block(s, s->exit.x, s->exit.y, j, dist);
        if (dist[p.y][p.x] < UNREACHABLE) b = j;
    }
    if (b < 0) return -1;
    {
        const Position e = s->players[b].pos;
        if (!g_ab.approach && chebyshev(p.x, p.y, e.x, e.y) < CA_MIN_DIST) return -1;
        /* 목표 칸: B 와 체비쇼프 2 인 칸 중 가장 가까운 칸. 이미 서 있으면 옆의 같은 조건 칸으로 오가며 기다린다 */
        for (d = 0; d < DIR_COUNT; ++d) {
            const int nx = p.x + DX[d], ny = p.y + DY[d];
            int value = UNREACHABLE, cd;
            if (!is_floor(s, nx, ny) || other_player_at(s, me, nx, ny)) continue;
            cd = chebyshev(nx, ny, e.x, e.y);
            if (cd < CA_STAND_DIST) continue;
            if (chebyshev(p.x, p.y, e.x, e.y) == CA_STAND_DIST) value = cd == CA_STAND_DIST ? 0 : 1;
            else {
                bfs_people_block(s, nx, ny, -1, dist);
                for (y = 0; y < s->size; ++y) for (x = 0; x < s->size; ++x)
                    if (chebyshev(x, y, e.x, e.y) == CA_STAND_DIST && dist[y][x] < value) value = dist[y][x];
            }
            if (value < best_value) { best_value = value; best = d; }
        }
    }
    if (best < 0 || best_value >= UNREACHABLE) return -1;
    ++g_ab.approach;
    return best;
}
#endif

#if KEYROOM_BREAK
static char g_kb_path[1024];

static int kb_drop_turn(void)
{
    FILE *f;
    int turn = -1;
    if (!g_kb_path[0] || fopen_s(&f, g_kb_path, "r") != 0) return -1;
    if (fscanf_s(f, "%d", &turn) != 1) turn = -1;
    fclose(f);
    return turn;
}

static void kb_save(int turn)
{
    FILE *f;
    if (!g_kb_path[0] || fopen_s(&f, g_kb_path, "w") != 0) return;
    fprintf(f, "%d\n", turn);
    fclose(f);
}

/* 고착 중 HP 2 소유자: 출구 쪽 최단 칸에 붙어 길을 막은 적 B가 못 치거나(충전 0) HP 1이면, B 반대쪽 칸에 열쇠를 버린다.
   다음 턴(버린 턴 + 1) 열쇠가 그대로 바닥이면 B를 친다. 그 밖에는 -1 */
static int keyroom_break(const Snapshot *s)
{
    int dist[MAP_MAX][MAP_MAX], d, j, b = -1, best = -1, best_dist = -1;
    const int me = s->self;
    const Position p = s->players[me].pos;
    if (s->key_owner < 0 && kb_drop_turn() == s->turn - 1 && can_attack(g_charge[me])) {
        for (j = 0; j < PLAYER_COUNT; ++j) {
            if (j == me || !is_active(s, j) || manhattan(p.x, p.y, s->players[j].pos.x, s->players[j].pos.y) != 1) continue;
            for (d = 0; d < DIR_COUNT; ++d) if (in_attack_fan(p.x, p.y, d, s->players[j].pos.x, s->players[j].pos.y)) return COMMAND_ATTACK_UP + d;
        }
        return -1;
    }
    if (s->key_owner != me || g_stall_count < KB_STALL_COUNT || s->players[me].hp != MAX_HP) return -1;
    bfs_fill(s, s->exit.x, s->exit.y, 1, dist);
    for (j = 0; j < PLAYER_COUNT && b < 0; ++j) {
        const Position e = s->players[j].pos;
        if (j == me || !is_active(s, j) || manhattan(p.x, p.y, e.x, e.y) != 1) continue;
        if (dist[e.y][e.x] >= dist[p.y][p.x] || (g_charge[j] > 0 && s->players[j].hp > 1)) continue;
        b = j;
    }
    if (b < 0) return -1;
    for (d = 0; d < DIR_COUNT; ++d) {
        const int nx = p.x + DX[d], ny = p.y + DY[d];
        int k, md, armed_near = 0;
        if (!is_floor(s, nx, ny) || other_player_at(s, me, nx, ny)) continue;
        for (k = 0; k < PLAYER_COUNT; ++k)
            if (k != me && k != b && is_active(s, k) && is_armed(k) && manhattan(nx, ny, s->players[k].pos.x, s->players[k].pos.y) <= KB_GUARD_RANGE) armed_near = 1;
        if (armed_near) continue;
        md = manhattan(nx, ny, s->players[b].pos.x, s->players[b].pos.y);
        if (md > best_dist) { best_dist = md; best = d; }
    }
    if (best < 0 || best_dist < 2) return -1; /* B 옆에 버리면 B가 바로 줍는다 */
    kb_save(s->turn);
    return COMMAND_DROP_UP + best;
}
#endif

/* ============================= 9. 명령 선택 ============================= */

/* --- 페르소나 전환 --- */

/* 청소: 열쇠가 오래 바닥에 있거나(CLEAN_START_TURN) 소유자가 오래 못 나가면(HUNT_START_TURN) 가까운 적이나 소유자를 친다.
   쫓는 동안에도 위험 지도는 유지하고 쫓는 대상의 영향만 빼며, 내 HP가 1이면 멈춘다 */
static void decide_clean_persona(Turn *t)
{
    const Snapshot *s = t->s;
    const int stalled = g_stall_level != STALL_NONE;
    int i;
    t->clean = !t->carrier && ((s->key_owner < 0 && s->turn >= CLEAN_START_TURN && t->alive_enemies > CLEAN_MAX_ENEMIES) ||
                               (s->key_owner >= 0 && s->turn >= HUNT_START_TURN));
    if (stalled && !t->carrier) t->clean = s->key_owner >= 0; /* 고착 깨기: 남이 든 열쇠는 쫓고, 바닥 열쇠는 청소 대신 줍기 */
    if (!t->clean) return;
    if (t->hp == 1 && !stalled) { t->clean = 0; return; }   /* 고착 깨기 중에는 HP 1이어도 소유자를 쫓는다 */
    if (s->key_owner >= 0) t->chase_target = s->key_owner;
    else {
        int best = 1000000;
        for (i = 0; i < PLAYER_COUNT; ++i) {
            int v;
            if (i == t->me || s->players[i].hp <= 0) continue;
            v = manhattan(s->players[i].pos.x, s->players[i].pos.y, t->pos.x, t->pos.y) - (s->players[i].hp == 1 ? CHASE_HP1_BONUS : 0);
            if (v < best) { best = v; t->chase_target = i; }
        }
    }
    if (t->chase_target >= 0)
        add_threat_area(s, s->players[t->chase_target].pos.x, s->players[t->chase_target].pos.y, -1, t->danger);
}

/* 출구 접근 칸(출구 상하좌우 바닥) 중 lone 이 서 있지 않고 위험 없는 칸이 있나 */
static int exit_approach_open(const Turn *t, int lone)
{
    const Snapshot *s = t->s;
    int d;
    for (d = 0; d < DIR_COUNT; ++d) {
        const int nx = s->exit.x + DX[d], ny = s->exit.y + DY[d];
        if (!is_floor(s, nx, ny)) continue;
        if (s->players[lone].pos.x == nx && s->players[lone].pos.y == ny) continue;
        if (t->danger[ny][nx] == 0) return 1;
    }
    return 0;
}

/* 1대1 결판: 남은 적이 HP 1 하나뿐이고 내가 HP 2일 때.
   - 열쇠가 바닥이면 줍기 전에 그 적부터 쓰러뜨린다(청소). 쓰러뜨리면 평소대로 줍고 나간다.
   - 열쇠를 든 채 출구 접근 칸이 모두 그 적의 공격 범위면, 열쇠를 든 동안은 공격할 수 없으므로
     적에게서 가장 먼 옆 칸에 열쇠를 내려놓는다(버리기 명령을 돌려준다). 그 밖에는 -1 */
static int lone_duel(Turn *t)
{
    const Snapshot *s = t->s;
    int lone = -1, i, d, best_dist = -1, best_dir = -1;
    Position enemy;
    if (t->alive_enemies != 1 || t->hp != MAX_HP) return -1;
    for (i = 0; i < PLAYER_COUNT; ++i) if (i != t->me && s->players[i].hp > 0) lone = i;
    if (lone < 0 || s->players[lone].hp != 1) return -1;
    enemy = s->players[lone].pos;
    if (!t->carrier && s->key_owner < 0) {
        t->clean = 1; t->finish = 1; t->chase_target = lone;
        memset(t->danger, 0, sizeof(t->danger));
        return -1;
    }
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

#if SL_GUARD_CLEAR
/* 출구를 칠 수 있는 칸(출구 체비쇼프 1)에 선 열쇠 없는 적 */
static int on_exit_guard_cell(const Snapshot *s, int j)
{
    return j != s->self && j != s->key_owner && is_active(s, j) &&
           abs(s->players[j].pos.x - s->exit.x) <= 1 && abs(s->players[j].pos.y - s->exit.y) <= 1;
}

/* 붙지 않을 지킴이: 충전이 우리 이상. H(SL_LATE_CLEAR): 아무도 못 나간 채 LATE_CLEAR_TURN 이 지나면 우리보다 많을 때만 */
static int guard_too_strong(const Snapshot *s, int j)
{
    int late = 0;
#if SL_LATE_CLEAR
    int i;
    late = s->turn >= LATE_CLEAR_TURN;
    for (i = 0; i < PLAYER_COUNT; ++i) if (s->players[i].rank) late = 0;
#endif
    if (late && g_charge[j] == g_charge[s->self]) SLF(128);
    return g_charge[j] + 1 - late > g_charge[s->self];
}

/* 지킴이 연속 턴 수 갱신(메모 꼬리 GD 가 바로 지난 턴 것일 때만 이어 센다) */
static void guard_update(const Snapshot *s)
{
    int j;
    for (j = 0; j < PLAYER_COUNT; ++j)
        g_gd[j] = on_exit_guard_cell(s, j) ? (g_gd_turn == s->turn - 1 ? g_gd[j] + 1 : 1) : 0;
}

/* 우리 HP 2·열쇠 없음, 오래 선 지킴이 중 충전이 우리보다 낮은 가장 가까운 적을 쫓는다(청소 장치를 그대로 쓴다) */
static void decide_guard_clear(Turn *t)
{
    const Snapshot *s = t->s;
    int j, best = UNREACHABLE;
    if (t->clean && t->chase_target >= 0 && s->key_owner < 0 && on_exit_guard_cell(s, t->chase_target) &&
        guard_too_strong(s, t->chase_target)) { /* 청소가 맞받아칠 지킴이를 쫓으면 청소를 끈다 */
        add_threat_area(s, s->players[t->chase_target].pos.x, s->players[t->chase_target].pos.y, +1, t->danger);
        t->clean = 0; t->chase_target = -1;
    }
    if (t->clean || t->carrier || t->hp != MAX_HP) return;
    for (j = 0; j < PLAYER_COUNT; ++j) {
        const int d = manhattan(s->players[j].pos.x, s->players[j].pos.y, t->pos.x, t->pos.y);
        if (!on_exit_guard_cell(s, j) || g_gd[j] < GUARD_LONG_TURNS || guard_too_strong(s, j) || d >= best) continue;
        best = d; t->chase_target = j;
    }
    if (t->chase_target < 0) return;
    t->clean = t->guard_clear = 1; SLF(2);
    add_threat_area(s, s->players[t->chase_target].pos.x, s->players[t->chase_target].pos.y, -1, t->danger);
}
#endif

#if SL_KEY_HOLD
/* 바닥 열쇠가 막다른 칸(바닥 이웃 1개 이하)이고, 열쇠→출구 최단 길 첫 HOLD_PATH_STEPS 칸 옆(체비쇼프 1)에 무장 적이 2명 이상이면
   그 길 밖 칸(HOLD_PATH_STEPS+2 번째)을 out 에 주고 1 */
static int key_hold(const Turn *t, int *ox, int *oy)
{
    const Snapshot *s = t->s;
    int x = s->key.x, y = s->key.y, d, j, k, n = 0, px[HOLD_PATH_STEPS + 3], py[HOLD_PATH_STEPS + 3];
    if (s->key_owner >= 0) return 0;
    for (d = 0; d < DIR_COUNT; ++d) n += is_floor(s, x + DX[d], y + DY[d]);
    if (n > 1 || t->dist_exit[y][x] >= UNREACHABLE) return 0;
    for (k = 1; k <= HOLD_PATH_STEPS + 2; ++k) {
        for (d = 0; d < DIR_COUNT; ++d)
            if (is_floor(s, x + DX[d], y + DY[d]) && t->dist_exit[y + DY[d]][x + DX[d]] == t->dist_exit[y][x] - 1) break;
        if (d == DIR_COUNT) return 0; /* 출구에 너무 가깝다 */
        px[k] = x += DX[d]; py[k] = y += DY[d];
    }
    for (n = 0, j = 0; j < PLAYER_COUNT; ++j) {
        if (j == t->me || !is_active(s, j) || !is_armed(j)) continue;
        for (k = 1; k <= HOLD_PATH_STEPS; ++k)
            if (abs(s->players[j].pos.x - px[k]) <= 1 && abs(s->players[j].pos.y - py[k]) <= 1) { ++n; break; }
    }
    if (n < HOLD_MIN_ENEMIES) return 0;
    *ox = px[HOLD_PATH_STEPS + 2]; *oy = py[HOLD_PATH_STEPS + 2];
    return 1;
}
#endif

/* --- 이번 턴 목표 칸 --- */

/* 열쇠 기준점(들었으면 출구, 바닥이면 열쇠, 남이 들었으면 소유자)·나·출구에서의 거리표 */
static void build_distance_maps(Turn *t)
{
    const Snapshot *s = t->s;
    Position anchor;
    if (t->carrier) anchor = s->exit;
    else if (s->key_owner < 0) anchor = s->key;
    else anchor = s->players[s->key_owner].pos;
    bfs_fill(s, anchor.x, anchor.y, t->carrier, t->dist_key);
    bfs_fill(s, t->pos.x, t->pos.y, t->carrier, t->dist_me);
    bfs_fill(s, s->exit.x, s->exit.y, t->carrier, t->dist_exit);
}

/* 경비 자리: 출구 접근 칸을 공격 부채꼴로 가장 많이 덮는 칸(접근 칸 2점, 출구 1점, 접근 칸 위에 서면 길을 막아 2점 더) */
static int find_guard_spot(const Turn *t, int *gx, int *gy)
{
    const Snapshot *s = t->s;
    int x, y, d, k, best = 0;
    *gx = *gy = -1;
    for (y = 0; y < s->size; ++y) for (x = 0; x < s->size; ++x) {
        int blocks;
        if (s->terrain[y][x] != ' ' || t->dist_me[y][x] >= UNREACHABLE || other_player_at(s, t->me, x, y)) continue;
        blocks = manhattan(x, y, s->exit.x, s->exit.y) == 1;
        for (d = 0; d < DIR_COUNT; ++d) {
            int cover = blocks * 2;
            for (k = -1; k <= 1; ++k) {
                const int ax = x + DX[d] + (d < 2 ? k : 0), ay = y + DY[d] + (d < 2 ? 0 : k);
                if (!not_wall(s, ax, ay)) continue;
                if (ax == s->exit.x && ay == s->exit.y) cover += 1;
                else if (manhattan(ax, ay, s->exit.x, s->exit.y) == 1) cover += 2;
            }
            if (cover > best) { best = cover; *gx = x; *gy = y; }
        }
    }
    return *gx >= 0;
}

/* 소유자가 들어올 접근 칸 a 와 출구를 한 번의 부채꼴로 함께 덮는 칸(a·출구 옆 4곳) 중
   소유자가 a 에 닿기 전에 도착할 수 있는 가장 가까운 칸 (HP 2 소유자를 두 번 쳐서 죽이기 위함) */
static int find_flank_cell(const Turn *t, int *tx, int *ty)
{
    const Snapshot *s = t->s;
    int d, q, ax = -1, ay = -1, a_dist = UNREACHABLE, best = UNREACHABLE, found = 0;
    int cand_x[4], cand_y[4], ux, uy;
    for (d = 0; d < DIR_COUNT; ++d) {
        const int nx = s->exit.x + DX[d], ny = s->exit.y + DY[d];
        if (!is_floor(s, nx, ny)) continue;
        if (t->dist_key[ny][nx] < a_dist) { a_dist = t->dist_key[ny][nx]; ax = nx; ay = ny; }
    }
    if (ax < 0 || a_dist >= UNREACHABLE) return 0;
    ux = s->exit.x - ax; uy = s->exit.y - ay;
    cand_x[0] = ax + uy; cand_y[0] = ay + ux; cand_x[1] = ax - uy; cand_y[1] = ay - ux;
    cand_x[2] = s->exit.x + uy; cand_y[2] = s->exit.y + ux; cand_x[3] = s->exit.x - uy; cand_y[3] = s->exit.y - ux;
    for (q = 0; q < 4; ++q) {
        const int cx = cand_x[q], cy = cand_y[q];
        if (!is_floor(s, cx, cy)) continue;
        if (t->dist_me[cy][cx] > a_dist - 1 || t->dist_me[cy][cx] >= best) continue;
        if (other_player_at(s, t->me, cx, cy)) continue;
        best = t->dist_me[cy][cx]; *tx = cx; *ty = cy; found = 1;
    }
    return found;
}

/* 요격: 소유자는 출구 거리가 1씩 줄어드는 칸으로 간다고 보고, step 번째 칸을 칠 수 있는(8방향 이웃) 칸에
   step-1 턴 안에 도착할 수 있으면 그중 가장 가까운 칸 */
static int find_intercept_cell(const Turn *t, Position owner, int owner_exit_dist, int *tx, int *ty)
{
    const Snapshot *s = t->s;
    int step, d, ax, ay, found = 0;
    for (step = 1; !found && step <= owner_exit_dist && step < MAP_MAX * MAP_MAX; ++step) {
        int moved = 0, best = 1000000;
        for (d = 0; d < DIR_COUNT && !moved; ++d) {
            const int nx = owner.x + DX[d], ny = owner.y + DY[d];
            if (!in_map(s, nx, ny) || t->dist_exit[ny][nx] != t->dist_exit[owner.y][owner.x] - 1) continue;
            owner.x = nx; owner.y = ny; moved = 1;
        }
        if (!moved) break;
        for (ay = owner.y - 1; ay <= owner.y + 1; ++ay) for (ax = owner.x - 1; ax <= owner.x + 1; ++ax) {
            if (!in_map(s, ax, ay) || (ax == owner.x && ay == owner.y)) continue;
            if (s->terrain[ay][ax] != ' ' || t->dist_me[ay][ax] > step - 1 || t->dist_me[ay][ax] >= best) continue;
            best = t->dist_me[ay][ax]; *tx = ax; *ty = ay; found = 1;
        }
    }
    return found;
}

#if SL_AMBUSH
/* 외길 매복: 소유자가 쓸 출구 접근 칸이 1칸 길목(출구 말고 바닥 이웃 1개)이고 우리가 먼저 닿으면 그 칸. 소유자는 못 치므로
   길목에 서면 막고, 들어오는 칸을 부채꼴로 친다(점수표 score_attack). 충전 2 미만·길목 옆 무장 적이면 0 */
static int find_ambush_cell(const Turn *t, int *tx, int *ty)
{
    const Snapshot *s = t->s;
    int d, q, j, ax = -1, ay = -1, a_dist = UNREACHABLE;
    if (g_charge[t->me] < AMBUSH_MIN_CHARGE) return 0;
    for (d = 0; d < DIR_COUNT; ++d) {
        const int nx = s->exit.x + DX[d], ny = s->exit.y + DY[d];
        if (is_floor(s, nx, ny) && t->dist_key[ny][nx] < a_dist) { a_dist = t->dist_key[ny][nx]; ax = nx; ay = ny; }
    }
    if (ax < 0 || a_dist < 1 || a_dist >= UNREACHABLE || t->dist_me[ay][ax] >= a_dist) return 0;
    for (q = 0, d = 0; d < DIR_COUNT; ++d) q += is_floor(s, ax + DX[d], ay + DY[d]);
    if (q != 1) return 0;
    for (j = 0; j < PLAYER_COUNT; ++j)
        if (j != t->me && j != s->key_owner && is_active(s, j) && is_armed(j) &&
            abs(s->players[j].pos.x - ax) <= AMBUSH_GUARD_RANGE && abs(s->players[j].pos.y - ay) <= AMBUSH_GUARD_RANGE) return 0;
    *tx = ax; *ty = ay;
    return 1;
}
#endif

/* 남이 열쇠를 들었다: (외길 매복) → 접근 칸·출구 협공 칸 → 제때 닿는 경비 자리 → 예측 경로 요격 → 경비 자리 → 소유자 직접 */
static void target_against_owner(Turn *t, int has_guard, int gx, int gy)
{
    const Position owner = t->s->players[t->s->key_owner].pos;
    const int owner_exit_dist = t->dist_exit[owner.y][owner.x];
#if SL_AMBUSH
    if (find_ambush_cell(t, &t->tx, &t->ty)) { SLF(1); return; }
#endif
    if (find_flank_cell(t, &t->tx, &t->ty)) return;
    if (has_guard && t->dist_me[gy][gx] <= owner_exit_dist - 2) { t->tx = gx; t->ty = gy; return; }
    if (find_intercept_cell(t, owner, owner_exit_dist, &t->tx, &t->ty)) return;
    if (has_guard) { t->tx = gx; t->ty = gy; }
    else { t->tx = owner.x; t->ty = owner.y; }
}

/* 청소 중 목표: 소유자가 있으면 소유자, 아니면 가장 가까운 적(BFS, HP 1이면 2칸 가까운 것으로 친다) */
static void target_for_clean(Turn *t)
{
    const Snapshot *s = t->s;
    int i, best = 1000000;
    if (s->key_owner >= 0) { t->tx = s->players[s->key_owner].pos.x; t->ty = s->players[s->key_owner].pos.y; return; }
    for (i = 0; i < PLAYER_COUNT; ++i) {
        int v;
        if (i == t->me || s->players[i].hp <= 0) continue;
        v = t->dist_me[s->players[i].pos.y][s->players[i].pos.x];
        if (v >= UNREACHABLE) continue;
        v -= s->players[i].hp == 1 ? CHASE_HP1_BONUS : 0;
        if (v < best) { best = v; t->tx = s->players[i].pos.x; t->ty = s->players[i].pos.y; }
    }
}

/* 목표(출구 경비 점수표): 들었으면 출구, 바닥이면 열쇠(경쟁에서 확실히 지면 경비 자리), 남이 들었으면 경비·요격 */
static void choose_target(Turn *t)
{
    const Snapshot *s = t->s;
    int gx = -1, gy = -1, has_guard = 0, i;
    if (!t->carrier) has_guard = find_guard_spot(t, &gx, &gy);
    if (t->carrier) { t->tx = s->exit.x; t->ty = s->exit.y; }
    else if (s->key_owner < 0) {
        const int my_dist = t->dist_key[t->pos.y][t->pos.x];
        int enemy_min = 1000000;
        for (i = 0; i < PLAYER_COUNT; ++i)
            if (i != t->me && s->players[i].hp > 0 && t->dist_key[s->players[i].pos.y][s->players[i].pos.x] < enemy_min)
                enemy_min = t->dist_key[s->players[i].pos.y][s->players[i].pos.x];
        t->tx = s->key.x; t->ty = s->key.y;
        /* 게임이 길어질수록 여유를 늘려 적극적으로 줍는다. 고착 깨기 중에는 경비하지 않는다 */
        if (my_dist > enemy_min + s->turn / LATE_TURNS_PER_MARGIN && has_guard && g_stall_level == STALL_NONE) { t->tx = gx; t->ty = gy; }
#if SL_KEY_HOLD
        { int hx, hy; if ((t->hold = key_hold(t, &hx, &hy)) != 0) { t->tx = hx; t->ty = hy; SLF(4); } }
        if (t->hold && t->clean && !t->guard_clear) { /* 보류 중에는 주머니 안 적을 쫓아 들어가지 않는다 */
            if (t->chase_target >= 0) add_threat_area(s, s->players[t->chase_target].pos.x, s->players[t->chase_target].pos.y, +1, t->danger);
            t->clean = 0; t->chase_target = -1;
        }
#endif
    } else target_against_owner(t, has_guard, gx, gy);
    if (t->clean) target_for_clean(t);
#if SL_GUARD_CLEAR
    if (t->guard_clear) { t->tx = s->players[t->chase_target].pos.x; t->ty = s->players[t->chase_target].pos.y; }
#endif
}

/* --- 경로 비용과 점수표 --- */

#if SL_EXIT_WAIT
/* HP 1 소유자에게 출구 칸이 이번 턴 맞을 수 있는 칸인가(출구 체비쇼프 1 에 무장 적). 코어는 사망을 탈출보다 먼저 판정한다 */
static int exit_guarded(const Turn *t)
{
    const Snapshot *s = t->s;
    int j;
    if (t->hp != 1) return 0;
    for (j = 0; j < PLAYER_COUNT; ++j)
        if (j != t->me && is_active(t->s, j) && is_armed(j) &&
            abs(s->players[j].pos.x - s->exit.x) <= 1 && abs(s->players[j].pos.y - s->exit.y) <= 1) { SLF(8); return 1; }
    return 0;
}
#endif

/* 열쇠를 들고 출구 옆이면 바로 들어간다. HP 1이고 출구 칸이 공격 범위면 맞아 죽을 수 있지만(사망 판정이 승리보다 먼저)
   위험 때 멈추면 시뮬 승률이 더 낮았다(73.1% → 72.0%) */
static int exit_entry_move(const Turn *t)
{
    const Snapshot *s = t->s;
    int d;
    if (!t->carrier) return -1;
#if SL_EXIT_WAIT
    if (exit_guarded(t)) return -1;
#endif
    for (d = 0; d < DIR_COUNT; ++d) {
        const int nx = t->pos.x + DX[d], ny = t->pos.y + DY[d];
        if (walkable(s, nx, ny, 1) && s->terrain[ny][nx] == 'E' && !other_player_at(s, t->me, nx, ny)) return d;
    }
    return -1;
}

/* 지금 칸과 이웃 4칸에서 목표까지의 A* 비용(점수표가 쓰는 값은 이 다섯 개뿐) */
static void fill_astar_costs(Turn *t)
{
    const Snapshot *s = t->s;
    int reach[PLAYER_COUNT][MAP_MAX][MAP_MAX], x, y, d;
    enemy_reach(s, t->me, reach);
    for (y = 0; y < MAP_MAX; ++y) for (x = 0; x < MAP_MAX; ++x) t->cost[y][x] = UNREACHABLE;
    t->cost[t->pos.y][t->pos.x] = astar_cost(s, t->pos.x, t->pos.y, 0, t->tx, t->ty, t->carrier, t->danger, reach);
    for (d = 0; d < DIR_COUNT; ++d) {
        const int nx = t->pos.x + DX[d], ny = t->pos.y + DY[d];
        if (!walkable(s, nx, ny, t->carrier)) continue;
        t->cost[ny][nx] = astar_cost(s, nx, ny, 1, t->tx, t->ty, t->carrier, t->danger, reach);
    }
}

/* 이동: 목표 쪽 A* 비용 감소, 충전 채우기, 옆 사람(충돌) 감점, 고착 깨기 중 재방문 감점 */
static int score_move(const Turn *t, int nx, int ny)
{
    const Snapshot *s = t->s;
    int j, crowd = 0, score = 0;
    if (!walkable(s, nx, ny, t->carrier)) return NO_SCORE;
#if SL_EXIT_WAIT
    if (s->terrain[ny][nx] == 'E' && exit_guarded(t)) return NO_SCORE;
#endif
    for (j = 0; j < PLAYER_COUNT; ++j) {
        if (j == t->me || s->players[j].hp <= 0) continue;
        if (s->players[j].pos.x == nx && s->players[j].pos.y == ny) return NO_SCORE; /* 남이 서 있는 칸 */
        if (manhattan(s->players[j].pos.x, s->players[j].pos.y, nx, ny) == 1 && !(t->clean && j == t->chase_target)) ++crowd;
    }
    score -= crowd * (t->hp == 1 ? CROWD_PENALTY_HP1 : CROWD_PENALTY_HP2);
    score += move_charge_gain(g_charge[t->me]); /* 기다리는 동안 충전을 채운다 */
    if (g_stall_level != STALL_NONE) score -= g_recent_visits[ny][nx] * STALL_REVISIT_PENALTY;
    if (t->cost[ny][nx] < UNREACHABLE)
        score += (t->cost[t->pos.y][t->pos.x] - t->cost[ny][nx]) * (t->clean ? MOVE_STEP_SCORE * CLEAN_MOVE_MULT : MOVE_STEP_SCORE);
    return score;
}

/* 줍기: 경쟁 없으면 최우선, 경쟁 줍기도 시도(실패해도 피해 1, 성공하면 열쇠. HP 1에서 막으면 승률이 63%로 폭락) */
static int score_pick(const Turn *t, int dir)
{
    const Snapshot *s = t->s;
    int j, contest = 0;
    if (t->finish) return NO_SCORE;
#if SL_KEY_HOLD
    if (t->hold) return NO_SCORE;
#endif
    if (s->key_owner != -1 || t->pos.x + DX[dir] != s->key.x || t->pos.y + DY[dir] != s->key.y) return NO_SCORE;
    for (j = 0; j < PLAYER_COUNT; ++j) {
        int dist;
        if (j == t->me || s->players[j].hp <= 0) continue;
        dist = manhattan(s->players[j].pos.x, s->players[j].pos.y, s->key.x, s->key.y);
        if (t->clean && dist <= CLEAN_KEY_SAFE_DIST) return NO_SCORE; /* 청소 중에는 열쇠 근처에 적이 있으면 줍지 않는다 */
        if (dist == 1) ++contest;
    }
    return (contest ? PICK_CONTESTED_SCORE : PICK_SCORE) + move_charge_gain(g_charge[t->me]);
}

/* 공격: 각 적이 갈 수 있는 위치(제자리 + 이동 4곳) 중 부채꼴에 들어가는 비율만큼 가치. hits_owner: 소유자가 부채꼴 안에 들 수 있나 */
static int score_attack(const Turn *t, int dir, int *hits_owner)
{
    const Snapshot *s = t->s;
    int j, d, m, score = 0;
    for (j = 0; j < PLAYER_COUNT; ++j) {
        const Position e = s->players[j].pos;
        int px[5], py[5], n = 0, covered = 0, weight_sum = 0, value;
        if (j == t->me || s->players[j].hp <= 0) continue;
        if (abs(e.x - t->pos.x) > ATTACK_CONSIDER_RANGE || abs(e.y - t->pos.y) > ATTACK_CONSIDER_RANGE) continue;
#if SL_GUARD_CLEAR
        if (on_exit_guard_cell(s, j) && guard_too_strong(s, j)) { SLF(2); continue; } /* 맞받아칠 충전이 같거나 많은 지킴이와는 맞바꾸지 않는다 */
#endif
        px[n] = e.x; py[n++] = e.y;
        for (d = 0; d < DIR_COUNT; ++d) {
            const int ex = e.x + DX[d], ey = e.y + DY[d];
            if (!walkable(s, ex, ey, s->key_owner == j) || (ex == t->pos.x && ey == t->pos.y)) continue;
            px[n] = ex; py[n++] = ey;
        }
        for (m = 0; m < n; ++m) {
            const int w = (j == s->key_owner && px[m] == s->exit.x && py[m] == s->exit.y) ? OWNER_EXIT_WEIGHT : 1;
            weight_sum += w;
            if (in_attack_fan(t->pos.x, t->pos.y, dir, px[m], py[m])) covered += w;
        }
        value = s->players[j].hp == 1 ? HIT_VALUE_HP1 : HIT_VALUE_HP2;
        if (j == s->key_owner) { value *= KEY_OWNER_HIT_MULT; if (covered) *hits_owner = 1; }
        score += value * covered / weight_sum;
    }
    return score - attack_charge_cost(g_charge[t->me]);
}

/* 도착(또는 제자리) 칸의 피격 위험 감점 */
static int risk_penalty(const Turn *t, int x, int y)
{
    const int risk = t->danger[y][x];
    int penalty;
    if (!risk) return 0;
    penalty = (t->hp == 1 ? RISK_PENALTY_HP1 : RISK_PENALTY_HP2) * (t->carrier ? CARRY_RISK_FACTOR : 1) + RISK_PENALTY_STEP * (risk - 1);
    if (g_stall_level != STALL_NONE && t->hp == MAX_HP) penalty /= 4; /* 고착 깨기: HP 2면 한 대 맞을 각오 */
    else if (g_clock_risk) penalty /= 2;
    return penalty;
}

/* 이동 4·공격 4·줍기 4 점수표. 낼 수 없는 행동은 NO_SCORE. 1등 행동을 돌려준다 */
static int score_actions(const Turn *t, int scores[ACTION_COUNT])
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
        default: /* 열쇠를 든 동안은 공격이 안 되고, 충전 0이면 자해라 후보에서 뺀다 */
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

#if SL_SAT2
/* 행동 k 뒤 우리 칸을 이번 턴 칠 수 있는 적(무장, 체비쇼프 1) + 이동이면 그 칸으로 들어올 수 있는 적(맨해튼 1, 같은 칸 충돌) 수.
   충전 크기는 안 센다: 충전 1 적은 공격 대신 다가와 충돌시키는 일이 많았다(장면 E4) */
static int threats_at(const Turn *t, int k)
{
    const Snapshot *s = t->s;
    const int moved = kind_of(k) == KIND_MOVE;
    const int x = t->pos.x + (moved ? DX[dir_of(k)] : 0), y = t->pos.y + (moved ? DY[dir_of(k)] : 0);
    int j, n = 0;
    for (j = 0; j < PLAYER_COUNT; ++j) {
        const Position e = s->players[j].pos;
        if (j == t->me || !is_active(s, j)) continue;
        if ((j != s->key_owner && is_armed(j) && abs(e.x - x) <= 1 && abs(e.y - y) <= 1) || (moved && manhattan(e.x, e.y, x, y) == 1)) ++n;
    }
    return n;
}
#endif

/* 미니맥스 거르기: 최선 값보다 g_slack 넘게 나쁜 행동(맞아 죽거나 열쇠를 뺏기는 수)을 빼고 점수표 1등 */
static int minimax_filter(const Turn *t, const int scores[ACTION_COUNT], int best)
{
    int values[ACTION_COUNT], k, vmax = SEARCH_MIN_SCORE, filtered = -1, filtered_score = NO_SCORE;
    search_root(t->s, t->me, t->tx, t->ty, values);
    for (k = 0; k < ACTION_COUNT; ++k) if (scores[k] > NO_SCORE && values[k] > vmax) vmax = values[k];
    for (k = 0; k < ACTION_COUNT; ++k)
        if (scores[k] > NO_SCORE && values[k] >= vmax - g_slack && scores[k] > filtered_score) { filtered_score = scores[k]; filtered = k; }
#if SL_SAT2
    if (vmax <= -EVAL_DEATH) { SLF(16); /* 포화: 최악 가정으로는 못 가른다 */
        int fewest = PLAYER_COUNT + 1;
        for (k = 0; k < ACTION_COUNT; ++k) {
            int n;
            if (scores[k] <= NO_SCORE) continue;
            n = threats_at(t, k);
            if (n < fewest || (n == fewest && scores[k] > filtered_score)) { fewest = n; filtered_score = scores[k]; filtered = k; }
        }
    }
#endif
#ifdef SL_DEBUG /* 장면 루프 디버그: 목표·점수표·미니맥스 값 */
    printf("  target(%d,%d) stall%d clean%d\n", t->tx, t->ty, g_stall_level, t->clean);
    for (k = 0; k < ACTION_COUNT; ++k) if (scores[k] > NO_SCORE) printf("  act%-2d score %6d mm %8d\n", k, scores[k], values[k]);
#endif
    return filtered >= 0 ? filtered : best;
}

/* 남은 후보가 막힌 공격뿐이면 자해 대신 갈 수 있는 이동 */
static int avoid_blocked_attack(const Turn *t, int best)
{
    int d;
    if (kind_of(best) != KIND_ATTACK || !(t->carrier || !can_attack(g_charge[t->me]))) return best;
    for (d = 0; d < DIR_COUNT; ++d) {
        const int nx = t->pos.x + DX[d], ny = t->pos.y + DY[d];
        if (is_floor(t->s, nx, ny) && !other_player_at(t->s, t->me, nx, ny)) return d;
    }
    return best;
}

static void init_turn(Turn *t, const Snapshot *s)
{
    int i;
    t->s = s;
    t->me = s->self;
    t->hp = s->players[t->me].hp;
    t->pos = s->players[t->me].pos;
    t->carrier = s->key_owner == t->me;
    t->alive_enemies = 0;
    for (i = 0; i < PLAYER_COUNT; ++i) if (i != t->me && s->players[i].hp > 0) ++t->alive_enemies;
    t->clean = 0; t->chase_target = -1; t->finish = 0; t->guard_clear = 0; t->hold = 0;
    t->tx = t->pos.x; t->ty = t->pos.y;
}

static Command choose_command(const Snapshot *s)
{
    Turn t;
    int scores[ACTION_COUNT], command;
    init_turn(&t, s);
#if DRAW_RUSH
    if (draw_rush_due(s)) g_stall_level = STALL_DIRECT; /* 직행 재사용. 버리기(교착 돌파)는 하지 않는다 */
    else
#endif
    {
#if KEYROOM_BREAK
        if ((command = keyroom_break(s)) >= 0) return (Command)command;
#endif
#if SAFE_HUNT
        if ((command = safe_hunt(s)) >= 0) return (Command)command;
#endif
#if CARRIER_APPROACH
        if ((command = carrier_approach(s)) >= 0) return (Command)command;
#endif
    }
    if (g_stall_level == STALL_DIRECT && (command = stall_direct_move(s)) >= 0) return (Command)command;

    build_danger_map(&t);
    decide_clean_persona(&t);
#if SL_GUARD_CLEAR
    decide_guard_clear(&t);
#endif
    if ((command = lone_duel(&t)) >= 0) return (Command)command;

    build_distance_maps(&t);
    choose_target(&t);
    if (t.carrier) { /* 최악 가정에서도 살아서 들어가는 경로가 있으면 그대로 간다 */
        int reach[PLAYER_COUNT][MAP_MAX][MAP_MAX];
        enemy_reach(s, t.me, reach);
        if ((command = safe_path_first_step(s, t.me, reach)) >= 0) return (Command)command;
    }
    if ((command = exit_entry_move(&t)) >= 0) return (Command)command;

    fill_astar_costs(&t);
    command = score_actions(&t, scores);
    command = minimax_filter(&t, scores, command);
    return (Command)avoid_blocked_attack(&t, command);
}

/* ================================ 10. 진입점 ================================ */

/* 화면에 보일 팀 이름(FinalExam01부터 필수, UTF-8 63바이트 이하) */
char player0_name[PLAYER_NAME_BYTES] = u8"3인분";

Command player0_choose_command(const char *state_path)
{
    Snapshot snapshot;
    FILE *file;
    int read_ok, i;
    Command command;
    timer_start();
#if SL_LOG
    g_slf = 0;
#endif
    if (fopen_s(&file, state_path, "r") != 0) return COMMAND_ATTACK_UP; /* 상태를 못 읽으면 판단할 근거가 없다(기존 동작 유지) */
    read_ok = snapshot_read(file, &snapshot);
    fclose(file);
    if (!read_ok) return COMMAND_ATTACK_UP;
    for (i = 0; i < PLAYER_COUNT; ++i) g_charge[i] = snapshot.players[i].attack_charge;
#if SL_CARRY_ROUTE
    mark_exit_corridors(&snapshot);
#endif
    stall_update(&snapshot, state_path);
#if SL_GUARD_CLEAR
    guard_update(&snapshot);
#endif
#if CARRIER_APPROACH || HARMLESS
    if (g_memo_path[0]) ab_update(&snapshot);
#endif
#if KEYROOM_BREAK
    if (_snprintf_s(g_kb_path, sizeof(g_kb_path), _TRUNCATE, "%s" KB_SUFFIX, state_path) < 0) g_kb_path[0] = 0;
#endif
    command = choose_command(&snapshot);
    if (g_memo_path[0]) memo_save(g_memo_path, &g_memo);
#if SL_LOG
    { char lp[1100]; FILE *lf;
      if (_snprintf_s(lp, sizeof(lp), _TRUNCATE, "%s.sl", state_path) >= 0 && fopen_s(&lf, lp, "a") == 0) {
          fprintf(lf, "T %d ms %.0f f %u\n", snapshot.turn, elapsed_ms(), g_slf); fclose(lf); } }
#endif
    return command;
}

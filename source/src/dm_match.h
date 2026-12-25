// ============================================================================
// dm_match.h - TDM & FFA scoring, warmup/live/intermission lifecycle,
//              compact HudMsg scoreboard, top-3 summary, map rotation,
//              and self-contained battlefield cleanup.
// ============================================================================
#pragma once

#include "dm_offsets.h"

enum DMMatchPhase
{
    DM_PHASE_IDLE = 0,
    DM_PHASE_WARMUP = 1,
    DM_PHASE_LIVE = 2,
    DM_PHASE_ENDED = 3
};

struct DMScoreEntry
{
    int client;
    int kills;
    int deaths;
    int streak;
};

struct DMMatchState
{
    int   mode;
    int   phase;
    float phaseStartTime;
    float matchStartTime;
    int   teamScore[4];
    int   kills[INSDM_MAX_PLAYERS + 1];
    int   deaths[INSDM_MAX_PLAYERS + 1];
    int   streak[INSDM_MAX_PLAYERS + 1];
    int   winnerId;   // TDM: team (1/2/0=draw), FFA: client index (0=draw)
    int   winReason;  // 0=none, 1=scorelimit, 2=timelimit
};

// Pure testable scoring & win-condition logic
void DM_MatchStateInit(DMMatchState &st, int mode, float nowTime, float warmupSec);
void DM_MatchStateRebaseClock(DMMatchState &st, float nowTime);
void DM_MatchStateRecordKill(DMMatchState &st, int attacker, int victim,
                             int attackerTeam, int victimTeam);
int  DM_MatchStateEvaluateWin(DMMatchState &st, int maxClients,
                              int tdmLimit, int ffaLimit,
                              float nowTime, float timeLimitSec);
int  DM_MatchStateGetTopPlayers(const DMMatchState &st, int maxClients,
                                const bool *inGameMask,
                                DMScoreEntry *out, int maxOut);

#ifndef TESTING_NATIVE
void DM_MatchOnLevelInit(const char *mapName, int mode);
void DM_MatchReset(int mode, bool announce);
void DM_MatchOnClientDisconnect(int client);
void DM_MatchOnPlayerDeath(int attacker, int victim);
void DM_MatchTick();
bool DM_MatchIsEnded();
const DMMatchState &DM_MatchGetState();
void DM_MatchPrintScoreToClient(int clientOrZero);
void DM_CleanupBattlefieldNow();
#endif

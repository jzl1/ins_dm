// ============================================================================
// dm_match.cpp - Match lifecycle, scoring, HudMsg ticker, map rotation,
//                and self-contained dropped-weapon / ragdoll cleanup.
// ============================================================================
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dm_match.h"

#ifndef TESTING_NATIVE
#include "tier0/dbg.h"
#include "eiface.h"
#include "edict.h"
#include "iserverunknown.h"
#include "convar.h"
#include "icvar.h"
#include "dm_engine.h"
#include "dm_hooks.h"
#include "cfgvar.h"

extern CfgVar insdm_mode;
extern CfgVar insdm_scorelimit_tdm;
extern CfgVar insdm_scorelimit_ffa;
extern CfgVar insdm_timelimit;
extern CfgVar insdm_warmup_time;
extern CfgVar insdm_intermission_time;
extern CfgVar insdm_hud_scoreboard;
extern CfgVar insdm_scoreboard_kd;
extern CfgVar insdm_cleanup_weapons;
extern CfgVar insdm_cleanup_ragdolls;
extern CfgVar insdm_cleanup_interval;
extern CfgVar insdm_debug;
#endif

// ============================================================================
// Pure testable match state logic
// ============================================================================
void DM_MatchStateInit(DMMatchState &st, int mode, float nowTime, float warmupSec)
{
    memset(&st, 0, sizeof(st));
    st.mode = mode;
    st.phaseStartTime = nowTime;
    if (mode == DM_MODE_OFF)
    {
        st.phase = DM_PHASE_IDLE;
    }
    else if (warmupSec > 0.0f)
    {
        st.phase = DM_PHASE_WARMUP;
    }
    else
    {
        st.phase = DM_PHASE_LIVE;
        st.matchStartTime = nowTime;
    }
}

void DM_MatchStateRebaseClock(DMMatchState &st, float nowTime)
{
    st.phaseStartTime = nowTime;
    if (st.phase == DM_PHASE_LIVE)
        st.matchStartTime = nowTime;
}

void DM_MatchStateRecordKill(DMMatchState &st, int attacker, int victim,
                             int attackerTeam, int victimTeam)
{
    if (st.phase != DM_PHASE_LIVE) return;

    if (victim >= 1 && victim <= INSDM_MAX_PLAYERS)
    {
        st.deaths[victim]++;
        st.streak[victim] = 0;
    }

    if (attacker < 1 || attacker > INSDM_MAX_PLAYERS || attacker == victim)
        return;

    if (st.mode == DM_MODE_FFA)
    {
        st.kills[attacker]++;
        st.streak[attacker]++;
    }
    else if (st.mode == DM_MODE_TDM)
    {
        if (attackerTeam != victimTeam &&
            (attackerTeam == INS_TEAM_ONE || attackerTeam == INS_TEAM_TWO))
        {
            st.kills[attacker]++;
            st.streak[attacker]++;
            st.teamScore[attackerTeam]++;
        }
        else if (attackerTeam == victimTeam &&
                 (attackerTeam == INS_TEAM_ONE || attackerTeam == INS_TEAM_TWO))
        {
            if (st.teamScore[attackerTeam] > 0)
                st.teamScore[attackerTeam]--;
        }
    }
}

static bool ScoreEntryBetter(const DMScoreEntry &a, const DMScoreEntry &b)
{
    if (a.kills != b.kills) return a.kills > b.kills;
    if (a.deaths != b.deaths) return a.deaths < b.deaths;
    return a.client < b.client;
}

int DM_MatchStateGetTopPlayers(const DMMatchState &st, int maxClients,
                               const bool *inGameMask,
                               DMScoreEntry *out, int maxOut)
{
    if (!out || maxOut <= 0) return 0;
    if (maxClients > INSDM_MAX_PLAYERS) maxClients = INSDM_MAX_PLAYERS;

    DMScoreEntry tmp[INSDM_MAX_PLAYERS];
    int n = 0;
    for (int i = 1; i <= maxClients; i++)
    {
        if (inGameMask && !inGameMask[i]) continue;
        if (!inGameMask && st.kills[i] == 0 && st.deaths[i] == 0) continue;
        tmp[n].client = i;
        tmp[n].kills  = st.kills[i];
        tmp[n].deaths = st.deaths[i];
        tmp[n].streak = st.streak[i];
        n++;
    }
    for (int i = 1; i < n; i++)
    {
        DMScoreEntry key = tmp[i];
        int j = i - 1;
        while (j >= 0 && ScoreEntryBetter(key, tmp[j]))
        {
            tmp[j + 1] = tmp[j];
            j--;
        }
        tmp[j + 1] = key;
    }

    int take = (n < maxOut) ? n : maxOut;
    for (int i = 0; i < take; i++)
        out[i] = tmp[i];
    return take;
}

int DM_MatchStateEvaluateWin(DMMatchState &st, int maxClients,
                             int tdmLimit, int ffaLimit,
                             float nowTime, float timeLimitSec)
{
    if (st.phase != DM_PHASE_LIVE) return 0;
    if (maxClients > INSDM_MAX_PLAYERS) maxClients = INSDM_MAX_PLAYERS;

    // 1. Score limit check
    if (st.mode == DM_MODE_TDM && tdmLimit > 0)
    {
        if (st.teamScore[INS_TEAM_ONE] >= tdmLimit)
        {
            st.phase = DM_PHASE_ENDED;
            st.phaseStartTime = nowTime;
            st.winnerId = INS_TEAM_ONE;
            st.winReason = 1;
            return 1;
        }
        if (st.teamScore[INS_TEAM_TWO] >= tdmLimit)
        {
            st.phase = DM_PHASE_ENDED;
            st.phaseStartTime = nowTime;
            st.winnerId = INS_TEAM_TWO;
            st.winReason = 1;
            return 1;
        }
    }
    else if (st.mode == DM_MODE_FFA && ffaLimit > 0)
    {
        for (int i = 1; i <= maxClients; i++)
        {
            if (st.kills[i] >= ffaLimit)
            {
                st.phase = DM_PHASE_ENDED;
                st.phaseStartTime = nowTime;
                st.winnerId = i;
                st.winReason = 1;
                return 1;
            }
        }
    }

    // 2. Time limit check
    if (timeLimitSec > 0.0f && (nowTime - st.matchStartTime) >= timeLimitSec)
    {
        st.phase = DM_PHASE_ENDED;
        st.phaseStartTime = nowTime;
        st.winReason = 2;

        if (st.mode == DM_MODE_TDM)
        {
            if (st.teamScore[INS_TEAM_ONE] > st.teamScore[INS_TEAM_TWO])
                st.winnerId = INS_TEAM_ONE;
            else if (st.teamScore[INS_TEAM_TWO] > st.teamScore[INS_TEAM_ONE])
                st.winnerId = INS_TEAM_TWO;
            else
                st.winnerId = 0; // draw
        }
        else if (st.mode == DM_MODE_FFA)
        {
            int bestClient = 0;
            int bestKills = -1;
            int bestDeaths = 999999;
            for (int i = 1; i <= maxClients; i++)
            {
                if (st.kills[i] > bestKills ||
                    (st.kills[i] == bestKills && st.kills[i] > 0 && st.deaths[i] < bestDeaths))
                {
                    bestKills = st.kills[i];
                    bestDeaths = st.deaths[i];
                    bestClient = i;
                }
            }
            st.winnerId = (bestKills > 0) ? bestClient : 0;
        }
        return 2;
    }

    return 0;
}

// ============================================================================
// Engine-integrated match loop, HUD, map rotation & battlefield cleanup
// ============================================================================
#ifndef TESTING_NATIVE

static DMMatchState s_match;
static char         s_currentMap[64] = {0};
static char         s_szWinnerBanner[96] = {0};
static float        s_nextHudTime = 0.0f;
static float        s_nextCleanupTime = 0.0f;
static bool         s_mapChangeIssued = false;
static bool         s_scoreboardSyncDirty = false;
static bool         s_bNeedsFirstFrameClockSync = false;
static int          s_off_WeaponOwner = -1;

static void SyncAllPlayerScoreboardKD()
{
    if (!g_pGlobals || s_match.mode == DM_MODE_OFF || !insdm_scoreboard_kd.GetBool())
        return;

    int maxCli = g_pGlobals->maxClients;
    if (maxCli > INSDM_MAX_PLAYERS) maxCli = INSDM_MAX_PLAYERS;
    for (int i = 1; i <= maxCli; i++)
    {
        if (!DM_IsClientInGame(i)) continue;
        DM_SyncPlayerScoreboardKD(i, s_match.kills[i], s_match.deaths[i]);
    }
}

static bool IsSafeMapToken(const char *map)
{
    if (!map || !map[0]) return false;
    for (const char *p = map; *p; p++)
    {
        unsigned char c = (unsigned char)*p;
        if (c <= ' ' || c == '"' || c == ';' || c == '\\' || c == '/')
            return false;
    }
    return true;
}

static bool PickNextMap(char *outMap, size_t outSize)
{
    if (!outMap || outSize == 0) return false;
    outMap[0] = 0;

    // 1. Respect SourceMod sm_nextmap if loaded, valid, and not stuck on the current map
    if (g_pCVar)
    {
        ConVar *cvNext = g_pCVar->FindVar("sm_nextmap");
        if (cvNext)
        {
            const char *val = cvNext->GetString();
            if (IsSafeMapToken(val) &&
                (!s_currentMap[0] || _stricmp(val, s_currentMap) != 0) &&
                g_pEngine && g_pEngine->IsMapValid(val))
            {
                strncpy(outMap, val, outSize - 1);
                outMap[outSize - 1] = 0;
                return true;
            }
        }
    }

    // 2. Read <gamedir>/mapcycle.txt (advance to the map after s_currentMap)
    char gamedir[512];
    DM_GetGameDir(gamedir, sizeof(gamedir));
    if (gamedir[0])
    {
        char path[640];
        _snprintf(path, sizeof(path), "%s/mapcycle.txt", gamedir);
        path[sizeof(path) - 1] = 0;
        FILE *fp = fopen(path, "rb");
        if (fp)
        {
            char maps[64][64];
            int count = 0;
            char line[128];
            while (count < 64 && fgets(line, sizeof(line), fp))
            {
                char *s = line;
                while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
                if (!*s || (s[0] == '/' && s[1] == '/') || s[0] == '#') continue;
                char *end = s;
                while (*end && *end != ' ' && *end != '\t' && *end != '\r' && *end != '\n') end++;
                *end = 0;
                if (IsSafeMapToken(s) && (!g_pEngine || g_pEngine->IsMapValid(s)))
                {
                    strncpy(maps[count], s, 63);
                    maps[count][63] = 0;
                    count++;
                }
            }
            fclose(fp);

            if (count > 0)
            {
                int curIdx = -1;
                for (int i = 0; i < count; i++)
                {
                    if (_stricmp(maps[i], s_currentMap) == 0)
                    {
                        curIdx = i;
                        break;
                    }
                }
                int nextIdx = (curIdx >= 0) ? ((curIdx + 1) % count) : 0;
                strncpy(outMap, maps[nextIdx], outSize - 1);
                outMap[outSize - 1] = 0;
                return true;
            }
        }
    }

    // 3. Fallback: reload current map
    if (s_currentMap[0])
    {
        strncpy(outMap, s_currentMap, outSize - 1);
        outMap[outSize - 1] = 0;
        return true;
    }
    return false;
}

static void AnnounceMatchEnd()
{
    // Stop any queued respawns and refresh the HUD banner immediately on next tick
    DM_ClearAllRespawns();
    s_nextHudTime = 0.0f;

    char header[160];
    s_szWinnerBanner[0] = 0;
    if (s_match.mode == DM_MODE_TDM)
    {
        const char *n1 = DM_GetTeamDisplayName(INS_TEAM_ONE);
        const char *n2 = DM_GetTeamDisplayName(INS_TEAM_TWO);
        if (s_match.winnerId == INS_TEAM_ONE)
        {
            _snprintf(s_szWinnerBanner, sizeof(s_szWinnerBanner), "%s WIN! (%d - %d)",
                      n1, s_match.teamScore[INS_TEAM_ONE], s_match.teamScore[INS_TEAM_TWO]);
            _snprintf(header, sizeof(header), "[DM] %s", s_szWinnerBanner);
        }
        else if (s_match.winnerId == INS_TEAM_TWO)
        {
            _snprintf(s_szWinnerBanner, sizeof(s_szWinnerBanner), "%s WIN! (%d - %d)",
                      n2, s_match.teamScore[INS_TEAM_TWO], s_match.teamScore[INS_TEAM_ONE]);
            _snprintf(header, sizeof(header), "[DM] %s", s_szWinnerBanner);
        }
        else
        {
            _snprintf(s_szWinnerBanner, sizeof(s_szWinnerBanner), "MATCH DRAW! (%d - %d)",
                      s_match.teamScore[INS_TEAM_ONE], s_match.teamScore[INS_TEAM_TWO]);
            _snprintf(header, sizeof(header), "[DM] %s", s_szWinnerBanner);
        }
    }
    else
    {
        if (s_match.winnerId > 0)
        {
            _snprintf(s_szWinnerBanner, sizeof(s_szWinnerBanner), "%s WINS (%d kills)",
                      DM_GetPlayerName(s_match.winnerId), s_match.kills[s_match.winnerId]);
            _snprintf(header, sizeof(header), "[FFA] %s WINS with %d kills!",
                      DM_GetPlayerName(s_match.winnerId), s_match.kills[s_match.winnerId]);
        }
        else
        {
            _snprintf(s_szWinnerBanner, sizeof(s_szWinnerBanner), "MATCH DRAW!");
            _snprintf(header, sizeof(header), "[FFA] MATCH ENDED IN A DRAW!");
        }
    }
    s_szWinnerBanner[sizeof(s_szWinnerBanner) - 1] = 0;
    header[sizeof(header) - 1] = 0;
    DM_SendChat(0, header);
    DM_SendCenterText(0, header);

    // Top 3 summary
    bool mask[INSDM_MAX_PLAYERS + 1];
    memset(mask, 0, sizeof(mask));
    int maxCli = g_pGlobals ? g_pGlobals->maxClients : 0;
    if (maxCli > INSDM_MAX_PLAYERS) maxCli = INSDM_MAX_PLAYERS;
    for (int i = 1; i <= maxCli; i++)
        mask[i] = DM_IsClientInGame(i);

    DMScoreEntry top[3];
    int nTop = DM_MatchStateGetTopPlayers(s_match, maxCli, mask, top, 3);
    if (nTop > 0)
    {
        char line[192];
        int off = _snprintf(line, sizeof(line), "[DM] Top Players: ");
        for (int i = 0; i < nTop; i++)
        {
            off += _snprintf(line + off, (int)sizeof(line) - off, "%s#%d %s (%dK/%dD)",
                             (i > 0) ? " | " : "",
                             i + 1, DM_GetPlayerName(top[i].client),
                             top[i].kills, top[i].deaths);
        }
        line[sizeof(line) - 1] = 0;
        DM_SendChat(0, line);
    }
    Msg("%s\n", header);
}

static void SendShadowedHudBanner(int clientOrZero, float y, int r, int g, int b, const char *msg)
{
    if (!msg || !msg[0]) return;
    // Draw solid black drop-shadow on channel 3 first, then bright foreground on channel 4
    // (CHudMessage::Paint iterates slots in order with standard alpha blending).
    DM_SendHudMsg(clientOrZero, 3, -1.0f, y + 0.0028f, 0, 0, 0, 255, 0.0f, 0.0f, 1.6f, msg);
    DM_SendHudMsg(clientOrZero, 4, -1.0f, y,           r, g, b, 255, 0.0f, 0.0f, 1.6f, msg);
}

static void RefreshHudScoreboard()
{
    if (!insdm_hud_scoreboard.GetBool() || !g_pGlobals) return;
    float now = g_pGlobals->curtime;
    float timeLimSec = insdm_timelimit.GetFloat() * 60.0f;

    char timeBuf[24] = "";
    if (s_match.phase == DM_PHASE_LIVE && timeLimSec > 0.0f)
    {
        int rem = (int)(timeLimSec - (now - s_match.matchStartTime));
        if (rem < 0) rem = 0;
        _snprintf(timeBuf, sizeof(timeBuf), "   %02d:%02d", rem / 60, rem % 60);
    }

    int maxCli = g_pGlobals->maxClients;
    if (maxCli > INSDM_MAX_PLAYERS) maxCli = INSDM_MAX_PLAYERS;

    const float kBannerY = 0.045f; // Cleanly below Insurgency's top commander/timer bar

    if (s_match.phase == DM_PHASE_WARMUP)
    {
        int rem = (int)(insdm_warmup_time.GetFloat() - (now - s_match.phaseStartTime));
        if (rem < 0) rem = 0;
        char msg[160];
        _snprintf(msg, sizeof(msg), "[ DM WARMUP - %ds ]\nType !guns in chat for weapons", rem);
        msg[sizeof(msg) - 1] = 0;
        SendShadowedHudBanner(0, kBannerY, 255, 225, 45, msg);
        return;
    }

    if (s_match.phase == DM_PHASE_ENDED)
    {
        int rem = (int)(insdm_intermission_time.GetFloat() - (now - s_match.phaseStartTime));
        if (rem < 0) rem = 0;
        char msg[192];
        if (s_szWinnerBanner[0])
            _snprintf(msg, sizeof(msg), "[ MATCH COMPLETE ]\n%s  |  Next map in %ds", s_szWinnerBanner, rem);
        else
            _snprintf(msg, sizeof(msg), "[ MATCH COMPLETE ]\nNext map in %ds", rem);
        msg[sizeof(msg) - 1] = 0;
        SendShadowedHudBanner(0, kBannerY, 80, 255, 110, msg);
        return;
    }

    if (s_match.mode == DM_MODE_TDM)
    {
        const char *n1 = DM_GetTeamDisplayName(INS_TEAM_ONE);
        const char *n2 = DM_GetTeamDisplayName(INS_TEAM_TWO);
        int lim = insdm_scorelimit_tdm.GetInt();
        char goalBuf[24] = "";
        if (lim > 0)
            _snprintf(goalBuf, sizeof(goalBuf), "  (Goal: %d)", lim);

        for (int i = 1; i <= maxCli; i++)
        {
            if (!DM_IsClientInGame(i) || DM_IsClientBot(i)) continue;
            char msg[192];
            if (s_match.streak[i] >= 2)
            {
                _snprintf(msg, sizeof(msg),
                          "[ TDM ]  %s %d  -  %d %s%s%s\nYou: %dK / %dD  |  Streak: %d  |  !guns",
                          n1, s_match.teamScore[INS_TEAM_ONE],
                          s_match.teamScore[INS_TEAM_TWO], n2,
                          goalBuf, timeBuf,
                          s_match.kills[i], s_match.deaths[i], s_match.streak[i]);
            }
            else
            {
                _snprintf(msg, sizeof(msg),
                          "[ TDM ]  %s %d  -  %d %s%s%s\nYou: %dK / %dD   |   !guns",
                          n1, s_match.teamScore[INS_TEAM_ONE],
                          s_match.teamScore[INS_TEAM_TWO], n2,
                          goalBuf, timeBuf,
                          s_match.kills[i], s_match.deaths[i]);
            }
            msg[sizeof(msg) - 1] = 0;
            // Bright electric cyan pops cleanly over both sunlit sand and dark interiors
            SendShadowedHudBanner(i, kBannerY, 0, 245, 255, msg);
        }
    }
    else if (s_match.mode == DM_MODE_FFA)
    {
        bool mask[INSDM_MAX_PLAYERS + 1];
        memset(mask, 0, sizeof(mask));
        for (int i = 1; i <= maxCli; i++) mask[i] = DM_IsClientInGame(i);
        DMScoreEntry leader[1];
        int hasLeader = DM_MatchStateGetTopPlayers(s_match, maxCli, mask, leader, 1);
        int lim = insdm_scorelimit_ffa.GetInt();

        for (int i = 1; i <= maxCli; i++)
        {
            if (!DM_IsClientInGame(i) || DM_IsClientBot(i)) continue;
            char msg[192];
            if (hasLeader > 0)
            {
                if (s_match.streak[i] >= 2)
                {
                    _snprintf(msg, sizeof(msg),
                              "[ FREE-FOR-ALL ]  Leader: %s (%d/%d)%s\nYou: %dK / %dD  |  Streak: %d  |  !guns",
                              DM_GetPlayerName(leader[0].client), leader[0].kills, lim,
                              timeBuf, s_match.kills[i], s_match.deaths[i], s_match.streak[i]);
                }
                else
                {
                    _snprintf(msg, sizeof(msg),
                              "[ FREE-FOR-ALL ]  Leader: %s (%d/%d)%s\nYou: %dK / %dD   |   !guns",
                              DM_GetPlayerName(leader[0].client), leader[0].kills, lim,
                              timeBuf, s_match.kills[i], s_match.deaths[i]);
                }
            }
            else
            {
                _snprintf(msg, sizeof(msg),
                          "[ FREE-FOR-ALL ]  Shoot Everyone (Goal: %d)%s\nYou: %dK / %dD   |   !guns",
                          lim, timeBuf, s_match.kills[i], s_match.deaths[i]);
            }
            msg[sizeof(msg) - 1] = 0;
            // Bright lime-green distinguishes FFA clearly from TDM
            SendShadowedHudBanner(i, kBannerY, 90, 255, 110, msg);
        }
    }
}

void DM_CleanupBattlefieldNow()
{
    if (!g_pEngine) return;
    bool cleanWpns = insdm_cleanup_weapons.GetBool();
    bool cleanRags = insdm_cleanup_ragdolls.GetBool();
    if (!cleanWpns && !cleanRags) return;

    if (cleanWpns && s_off_WeaponOwner < 0)
        s_off_WeaponOwner = DM_FindSendPropOffset("CBaseCombatWeapon", "m_hOwnerEntity");

    int removedWpns = 0, removedRags = 0;
    int maxEnts = g_pEngine->GetEntityCount();
    for (int i = 1; i < maxEnts; i++)
    {
        edict_t *ed = g_pEngine->PEntityOfEntIndex(i);
        if (!ed || ed->IsFree()) continue;
        const char *cn = ed->GetClassName();
        if (!cn) continue;

        if (cleanRags && strcmp(cn, "ins_ragdoll") == 0)
        {
            IServerUnknown *unk = ed->GetUnknown();
            CBaseEntity *ent = unk ? unk->GetBaseEntity() : NULL;
            if (ent && DM_AcceptInput(ent, "Kill"))
                removedRags++;
        }
        else if (cleanWpns && strncmp(cn, "weapon_", 7) == 0 && s_off_WeaponOwner >= 0)
        {
            IServerUnknown *unk = ed->GetUnknown();
            CBaseEntity *ent = unk ? unk->GetBaseEntity() : NULL;
            if (!ent) continue;
            unsigned int ownerHandle = *(unsigned int *)((char *)ent + s_off_WeaponOwner);
            if (ownerHandle == 0xFFFFFFFFu)
            {
                if (DM_AcceptInput(ent, "Kill"))
                    removedWpns++;
            }
        }
    }

    if (insdm_debug.GetBool() && (removedWpns > 0 || removedRags > 0))
        Msg("[ins_dm] Cleanup removed %d dropped weapons, %d ragdolls\n", removedWpns, removedRags);
}

void DM_MatchOnLevelInit(const char *mapName, int mode)
{
    s_currentMap[0] = 0;
    if (mapName)
    {
        strncpy(s_currentMap, mapName, sizeof(s_currentMap) - 1);
        s_currentMap[sizeof(s_currentMap) - 1] = 0;
    }
    s_off_WeaponOwner = -1;
    s_mapChangeIssued = false;
    s_bNeedsFirstFrameClockSync = true;
    s_szWinnerBanner[0] = 0;
    s_nextHudTime = 0.0f;
    s_nextCleanupTime = 0.0f;
    DM_MatchReset(mode, false);
}

void DM_MatchReset(int mode, bool announce)
{
    float now = g_pGlobals ? g_pGlobals->curtime : 0.0f;
    float warmup = insdm_warmup_time.GetFloat();
    if (warmup < 0.0f) warmup = 0.0f;

    DM_MatchStateInit(s_match, mode, now, warmup);
    s_mapChangeIssued = false;
    s_szWinnerBanner[0] = 0;
    s_nextHudTime = now + 0.5f;
    s_nextCleanupTime = now + insdm_cleanup_interval.GetFloat();

    DM_SetTeamScore(INS_TEAM_ONE, 0);
    DM_SetTeamScore(INS_TEAM_TWO, 0);
    s_scoreboardSyncDirty = true;

    if (announce && mode != DM_MODE_OFF)
    {
        char msg[128];
        _snprintf(msg, sizeof(msg), "[DM] %s started! Type !guns to pick weapons.",
                  (mode == DM_MODE_FFA) ? "Free-for-All Deathmatch" : "Team Deathmatch");
        DM_SendChat(0, msg);
    }
}

void DM_MatchOnClientDisconnect(int client)
{
    if (client < 1 || client > INSDM_MAX_PLAYERS) return;
    s_match.kills[client] = 0;
    s_match.deaths[client] = 0;
    s_match.streak[client] = 0;
}

void DM_MatchOnPlayerDeath(int attacker, int victim)
{
    if (s_match.phase != DM_PHASE_LIVE) return;

    int aTeam = (attacker > 0) ? DM_GetPlayerTeam(attacker) : INS_TEAM_UNASSIGNED;
    int vTeam = (victim > 0) ? DM_GetPlayerTeam(victim) : INS_TEAM_UNASSIGNED;

    DM_MatchStateRecordKill(s_match, attacker, victim, aTeam, vTeam);
    s_scoreboardSyncDirty = true;

    if (s_match.mode == DM_MODE_TDM)
    {
        DM_SetTeamScore(INS_TEAM_ONE, s_match.teamScore[INS_TEAM_ONE]);
        DM_SetTeamScore(INS_TEAM_TWO, s_match.teamScore[INS_TEAM_TWO]);
    }

    int maxCli = g_pGlobals ? g_pGlobals->maxClients : INSDM_MAX_PLAYERS;
    float now = g_pGlobals ? g_pGlobals->curtime : 0.0f;
    int res = DM_MatchStateEvaluateWin(s_match, maxCli,
                                       insdm_scorelimit_tdm.GetInt(),
                                       insdm_scorelimit_ffa.GetInt(),
                                       now, insdm_timelimit.GetFloat() * 60.0f);
    if (res != 0)
        AnnounceMatchEnd();
}

void DM_MatchTick()
{
    if (s_match.mode == DM_MODE_OFF || !g_pGlobals) return;
    float now = g_pGlobals->curtime;
    float cleanInt = insdm_cleanup_interval.GetFloat();

    // Rebase match/HUD/cleanup clocks on the first simulated frame after a map
    // change (or if curtime ever resets backwards from the previous map's uptime).
    if (s_bNeedsFirstFrameClockSync ||
        now < s_match.phaseStartTime ||
        (s_match.phase == DM_PHASE_LIVE && now < s_match.matchStartTime))
    {
        s_bNeedsFirstFrameClockSync = false;
        DM_MatchStateRebaseClock(s_match, now);
        s_nextHudTime = now + 0.5f;
        s_nextCleanupTime = now + (cleanInt > 0.5f ? cleanInt : 8.0f);
    }

    // Warmup -> Live transition
    if (s_match.phase == DM_PHASE_WARMUP)
    {
        if (now - s_match.phaseStartTime >= insdm_warmup_time.GetFloat())
        {
            DM_MatchStateInit(s_match, s_match.mode, now, 0.0f);
            s_scoreboardSyncDirty = true;
            DM_SendChat(0, "[DM] Warmup over — LIVE MATCH STARTED!");
            DM_SendCenterText(0, "LIVE MATCH STARTED!");
        }
    }
    else if (s_match.phase == DM_PHASE_LIVE)
    {
        int maxCli = g_pGlobals->maxClients;
        int res = DM_MatchStateEvaluateWin(s_match, maxCli,
                                           insdm_scorelimit_tdm.GetInt(),
                                           insdm_scorelimit_ffa.GetInt(),
                                           now, insdm_timelimit.GetFloat() * 60.0f);
        if (res != 0)
            AnnounceMatchEnd();
    }
    else if (s_match.phase == DM_PHASE_ENDED && !s_mapChangeIssued)
    {
        float inter = insdm_intermission_time.GetFloat();
        if (inter < 2.0f) inter = 2.0f;
        if (now - s_match.phaseStartTime >= inter)
        {
            s_mapChangeIssued = true;
            char nextMap[64];
            if (PickNextMap(nextMap, sizeof(nextMap)) && g_pEngine)
            {
                char cmd[128];
                _snprintf(cmd, sizeof(cmd), "changelevel %s\n", nextMap);
                cmd[sizeof(cmd) - 1] = 0;
                Msg("[ins_dm] Rotating to next map: %s\n", nextMap);
                g_pEngine->ServerCommand(cmd);
            }
        }
    }

    if (s_scoreboardSyncDirty)
    {
        s_scoreboardSyncDirty = false;
        SyncAllPlayerScoreboardKD();
    }

    if (s_nextHudTime > now + 5.0f)
        s_nextHudTime = now + 0.5f;
    if (now >= s_nextHudTime)
    {
        s_nextHudTime = now + 1.0f;
        SyncAllPlayerScoreboardKD();
        RefreshHudScoreboard();
    }

    if (cleanInt > 0.5f)
    {
        if (s_nextCleanupTime > now + cleanInt + 5.0f)
            s_nextCleanupTime = now + cleanInt;
        if (now >= s_nextCleanupTime)
        {
            s_nextCleanupTime = now + cleanInt;
            DM_CleanupBattlefieldNow();
        }
    }
}

bool DM_MatchIsEnded()
{
    return s_match.phase == DM_PHASE_ENDED;
}

const DMMatchState &DM_MatchGetState()
{
    return s_match;
}

void DM_MatchPrintScoreToClient(int clientOrZero)
{
    char msg[192];
    if (s_match.mode == DM_MODE_TDM)
    {
        _snprintf(msg, sizeof(msg), "[TDM] %s: %d | %s: %d (Limit: %d)",
                  DM_GetTeamDisplayName(INS_TEAM_ONE), s_match.teamScore[INS_TEAM_ONE],
                  DM_GetTeamDisplayName(INS_TEAM_TWO), s_match.teamScore[INS_TEAM_TWO],
                  insdm_scorelimit_tdm.GetInt());
    }
    else if (s_match.mode == DM_MODE_FFA)
    {
        bool mask[INSDM_MAX_PLAYERS + 1];
        memset(mask, 0, sizeof(mask));
        int maxCli = g_pGlobals ? g_pGlobals->maxClients : 0;
        if (maxCli > INSDM_MAX_PLAYERS) maxCli = INSDM_MAX_PLAYERS;
        for (int i = 1; i <= maxCli; i++) mask[i] = DM_IsClientInGame(i);
        DMScoreEntry top[3];
        int n = DM_MatchStateGetTopPlayers(s_match, maxCli, mask, top, 3);
        int off = _snprintf(msg, sizeof(msg), "[FFA] Limit %d: ", insdm_scorelimit_ffa.GetInt());
        for (int i = 0; i < n; i++)
            off += _snprintf(msg + off, (int)sizeof(msg) - off, "%s#%d %s(%d)",
                             i ? ", " : "", i + 1, DM_GetPlayerName(top[i].client), top[i].kills);
        if (n == 0)
            _snprintf(msg, sizeof(msg), "[FFA] No kills yet (Limit: %d).", insdm_scorelimit_ffa.GetInt());
    }
    else
    {
        _snprintf(msg, sizeof(msg), "[DM] Deathmatch mode is currently OFF.");
    }
    msg[sizeof(msg) - 1] = 0;
    DM_SendChat(clientOrZero, msg);
}
#endif

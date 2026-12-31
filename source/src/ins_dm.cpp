// ============================================================================
// ins_dm.cpp - Standalone Valve Server Plugin (VSP) implementing Team
//              Deathmatch (TDM) and Free-for-All (FFA) for
//              Insurgency: Modern Infantry Combat (Source 2006 / Episode 1).
//
// Zero MetaMod / SourceMod dependency. Uses the single `ins_dm` ConCommand +
// CfgVar pattern so it never triggers Source 2006's ConVar autocomplete crash.
// ============================================================================
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "tier0/dbg.h"
#include "interface.h"
#include "engine/iserverplugin.h"
#include "eiface.h"
#include "edict.h"
#include "dlls/iplayerinfo.h"
#include "engine/IEngineTrace.h"
#include "igameevents.h"
#include "convar.h"
#include "icvar.h"
#include "tier1.h"

#include "cfgvar.h"
#include "dm_offsets.h"
#include "dm_engine.h"
#include "dm_hooks.h"
#include "dm_spawns.h"
#include "dm_loadout.h"
#include "dm_match.h"
#include "ins_dm_api.h"

// ---- Engine interfaces -----------------------------------------------------
IVEngineServer       *g_pEngine = NULL;
IPlayerInfoManager   *g_pPlayerInfoManager = NULL;
IEngineTrace         *g_pEngineTrace = NULL;
IGameEventManager2   *g_pGameEventManager = NULL;
ICvar                *g_pCVar = NULL;
CGlobalVars          *g_pGlobals = NULL;
IServerPluginHelpers *g_pHelpers = NULL;

// ---- CfgVars (all managed via single `ins_dm` command, never registered
//      as separate engine ConVars) -------------------------------------------
CfgVar insdm_mode("mode", "1", "Deathmatch mode: 0=off, 1=TDM, 2=FFA");
CfgVar insdm_respawn_delay("respawn_delay", "2.5", "Individual respawn delay in seconds");
CfgVar insdm_spawn_protection("spawn_protection", "1.5", "Spawn protection duration in seconds (broken on fire)");
CfgVar insdm_spawn_protection_alpha("spawn_protection_alpha", "128", "Alpha opacity for spawn-protected players (0-255; 255=opaque/disabled)");
CfgVar insdm_spawn_min_dist("spawn_min_dist", "400", "Minimum preferred distance from enemies when spawning");
CfgVar insdm_spawn_ideal_dist("spawn_ideal_dist", "950", "Ideal engagement distance from nearest enemy when spawning");
CfgVar insdm_scorelimit_tdm("scorelimit_tdm", "75", "Team kills required to win TDM (0=disabled)");
CfgVar insdm_scorelimit_ffa("scorelimit_ffa", "30", "Individual kills required to win FFA (0=disabled)");
CfgVar insdm_timelimit("timelimit", "15", "Match time limit in minutes (0=disabled)");
CfgVar insdm_warmup_time("warmup_time", "0", "Warmup duration in seconds before live scoring (0=immediate)");
CfgVar insdm_intermission_time("intermission_time", "8", "End-of-match summary delay before map change (seconds)");
CfgVar insdm_allow_explosives("allow_explosives", "0", "Allow M203/RPG-7/grenades in DM loadouts (1=on, 0=off)");
CfgVar insdm_refill_on_kill("refill_on_kill", "1", "Refill active weapon magazine and grant 1 mag on kill (1=on, 0=off)");
CfgVar insdm_skip_class_menu("skip_class_menu", "1", "Skip class selection menu after picking a team and deploy into a random slot (1=on, 0=off)");
CfgVar insdm_auto_slot("auto_slot", "1", "Auto-assign unassigned human joiners into a team & squad slot (1=on, 0=off)");
CfgVar insdm_auto_slot_delay("auto_slot_delay", "10.0", "Seconds before auto-slotting an unassigned joiner");
CfgVar insdm_instant_weapon_swap("instant_weapon_swap", "1", "Allow immediate weapon swap when choosing from !guns (0=next spawn or while protected)");
CfgVar insdm_fast_equip("fast_equip", "1", "Skip weapon equip/cocking animation on spawn and !guns swap (1=on, 0=off)");
CfgVar insdm_bot_random_loadout("bot_random_loadout", "1", "Bot DM weapon loadout: 0=team default AK/M4, 1=weighted random per spawn, 2=weighted random per bot");
CfgVar insdm_hud_scoreboard("hud_scoreboard", "1", "Show compact persistent HudMsg scoreboard (1=on, 0=off)");
CfgVar insdm_scoreboard_kd("scoreboard_kd", "1", "Always show live Kills/Deaths columns on TAB scoreboard (1=on, 0=off)");
CfgVar insdm_cleanup_weapons("cleanup_weapons", "1", "Remove unowned dropped weapons periodically (1=on, 0=off)");
CfgVar insdm_cleanup_ragdolls("cleanup_ragdolls", "1", "Remove server ragdolls periodically (1=on, 0=off)");
CfgVar insdm_cleanup_interval("cleanup_interval", "8.0", "Battlefield cleanup interval in seconds");
CfgVar insdm_debug("debug", "0", "Verbose debug logging to server console (1=on, 0=off)");

static char s_szCurrentMap[64] = {0};
static int  s_nAppliedMode = -1;
static bool s_bPluginLoaded = false;
static bool s_bLevelActive = false;
static bool s_bServerFramesReady = false;
static bool s_bSpawnLoadPending = false;
static bool s_bPostCfgConVarsReasserted = false;
static float s_flLevelStartTime = 0.0f;

// Deferred spawn relocation/equip queue: player_spawn fires right before the
// engine finishes post-spawn initialization, so applying loadout + teleporting
// on the very next GameFrame guarantees clean weapon switches & collision.
static bool s_bPendingSpawnSetup[INSDM_MAX_PLAYERS + 1];

static bool ParseDMModeValue(const char *val, int *outMode)
{
    if (!val || !val[0] || !outMode) return false;
    if (strcmp(val, "0") == 0 || _stricmp(val, "off") == 0 ||
        _stricmp(val, "none") == 0 || _stricmp(val, "disable") == 0)
    {
        *outMode = DM_MODE_OFF;
        return true;
    }
    if (strcmp(val, "1") == 0 || _stricmp(val, "tdm") == 0 ||
        _stricmp(val, "team") == 0)
    {
        *outMode = DM_MODE_TDM;
        return true;
    }
    if (strcmp(val, "2") == 0 || _stricmp(val, "ffa") == 0 ||
        _stricmp(val, "dm") == 0 || _stricmp(val, "freeforall") == 0)
    {
        *outMode = DM_MODE_FFA;
        return true;
    }
    return false;
}

static const char *DMModeNumStr(int mode)
{
    if (mode == DM_MODE_TDM) return "1";
    if (mode == DM_MODE_FFA) return "2";
    return "0";
}

static const char *DMModeLabel(int mode)
{
    if (mode == DM_MODE_TDM) return "TDM";
    if (mode == DM_MODE_FFA) return "FFA";
    return "OFF";
}

// ---- Config file loader (reads `cfg/ins_dm.cfg` & per-map cfg) -------------
static void ExecuteCfgFile(const char *relPath)
{
    char gamedir[512];
    DM_GetGameDir(gamedir, sizeof(gamedir));
    if (!gamedir[0] || !relPath || !relPath[0]) return;

    char fullPath[640];
    _snprintf(fullPath, sizeof(fullPath), "%s/%s", gamedir, relPath);
    fullPath[sizeof(fullPath) - 1] = 0;

    FILE *fp = fopen(fullPath, "rb");
    if (!fp) return;

    char line[256];
    int applied = 0;
    while (fgets(line, sizeof(line), fp))
    {
        char *s = line;
        while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
        if (!*s || s[0] == '#' || (s[0] == '/' && s[1] == '/')) continue;

        // Strip trailing comments/newline
        for (char *c = s; *c; c++)
        {
            if (*c == '\r' || *c == '\n' || (*c == '/' && c[1] == '/'))
            {
                *c = 0;
                break;
            }
        }

        // Accept `ins_dm set <key> <val>`, `ins_dm mode <val>`, `set <key> <val>`, or `<key> <val>`
        char tok1[64] = {0}, tok2[64] = {0}, tok3[64] = {0}, tok4[128] = {0};
        int n = sscanf(s, "%63s %63s %63s %127[^\n]", tok1, tok2, tok3, tok4);
        const char *key = NULL;
        const char *val = NULL;
        if (n >= 4 && _stricmp(tok1, "ins_dm") == 0 && _stricmp(tok2, "set") == 0)
        {
            key = tok3; val = tok4;
        }
        else if (n >= 3 && _stricmp(tok1, "ins_dm") == 0 && _stricmp(tok2, "mode") == 0)
        {
            key = "mode"; val = tok3;
        }
        else if (n >= 3 && _stricmp(tok1, "set") == 0)
        {
            key = tok2; val = tok3;
        }
        else if (n >= 2)
        {
            key = tok1; val = tok2;
        }

        if (key && val)
        {
            // Trim quotes/spaces from val
            while (*val == ' ' || *val == '\t' || *val == '"') val++;
            char cleanVal[128];
            strncpy(cleanVal, val, sizeof(cleanVal) - 1);
            cleanVal[sizeof(cleanVal) - 1] = 0;
            size_t len = strlen(cleanVal);
            while (len > 0 && (cleanVal[len - 1] == ' ' || cleanVal[len - 1] == '\t' || cleanVal[len - 1] == '"'))
                cleanVal[--len] = 0;

            CfgVar *v = CfgFind(key);
            if (v)
            {
                if (v == &insdm_mode)
                {
                    int parsedMode = DM_MODE_OFF;
                    if (ParseDMModeValue(cleanVal, &parsedMode))
                    {
                        v->SetValue(DMModeNumStr(parsedMode));
                        applied++;
                    }
                    else
                    {
                        Msg("[ins_dm] Ignoring invalid mode '%s' in %s (use 0|off, 1|tdm, or 2|ffa)\n",
                            cleanVal, relPath);
                    }
                }
                else
                {
                    v->SetValue(cleanVal);
                    applied++;
                }
            }
        }
    }
    fclose(fp);
    if (applied > 0)
        Msg("[ins_dm] Loaded %d settings from %s\n", applied, relPath);
}

static void SyncModeTransition(bool announce)
{
    int mode = insdm_mode.GetInt();
    if (mode < DM_MODE_OFF || mode > DM_MODE_FFA)
        mode = DM_MODE_OFF;

    if (mode == s_nAppliedMode)
        return;

    s_nAppliedMode = mode;
    DM_ApplyModeConVars(mode);
    DM_ClearAllSpawnProtection();
    DM_ClearAllRespawns();
    DM_LoadoutClearPendingTeamPicks();
    DM_MatchReset(mode, announce);

    if (mode != DM_MODE_OFF)
    {
        DM_HooksInstallIfReady();
        // Never queue UTIL_Remove / Kill inputs before CServerGameDLL::ServerActivate()
        // finishes: CServerGameDLL::ServerActivate() calls gEntList.ResetDeleteList()
        // which drops queued deletions while leaving EFL_KILLME set and m_iName cleared.
        if (s_bServerFramesReady)
            DM_DisableMapBarriers(s_szCurrentMap,
                                  g_pGlobals && (g_pGlobals->curtime - s_flLevelStartTime >= 0.5f),
                                  true);
        DM_SetObjectivesHidden(true);
        DM_ClearAllSquadObjOrders(true);
        DM_SendClearPlayerStatus(0);
        DM_MarkRulesProxyChanged();
        if (DM_SpawnsCount() == 0 && s_szCurrentMap[0])
            DM_SpawnsLoadForMap(s_szCurrentMap);
        if (DM_SpawnsCount() > 0)
            s_bSpawnLoadPending = false;
    }
    else
    {
        DM_SetObjectivesHidden(false);
        DM_MarkRulesProxyChanged();
    }

    Msg("[ins_dm] Mode switched to %s (%d)\n",
        mode == DM_MODE_TDM ? "TDM" : (mode == DM_MODE_FFA ? "FFA" : "OFF"),
        mode);
}

// ---- Single `ins_dm` console command ---------------------------------------
static bool ApplyModeSetting(const char *val, bool announce)
{
    int parsedMode = DM_MODE_OFF;
    if (!ParseDMModeValue(val, &parsedMode))
    {
        Msg("[ins_dm] Invalid mode '%s'. Use 0|off, 1|tdm, or 2|ffa.\n", val ? val : "");
        return false;
    }
    insdm_mode.SetValue(DMModeNumStr(parsedMode));
    Msg("[ins_dm] mode = %s (%d)\n", DMModeLabel(parsedMode), parsedMode);
    if (parsedMode == s_nAppliedMode)
    {
        // Re-assert mode ConVars (e.g. ins_forcesquadopen, mp_friendlyfire) without
        // resetting scores in case server.cfg overwrote them earlier on a map change.
        DM_ApplyModeConVars(parsedMode);
        if (parsedMode != DM_MODE_OFF)
        {
            DM_SetObjectivesHidden(true);
            DM_MarkRulesProxyChanged();
        }
    }
    else
    {
        SyncModeTransition(announce);
    }
    return true;
}

static void InsDM_ConCommand()
{
    if (!g_pEngine) return;
    int argc = g_pEngine->Cmd_Argc();
    if (argc < 2)
    {
        Msg("ins_dm %s — Team Deathmatch & Free-for-All plugin\n"
            "Usage:\n"
            "  ins_dm mode <off|tdm|ffa|0|1|2>        Switch mode (or query current mode)\n"
            "  ins_dm set <key> <val>                 Set a tunable (e.g. ins_dm set mode ffa)\n"
            "  ins_dm get <key>                       Query a tunable\n"
            "  ins_dm list                            List all tunables\n"
            "  ins_dm status                          Show live match & spawn status\n"
            "  ins_dm version                         Show plugin version\n"
            "  ins_dm version_raw                     Show raw plugin version string\n"
            "  ins_dm restart                         Reset scores and restart match\n"
            "  ins_dm loadout <userid> <pri> [sec]    Set player DM loadout\n"
            "  ins_dm addspawn <x> <y> <z> [yaw]      Add custom spawn point\n"
            "  ins_dm savespawns                      Save custom spawns to cfg/ins_dm/<map>.cfg\n"
            "  ins_dm exec                            Reload cfg/ins_dm.cfg\n",
            INSDM_VERSION);
        return;
    }

    const char *sub = g_pEngine->Cmd_Argv(1);
    if (_stricmp(sub, "mode") == 0)
    {
        if (argc < 3)
        {
            int cur = insdm_mode.GetInt();
            Msg("[ins_dm] mode = %s (%d) (use: ins_dm mode off|tdm|ffa)\n", DMModeLabel(cur), cur);
            return;
        }
        ApplyModeSetting(g_pEngine->Cmd_Argv(2), true);
    }
    else if (_stricmp(sub, "set") == 0)
    {
        if (argc < 4) { Msg("[ins_dm] Usage: ins_dm set <key> <value>\n"); return; }
        const char *key = g_pEngine->Cmd_Argv(2);
        const char *val = g_pEngine->Cmd_Argv(3);
        CfgVar *v = CfgFind(key);
        if (!v) { Msg("[ins_dm] Unknown setting '%s'. Run 'ins_dm list'.\n", key); return; }
        if (v == &insdm_mode)
        {
            ApplyModeSetting(val, true);
        }
        else
        {
            v->SetValue(val);
            Msg("[ins_dm] %s = %s\n", v->Name(), v->GetString());
            if (v == &insdm_scoreboard_kd)
                DM_MarkRulesProxyChanged();
        }
    }
    else if (_stricmp(sub, "get") == 0)
    {
        if (argc < 3) { Msg("[ins_dm] Usage: ins_dm get <key>\n"); return; }
        CfgVar *v = CfgFind(g_pEngine->Cmd_Argv(2));
        if (!v) { Msg("[ins_dm] Unknown setting.\n"); return; }
        Msg("[ins_dm] %s = \"%s\" (%s)\n", v->Name(), v->GetString(), v->Help());
    }
    else if (_stricmp(sub, "list") == 0)
    {
        Msg("[ins_dm] Settings (use 'ins_dm set <name> <val>'):\n");
        for (CfgVar *v = CfgVar::s_head; v; v = v->m_next)
            Msg("  %-22s = %-8s  %s\n", v->Name(), v->GetString(), v->Help());
    }
    else if (_stricmp(sub, "status") == 0)
    {
        const DMMatchState &st = DM_MatchGetState();
        const char *mstr = (st.mode == DM_MODE_TDM) ? "TDM" : (st.mode == DM_MODE_FFA ? "FFA" : "OFF");
        const char *sstr = (DM_SpawnsSource() == DMSPAWN_CONFIG) ? "custom cfg" :
                           (DM_SpawnsSource() == DMSPAWN_NAV) ? ".nav mesh" :
                           (DM_SpawnsSource() == DMSPAWN_ENTITY) ? "ins_spawnpoint" : "none";
        Msg("[ins_dm] v%s | map=%s | mode=%s | phase=%d | spawns=%d (%s) | TDM=%d:%d\n",
            INSDM_VERSION, s_szCurrentMap, mstr, st.phase, DM_SpawnsCount(), sstr,
            st.teamScore[INS_TEAM_ONE], st.teamScore[INS_TEAM_TWO]);
    }
    else if (_stricmp(sub, "version") == 0)
    {
        Msg("[ins_dm] version %s\n", INSDM_VERSION);
    }
    else if (_stricmp(sub, "version_raw") == 0)
    {
        Msg("%s\n", INSDM_VERSION);
    }
    else if (_stricmp(sub, "restart") == 0)
    {
        DM_MatchReset(insdm_mode.GetInt(), true);
        Msg("[ins_dm] Match restarted.\n");
    }
    else if (_stricmp(sub, "loadout") == 0)
    {
        if (argc < 4)
        {
            Msg("[ins_dm] Usage: ins_dm loadout <userid> <primary|-> [secondary|-]\n");
            return;
        }
        int userid = atoi(g_pEngine->Cmd_Argv(2));
        const char *pri = g_pEngine->Cmd_Argv(3);
        const char *sec = (argc >= 5) ? g_pEngine->Cmd_Argv(4) : "-";
        char err[128] = {0};
        if (DM_LoadoutSetByCommand(userid, pri, sec, err, sizeof(err)))
            Msg("[ins_dm] Updated loadout for userid %d (%s / %s)\n", userid, pri, sec);
        else
            Msg("[ins_dm] loadout error: %s\n", err);
    }
    else if (_stricmp(sub, "addspawn") == 0)
    {
        if (argc < 5)
        {
            Msg("[ins_dm] Usage: ins_dm addspawn <x> <y> <z> [yaw]\n");
            return;
        }
        float x = (float)atof(g_pEngine->Cmd_Argv(2));
        float y = (float)atof(g_pEngine->Cmd_Argv(3));
        float z = (float)atof(g_pEngine->Cmd_Argv(4));
        float yaw = (argc >= 6) ? (float)atof(g_pEngine->Cmd_Argv(5)) : 0.0f;
        if (DM_AddCustomSpawnAt(x, y, z, yaw))
            Msg("[ins_dm] Added custom spawn #%d at (%.1f, %.1f, %.1f) yaw=%.1f\n",
                DM_SpawnsCount(), x, y, z, yaw);
        else
            Msg("[ins_dm] Failed to add custom spawn (pool full).\n");
    }
    else if (_stricmp(sub, "savespawns") == 0)
    {
        char outPath[640] = {0};
        if (DM_SaveCustomSpawnsForCurrentMap(outPath, sizeof(outPath)))
            Msg("[ins_dm] Saved %d spawns to %s\n", DM_SpawnsCount(), outPath);
        else
            Msg("[ins_dm] Failed to save spawns (ensure cfg/ins_dm/ directory exists).\n");
    }
    else if (_stricmp(sub, "exec") == 0)
    {
        ExecuteCfgFile("cfg/ins_dm.cfg");
        SyncModeTransition(false);
    }
    else
    {
        Msg("[ins_dm] Unknown subcommand '%s'. Run 'ins_dm' for help.\n", sub);
    }
}

static ConCommand s_cmdInsDM("ins_dm", InsDM_ConCommand,
                             "Insurgency Deathmatch (TDM & FFA) control command",
                             FCVAR_PLUGIN);

// ---- Chat ConCommand hooks (`say2`, `say`, `say_team`) ---------------------
// In Source 2006 / Insurgency MIC, in-game chat invokes `say2 <type> <radio> <msg>`
// (or `say <msg>`), which are registered as FCVAR_GAMEDLL ConCommands. The engine
// dispatches those directly via ConCommand::Dispatch() without invoking
// IServerPluginCallbacks::ClientCommand(), so we wrap their m_fnCommandCallback
// pointers while tracking the active speaker via SetCommandClient().
static int s_nCommandClientIndex = -1;

struct HookedChatCmd
{
    const char        *name;
    ConCommandBase    *cmd;
    FnCommandCallback  origCb;
    FnCommandCallback  hookCb;
    bool               isSay2;
};

static int s_nConCmdCbOffset = -1;

static int FindConCommandCallbackOffset()
{
    void *target = (void *)&InsDM_ConCommand;
    const unsigned char *base = (const unsigned char *)&s_cmdInsDM;
    for (int off = (int)sizeof(ConCommandBase);
         off <= (int)sizeof(ConCommand) - (int)sizeof(void *);
         off += (int)sizeof(void *))
    {
        if (*(void *const *)(base + off) == target)
            return off;
    }
    return -1;
}

static bool TryHandleChatCommand(int client, bool isSay2)
{
    if (!g_pEngine || insdm_mode.GetInt() == DM_MODE_OFF)
        return false;
    if (client < 1 || client > INSDM_MAX_PLAYERS)
        return false;
    if (!DM_IsClientInGame(client) || DM_IsClientBot(client))
        return false;

    int argc = g_pEngine->Cmd_Argc();
    int msgArgIdx = isSay2 ? 3 : 1;
    if (argc <= msgArgIdx)
        return false;

    const char *raw = g_pEngine->Cmd_Argv(msgArgIdx);
    if (!raw) return false;
    while (*raw == ' ' || *raw == '\t' || *raw == '"') raw++;
    if (!*raw) return false;

    // Extract first whitespace-delimited token and optional second token
    char tok1[32] = {0};
    char tok2[32] = {0};
    int len1 = 0;
    const char *p = raw;
    while (*p && *p != ' ' && *p != '\t' && *p != '"' && *p != '\r' && *p != '\n' && len1 < 31)
        tok1[len1++] = *p++;
    tok1[len1] = 0;

    while (*p == ' ' || *p == '\t' || *p == '"') p++;
    if (*p)
    {
        int len2 = 0;
        while (*p && *p != ' ' && *p != '\t' && *p != '"' && *p != '\r' && *p != '\n' && len2 < 31)
            tok2[len2++] = *p++;
        tok2[len2] = 0;
    }
    else if (argc > msgArgIdx + 1)
    {
        const char *next = g_pEngine->Cmd_Argv(msgArgIdx + 1);
        if (next)
        {
            while (*next == ' ' || *next == '\t' || *next == '"') next++;
            int len2 = 0;
            while (*next && *next != ' ' && *next != '\t' && *next != '"' && *next != '\r' && *next != '\n' && len2 < 31)
                tok2[len2++] = *next++;
            tok2[len2] = 0;
        }
    }

    if (_stricmp(tok1, "!guns") == 0 || _stricmp(tok1, "/guns") == 0 ||
        _stricmp(tok1, "!gun") == 0  || _stricmp(tok1, "/gun") == 0  ||
        _stricmp(tok1, "!weapons") == 0 || _stricmp(tok1, "/weapons") == 0 ||
        _stricmp(tok1, "!loadout") == 0 || _stricmp(tok1, "/loadout") == 0 ||
        _stricmp(tok1, "guns") == 0)
    {
        if (tok2[0])
        {
            const DMWeaponDef *wpn = DM_FindWeaponByName(tok2);
            if (wpn && (wpn->slot == DMWPN_PRIMARY || wpn->slot == DMWPN_SECONDARY))
            {
                char err[128] = {0};
                int uid = DM_GetPlayerUserId(client);
                bool ok = (wpn->slot == DMWPN_PRIMARY)
                    ? DM_LoadoutSetByCommand(uid, wpn->shortName, "-", err, sizeof(err))
                    : DM_LoadoutSetByCommand(uid, "-", wpn->shortName, err, sizeof(err));
                char reply[160];
                if (ok)
                    _snprintf(reply, sizeof(reply), "[DM] Selected %s.", wpn->displayName);
                else
                    _snprintf(reply, sizeof(reply), "[DM] %s", err[0] ? err : "Could not select weapon.");
                reply[sizeof(reply) - 1] = 0;
                DM_SendChat(client, reply);
                return true;
            }
        }
        DM_LoadoutOpenMenu(client);
        return true;
    }

    if (_stricmp(tok1, "!score") == 0 || _stricmp(tok1, "/score") == 0 ||
        _stricmp(tok1, "!dm") == 0    || _stricmp(tok1, "/dm") == 0)
    {
        DM_MatchPrintScoreToClient(client);
        return true;
    }

    return false;
}

static void Hook_Say2Callback();
static void Hook_SayCallback();
static void Hook_SayTeamCallback();

static HookedChatCmd s_chatHooks[3] = {
    { "say2",     NULL, NULL, Hook_Say2Callback,    true  },
    { "say",      NULL, NULL, Hook_SayCallback,     false },
    { "say_team", NULL, NULL, Hook_SayTeamCallback, false }
};

static void DispatchHookedChat(int idx)
{
    int client = s_nCommandClientIndex + 1;
    if (TryHandleChatCommand(client, s_chatHooks[idx].isSay2))
        return;
    if (s_chatHooks[idx].origCb)
        s_chatHooks[idx].origCb();
}

static void Hook_Say2Callback()    { DispatchHookedChat(0); }
static void Hook_SayCallback()     { DispatchHookedChat(1); }
static void Hook_SayTeamCallback() { DispatchHookedChat(2); }

static void InstallChatCommandHooks()
{
    if (!g_pCVar) return;
    if (s_nConCmdCbOffset < 0)
        s_nConCmdCbOffset = FindConCommandCallbackOffset();
    if (s_nConCmdCbOffset < 0)
    {
        Msg("[ins_dm] WARNING: could not resolve ConCommand callback offset; chat hooks skipped\n");
        return;
    }

    int newlyHooked = 0;
    for (ConCommandBase *cur = g_pCVar->GetCommands(); cur; cur = const_cast<ConCommandBase *>(cur->GetNext()))
    {
        if (!cur->IsCommand()) continue;
        // Only hook game-DLL-owned commands (never another plugin's dynamically freed ConCommands)
        if (!cur->IsBitSet(FCVAR_GAMEDLL)) continue;
        const char *nm = cur->GetName();
        if (!nm) continue;

        for (int i = 0; i < 3; i++)
        {
            if (s_chatHooks[i].cmd != NULL) continue;
            if (_stricmp(nm, s_chatHooks[i].name) != 0) continue;

            FnCommandCallback *pSlot = (FnCommandCallback *)((char *)cur + s_nConCmdCbOffset);
            if (*pSlot && *pSlot != s_chatHooks[i].hookCb)
            {
                s_chatHooks[i].cmd = cur;
                s_chatHooks[i].origCb = *pSlot;
                *pSlot = s_chatHooks[i].hookCb;
                newlyHooked++;
            }
        }
    }

    if (newlyHooked > 0)
        Msg("[ins_dm] Hooked %d chat ConCommands (say2=%d say=%d say_team=%d, cbOff=%d)\n",
            newlyHooked,
            s_chatHooks[0].cmd != NULL,
            s_chatHooks[1].cmd != NULL,
            s_chatHooks[2].cmd != NULL,
            s_nConCmdCbOffset);
}

static void UninstallChatCommandHooks()
{
    if (!g_pCVar || s_nConCmdCbOffset < 0) return;

    // Walk the live ConCommand list first so we never dereference an already-unloaded command
    for (ConCommandBase *cur = g_pCVar->GetCommands(); cur; cur = const_cast<ConCommandBase *>(cur->GetNext()))
    {
        for (int i = 0; i < 3; i++)
        {
            if (s_chatHooks[i].cmd == cur && s_chatHooks[i].origCb)
            {
                FnCommandCallback *pSlot = (FnCommandCallback *)((char *)cur + s_nConCmdCbOffset);
                if (*pSlot == s_chatHooks[i].hookCb)
                    *pSlot = s_chatHooks[i].origCb;
                s_chatHooks[i].cmd = NULL;
                s_chatHooks[i].origCb = NULL;
            }
        }
    }

    for (int i = 0; i < 3; i++)
    {
        s_chatHooks[i].cmd = NULL;
        s_chatHooks[i].origCb = NULL;
    }
}

// ---- Plugin class ----------------------------------------------------------
class CInsDMPlugin : public IServerPluginCallbacks, public IGameEventListener2
{
public:
    CInsDMPlugin() {}
    virtual ~CInsDMPlugin() {}

    virtual bool Load(CreateInterfaceFn interfaceFactory, CreateInterfaceFn gameServerFactory)
    {
        g_pEngine = (IVEngineServer *)interfaceFactory(INTERFACEVERSION_VENGINESERVER, NULL);
        g_pHelpers = (IServerPluginHelpers *)interfaceFactory(INTERFACEVERSION_ISERVERPLUGINHELPERS, NULL);
        g_pEngineTrace = (IEngineTrace *)interfaceFactory(INTERFACEVERSION_ENGINETRACE_SERVER, NULL);
        g_pGameEventManager = (IGameEventManager2 *)interfaceFactory(INTERFACEVERSION_GAMEEVENTSMANAGER2, NULL);
        g_pCVar = (ICvar *)interfaceFactory(VENGINE_CVAR_INTERFACE_VERSION, NULL);

        g_pPlayerInfoManager = (IPlayerInfoManager *)gameServerFactory(INTERFACEVERSION_PLAYERINFOMANAGER, NULL);
        if (g_pPlayerInfoManager)
            g_pGlobals = g_pPlayerInfoManager->GetGlobalVars();

        if (!g_pEngine || !g_pPlayerInfoManager)
        {
            Warning("[ins_dm] Failed to acquire required interfaces (engine=%p playerinfo=%p)\n",
                    (void *)g_pEngine, (void *)g_pPlayerInfoManager);
            return false;
        }

        if (g_pCVar)
            g_pCVar->RegisterConCommandBase(&s_cmdInsDM);

        InstallChatCommandHooks();

        srand((unsigned int)time(NULL));
        DM_ResolveUserMessages();
        DM_RefreshCachedOffsets();
        ExecuteCfgFile("cfg/ins_dm.cfg");

        if (g_pGameEventManager)
        {
            g_pGameEventManager->AddListener(this, "player_spawn", true);
            g_pGameEventManager->AddListener(this, "player_death", true);
            g_pGameEventManager->AddListener(this, "round_reset", true);
        }

        s_bPluginLoaded = true;
        Msg("[ins_dm] Loaded v%s (mode=%d)\n", INSDM_VERSION, insdm_mode.GetInt());
        return true;
    }

    virtual void Unload(void)
    {
        s_bPluginLoaded = false;
        if (g_pGameEventManager)
            g_pGameEventManager->RemoveListener(this);

        if (s_bLevelActive)
        {
            DM_ClearAllSpawnProtection();
            DM_SetObjectivesHidden(false);
            DM_SetFFMsgSuppressed(false);
            DM_SetCommanderPromotionsSuppressed(false);
        }
        UninstallChatCommandHooks();
        DM_HooksUninstallAll();
        DM_SpawnsReset();
        DM_LoadoutResetAll();

        if (g_pCVar)
            g_pCVar->UnlinkVariables(FCVAR_PLUGIN);

        Msg("[ins_dm] Unloaded cleanly.\n");
    }

    virtual void Pause(void) {}
    virtual void UnPause(void) {}
    virtual const char *GetPluginDescription(void) { return "Insurgency Deathmatch (TDM & FFA) " INSDM_VERSION; }

    virtual void LevelInit(char const *pMapName)
    {
        s_szCurrentMap[0] = 0;
        if (pMapName)
        {
            strncpy(s_szCurrentMap, pMapName, sizeof(s_szCurrentMap) - 1);
            s_szCurrentMap[sizeof(s_szCurrentMap) - 1] = 0;
        }
        memset(s_bPendingSpawnSetup, 0, sizeof(s_bPendingSpawnSetup));
        s_nAppliedMode = -1;
        s_bServerFramesReady = false;
        s_bSpawnLoadPending = true;
        s_bPostCfgConVarsReasserted = false;
        s_flLevelStartTime = g_pGlobals ? g_pGlobals->curtime : 0.0f;

        DM_ResetCachedOffsets();
        DM_HooksOnLevelInit();
        DM_SpawnsReset();
        DM_LoadoutResetAll();
        DM_LoadTeamNamesFromImc(s_szCurrentMap);

        ExecuteCfgFile("cfg/ins_dm.cfg");
        if (s_szCurrentMap[0])
        {
            char mapCfg[128];
            _snprintf(mapCfg, sizeof(mapCfg), "cfg/ins_dm/map_%s.cfg", s_szCurrentMap);
            ExecuteCfgFile(mapCfg);
        }
        DM_MatchOnLevelInit(s_szCurrentMap, insdm_mode.GetInt());
    }

    virtual void ServerActivate(edict_t *pEdictList, int edictCount, int clientMax)
    {
        (void)pEdictList; (void)edictCount; (void)clientMax;
        DM_RefreshCachedOffsets();
        DM_HooksInstallIfReady();
        InstallChatCommandHooks();
        s_bLevelActive = true;
        s_bServerFramesReady = false;
        s_bPostCfgConVarsReasserted = false;
        s_flLevelStartTime = g_pGlobals ? g_pGlobals->curtime : 0.0f;
        if (insdm_mode.GetInt() != DM_MODE_OFF)
        {
            SyncModeTransition(false);
            if (DM_SpawnsCount() == 0 && s_szCurrentMap[0])
                DM_SpawnsLoadForMap(s_szCurrentMap);
            s_bSpawnLoadPending = false;
            // Defer barrier Kill/KillHierarchy inputs until GameFrame() so we never
            // enqueue deletions prior to CServerGameDLL::ServerActivate()->ResetDeleteList().
            DM_SetObjectivesHidden(true);
            DM_SetCommanderPromotionsSuppressed(true);
        }
    }

    virtual void GameFrame(bool simulating)
    {
        if (!simulating || !g_pGlobals) return;
        s_bServerFramesReady = true;

        int mode = insdm_mode.GetInt();
        if (mode != s_nAppliedMode)
            SyncModeTransition(false);

        if (mode == DM_MODE_OFF)
            return;

        DM_RefreshCachedOffsets();
        DM_HooksInstallIfReady();

        if (s_bSpawnLoadPending && s_szCurrentMap[0])
        {
            DM_SpawnsLoadForMap(s_szCurrentMap);
            s_bSpawnLoadPending = false;
        }

        // Guard against curtime resetting to 0 after LevelInit/ServerActivate on map change
        if (g_pGlobals->curtime < s_flLevelStartTime)
            s_flLevelStartTime = g_pGlobals->curtime;

        // Wait 0.5s after level init before finalizing barrier pass and re-asserting
        // mode ConVars (in case server.cfg overwrote ins_forcesquadopen/mp_friendlyfire)
        if (g_pGlobals->curtime - s_flLevelStartTime >= 0.5f)
        {
            DM_DisableMapBarriers(s_szCurrentMap, true);
            if (!s_bPostCfgConVarsReasserted)
            {
                s_bPostCfgConVarsReasserted = true;
                DM_ApplyModeConVars(mode);
            }
        }

        // Keep reinforcements non-zero & disable native round timer expiry
        DM_KeepRoundAlive();

        // Process deferred post-spawn relocation + loadout + spawn protection
        int maxCli = g_pGlobals->maxClients;
        if (maxCli > INSDM_MAX_PLAYERS) maxCli = INSDM_MAX_PLAYERS;
        for (int i = 1; i <= maxCli; i++)
        {
            if (!s_bPendingSpawnSetup[i]) continue;
            s_bPendingSpawnSetup[i] = false;
            if (!DM_IsPlayerAlive(i)) continue;

            CBaseEntity *pPlayer = DM_GetBaseEntity(i);
            if (pPlayer)
                DM_HooksTryInstallPlayerVtable(pPlayer);

            DM_RelocatePlayerToBestSpawn(i, mode);
            DM_LoadoutApplyToPlayer(i);
            DM_GrantSpawnProtection(i, insdm_spawn_protection.GetFloat());
            if (!DM_IsClientBot(i))
                DM_SendClearObjOrder(i);
        }

        // Process team-menu skip completions, auto-slot idle joiners, spawn protection, respawns, and match/HUD/cleanup
        DM_LoadoutTickTeamSetup();
        DM_LoadoutTickAutoSlot();
        DM_TickSpawnProtection();
        DM_TickRespawns(!DM_MatchIsEnded());
        DM_MatchTick();
    }

    virtual void LevelShutdown(void)
    {
        s_bLevelActive = false;
        s_bServerFramesReady = false;
        memset(s_bPendingSpawnSetup, 0, sizeof(s_bPendingSpawnSetup));
        DM_ClearAllSpawnProtection();
        DM_ClearAllRespawns();
    }

    virtual void ClientActive(edict_t *pEntity)
    {
        if (!pEntity || !g_pEngine) return;
        int client = g_pEngine->IndexOfEdict(pEntity);
        if (client >= 1 && client <= INSDM_MAX_PLAYERS)
        {
            DM_LoadoutOnClientConnect(client);
            if (insdm_mode.GetInt() != DM_MODE_OFF && !DM_IsClientBot(client))
            {
                char msg[160];
                _snprintf(msg, sizeof(msg), "[DM] %s active! Type !guns in chat to choose your weapons.",
                          insdm_mode.GetInt() == DM_MODE_FFA ? "Free-for-All" : "Team Deathmatch");
                DM_SendChat(client, msg);
            }
        }
    }

    virtual void ClientDisconnect(edict_t *pEntity)
    {
        if (!pEntity || !g_pEngine) return;
        int client = g_pEngine->IndexOfEdict(pEntity);
        if (client >= 1 && client <= INSDM_MAX_PLAYERS)
        {
            s_bPendingSpawnSetup[client] = false;
            DM_CancelPlayerRespawn(client);
            DM_BreakSpawnProtection(client);
            DM_LoadoutOnClientDisconnect(client);
            DM_MatchOnClientDisconnect(client);
        }
    }

    virtual void ClientPutInServer(edict_t *pEntity, char const *playername)
    {
        (void)pEntity; (void)playername;
    }
    virtual void SetCommandClient(int index) { s_nCommandClientIndex = index; }
    virtual void ClientSettingsChanged(edict_t *pEdict) { (void)pEdict; }
    virtual PLUGIN_RESULT ClientConnect(bool *bAllowConnect, edict_t *pEntity,
                                        const char *pszName, const char *pszAddress,
                                        char *reject, int maxrejectlen)
    {
        (void)bAllowConnect; (void)pEntity; (void)pszName;
        (void)pszAddress; (void)reject; (void)maxrejectlen;
        return PLUGIN_CONTINUE;
    }

    virtual PLUGIN_RESULT ClientCommand(edict_t *pEntity)
    {
        if (!pEntity || !g_pEngine || insdm_mode.GetInt() == DM_MODE_OFF)
            return PLUGIN_CONTINUE;

        int client = g_pEngine->IndexOfEdict(pEntity);
        if (client < 1 || client > INSDM_MAX_PLAYERS)
            return PLUGIN_CONTINUE;

        const char *cmd = g_pEngine->Cmd_Argv(0);
        if (!cmd || !cmd[0]) return PLUGIN_CONTINUE;

        // Built-in team menu (`CAllegiance`) selection -> skip class selection and deploy into random slot
        if (_stricmp(cmd, "pteamsetup") == 0 && g_pEngine->Cmd_Argc() == 2)
        {
            int arg = atoi(g_pEngine->Cmd_Argv(1));
            if (DM_LoadoutHandleTeamSetup(client, arg))
                return PLUGIN_STOP;
            return PLUGIN_CONTINUE;
        }

        // Native ShowMenu response
        if (_stricmp(cmd, "menuselect") == 0 && g_pEngine->Cmd_Argc() >= 2)
        {
            int key = atoi(g_pEngine->Cmd_Argv(1));
            if (DM_LoadoutHandleMenuSelect(client, key))
                return PLUGIN_STOP;
            return PLUGIN_CONTINUE;
        }

        // Direct console commands
        if (_stricmp(cmd, "guns") == 0 || _stricmp(cmd, "dm_guns") == 0)
        {
            DM_LoadoutOpenMenu(client);
            return PLUGIN_STOP;
        }

        // Chat commands fallback (`say2` / `say` / `say_team`)
        if (_stricmp(cmd, "say2") == 0)
        {
            if (TryHandleChatCommand(client, true))
                return PLUGIN_STOP;
        }
        else if (_stricmp(cmd, "say") == 0 || _stricmp(cmd, "say_team") == 0)
        {
            if (TryHandleChatCommand(client, false))
                return PLUGIN_STOP;
        }

        return PLUGIN_CONTINUE;
    }

    virtual PLUGIN_RESULT NetworkIDValidated(const char *pszUserName, const char *pszNetworkID)
    {
        (void)pszUserName; (void)pszNetworkID;
        return PLUGIN_CONTINUE;
    }

    // ---- IGameEventListener2 -----------------------------------------------
    virtual void FireGameEvent(IGameEvent *event)
    {
        if (!event || insdm_mode.GetInt() == DM_MODE_OFF) return;
        const char *name = event->GetName();
        if (!name) return;

        if (strcmp(name, "player_spawn") == 0)
        {
            // Ignore dead-spawns (Insurgency fires player_spawn with dead=true on join)
            if (event->GetBool("dead"))
                return;
            int client = DM_FindClientByUserId(event->GetInt("userid"));
            if (client >= 1 && client <= INSDM_MAX_PLAYERS)
            {
                DM_CancelPlayerRespawn(client);
                s_bPendingSpawnSetup[client] = true;
            }
        }
        else if (strcmp(name, "player_death") == 0)
        {
            int victim = DM_FindClientByUserId(event->GetInt("userid"));
            int attacker = DM_FindClientByUserId(event->GetInt("attacker"));
            bool wasLive = (DM_MatchGetState().phase == DM_PHASE_LIVE);

            if (victim >= 1 && victim <= INSDM_MAX_PLAYERS)
            {
                s_bPendingSpawnSetup[victim] = false;
                DM_BreakSpawnProtection(victim);
            }

            DM_MatchOnPlayerDeath(attacker, victim);

            if (wasLive && attacker >= 1 && attacker <= INSDM_MAX_PLAYERS && attacker != victim)
            {
                const char *killWpn = event->GetString("weapon");
                bool isProjectileKill = (killWpn && strcmp(killWpn, "world") == 0);
                DM_LoadoutOnPlayerKill(attacker, isProjectileKill);
            }

            if (victim >= 1 && victim <= INSDM_MAX_PLAYERS && !DM_MatchIsEnded())
                DM_SchedulePlayerRespawn(victim, insdm_respawn_delay.GetFloat());
        }
        else if (strcmp(name, "round_reset") == 0)
        {
            // Re-clear any recreated map barriers after a round reset
            DM_HooksOnRoundReset();
            DM_ApplyModeConVars(insdm_mode.GetInt());
        }
    }
};

static CInsDMPlugin g_InsDMPlugin;

// ---- Read-only cross-plugin state interface (INSDM_State001) ---------------
static int DMState_GetMode()
{
    if (!s_bPluginLoaded)
        return INSDM_STATE_MODE_OFF;
    int m = insdm_mode.GetInt();
    if (m < INSDM_STATE_MODE_OFF || m > INSDM_STATE_MODE_FFA)
        return INSDM_STATE_MODE_OFF;
    return m;
}

static int DMState_GetMatchPhase()
{
    if (!s_bPluginLoaded || insdm_mode.GetInt() == DM_MODE_OFF)
        return INSDM_STATE_PHASE_IDLE;
    return DM_MatchGetState().phase;
}

static int DMState_GetAllowExplosives()
{
    return insdm_allow_explosives.GetBool() ? 1 : 0;
}

static int DMState_GetRefillOnKill()
{
    return insdm_refill_on_kill.GetBool() ? 1 : 0;
}

static int DMState_IsSpawnProtected(int entIndex)
{
    if (!s_bPluginLoaded || insdm_mode.GetInt() == DM_MODE_OFF)
        return 0;
    return DM_IsSpawnProtected(entIndex) ? 1 : 0;
}

static InsDMStateV1 s_DMStateAPI = {
    INSDM_STATE_ABI_VERSION,
    (int)sizeof(InsDMStateV1),
    DMState_GetMode,
    DMState_GetMatchPhase,
    DMState_GetAllowExplosives,
    DMState_GetRefillOnKill,
    DMState_IsSpawnProtected
};

// ---- Hand-rolled CreateInterface (standalone VSP, no MetaMod required) -----
#ifdef _LINUX
  #define VSP_EXPORT extern "C" __attribute__((visibility("default")))
#else
  #define VSP_EXPORT extern "C" __declspec(dllexport)
#endif

VSP_EXPORT void *CreateInterface(const char *pName, int *pReturnCode)
{
    if (pName && strcmp(pName, INTERFACEVERSION_ISERVERPLUGINCALLBACKS) == 0)
    {
        if (pReturnCode) *pReturnCode = IFACE_OK;
        return static_cast<IServerPluginCallbacks *>(&g_InsDMPlugin);
    }
    if (pName && strcmp(pName, INSDM_STATE_INTERFACE_VERSION) == 0)
    {
        if (!s_bPluginLoaded)
        {
            if (pReturnCode) *pReturnCode = IFACE_FAILED;
            return NULL;
        }
        if (pReturnCode) *pReturnCode = IFACE_OK;
        return &s_DMStateAPI;
    }
    if (pReturnCode) *pReturnCode = IFACE_FAILED;
    return NULL;
}

// ============================================================================
// dm_engine.h - Cross-platform engine helpers, SendProp resolution, player &
//               weapon primitives, and native Source 2006 usermessages.
// ============================================================================
#pragma once

#include <stddef.h>
#include "vector.h"
#include "dm_offsets.h"

struct edict_t;
class CBaseEntity;
class SendProp;
class IVEngineServer;
class IPlayerInfoManager;
class IEngineTrace;
class ICvar;
class CGlobalVars;
class IServerPluginHelpers;

extern IVEngineServer       *g_pEngine;
extern IPlayerInfoManager   *g_pPlayerInfoManager;
extern IEngineTrace         *g_pEngineTrace;
extern ICvar                *g_pCVar;
extern CGlobalVars          *g_pGlobals;
extern IServerPluginHelpers *g_pHelpers;

// ---- Memory protection & symbol/pattern resolution -------------------------
bool DM_MakeWritable(void *addr, size_t size, unsigned long *oldProtect);
bool DM_RestoreProtection(void *addr, size_t size, unsigned long oldProtect, bool code);

#ifndef _LINUX
unsigned char *DM_FindWindowsTextPattern(const unsigned char *pattern,
                                         const char *mask,
                                         size_t patternSize);
#endif

// ---- GameRules & CRunningMode access ---------------------------------------
void  *DM_GetGameRules();
void  *DM_GetRunningMode();
bool   DM_IsRunningModeActive();

// ---- SendProp / offset cache -----------------------------------------------
void DM_ResetCachedOffsets();
void DM_RefreshCachedOffsets();

int       DM_FindSendPropOffset(const char *serverClassName, const char *propName);
SendProp *DM_FindSendProp(const char *serverClassName, const char *propName);
void      DM_MarkRulesProxyChanged();
void      DM_SyncPlayerScoreboardKD(int client, int kills, int deaths);
void      DM_SetPlayerRenderAlpha(int client, bool translucent, int alpha);

// ---- Player queries & entity helpers ---------------------------------------
edict_t     *DM_GetPlayerEdict(int client);
CBaseEntity *DM_GetBaseEntity(int entIndex);
int          DM_EntIndexOfBaseEntity(CBaseEntity *pEnt);
int          DM_FindClientByUserId(int userid);
bool         DM_IsClientInGame(int client);
bool         DM_IsClientBot(int client);
bool         DM_IsPlayerAlive(int client);
int          DM_GetPlayerTeam(int client);
int          DM_GetPlayerHealth(int client);
void         DM_SetPlayerHealth(int client, int hp);
bool         DM_GetPlayerOrigin(int client, Vector &out);
const char  *DM_GetPlayerName(int client);
int          DM_GetPlayerUserId(int client);
bool         DM_PlayerHasSquadSlot(int client);
int          DM_GetTeamPlayerCount(int team);

// ---- Team / CPlayTeam helpers ----------------------------------------------
CBaseEntity *DM_FindPlayTeamEntity(int teamNum);
void         DM_ForceTeamReinforcementWave(int teamNum);
void         DM_KeepTeamReinforcementsFull();
void         DM_SetTeamScore(int teamNum, int score);
const char  *DM_GetTeamDisplayName(int teamNum);
void         DM_LoadTeamNamesFromImc(const char *mapName);

// ---- Objective visibility, capture bar & squad order suppression -----------
void DM_MarkEdictChanged(edict_t *ed);
void DM_ResetSavedObjectives();
void DM_SetObjectivesHidden(bool hide);
void DM_ClearAllSquadObjOrders(bool forceBroadcast);
void DM_SetCommanderPromotionsSuppressed(bool suppress);
void DM_ClearAllPlayerCurrentObjectives();

// ---- Player actions (virtual calls) ----------------------------------------
const char  *DM_GetEntityTargetName(CBaseEntity *pEnt);
bool         DM_AcceptInput(CBaseEntity *pEnt, const char *szInput);
bool         DM_PlayerSpawn(CBaseEntity *pPlayer);
bool         DM_PlayerTeleport(CBaseEntity *pPlayer, const Vector *pos, const QAngle *ang, const Vector *vel);
void         DM_PlayerRemoveAllWeapons(CBaseEntity *pPlayer);
CBaseEntity *DM_PlayerCreateWeapon(CBaseEntity *pPlayer, int weaponId, int clips, int ammo);
bool         DM_PlayerSwitchWeapon(CBaseEntity *pPlayer, CBaseEntity *pWeapon);
void         DM_WeaponPreChamber(CBaseEntity *pWeapon);
void         DM_FinishWeaponEquipInstant(CBaseEntity *pPlayer, CBaseEntity *pWeapon);
bool         DM_RefillActiveWeaponClip(int client, int maxClipFallback, bool isProjectileKill = false);
int          DM_GetWeaponId(CBaseEntity *pWeapon);

// ---- UserMessages (resolved dynamically via IServerGameDLL) ----------------
void DM_ResolveUserMessages();
void DM_SendChat(int clientOrZeroForAll, const char *msg);
void DM_SendCenterText(int clientOrZeroForAll, const char *msg);
void DM_SendHintText(int clientOrZeroForAll, const char *msg);
void DM_SendHudMsg(int clientOrZeroForAll, int channel,
                   float x, float y,
                   int r, int g, int b, int a,
                   float fadeIn, float fadeOut, float holdTime,
                   const char *msg);
void DM_SendShowMenu(int client, int validSlotsMask, int displayTimeSec, bool needMore, const char *text);
void DM_SendVGUIMenu(int client, const char *panelName, bool show);
void DM_SendClearObjOrder(int clientOrZeroForAll);
void DM_SendClearPlayerStatus(int clientOrZeroForAll);

// ---- Server ConVar save/override/restore -----------------------------------
int  DM_GetConVarInt(const char *name, int defaultVal);
void DM_SetSavedConVarInt(const char *name, int value);
void DM_RestoreAllSavedConVars();
void DM_GetGameDir(char *out, size_t outSize);

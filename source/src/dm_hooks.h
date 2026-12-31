// ============================================================================
// dm_hooks.h - CINSRules & CINSPlayer vtable hooks for TDM/FFA damage,
//              relationship, objective suppression, spawn protection break,
//              round keep-alive, and individual per-player respawn scheduling.
// ============================================================================
#pragma once

class CBaseEntity;

// Lifecycle
void DM_HooksInstallIfReady();
void DM_HooksTryInstallPlayerVtable(CBaseEntity *pPlayer);
void DM_HooksUninstallAll();
void DM_HooksOnLevelInit();
void DM_HooksOnRoundReset();

// Mode transitions & map barriers
void        DM_ApplyModeConVars(int mode);
const char *DM_GetMapBarrierAction(const char *mapName,
                                   const char *classname,
                                   const char *targetname);
void        DM_DisableMapBarriers(const char *mapName, bool markDone = true, bool force = false);
void        DM_KeepRoundAlive();
void        DM_SetFFMsgSuppressed(bool suppress);

// Spawn protection
int  DM_ClampSpawnProtectionAlpha(int alpha);
bool DM_ShouldApplySpawnProtectionVisual(float durationSec, int alpha);
void DM_GrantSpawnProtection(int client, float durationSec);
void DM_BreakSpawnProtection(int client);
bool DM_IsSpawnProtected(int client);
void DM_TickSpawnProtection();
void DM_ClearAllSpawnProtection();

// Individual per-player respawn queue & commander promotion suppression
bool DM_ShouldClearReinforcementTimer(float startReinforceTime, float now, float allowFallbackUntil);
bool DM_ApplyCommanderPromoSuppression(bool suppress,
                                       unsigned int *pPendingHandle,
                                       unsigned char *pPromoPending,
                                       float *pNoCmdrTimer);
void DM_SchedulePlayerRespawn(int client, float delaySec);
void DM_ScheduleImmediateDeploy(int client);
void DM_CancelPlayerRespawn(int client);
void DM_ClearAllRespawns();
void DM_TickRespawns(bool allowRespawns);

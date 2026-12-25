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

// Mode transitions
void DM_ApplyModeConVars(int mode);
void DM_DisableMapBarriers();
void DM_KeepRoundAlive();
void DM_SetFFMsgSuppressed(bool suppress);

// Spawn protection
void DM_GrantSpawnProtection(int client, float durationSec);
void DM_BreakSpawnProtection(int client);
bool DM_IsSpawnProtected(int client);
void DM_ClearAllSpawnProtection();

// Individual per-player respawn queue
void DM_SchedulePlayerRespawn(int client, float delaySec);
void DM_CancelPlayerRespawn(int client);
void DM_ClearAllRespawns();
void DM_TickRespawns(bool allowRespawns);

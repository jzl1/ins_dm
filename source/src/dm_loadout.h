// ============================================================================
// dm_loadout.h - Verified Insurgency MIC weapon catalog, per-player DM
//                loadouts, native ShowMenu + menuselect (!guns), external
//                `ins_dm loadout` command, auto-slotting, and kill refill.
// ============================================================================
#pragma once

enum DMWeaponSlot
{
    DMWPN_PRIMARY = 0,
    DMWPN_SECONDARY = 1,
    DMWPN_GRENADE = 2
};

struct DMWeaponDef
{
    int         id;
    const char *shortName;   // e.g. "ak47", "m4", "m9"
    const char *displayName; // e.g. "AK-47", "M4A1", "M9 Beretta"
    int         slot;
    int         clipSize;
    int         spareClips;
    bool        isExplosive;
    int         botWeight;   // relative weight for DM bot random loadouts
};

struct DMPlayerLoadout
{
    int  primaryId;
    int  secondaryId;
    bool initialized;
    bool manualOverride;     // true if set explicitly via !guns or `ins_dm loadout`
};

enum DMMenuState
{
    DMMENU_NONE = 0,
    DMMENU_MAIN = 1,
    DMMENU_PRIMARY = 2,
    DMMENU_SECONDARY = 3
};

enum DMTeamMenuAction
{
    DMTEAM_PASSTHROUGH = 0,      // Let engine handle normally (spectate, feature off, positive arg)
    DMTEAM_BLOCK_KEEP_MENU = 1,  // Intercept & leave changeteam open (mp_forceautoassign / mp_limitteams)
    DMTEAM_CLOSE_ONLY = 2,       // Already on desired team with slot: close changeteam without disturbing
    DMTEAM_ASSIGN_SLOT_ONLY = 3, // Already on desired team without slot: psquadsetup + immediate deploy
    DMTEAM_FULL_SETUP = 4        // Switch/join desired team + random slot via pfullsetup
};

struct DMTeamMenuDecision
{
    DMTeamMenuAction action;
    int              desiredTeam;
    int              setupTeamArg;     // 0 = Team 1, 1 = Team 2 (for pfullsetup)
    bool             immediateDeploy;  // true on initial join / unslotted, false on mid-match switch
    bool             allowFfaFallback; // true in FFA on initial join to spill over if chosen team is full
};

// Pure testable catalog & lookup helpers
const DMWeaponDef *DM_GetWeaponCatalog(int *outCount);
const DMWeaponDef *DM_FindWeaponById(int weaponId);
const DMWeaponDef *DM_FindWeaponByName(const char *name);
int                DM_GetWeaponClipSize(int weaponId);
int                DM_ResolveActiveWeaponClipCap(int activeWeaponId, int fallbackClipCap);
bool               DM_ShouldGrantSpareClip(int currentSpareClips, int maxSpareClips);
int                DM_ComputeLoadableRefillReserve(int currentReserve, int maxReserve);
int                DM_CollectAllowedWeapons(int slot, bool allowExplosives,
                                            const DMWeaponDef **outList, int maxOut);
const DMWeaponDef *DM_PickWeightedWeapon(int slot, bool allowExplosives,
                                         unsigned int randVal);

// Pure testable team-menu skip & auto-slot helpers
int                DM_PickRandomRoleId(unsigned int randVal);
int                DM_AutoSlotTeamArg(int team1Count, int team2Count);
DMTeamMenuDecision DM_DecideTeamMenuAction(int mode,
                                           bool skipClassMenu,
                                           int pteamArg,
                                           int currentTeam,
                                           bool hasSquadSlot,
                                           int team1Count,
                                           int team2Count,
                                           bool forceAutoAssign,
                                           int limitTeams);

#ifndef TESTING_NATIVE
void DM_LoadoutResetAll();
void DM_LoadoutClearPendingTeamPicks();
void DM_LoadoutOnClientConnect(int client);
void DM_LoadoutOnClientDisconnect(int client);

// Apply player's DM loadout (strips class weapons and equips chosen primary + secondary)
void DM_LoadoutApplyToPlayer(int client);

// Refill active weapon magazine (or RPG-7 launcher) on kill (if enabled)
void DM_LoadoutOnPlayerKill(int attackerClient, bool isProjectileKill = false);

// Native ShowMenu UI (`!guns` / `guns` / `menuselect`)
void DM_LoadoutOpenMenu(int client);
bool DM_LoadoutHandleMenuSelect(int client, int key); // returns true if consumed

// Built-in team menu (`pteamsetup -1/-2`) interception to skip class selection
bool DM_LoadoutHandleTeamSetup(int client, int pteamArg); // returns true if consumed
void DM_LoadoutTickTeamSetup();

// External / scriptable command: `ins_dm loadout <userid> <primary> [secondary]`
bool DM_LoadoutSetByCommand(int userid, const char *primaryName, const char *secondaryName,
                            char *errOut, int errSize);

// Auto-slot idle/unassigned joiners so players enter DM immediately
void DM_LoadoutTickAutoSlot();
#endif

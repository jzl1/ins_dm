// ============================================================================
// dm_loadout.cpp - Weapon catalog, per-player DM loadouts, native ShowMenu
//                  !guns UI, external loadout command, auto-slot, kill refill.
// ============================================================================
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dm_loadout.h"
#include "dm_offsets.h"

#ifndef TESTING_NATIVE
#include "tier0/dbg.h"
#include "eiface.h"
#include "edict.h"
#include "engine/iserverplugin.h"
#include "dm_engine.h"
#include "dm_hooks.h"
#include "cfgvar.h"

extern CfgVar insdm_allow_explosives;
extern CfgVar insdm_refill_on_kill;
extern CfgVar insdm_auto_slot;
extern CfgVar insdm_auto_slot_delay;
extern CfgVar insdm_instant_weapon_swap;
extern CfgVar insdm_fast_equip;
extern CfgVar insdm_bot_random_loadout;
extern CfgVar insdm_debug;
#endif

// ---- Verified Insurgency MIC weapon catalog (from GetWeaponID() in IDA) ----
static const DMWeaponDef s_weaponCatalog[] = {
    // Primaries (non-explosive) — weighted heavily toward rifles/carbines,
    // with smaller shares for LMGs, DMRs/snipers, and shotguns.
    {  4, "m4",      "M4A1 Aimpoint",  DMWPN_PRIMARY,   30, 5, false, 14 },
    {  5, "m4med",   "M4A1 Vert Grip", DMWPN_PRIMARY,   30, 5, false, 12 },
    {  2, "m16a4",   "M16A4",          DMWPN_PRIMARY,   30, 5, false, 12 },
    { 14, "ak47",    "AK-47",          DMWPN_PRIMARY,   30, 5, false, 14 },
    { 24, "aks74u",  "AKS-74U",        DMWPN_PRIMARY,   30, 5, false, 12 },
    { 18, "fnfal",   "FN FAL",         DMWPN_PRIMARY,   20, 5, false,  8 },
    {  8, "m14",     "M14 EBR",        DMWPN_PRIMARY,   20, 5, false,  7 },
    { 19, "sks",     "SKS",            DMWPN_PRIMARY,   10, 9, false,  6 },
    { 22, "svd",     "SVD Dragunov",   DMWPN_PRIMARY,   10, 5, false,  4 },
    { 21, "l42a1",   "L42A1 Sniper",   DMWPN_PRIMARY,   10, 5, false,  4 },
    {  9, "m249",    "M249 SAW",       DMWPN_PRIMARY,  200, 3, false,  5 },
    { 15, "rpk",     "RPK",            DMWPN_PRIMARY,   75, 3, false,  5 },
    { 10, "m1014",   "M1014 Shotgun",  DMWPN_PRIMARY,    7, 5, false,  4 },
    { 20, "toz",     "TOZ-194",        DMWPN_PRIMARY,    6, 5, false,  4 },
    // Primaries (explosive — gated by insdm_allow_explosives)
    {  3, "m16m203", "M16A4 M203",     DMWPN_PRIMARY,   30, 5, true,   4 },
    { 16, "rpg7",    "RPG-7",          DMWPN_PRIMARY,    1, 2, true,   2 },
    // Sidearms
    {  6, "m9",      "M9 Beretta",     DMWPN_SECONDARY, 15, 3, false, 10 },
    {  7, "1911",    "M1911 .45",      DMWPN_SECONDARY,  7, 3, false,  8 },
    { 17, "makarov", "Makarov",        DMWPN_SECONDARY, 10, 3, false, 10 },
    // Grenades (optional when allow_explosives=1)
    {  0, "m67",     "M67 Frag",       DMWPN_GRENADE,    1, 1, true,   1 },
    { 13, "rgd5",    "RGD-5 Frag",     DMWPN_GRENADE,    1, 1, true,   1 },
    {  1, "m18",     "M18 Smoke",      DMWPN_GRENADE,    1, 1, false,  1 },
};

static const int s_weaponCatalogCount = (int)(sizeof(s_weaponCatalog) / sizeof(s_weaponCatalog[0]));

static int StrCaseEq(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b)
    {
        char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
        if (ca != cb) return 0;
        a++; b++;
    }
    return *a == 0 && *b == 0;
}

const DMWeaponDef *DM_GetWeaponCatalog(int *outCount)
{
    if (outCount) *outCount = s_weaponCatalogCount;
    return s_weaponCatalog;
}

const DMWeaponDef *DM_FindWeaponById(int weaponId)
{
    for (int i = 0; i < s_weaponCatalogCount; i++)
    {
        if (s_weaponCatalog[i].id == weaponId)
            return &s_weaponCatalog[i];
    }
    return NULL;
}

const DMWeaponDef *DM_FindWeaponByName(const char *name)
{
    if (!name || !name[0]) return NULL;
    // Accept either "ak47" or "weapon_ak47"
    const char *trimmed = name;
    if (strncmp(trimmed, "weapon_", 7) == 0)
        trimmed += 7;
    for (int i = 0; i < s_weaponCatalogCount; i++)
    {
        if (StrCaseEq(s_weaponCatalog[i].shortName, trimmed) ||
            StrCaseEq(s_weaponCatalog[i].displayName, name))
            return &s_weaponCatalog[i];
    }
    return NULL;
}

int DM_GetWeaponClipSize(int weaponId)
{
    const DMWeaponDef *def = DM_FindWeaponById(weaponId);
    return def ? def->clipSize : 30;
}

int DM_ResolveActiveWeaponClipCap(int activeWeaponId, int fallbackClipCap)
{
    const DMWeaponDef *def = DM_FindWeaponById(activeWeaponId);
    if (def)
    {
        // Grenades and single-shot launchers (RPG-7, id=16) are not magazine weapons.
        if (def->slot == DMWPN_GRENADE || def->id == 16)
            return 0;
        return def->clipSize;
    }
    return (fallbackClipCap > 0) ? fallbackClipCap : 0;
}

bool DM_ShouldGrantSpareClip(int currentSpareClips, int maxSpareClips)
{
    return currentSpareClips >= 0 && maxSpareClips > 0 && currentSpareClips < maxSpareClips;
}

int DM_ComputeLoadableRefillReserve(int currentReserve, int maxReserve)
{
    if (currentReserve < 0) return currentReserve;
    if (maxReserve > 0 && currentReserve < maxReserve)
        return currentReserve + 1;
    return currentReserve;
}

int DM_CollectAllowedWeapons(int slot, bool allowExplosives,
                             const DMWeaponDef **outList, int maxOut)
{
    if (!outList || maxOut <= 0) return 0;
    int n = 0;
    for (int i = 0; i < s_weaponCatalogCount && n < maxOut; i++)
    {
        if (s_weaponCatalog[i].slot != slot) continue;
        if (s_weaponCatalog[i].isExplosive && !allowExplosives) continue;
        outList[n++] = &s_weaponCatalog[i];
    }
    return n;
}

const DMWeaponDef *DM_PickWeightedWeapon(int slot, bool allowExplosives,
                                         unsigned int randVal)
{
    const DMWeaponDef *list[32];
    int n = DM_CollectAllowedWeapons(slot, allowExplosives, list, 32);
    if (n <= 0) return NULL;

    unsigned int totalWeight = 0;
    for (int i = 0; i < n; i++)
    {
        int w = list[i]->botWeight;
        if (w < 1) w = 1;
        totalWeight += (unsigned int)w;
    }
    if (totalWeight == 0) return list[0];

    unsigned int target = randVal % totalWeight;
    unsigned int accum = 0;
    for (int i = 0; i < n; i++)
    {
        int w = list[i]->botWeight;
        if (w < 1) w = 1;
        accum += (unsigned int)w;
        if (target < accum)
            return list[i];
    }
    return list[n - 1];
}

// ============================================================================
// Engine-integrated loadout state, native ShowMenu, auto-slot, kill refill
// ============================================================================
#ifndef TESTING_NATIVE

static DMPlayerLoadout s_loadouts[INSDM_MAX_PLAYERS + 1];
static int             s_menuState[INSDM_MAX_PLAYERS + 1];
static int             s_menuPage[INSDM_MAX_PLAYERS + 1];
static float           s_clientJoinTime[INSDM_MAX_PLAYERS + 1];
static float           s_nextAutoSlotTry[INSDM_MAX_PLAYERS + 1];
static int             s_autoSlotStep[INSDM_MAX_PLAYERS + 1];

// Same 16 sparse role IDs emitted by stock USMC/Iraqi menus (verified in insbots)
static const int s_roleIds[16] = {
    9, 13, 25, 29, 10, 5, 21, 6,
    22, 17, 33, 18, 34, 26, 14, 30
};

static void EnsureDefaultLoadout(int client)
{
    if (client < 1 || client > INSDM_MAX_PLAYERS) return;
    if (!s_loadouts[client].initialized)
    {
        int team = DM_GetPlayerTeam(client);
        // Default to AK-47 + Makarov on Team 1, M4A1 + M9 on Team 2
        s_loadouts[client].primaryId = (team == INS_TEAM_TWO) ? 4 : 14;
        s_loadouts[client].secondaryId = (team == INS_TEAM_TWO) ? 6 : 17;
        s_loadouts[client].initialized = true;
    }
    // Enforce explosive toggle if admin disabled explosives mid-match
    if (!insdm_allow_explosives.GetBool())
    {
        const DMWeaponDef *p = DM_FindWeaponById(s_loadouts[client].primaryId);
        if (!p || p->isExplosive)
            s_loadouts[client].primaryId = 4; // M4A1 fallback
    }
}

void DM_LoadoutResetAll()
{
    memset(s_loadouts, 0, sizeof(s_loadouts));
    memset(s_menuState, 0, sizeof(s_menuState));
    memset(s_menuPage, 0, sizeof(s_menuPage));
    memset(s_clientJoinTime, 0, sizeof(s_clientJoinTime));
    memset(s_nextAutoSlotTry, 0, sizeof(s_nextAutoSlotTry));
    memset(s_autoSlotStep, 0, sizeof(s_autoSlotStep));
}

void DM_LoadoutOnClientConnect(int client)
{
    if (client < 1 || client > INSDM_MAX_PLAYERS) return;
    s_loadouts[client].initialized = false;
    s_loadouts[client].manualOverride = false;
    s_menuState[client] = DMMENU_NONE;
    s_menuPage[client] = 0;
    s_clientJoinTime[client] = g_pGlobals ? g_pGlobals->curtime : 0.0f;
    s_nextAutoSlotTry[client] = 0.0f;
    s_autoSlotStep[client] = 0;
}

void DM_LoadoutOnClientDisconnect(int client)
{
    if (client < 1 || client > INSDM_MAX_PLAYERS) return;
    s_loadouts[client].initialized = false;
    s_loadouts[client].manualOverride = false;
    s_menuState[client] = DMMENU_NONE;
    s_menuPage[client] = 0;
    s_clientJoinTime[client] = 0.0f;
    s_nextAutoSlotTry[client] = 0.0f;
    s_autoSlotStep[client] = 0;
}

static void RollBotWeightedLoadout(int client)
{
    bool allowExp = insdm_allow_explosives.GetBool();
    const DMWeaponDef *pri = DM_PickWeightedWeapon(DMWPN_PRIMARY, allowExp, (unsigned int)rand());
    const DMWeaponDef *sec = DM_PickWeightedWeapon(DMWPN_SECONDARY, allowExp, (unsigned int)rand());
    s_loadouts[client].primaryId = pri ? pri->id : 4;
    s_loadouts[client].secondaryId = sec ? sec->id : 6;
    s_loadouts[client].initialized = true;
}

void DM_LoadoutApplyToPlayer(int client)
{
    if (client < 1 || client > INSDM_MAX_PLAYERS) return;
    if (!DM_IsPlayerAlive(client)) return;

    CBaseEntity *pPlayer = DM_GetBaseEntity(client);
    if (!pPlayer) return;

    if (DM_IsClientBot(client) && !s_loadouts[client].manualOverride)
    {
        int botMode = insdm_bot_random_loadout.GetInt();
        if (botMode == 1 || (botMode == 2 && !s_loadouts[client].initialized))
            RollBotWeightedLoadout(client);
    }

    EnsureDefaultLoadout(client);
    const DMWeaponDef *pri = DM_FindWeaponById(s_loadouts[client].primaryId);
    const DMWeaponDef *sec = DM_FindWeaponById(s_loadouts[client].secondaryId);
    if (!pri) pri = DM_FindWeaponById(4);
    if (!sec) sec = DM_FindWeaponById(6);

    DM_PlayerRemoveAllWeapons(pPlayer);

    bool fastEquip = insdm_fast_equip.GetBool();
    CBaseEntity *priEnt = NULL;
    if (pri)
    {
        int ammo = (pri->id == 16) ? 2 : 0; // RPG-7 uses ammo count
        priEnt = DM_PlayerCreateWeapon(pPlayer, pri->id, pri->spareClips, ammo);
        if (priEnt && fastEquip)
            DM_WeaponPreChamber(priEnt);
    }
    if (sec)
    {
        CBaseEntity *secEnt = DM_PlayerCreateWeapon(pPlayer, sec->id, sec->spareClips, 0);
        if (secEnt && fastEquip)
            DM_WeaponPreChamber(secEnt);
    }
    if (insdm_allow_explosives.GetBool())
    {
        // Give 1 frag grenade when explosives are enabled
        int grenId = (DM_GetPlayerTeam(client) == INS_TEAM_TWO) ? 0 : 13;
        DM_PlayerCreateWeapon(pPlayer, grenId, 0, 1);
    }

    if (priEnt)
    {
        DM_PlayerSwitchWeapon(pPlayer, priEnt);
        if (fastEquip)
            DM_FinishWeaponEquipInstant(pPlayer, priEnt);
    }

    if (insdm_debug.GetBool())
        Msg("[ins_dm] Equipped client %d: primary=%s secondary=%s\n",
            client, pri ? pri->shortName : "none", sec ? sec->shortName : "none");
}

void DM_LoadoutOnPlayerKill(int attackerClient, bool isProjectileKill)
{
    if (!insdm_refill_on_kill.GetBool()) return;
    if (attackerClient < 1 || attackerClient > INSDM_MAX_PLAYERS) return;
    if (!DM_IsPlayerAlive(attackerClient)) return;

    EnsureDefaultLoadout(attackerClient);
    int clipCap = DM_GetWeaponClipSize(s_loadouts[attackerClient].primaryId);
    DM_RefillActiveWeaponClip(attackerClient, clipCap, isProjectileKill);
}

// ---- Native ShowMenu UI (!guns) --------------------------------------------
static void SendMainMenu(int client)
{
    EnsureDefaultLoadout(client);
    const DMWeaponDef *pri = DM_FindWeaponById(s_loadouts[client].primaryId);
    const DMWeaponDef *sec = DM_FindWeaponById(s_loadouts[client].secondaryId);

    char text[220];
    _snprintf(text, sizeof(text),
              "=== DM Weapons ===\n"
              "Cur: %s / %s\n"
              "1. Primary Weapon\n"
              "2. Sidearm\n"
              "3. Equip Now\n"
              "4. Random Loadout\n"
              "0. Exit",
              pri ? pri->displayName : "?",
              sec ? sec->displayName : "?");
    text[sizeof(text) - 1] = 0;

    s_menuState[client] = DMMENU_MAIN;
    s_menuPage[client] = 0;
    // Keys 1,2,3,4 and 0 (bit 9)
    int mask = (1 << 0) | (1 << 1) | (1 << 2) | (1 << 3) | (1 << 9);
    DM_SendShowMenu(client, mask, 25, false, text);
}

static void SendPrimaryMenu(int client, int page)
{
    const DMWeaponDef *list[32];
    int total = DM_CollectAllowedWeapons(DMWPN_PRIMARY, insdm_allow_explosives.GetBool(), list, 32);
    if (total <= 0) { s_menuState[client] = DMMENU_NONE; return; }

    const int perPage = 7;
    int maxPage = (total - 1) / perPage;
    if (page < 0) page = 0;
    if (page > maxPage) page = maxPage;

    int start = page * perPage;
    int end = start + perPage;
    if (end > total) end = total;

    char text[230];
    int off = _snprintf(text, sizeof(text), "Primary (%d/%d):\n", page + 1, maxPage + 1);
    int mask = (1 << 9); // 0 = Back

    for (int i = start; i < end; i++)
    {
        int keyIdx = i - start; // 0..6 -> keys 1..7
        mask |= (1 << keyIdx);
        off += _snprintf(text + off, (int)sizeof(text) - off, "%d. %s\n", keyIdx + 1, list[i]->displayName);
        if (off >= (int)sizeof(text) - 32) break;
    }
    if (page > 0)
    {
        mask |= (1 << 7); // key 8 = Prev
        off += _snprintf(text + off, (int)sizeof(text) - off, "8. Prev\n");
    }
    if (page < maxPage)
    {
        mask |= (1 << 8); // key 9 = Next
        off += _snprintf(text + off, (int)sizeof(text) - off, "9. Next\n");
    }
    _snprintf(text + off, (int)sizeof(text) - off, "0. Back");
    text[sizeof(text) - 1] = 0;

    s_menuState[client] = DMMENU_PRIMARY;
    s_menuPage[client] = page;
    DM_SendShowMenu(client, mask, 25, false, text);
}

static void SendSecondaryMenu(int client)
{
    const DMWeaponDef *list[16];
    int total = DM_CollectAllowedWeapons(DMWPN_SECONDARY, insdm_allow_explosives.GetBool(), list, 16);
    if (total <= 0) { s_menuState[client] = DMMENU_NONE; return; }

    char text[200];
    int off = _snprintf(text, sizeof(text), "Sidearm:\n");
    int mask = (1 << 9); // 0 = Back
    for (int i = 0; i < total && i < 7; i++)
    {
        mask |= (1 << i);
        off += _snprintf(text + off, (int)sizeof(text) - off, "%d. %s\n", i + 1, list[i]->displayName);
    }
    _snprintf(text + off, (int)sizeof(text) - off, "0. Back");
    text[sizeof(text) - 1] = 0;

    s_menuState[client] = DMMENU_SECONDARY;
    s_menuPage[client] = 0;
    DM_SendShowMenu(client, mask, 25, false, text);
}

void DM_LoadoutOpenMenu(int client)
{
    if (client < 1 || client > INSDM_MAX_PLAYERS) return;
    if (!DM_IsClientInGame(client) || DM_IsClientBot(client)) return;
    SendMainMenu(client);
}

static void ApplyIfAllowedNow(int client, const char *label)
{
    bool canSwapNow = DM_IsPlayerAlive(client) &&
                      (insdm_instant_weapon_swap.GetBool() || DM_IsSpawnProtected(client));
    char msg[128];
    if (canSwapNow)
    {
        DM_LoadoutApplyToPlayer(client);
        _snprintf(msg, sizeof(msg), "[DM] Equipped %s.", label);
    }
    else
    {
        _snprintf(msg, sizeof(msg), "[DM] Selected %s (applies on next spawn).", label);
    }
    msg[sizeof(msg) - 1] = 0;
    DM_SendChat(client, msg);
}

bool DM_LoadoutHandleMenuSelect(int client, int key)
{
    if (client < 1 || client > INSDM_MAX_PLAYERS) return false;
    int state = s_menuState[client];
    if (state == DMMENU_NONE) return false;

    // Source menuselect sends 1..9 and 10 (for key 0)
    if (state == DMMENU_MAIN)
    {
        if (key == 1) { SendPrimaryMenu(client, 0); return true; }
        if (key == 2) { SendSecondaryMenu(client); return true; }
        if (key == 3)
        {
            s_menuState[client] = DMMENU_NONE;
            if (DM_IsPlayerAlive(client))
            {
                DM_LoadoutApplyToPlayer(client);
                DM_SendChat(client, "[DM] Loadout equipped.");
            }
            else
            {
                DM_SendChat(client, "[DM] Your loadout will equip on respawn.");
            }
            return true;
        }
        if (key == 4)
        {
            const DMWeaponDef *pris[32];
            const DMWeaponDef *secs[16];
            int np = DM_CollectAllowedWeapons(DMWPN_PRIMARY, insdm_allow_explosives.GetBool(), pris, 32);
            int ns = DM_CollectAllowedWeapons(DMWPN_SECONDARY, insdm_allow_explosives.GetBool(), secs, 16);
            if (np > 0) s_loadouts[client].primaryId = pris[rand() % np]->id;
            if (ns > 0) s_loadouts[client].secondaryId = secs[rand() % ns]->id;
            s_loadouts[client].initialized = true;
            s_menuState[client] = DMMENU_NONE;
            ApplyIfAllowedNow(client, "Random Loadout");
            return true;
        }
        s_menuState[client] = DMMENU_NONE;
        return true;
    }

    if (state == DMMENU_PRIMARY)
    {
        const DMWeaponDef *list[32];
        int total = DM_CollectAllowedWeapons(DMWPN_PRIMARY, insdm_allow_explosives.GetBool(), list, 32);
        const int perPage = 7;
        int page = s_menuPage[client];

        if (key == 10 || key == 0) { SendMainMenu(client); return true; }
        if (key == 8 && page > 0)  { SendPrimaryMenu(client, page - 1); return true; }
        if (key == 9 && (page + 1) * perPage < total) { SendPrimaryMenu(client, page + 1); return true; }

        if (key >= 1 && key <= 7)
        {
            int idx = page * perPage + (key - 1);
            if (idx >= 0 && idx < total)
            {
                s_loadouts[client].primaryId = list[idx]->id;
                s_loadouts[client].initialized = true;
                s_menuState[client] = DMMENU_NONE;
                ApplyIfAllowedNow(client, list[idx]->displayName);
                return true;
            }
        }
        s_menuState[client] = DMMENU_NONE;
        return true;
    }

    if (state == DMMENU_SECONDARY)
    {
        const DMWeaponDef *list[16];
        int total = DM_CollectAllowedWeapons(DMWPN_SECONDARY, insdm_allow_explosives.GetBool(), list, 16);
        if (key == 10 || key == 0) { SendMainMenu(client); return true; }
        if (key >= 1 && key <= total)
        {
            s_loadouts[client].secondaryId = list[key - 1]->id;
            s_loadouts[client].initialized = true;
            s_menuState[client] = DMMENU_NONE;
            ApplyIfAllowedNow(client, list[key - 1]->displayName);
            return true;
        }
        s_menuState[client] = DMMENU_NONE;
        return true;
    }

    return false;
}

bool DM_LoadoutSetByCommand(int userid, const char *primaryName, const char *secondaryName,
                            char *errOut, int errSize)
{
    int client = DM_FindClientByUserId(userid);
    if (client <= 0)
    {
        if (errOut && errSize > 0) _snprintf(errOut, errSize, "player userid %d not found", userid);
        return false;
    }

    EnsureDefaultLoadout(client);
    bool allowExp = insdm_allow_explosives.GetBool();

    if (primaryName && primaryName[0] && strcmp(primaryName, "-") != 0)
    {
        const DMWeaponDef *pri = DM_FindWeaponByName(primaryName);
        if (!pri || pri->slot != DMWPN_PRIMARY)
        {
            if (errOut && errSize > 0) _snprintf(errOut, errSize, "unknown primary '%s'", primaryName);
            return false;
        }
        if (pri->isExplosive && !allowExp)
        {
            if (errOut && errSize > 0) _snprintf(errOut, errSize, "explosive '%s' disabled by allow_explosives", primaryName);
            return false;
        }
        s_loadouts[client].primaryId = pri->id;
    }

    if (secondaryName && secondaryName[0] && strcmp(secondaryName, "-") != 0)
    {
        const DMWeaponDef *sec = DM_FindWeaponByName(secondaryName);
        if (!sec || sec->slot != DMWPN_SECONDARY)
        {
            if (errOut && errSize > 0) _snprintf(errOut, errSize, "unknown secondary '%s'", secondaryName);
            return false;
        }
        s_loadouts[client].secondaryId = sec->id;
    }

    s_loadouts[client].initialized = true;
    s_loadouts[client].manualOverride = true;
    if (DM_IsPlayerAlive(client) && (insdm_instant_weapon_swap.GetBool() || DM_IsSpawnProtected(client)))
        DM_LoadoutApplyToPlayer(client);

    return true;
}

// ---- Auto-slotting joiners -------------------------------------------------
void DM_LoadoutTickAutoSlot()
{
    if (!insdm_auto_slot.GetBool() || !g_pGlobals || !g_pHelpers) return;
    float now = g_pGlobals->curtime;
    float delay = insdm_auto_slot_delay.GetFloat();
    if (delay < 0.5f) delay = 0.5f;

    for (int i = 1; i <= g_pGlobals->maxClients && i <= INSDM_MAX_PLAYERS; i++)
    {
        if (!DM_IsClientInGame(i) || DM_IsClientBot(i)) continue;
        if (DM_IsPlayerAlive(i)) continue;

        int team = DM_GetPlayerTeam(i);
        // Never yank intentional spectators
        if (team == INS_TEAM_SPECTATOR) continue;

        if (s_clientJoinTime[i] <= 0.0f)
            s_clientJoinTime[i] = now;
        if (now - s_clientJoinTime[i] < delay)
            continue;
        if (now < s_nextAutoSlotTry[i])
            continue;

        edict_t *ed = DM_GetPlayerEdict(i);
        if (!ed) continue;

        if (team == INS_TEAM_UNASSIGNED)
        {
            // Balance into smaller team (pteamsetup 1 -> Team 2, pteamsetup 2 -> Team 1)
            int c1 = DM_GetTeamPlayerCount(INS_TEAM_ONE);
            int c2 = DM_GetTeamPlayerCount(INS_TEAM_TWO);
            int setupArg = (c1 <= c2) ? 2 : 1;
            char cmd[32];
            _snprintf(cmd, sizeof(cmd), "pteamsetup %d", setupArg);
            g_pHelpers->ClientCommand(ed, cmd);
            s_nextAutoSlotTry[i] = now + 0.75f;
            continue;
        }

        if (!DM_PlayerHasSquadSlot(i))
        {
            int role = s_roleIds[s_autoSlotStep[i] % 16];
            s_autoSlotStep[i]++;
            char cmd[32];
            _snprintf(cmd, sizeof(cmd), "psquadsetup %d", role);
            g_pHelpers->ClientCommand(ed, cmd);
            s_nextAutoSlotTry[i] = now + 0.6f;
        }
    }
}
#endif

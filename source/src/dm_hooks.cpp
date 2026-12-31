// ============================================================================
// dm_hooks.cpp - Vtable hooks for CINSRules & CINSPlayer + respawn scheduler.
// ============================================================================
#include <stdio.h>
#include <string.h>

#include "dm_hooks.h"
#include "dm_offsets.h"

// ---- Pure testable map-barrier rule table ----------------------------------
static bool BarrierStrEqI(const char *a, const char *b)
{
    if (!a || !b) return false;
    while (*a && *b)
    {
        unsigned char ca = (unsigned char)*a++;
        unsigned char cb = (unsigned char)*b++;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb + ('a' - 'A'));
        if (ca != cb) return false;
    }
    return *a == 0 && *b == 0;
}

const char *DM_GetMapBarrierAction(const char *mapName,
                                   const char *classname,
                                   const char *targetname)
{
    if (!classname || !classname[0])
        return NULL;

    // Global map barriers across all Insurgency maps
    if (strcmp(classname, "ins_spawnprotection") == 0 ||
        strcmp(classname, "ins_minefield") == 0)
        return "Kill";

    if (!mapName || !mapName[0])
        return NULL;

    const char *tn = targetname ? targetname : "";

    if (BarrierStrEqI(mapName, "ins_karkar"))
    {
        // Objective A entrance tunnel barrier (+ 6 parented sandbag props)
        if (strcmp(classname, "func_door") == 0 && BarrierStrEqI(tn, "capdoor"))
            return "KillHierarchy";
        // Profile-gated tunnel blockades (Strike wall + tunnel 2 conveyor prop)
        if (strcmp(classname, "func_wall_toggle") == 0 && BarrierStrEqI(tn, "tunnelclosedstrike1"))
            return "Kill";
        if (strcmp(classname, "prop_dynamic") == 0 && BarrierStrEqI(tn, "tunnel2blockadeprop"))
            return "Kill";
    }
    else if (BarrierStrEqI(mapName, "ins_baghdad"))
    {
        // Objective-gated progression doors (spawnunlock2 starts closed)
        if (strcmp(classname, "func_door") == 0 &&
            (BarrierStrEqI(tn, "spawnunlock") || BarrierStrEqI(tn, "spawnunlock2")))
            return "KillHierarchy";
    }
    else if (BarrierStrEqI(mapName, "ins_karam"))
    {
        // Objective-gated rock blockade (+ parented rock04_bstk.mdl)
        if (strcmp(classname, "func_door") == 0 && BarrierStrEqI(tn, "rocksdoor"))
            return "KillHierarchy";
        // Objective-gated fence doorway blocker
        if (strcmp(classname, "func_wall_toggle") == 0 && BarrierStrEqI(tn, "fencetoggle"))
            return "Kill";
        // Objective-gated bridge: starts sunk (spawnpos=1), Close raises it flush to Z=-1
        if (strcmp(classname, "func_door") == 0 && BarrierStrEqI(tn, "spawnbridge"))
            return "Close";
        // Team-locked spawn room triggers & doors (+ parented door_handle.mdl)
        if (strcmp(classname, "ins_trigger") == 0)
            return "Kill";
        if (strcmp(classname, "func_door_rotating") == 0 &&
            (BarrierStrEqI(tn, "v2d1") || BarrierStrEqI(tn, "door6") ||
             BarrierStrEqI(tn, "d1v2") || BarrierStrEqI(tn, "door16")))
            return "KillHierarchy";
    }

    return NULL;
}

int DM_ClampSpawnProtectionAlpha(int alpha)
{
    if (alpha < 0) return 0;
    if (alpha > 255) return 255;
    return alpha;
}

bool DM_ShouldApplySpawnProtectionVisual(float durationSec, int alpha)
{
    return (durationSec > 0.0f) && (DM_ClampSpawnProtectionAlpha(alpha) < 255);
}

bool DM_ShouldClearReinforcementTimer(float startReinforceTime, float now, float allowFallbackUntil)
{
    if (startReinforceTime == 0.0f)
        return false;
    if (allowFallbackUntil > 0.0f && now < allowFallbackUntil)
        return false;
    return true;
}

bool DM_ApplyCommanderPromoSuppression(bool suppress,
                                       unsigned int *pPendingHandle,
                                       unsigned char *pPromoPending,
                                       float *pNoCmdrTimer)
{
    if (!pPendingHandle || !pPromoPending || !pNoCmdrTimer)
        return false;

    if (suppress)
    {
        bool changed = false;
        if (*pPendingHandle != INSDM_INVALID_EHANDLE_INDEX)
        {
            *pPendingHandle = INSDM_INVALID_EHANDLE_INDEX;
            changed = true;
        }
        if (*pPromoPending != 1)
        {
            *pPromoPending = 1;
            changed = true;
        }
        if (*pNoCmdrTimer != 0.0f)
        {
            *pNoCmdrTimer = 0.0f;
            changed = true;
        }
        return changed;
    }

    // Restore only from our own sentinel state (pending flag set with invalid
    // handle) so a genuine stock promotion in progress is never clobbered.
    if (*pPendingHandle == INSDM_INVALID_EHANDLE_INDEX && *pPromoPending != 0)
    {
        *pPromoPending = 0;
        *pNoCmdrTimer = 0.0f;
        return true;
    }
    return false;
}

#ifndef TESTING_NATIVE
#include "tier0/dbg.h"
#include "eiface.h"
#include "edict.h"
#include "iserverunknown.h"
#include "dt_send.h"

#include "dm_offsets.h"
#include "dm_engine.h"
#include "dm_match.h"
#include "cfgvar.h"

extern CfgVar insdm_mode;
extern CfgVar insdm_respawn_delay;
extern CfgVar insdm_spawn_protection_alpha;
extern CfgVar insdm_scoreboard_kd;
extern CfgVar insdm_debug;

// ---- Per-client spawn protection & respawn state ---------------------------
static float s_flSpawnProtUntil[INSDM_MAX_PLAYERS + 1];
static bool  s_bSpawnProtVisualActive[INSDM_MAX_PLAYERS + 1];
static float s_flRespawnAt[INSDM_MAX_PLAYERS + 1];
static float s_flWaveFallbackAt[INSDM_MAX_PLAYERS + 1];
static bool  s_bImmediateDeploy[INSDM_MAX_PLAYERS + 1];
static bool  s_bBarriersCleared = false;
static int   s_nLastBarrierModeIdx = -1;
static float s_flNextBarrierWatchdog = 0.0f;

struct ClosedBarrierEntry
{
    CBaseEntity *ent;
    int          serial;
};
static const int          kMaxClosedBarriers = 8;
static ClosedBarrierEntry s_closedBarriers[kMaxClosedBarriers];
static int                s_nClosedBarrierCount = 0;

static void ClearClosedBarrierCache()
{
    memset(s_closedBarriers, 0, sizeof(s_closedBarriers));
    s_nClosedBarrierCount = 0;
}

static bool IsClosedBarrierHandled(CBaseEntity *ent, int serial)
{
    for (int i = 0; i < s_nClosedBarrierCount; i++)
    {
        if (s_closedBarriers[i].ent == ent && s_closedBarriers[i].serial == serial)
            return true;
    }
    return false;
}

static void RecordClosedBarrierHandled(CBaseEntity *ent, int serial)
{
    if (IsClosedBarrierHandled(ent, serial))
        return;
    if (s_nClosedBarrierCount < kMaxClosedBarriers)
    {
        s_closedBarriers[s_nClosedBarrierCount].ent = ent;
        s_closedBarriers[s_nClosedBarrierCount].serial = serial;
        s_nClosedBarrierCount++;
    }
    else
    {
        // Overwrite oldest entry if ever exceeded
        memmove(&s_closedBarriers[0], &s_closedBarriers[1],
                (kMaxClosedBarriers - 1) * sizeof(ClosedBarrierEntry));
        s_closedBarriers[kMaxClosedBarriers - 1].ent = ent;
        s_closedBarriers[kMaxClosedBarriers - 1].serial = serial;
    }
}

// ---- Vtable & SendProxy hook state -----------------------------------------
static void **s_pHookedRulesVtable = NULL;
static void **s_pHookedPlayerVtable = NULL;
static SendProp      *s_pRunningStatusProp = NULL;
static SendVarProxyFn s_OrigRunningStatusProxy = NULL;
static bool           s_bWasRunningModeActive = false;

#ifdef _LINUX
typedef bool (*FPlayerCanTakeDamageFn)(void *pThis, void *pPlayer, void *pAttacker);
typedef int  (*PlayerRelationshipFn)(void *pThis, void *pPlayer, void *pTarget);
typedef bool (*ObjCaptureAllowedFn)(void *pThis, const void *pObj, int team);
typedef void (*NoteWeaponFiredFn)(void *pThis);
#else
typedef bool (__thiscall *FPlayerCanTakeDamageFn)(void *pThis, void *pPlayer, void *pAttacker);
typedef int  (__thiscall *PlayerRelationshipFn)(void *pThis, void *pPlayer, void *pTarget);
typedef bool (__thiscall *ObjCaptureAllowedFn)(void *pThis, const void *pObj, int team);
typedef void (__thiscall *NoteWeaponFiredFn)(void *pThis);
#endif

static FPlayerCanTakeDamageFn s_OrigCanTakeDamage = NULL;
static PlayerRelationshipFn   s_OrigPlayerRelationship = NULL;
static ObjCaptureAllowedFn    s_OrigObjCaptureAllowed = NULL;
static NoteWeaponFiredFn      s_OrigNoteWeaponFired = NULL;

static inline void SetPlayerNextFFMsg(CBaseEntity *pPlayer, float nextTime)
{
    if (!pPlayer) return;
    *(float *)((char *)pPlayer + INSDM_PLAYER_NEXT_FF_MSG_OFFSET) = nextTime;
}

void DM_SetFFMsgSuppressed(bool suppress)
{
    if (!g_pGlobals || !g_pEngine) return;
    int maxCli = g_pGlobals->maxClients;
    if (maxCli > INSDM_MAX_PLAYERS) maxCli = INSDM_MAX_PLAYERS;
    float target = suppress ? (g_pGlobals->curtime + 60.0f) : 0.0f;
    for (int i = 1; i <= maxCli; i++)
    {
        if (!DM_IsClientInGame(i)) continue;
        CBaseEntity *pPlayer = DM_GetBaseEntity(i);
        if (pPlayer)
            SetPlayerNextFFMsg(pPlayer, target);
    }
}

// ---- Hook implementations --------------------------------------------------
#ifdef _LINUX
static bool Hook_FPlayerCanTakeDamage(void *pThis, void *pPlayer, void *pAttacker)
#else
static bool __fastcall Hook_FPlayerCanTakeDamage(void *pThis, void *edx, void *pPlayer, void *pAttacker)
#endif
{
#ifndef _LINUX
    (void)edx;
#endif
    int mode = insdm_mode.GetInt();
    if (mode != DM_MODE_OFF && pPlayer)
    {
        if (DM_MatchIsEnded())
            return false;

        int victimIdx = DM_EntIndexOfBaseEntity((CBaseEntity *)pPlayer);
        if (victimIdx > 0 && victimIdx <= INSDM_MAX_PLAYERS && DM_IsSpawnProtected(victimIdx))
            return false;

        if (mode == DM_MODE_FFA)
        {
            // Keep attacker's m_flNextFFMessage in the future right before
            // CINSPlayer::OnTakeDamage_Alive checks CanSendFFMessage(), suppressing
            // both the "X Attacked a Teammate" (FFMsg) broadcast and friendly-hit hint.
            if (pAttacker && g_pGlobals)
            {
                int atkIdx = DM_EntIndexOfBaseEntity((CBaseEntity *)pAttacker);
                int maxCli = g_pGlobals->maxClients;
                if (maxCli > INSDM_MAX_PLAYERS) maxCli = INSDM_MAX_PLAYERS;
                if (atkIdx >= 1 && atkIdx <= maxCli)
                    SetPlayerNextFFMsg((CBaseEntity *)pAttacker, g_pGlobals->curtime + 60.0f);
            }
            return true;
        }
    }
    return s_OrigCanTakeDamage ? s_OrigCanTakeDamage(pThis, pPlayer, pAttacker) : true;
}

#ifdef _LINUX
static int Hook_PlayerRelationship(void *pThis, void *pPlayer, void *pTarget)
#else
static int __fastcall Hook_PlayerRelationship(void *pThis, void *edx, void *pPlayer, void *pTarget)
#endif
{
#ifndef _LINUX
    (void)edx;
#endif
    if (insdm_mode.GetInt() == DM_MODE_FFA)
    {
        // Returning INS_REL_NOTTEAMMATE (1) tells CINSRules::FPlayerCanTakeDamage,
        // PlayerAdjustDamage, and PlayerKilled that every other player is an enemy:
        // full damage, normal kill type, zero TK penalties/kicks/punishments.
        if (pPlayer && pTarget && pPlayer != pTarget)
            return INS_REL_NOTTEAMMATE;
    }
    return s_OrigPlayerRelationship ? s_OrigPlayerRelationship(pThis, pPlayer, pTarget) : INS_REL_NOTTEAMMATE;
}

#ifdef _LINUX
static bool Hook_ObjCaptureAllowed(void *pThis, const void *pObj, int team)
#else
static bool __fastcall Hook_ObjCaptureAllowed(void *pThis, void *edx, const void *pObj, int team)
#endif
{
#ifndef _LINUX
    (void)edx;
#endif
    if (insdm_mode.GetInt() != DM_MODE_OFF)
        return false;
    return s_OrigObjCaptureAllowed ? s_OrigObjCaptureAllowed(pThis, pObj, team) : false;
}

#ifdef _LINUX
static void Hook_NoteWeaponFired(void *pThis)
#else
static void __fastcall Hook_NoteWeaponFired(void *pThis, void *edx)
#endif
{
#ifndef _LINUX
    (void)edx;
#endif
    if (insdm_mode.GetInt() != DM_MODE_OFF && pThis)
    {
        int idx = DM_EntIndexOfBaseEntity((CBaseEntity *)pThis);
        if (idx > 0 && idx <= INSDM_MAX_PLAYERS)
            DM_BreakSpawnProtection(idx);
    }
    if (s_OrigNoteWeaponFired)
        s_OrigNoteWeaponFired(pThis);
}

static bool PatchVtableSlot(void **vt, int slot, void *hookFn, void **origOut)
{
    if (!vt || slot < 0 || !hookFn) return false;
    if (vt[slot] == hookFn) return true;
    unsigned long oldProt = 0;
    if (!DM_MakeWritable(&vt[slot], sizeof(void *), &oldProt))
        return false;
    if (origOut) *origOut = vt[slot];
    vt[slot] = hookFn;
    DM_RestoreProtection(&vt[slot], sizeof(void *), oldProt, false);
    return true;
}

static void RestoreVtableSlot(void **vt, int slot, void *hookFn, void *origFn)
{
    if (!vt || slot < 0 || !origFn) return;
    if (vt[slot] != hookFn) return;
    unsigned long oldProt = 0;
    if (!DM_MakeWritable(&vt[slot], sizeof(void *), &oldProt))
        return;
    vt[slot] = origFn;
    DM_RestoreProtection(&vt[slot], sizeof(void *), oldProt, false);
}

static void Hook_SendProxy_RunningStatus(const SendProp *pProp,
                                         const void *pStruct,
                                         const void *pData,
                                         DVariant *pOut,
                                         int iElement,
                                         int objectID)
{
    if (s_OrigRunningStatusProxy)
        s_OrigRunningStatusProxy(pProp, pStruct, pData, pOut, iElement, objectID);
    else if (pOut)
        pOut->m_Int = 0;

    // Set CRunningMode::IsEnding() bit (4) ONLY in outgoing client snapshots so
    // CClientScoreBoardDialog always renders the Kills & Deaths columns while
    // leaving server-side CRunningMode::IsEnding() untouched.
    if (pOut && insdm_mode.GetInt() != DM_MODE_OFF && insdm_scoreboard_kd.GetBool())
        pOut->m_Int |= INSDM_RMODE_STATUS_ENDING_BIT;
}

static void InstallRunningStatusProxyIfReady()
{
    if (s_pRunningStatusProp)
        return;

    // Match across all rules proxy subclasses (CBattleRulesProxy, CPushRulesProxy, etc.)
    SendProp *prop = DM_FindSendProp(NULL, "running_status");
    if (!prop)
        return;

    SendVarProxyFn orig = prop->GetProxyFn();
    if (orig == Hook_SendProxy_RunningStatus)
    {
        s_pRunningStatusProp = prop;
        return;
    }

    s_OrigRunningStatusProxy = orig;
    prop->SetProxyFn(Hook_SendProxy_RunningStatus);
    s_pRunningStatusProp = prop;
    DM_MarkRulesProxyChanged();
    Msg("[ins_dm] Hooked DT_RunningMode::running_status SendProxy @ %p (orig=%p)\n",
        (void *)prop, (void *)orig);
}

void DM_HooksInstallIfReady()
{
    InstallRunningStatusProxyIfReady();

    void *rules = DM_GetGameRules();
    if (!rules) return;
    void **vt = *(void ***)rules;
    if (!vt) return;

    if (vt == s_pHookedRulesVtable)
        return;

    // If map changed to a different CINSRules subclass (e.g. Battle -> Push),
    // restore the previous vtable first before hooking the new subclass vtable.
    if (s_pHookedRulesVtable)
    {
        RestoreVtableSlot(s_pHookedRulesVtable, INSDM_VT_RULES_FPLAYER_CAN_TAKE_DAMAGE, (void *)Hook_FPlayerCanTakeDamage, (void *)s_OrigCanTakeDamage);
        RestoreVtableSlot(s_pHookedRulesVtable, INSDM_VT_RULES_PLAYER_RELATIONSHIP, (void *)Hook_PlayerRelationship, (void *)s_OrigPlayerRelationship);
        RestoreVtableSlot(s_pHookedRulesVtable, INSDM_VT_RULES_OBJ_CAPTURE_ALLOWED, (void *)Hook_ObjCaptureAllowed, (void *)s_OrigObjCaptureAllowed);
        s_pHookedRulesVtable = NULL;
        s_OrigCanTakeDamage = NULL;
        s_OrigPlayerRelationship = NULL;
        s_OrigObjCaptureAllowed = NULL;
    }

    bool ok1 = PatchVtableSlot(vt, INSDM_VT_RULES_FPLAYER_CAN_TAKE_DAMAGE, (void *)Hook_FPlayerCanTakeDamage, (void **)&s_OrigCanTakeDamage);
    bool ok2 = PatchVtableSlot(vt, INSDM_VT_RULES_PLAYER_RELATIONSHIP, (void *)Hook_PlayerRelationship, (void **)&s_OrigPlayerRelationship);
    bool ok3 = PatchVtableSlot(vt, INSDM_VT_RULES_OBJ_CAPTURE_ALLOWED, (void *)Hook_ObjCaptureAllowed, (void **)&s_OrigObjCaptureAllowed);

    if (ok1 && ok2 && ok3)
    {
        s_pHookedRulesVtable = vt;
        Msg("[ins_dm] Installed CINSRules vtable hooks @ %p (dmg=%d rel=%d obj=%d)\n",
            (void *)vt,
            INSDM_VT_RULES_FPLAYER_CAN_TAKE_DAMAGE,
            INSDM_VT_RULES_PLAYER_RELATIONSHIP,
            INSDM_VT_RULES_OBJ_CAPTURE_ALLOWED);
    }
    else
    {
        Msg("[ins_dm] WARNING: partial CINSRules vtable hook failure (%d/%d/%d)\n", ok1, ok2, ok3);
    }
}

void DM_HooksTryInstallPlayerVtable(CBaseEntity *pPlayer)
{
    if (!pPlayer) return;
    void **vt = *(void ***)pPlayer;
    if (!vt || vt == s_pHookedPlayerVtable) return;

    if (PatchVtableSlot(vt, INSDM_VT_PLAYER_NOTE_WEAPON_FIRED, (void *)Hook_NoteWeaponFired, (void **)&s_OrigNoteWeaponFired))
    {
        s_pHookedPlayerVtable = vt;
        Msg("[ins_dm] Installed CINSPlayer::NoteWeaponFired vtable hook @ %p (slot %d)\n",
            (void *)vt, INSDM_VT_PLAYER_NOTE_WEAPON_FIRED);
    }
}

void DM_HooksUninstallAll()
{
    if (s_pHookedRulesVtable)
    {
        RestoreVtableSlot(s_pHookedRulesVtable, INSDM_VT_RULES_FPLAYER_CAN_TAKE_DAMAGE, (void *)Hook_FPlayerCanTakeDamage, (void *)s_OrigCanTakeDamage);
        RestoreVtableSlot(s_pHookedRulesVtable, INSDM_VT_RULES_PLAYER_RELATIONSHIP, (void *)Hook_PlayerRelationship, (void *)s_OrigPlayerRelationship);
        RestoreVtableSlot(s_pHookedRulesVtable, INSDM_VT_RULES_OBJ_CAPTURE_ALLOWED, (void *)Hook_ObjCaptureAllowed, (void *)s_OrigObjCaptureAllowed);
        s_pHookedRulesVtable = NULL;
    }
    if (s_pHookedPlayerVtable)
    {
        RestoreVtableSlot(s_pHookedPlayerVtable, INSDM_VT_PLAYER_NOTE_WEAPON_FIRED, (void *)Hook_NoteWeaponFired, (void *)s_OrigNoteWeaponFired);
        s_pHookedPlayerVtable = NULL;
    }
    if (s_pRunningStatusProp)
    {
        if (s_pRunningStatusProp->GetProxyFn() == Hook_SendProxy_RunningStatus)
            s_pRunningStatusProp->SetProxyFn(s_OrigRunningStatusProxy);
        s_pRunningStatusProp = NULL;
        s_OrigRunningStatusProxy = NULL;
        DM_MarkRulesProxyChanged();
    }
    s_bWasRunningModeActive = false;
    s_OrigCanTakeDamage = NULL;
    s_OrigPlayerRelationship = NULL;
    s_OrigObjCaptureAllowed = NULL;
    s_OrigNoteWeaponFired = NULL;
    DM_RestoreAllSavedConVars();
}

void DM_HooksOnRoundReset()
{
    s_bBarriersCleared = false;
    s_nLastBarrierModeIdx = -1;
    s_flNextBarrierWatchdog = 0.0f;
    s_bWasRunningModeActive = false;
    DM_ResetSavedObjectives();
    DM_ClearAllSpawnProtection();
    DM_ClearAllRespawns();
}

void DM_HooksOnLevelInit()
{
    ClearClosedBarrierCache();
    DM_HooksOnRoundReset();
}

// ---- Mode ConVars & map barriers -------------------------------------------
void DM_ApplyModeConVars(int mode)
{
    if (mode == DM_MODE_OFF)
    {
        DM_SetFFMsgSuppressed(false);
        DM_SetCommanderPromotionsSuppressed(false);
        DM_RestoreAllSavedConVars();
        return;
    }

    DM_SetSavedConVarInt("ins_objdisable", 1);
    DM_SetSavedConVarInt("ins_forcesquadopen", 1);
    DM_SetSavedConVarInt("ins_locksquads", 0);
    DM_SetSavedConVarInt("mp_tkremove", 0);
    DM_SetSavedConVarInt("mp_tkpunish", 0);
    DM_SetSavedConVarInt("ins_spawnprotection", 0);
    DM_SetSavedConVarInt("mp_friendlyfire", (mode == DM_MODE_FFA) ? 1 : 0);
    DM_SetFFMsgSuppressed(mode == DM_MODE_FFA);
    DM_SetCommanderPromotionsSuppressed(true);
}

void DM_DisableMapBarriers(const char *mapName, bool markDone, bool force)
{
    if (!g_pEngine) return;

    // Detect CINSRules mode transitions (Idle=0 -> Squad=1 -> Running=2).
    // CSquadMode::Init() calls CINSRules::CleanUpEntities() which re-parses the
    // BSP and respawns map barriers WITHOUT firing a round_reset event.
    int modeIdx = -1;
    void *rules = DM_GetGameRules();
    if (rules)
        modeIdx = *(int *)((char *)rules + INSDM_RULES_MODE_INDEX_OFFSET);
    if (force)
    {
        ClearClosedBarrierCache();
    }
    if (force || modeIdx != s_nLastBarrierModeIdx)
    {
        s_nLastBarrierModeIdx = modeIdx;
        s_bBarriersCleared = false;
    }

    float now = g_pGlobals ? g_pGlobals->curtime : 0.0f;
    if (s_bBarriersCleared)
    {
        if (!g_pGlobals || now < s_flNextBarrierWatchdog)
            return;
    }

    const char *effectiveMap = (mapName && mapName[0])
        ? mapName
        : (g_pGlobals ? g_pGlobals->mapname.ToCStr() : "");

    // Scan up to maxEntities (not GetEntityCount(), which is used-slot count and
    // can stop short of high-index entities like capdoor when earlier slots are free).
    int maxEnts = (g_pGlobals && g_pGlobals->maxEntities > 0)
        ? g_pGlobals->maxEntities
        : g_pEngine->GetEntityCount();

    int handled = 0;
    for (int i = 1; i < maxEnts; i++)
    {
        edict_t *ed = g_pEngine->PEntityOfEntIndex(i);
        if (!ed || ed->IsFree()) continue;
        const char *cn = ed->GetClassName();
        if (!cn) continue;

        IServerUnknown *unk = ed->GetUnknown();
        CBaseEntity *ent = unk ? unk->GetBaseEntity() : NULL;
        if (!ent) continue;

        const char *tn = DM_GetEntityTargetName(ent);
        const char *action = DM_GetMapBarrierAction(effectiveMap, cn, tn);
        if (!action) continue;

        // Non-destructive actions (e.g. ins_karam's spawnbridge "Close") keep the
        // entity alive, so skip any (entity, serial) instance already raised. If
        // CleanUpEntities() destroys and respawns it, its edict serial changes and
        // we raise & lock the fresh instance automatically without spamming on
        // mode transitions or watchdog sweeps.
        bool isCloseAction = (strcmp(action, "Close") == 0);
        if (isCloseAction && IsClosedBarrierHandled(ent, ed->m_NetworkSerialNumber))
            continue;

        if (DM_AcceptInput(ent, action))
        {
            handled++;
            if (isCloseAction)
            {
                DM_AcceptInput(ent, "Lock");
                RecordClosedBarrierHandled(ent, ed->m_NetworkSerialNumber);
            }
            if (insdm_debug.GetBool())
                Msg("[ins_dm] Barrier %s(%s) on %s -> %s\n", cn, tn, effectiveMap, action);
        }
    }
    if (handled > 0)
        Msg("[ins_dm] Cleared/opened %d map barriers/locked doors on %s (modeIdx=%d)\n",
            handled, effectiveMap, modeIdx);
    if (markDone)
        s_bBarriersCleared = true;
    if (g_pGlobals)
        s_flNextBarrierWatchdog = now + 2.0f;
}

void DM_KeepRoundAlive()
{
    // 1. Keep team reinforcement counts topped up so CheckDeathRoundWin never ends the round
    DM_KeepTeamReinforcementsFull();

    // 2. Keep map objectives hidden from client 3D/compass/overview HUD
    DM_SetObjectivesHidden(true);

    // 3. Keep CRunningMode round timer from expiring & resetting the map mid-match
    void *rmode = DM_GetRunningMode();
    if (rmode && g_pGlobals)
    {
        unsigned char *pObjEn = (unsigned char *)((char *)rmode + INSDM_RMODE_OBJ_ENABLED_OFFSET);
        int *pTimerType = (int *)((char *)rmode + INSDM_RMODE_TIMER_TYPE_OFFSET);
        bool changed = (*pObjEn != 0 || *pTimerType != 0);
        *pObjEn = 0;
        *pTimerType = 0;
        *(float *)((char *)rmode + INSDM_RMODE_ROUND_START_OFFSET) = g_pGlobals->curtime;
        if (!s_bWasRunningModeActive || changed)
        {
            s_bWasRunningModeActive = true;
            DM_MarkRulesProxyChanged();
        }
    }
    else
    {
        s_bWasRunningModeActive = false;
    }

    // 4. In FFA, keep per-player FFMsg cooldown pushed ahead so OnTakeDamage_Alive
    //    never emits "X Attacked a Teammate" or the friendly-hit hint.
    if (insdm_mode.GetInt() == DM_MODE_FFA)
        DM_SetFFMsgSuppressed(true);

    // 5. Suppress CINSSquad commander promotion prompts ("You have been selected
    //    for a promotion...") by holding the non-networked pending-promo sentinel.
    DM_SetCommanderPromotionsSuppressed(true);
}

// ---- Spawn protection ------------------------------------------------------
static void ClearSpawnProtectionVisual(int client)
{
    if (client < 1 || client > INSDM_MAX_PLAYERS) return;
    if (s_bSpawnProtVisualActive[client])
    {
        s_bSpawnProtVisualActive[client] = false;
        DM_SetPlayerRenderAlpha(client, false, 255);
    }
}

void DM_GrantSpawnProtection(int client, float durationSec)
{
    if (client < 1 || client > INSDM_MAX_PLAYERS || !g_pGlobals) return;
    if (durationSec <= 0.0f)
    {
        s_flSpawnProtUntil[client] = 0.0f;
        ClearSpawnProtectionVisual(client);
        return;
    }
    s_flSpawnProtUntil[client] = g_pGlobals->curtime + durationSec;

    int alpha = DM_ClampSpawnProtectionAlpha(insdm_spawn_protection_alpha.GetInt());
    if (DM_ShouldApplySpawnProtectionVisual(durationSec, alpha))
    {
        DM_SetPlayerRenderAlpha(client, true, alpha);
        s_bSpawnProtVisualActive[client] = true;
    }
    else
    {
        ClearSpawnProtectionVisual(client);
    }
}

void DM_BreakSpawnProtection(int client)
{
    if (client < 1 || client > INSDM_MAX_PLAYERS) return;
    if (s_flSpawnProtUntil[client] > 0.0f)
    {
        s_flSpawnProtUntil[client] = 0.0f;
        if (insdm_debug.GetBool())
            Msg("[ins_dm] Spawn protection cleared early on fire for client %d\n", client);
    }
    ClearSpawnProtectionVisual(client);
}

bool DM_IsSpawnProtected(int client)
{
    if (client < 1 || client > INSDM_MAX_PLAYERS || !g_pGlobals) return false;
    if (s_flSpawnProtUntil[client] <= 0.0f) return false;
    if (g_pGlobals->curtime >= s_flSpawnProtUntil[client])
    {
        s_flSpawnProtUntil[client] = 0.0f;
        ClearSpawnProtectionVisual(client);
        return false;
    }
    return true;
}

void DM_TickSpawnProtection()
{
    if (!g_pGlobals) return;
    int maxCli = g_pGlobals->maxClients;
    if (maxCli > INSDM_MAX_PLAYERS) maxCli = INSDM_MAX_PLAYERS;
    float now = g_pGlobals->curtime;
    int alpha = DM_ClampSpawnProtectionAlpha(insdm_spawn_protection_alpha.GetInt());

    for (int i = 1; i <= maxCli; i++)
    {
        if (s_flSpawnProtUntil[i] > 0.0f)
        {
            if (!DM_IsClientInGame(i) || !DM_IsPlayerAlive(i) || now >= s_flSpawnProtUntil[i])
            {
                s_flSpawnProtUntil[i] = 0.0f;
                ClearSpawnProtectionVisual(i);
            }
            else if (alpha >= 255)
            {
                ClearSpawnProtectionVisual(i);
            }
            else
            {
                DM_SetPlayerRenderAlpha(i, true, alpha);
                s_bSpawnProtVisualActive[i] = true;
            }
        }
        else if (s_bSpawnProtVisualActive[i])
        {
            ClearSpawnProtectionVisual(i);
        }
    }
}

void DM_ClearAllSpawnProtection()
{
    for (int i = 1; i <= INSDM_MAX_PLAYERS; i++)
        ClearSpawnProtectionVisual(i);
    memset(s_flSpawnProtUntil, 0, sizeof(s_flSpawnProtUntil));
    memset(s_bSpawnProtVisualActive, 0, sizeof(s_bSpawnProtVisualActive));
}

// ---- Per-player respawn queue ----------------------------------------------
void DM_SchedulePlayerRespawn(int client, float delaySec)
{
    if (client < 1 || client > INSDM_MAX_PLAYERS || !g_pGlobals) return;
    if (delaySec < 0.1f) delaySec = 0.1f;
    s_bImmediateDeploy[client] = false;
    s_flRespawnAt[client] = g_pGlobals->curtime + delaySec;
    s_flWaveFallbackAt[client] = 0.0f;
}

void DM_ScheduleImmediateDeploy(int client)
{
    if (client < 1 || client > INSDM_MAX_PLAYERS) return;
    s_bImmediateDeploy[client] = true;
    s_flRespawnAt[client] = 0.0f;
    s_flWaveFallbackAt[client] = 0.0f;
}

void DM_CancelPlayerRespawn(int client)
{
    if (client < 1 || client > INSDM_MAX_PLAYERS) return;
    s_bImmediateDeploy[client] = false;
    s_flRespawnAt[client] = 0.0f;
    s_flWaveFallbackAt[client] = 0.0f;
}

void DM_ClearAllRespawns()
{
    memset(s_bImmediateDeploy, 0, sizeof(s_bImmediateDeploy));
    memset(s_flRespawnAt, 0, sizeof(s_flRespawnAt));
    memset(s_flWaveFallbackAt, 0, sizeof(s_flWaveFallbackAt));
}

void DM_TickRespawns(bool allowRespawns)
{
    if (!allowRespawns || !g_pGlobals) return;
    float now = g_pGlobals->curtime;

    for (int i = 1; i <= g_pGlobals->maxClients && i <= INSDM_MAX_PLAYERS; i++)
    {
        if (!DM_IsClientInGame(i))
        {
            s_bImmediateDeploy[i] = false;
            s_flRespawnAt[i] = 0.0f;
            s_flWaveFallbackAt[i] = 0.0f;
            continue;
        }

        int team = DM_GetPlayerTeam(i);
        if (team != INS_TEAM_ONE && team != INS_TEAM_TWO)
        {
            s_bImmediateDeploy[i] = false;
            s_flRespawnAt[i] = 0.0f;
            s_flWaveFallbackAt[i] = 0.0f;
            continue;
        }

        if (DM_IsPlayerAlive(i))
        {
            s_bImmediateDeploy[i] = false;
            s_flRespawnAt[i] = 0.0f;
            s_flWaveFallbackAt[i] = 0.0f;
            continue;
        }

        if (s_bImmediateDeploy[i])
        {
            if (DM_PlayerHasSquadSlot(i) && DM_IsRunningModeActive())
            {
                s_bImmediateDeploy[i] = false;
                s_flRespawnAt[i] = now;
                s_flWaveFallbackAt[i] = 0.0f;
            }
            else
            {
                continue;
            }
        }

        // If player is dead on a play team with a squad slot and no timer yet
        // (e.g. just joined mid-match), schedule them to respawn.
        if (s_flRespawnAt[i] <= 0.0f && s_flWaveFallbackAt[i] <= 0.0f)
        {
            if (DM_PlayerHasSquadSlot(i))
            {
                float d = insdm_respawn_delay.GetFloat();
                if (d < 0.25f) d = 0.25f;
                s_flRespawnAt[i] = now + d;
            }
            continue;
        }

        // Primary path: individual CINSPlayer::Spawn()
        if (s_flRespawnAt[i] > 0.0f && now >= s_flRespawnAt[i])
        {
            s_flRespawnAt[i] = 0.0f;
            CBaseEntity *pPlayer = DM_GetBaseEntity(i);
            if (pPlayer)
            {
                DM_PlayerSpawn(pPlayer);
                if (!DM_IsPlayerAlive(i))
                {
                    // Arm wave fallback 0.35s later if Spawn() yielded dead state
                    s_flWaveFallbackAt[i] = now + 0.35f;
                    if (insdm_debug.GetBool())
                        Msg("[ins_dm] Direct Spawn() left client %d dead; arming wave fallback\n", i);
                }
            }
        }
        else if (s_flWaveFallbackAt[i] > 0.0f && now >= s_flWaveFallbackAt[i])
        {
            s_flWaveFallbackAt[i] = 0.0f;
            if (insdm_debug.GetBool())
                Msg("[ins_dm] Executing fallback reinforcement wave for client %d (team %d)\n", i, team);
            DM_ForceTeamReinforcementWave(team);
        }
    }
}
#endif // !TESTING_NATIVE

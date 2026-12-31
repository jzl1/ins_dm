// ============================================================================
// dm_engine.cpp - Cross-platform engine helpers, SendProps, usermessages,
//                 and verified CINSPlayer / CWeaponBallisticBase calls.
// ============================================================================
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tier0/dbg.h"
#include "interface.h"
#include "eiface.h"
#include "edict.h"
#include "iserverentity.h"
#include "iserverunknown.h"
#include "server_class.h"
#include "dt_send.h"
#include "convar.h"
#include "icvar.h"
#include "dlls/iplayerinfo.h"
#include "engine/IEngineTrace.h"
#include "irecipientfilter.h"
#include "bitbuf.h"
#include "datamap.h"
#include "variant_t.h"

#include "dm_engine.h"
#include "dm_hooks.h"
#include "dm_loadout.h"
#include "cfgvar.h"

extern CfgVar insdm_debug;

#ifdef _LINUX
#include <stdint.h>
#include <sys/mman.h>
#include <unistd.h>
#include <dlfcn.h>
#include <link.h>

static int FindServerSoCallback(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size;
    if (!info || !info->dlpi_name || !info->dlpi_name[0]) return 0;
    if (strstr(info->dlpi_name, "server_i486.so") != NULL ||
        strstr(info->dlpi_name, "server.so") != NULL)
    {
        char *out = (char *)data;
        strncpy(out, info->dlpi_name, 511);
        out[511] = 0;
        return 1;
    }
    return 0;
}

static void *ResolveLinuxServerSymbol(const char *symName)
{
    if (!symName || !symName[0]) return NULL;
    void *p = dlsym(RTLD_DEFAULT, symName);
    if (p) return p;

    static void *s_serverHandle = NULL;
    static bool  s_triedOpen = false;
    if (!s_triedOpen)
    {
        s_triedOpen = true;
        char soPath[512] = {0};
        dl_iterate_phdr(FindServerSoCallback, soPath);
        if (soPath[0])
            s_serverHandle = dlopen(soPath, RTLD_NOLOAD | RTLD_LAZY);
    }
    return s_serverHandle ? dlsym(s_serverHandle, symName) : NULL;
}

static bool SetMemProtect(void *addr, size_t size, int prot)
{
    long pageSize = sysconf(_SC_PAGESIZE);
    if (pageSize <= 0) pageSize = 4096;
    uintptr_t start = (uintptr_t)addr;
    uintptr_t base = start & ~((uintptr_t)pageSize - 1);
    size_t span = ((start - base) + size + (size_t)pageSize - 1) & ~((size_t)pageSize - 1);
    return mprotect((void *)base, span, prot) == 0;
}

bool DM_MakeWritable(void *addr, size_t size, unsigned long *oldProtect)
{
    if (oldProtect) *oldProtect = 0;
    return SetMemProtect(addr, size, PROT_READ | PROT_WRITE);
}

bool DM_RestoreProtection(void *addr, size_t size, unsigned long oldProtect, bool code)
{
    (void)oldProtect;
    return SetMemProtect(addr, size, code ? (PROT_READ | PROT_EXEC) : PROT_READ);
}
#else
extern "C" {
    unsigned long __stdcall VirtualProtect(void *lpAddress, unsigned long dwSize, unsigned long flNewProtect, unsigned long *lpflOldProtect);
    void *__stdcall GetModuleHandleA(const char *lpModuleName);
}
#define PAGE_READWRITE 4

bool DM_MakeWritable(void *addr, size_t size, unsigned long *oldProtect)
{
    unsigned long dummy = 0;
    return VirtualProtect(addr, (unsigned long)size, PAGE_READWRITE, oldProtect ? oldProtect : &dummy) != 0;
}

bool DM_RestoreProtection(void *addr, size_t size, unsigned long oldProtect, bool code)
{
    (void)code;
    unsigned long dummy = 0;
    return VirtualProtect(addr, (unsigned long)size, oldProtect, &dummy) != 0;
}

static unsigned char *FindWindowsPatternInRange(const unsigned char *start,
                                                size_t size,
                                                const unsigned char *pattern,
                                                const char *mask,
                                                size_t patternSize)
{
    if (!start || !pattern || !mask || patternSize == 0 || size < patternSize)
        return NULL;
    for (size_t i = 0; i <= size - patternSize; i++)
    {
        bool match = true;
        for (size_t j = 0; j < patternSize; j++)
        {
            if (mask[j] != '?' && start[i + j] != pattern[j])
            {
                match = false;
                break;
            }
        }
        if (match)
            return (unsigned char *)(start + i);
    }
    return NULL;
}

static bool GetWindowsTextRange(unsigned char **textStart, size_t *textSize)
{
    unsigned char *module = (unsigned char *)GetModuleHandleA("server.dll");
    if (!module || !textStart || !textSize)
        return false;

    unsigned long peOffset = *(unsigned long *)(module + 0x3C);
    unsigned char *nt = module + peOffset;
    if (*(unsigned long *)nt != 0x00004550UL)
        return false;

    unsigned short sectionCount = *(unsigned short *)(nt + 0x06);
    unsigned short optionalHeaderSize = *(unsigned short *)(nt + 0x14);
    unsigned char *section = nt + 0x18 + optionalHeaderSize;

    for (unsigned short i = 0; i < sectionCount; i++, section += 40)
    {
        if (memcmp(section, ".text", 5) != 0)
            continue;
        unsigned long virtualSize = *(unsigned long *)(section + 0x08);
        unsigned long virtualAddress = *(unsigned long *)(section + 0x0C);
        unsigned long rawSize = *(unsigned long *)(section + 0x10);
        unsigned long scanSize = virtualSize > rawSize ? virtualSize : rawSize;
        if (scanSize == 0)
            return false;
        *textStart = module + virtualAddress;
        *textSize = scanSize;
        return true;
    }
    return false;
}

unsigned char *DM_FindWindowsTextPattern(const unsigned char *pattern,
                                         const char *mask,
                                         size_t patternSize)
{
    unsigned char *textStart = NULL;
    size_t textSize = 0;
    if (!GetWindowsTextRange(&textStart, &textSize))
        return NULL;
    return FindWindowsPatternInRange(textStart, textSize, pattern, mask, patternSize);
}

static void **FindWindowsGameRulesGlobalFromModeAccessors()
{
    static const unsigned char pattern[] = {
        0xA1, 0x00, 0x00, 0x00, 0x00,
        0x83, 0xB8, 0xD8, 0x00, 0x00, 0x00, 0x02,
        0x74, 0x00
    };
    static const char mask[] = "x????xxxxxxxx?";

    unsigned char *textStart = NULL;
    size_t textSize = 0;
    if (!GetWindowsTextRange(&textStart, &textSize))
        return NULL;

    unsigned char *cursor = textStart;
    size_t remaining = textSize;
    unsigned long candidate = 0;
    int matches = 0;
    while (remaining >= sizeof(pattern))
    {
        unsigned char *hit = FindWindowsPatternInRange(cursor, remaining, pattern, mask, sizeof(pattern));
        if (!hit) break;
        unsigned long globalAddress = *(unsigned long *)(hit + 1);
        if (!candidate) candidate = globalAddress;
        if (globalAddress != candidate) return NULL;
        matches++;
        size_t consumed = (size_t)(hit - cursor) + 1;
        cursor = hit + 1;
        remaining -= consumed;
    }
    return (matches >= 4 && candidate) ? (void **)candidate : NULL;
}
#endif

// ---- Cached GameRules & SendProp offsets -----------------------------------
static void **s_pGameRulesGlobal = NULL;
static bool   s_bGameRulesSearchDone = false;

static int s_off_PlayTeam_TeamNum = -1;
static int s_off_PlayTeam_StartReinforce = -1;
static int s_off_PlayTeam_ReinforcementsLeft = -1;
static int s_off_PlayTeam_Score = -1;

static int s_off_Player_Health = -1;
static int s_off_Player_LifeState = -1;
static int s_off_Player_TeamNum = -1;
static int s_off_Player_ActiveWeapon = -1;
static int s_off_Player_MyWeapons = -1;
static int s_nPlayer_MyWeaponsCount = 0;
static int s_off_Player_NextAttack = -1;
static int s_off_Player_Squad = -1;
static int s_off_Player_Slot = -1;
static int s_off_Player_RenderMode = -1;
static int s_off_Player_ClrRender = -1;

static int s_off_Weapon_TimeIdle = -1;
static int s_off_Weapon_NextPrimaryAttack = -1;
static int s_off_Weapon_NextSecondaryAttack = -1;
static int s_off_Weapon_NextTertiaryAttack = -1;
static int s_off_Weapon_HolsterTime = -1;

static int s_off_Obj_Hidden = -1;
static int s_off_Obj_OrdersAllowed = -1;
static int s_off_Obj_CaptureBlocked = -1;

struct SavedObjectiveState
{
    int           entIndex;
    unsigned char origHidden;
    unsigned char origOrdersAllowed;
    unsigned char origCaptureBlocked;
    bool          valid;
};

static SavedObjectiveState s_savedObjectives[32];
static int                 s_savedObjectiveCount = 0;
static bool                s_bSavedUsingObj = false;
static unsigned char       s_origUsingObj = 1;

static char s_szTeamName[4][32] = { "Unassigned", "Team 1", "Team 2", "Spectator" };

// ---- Usermessage IDs -------------------------------------------------------
static int s_umTextMsg      = -1;
static int s_umHudMsg       = -1;
static int s_umShowMenu     = -1;
static int s_umVGUIMenu     = -1;
static int s_umHintText     = -1;
static int s_umSayText      = -1;
static int s_umObjOrder     = -1;
static int s_umPlayerStatus = -1;

// ---- GameRules resolution --------------------------------------------------
static bool ResolveGameRulesGlobal()
{
    if (s_pGameRulesGlobal) return true;
    if (s_bGameRulesSearchDone) return false;
    s_bGameRulesSearchDone = true;

#ifdef _LINUX
    s_pGameRulesGlobal = (void **)ResolveLinuxServerSymbol("g_pGameRules");
#else
    static const unsigned char signature[] = {
        0x8B, 0x0D, 0x00, 0x00, 0x00, 0x00, 0x85, 0xC9,
        0x74, 0x00, 0x8B, 0x01, 0x6A, 0x01, 0xFF, 0x50
    };
    static const char mask[] = "xx????xxx?xxxxxx";
    unsigned char *match = DM_FindWindowsTextPattern(signature, mask, sizeof(signature));
    if (match)
    {
        unsigned long addr = *(unsigned long *)(match + 2);
        if (addr) s_pGameRulesGlobal = (void **)addr;
    }
    if (!s_pGameRulesGlobal)
        s_pGameRulesGlobal = FindWindowsGameRulesGlobalFromModeAccessors();
#endif

    if (s_pGameRulesGlobal)
        Msg("[ins_dm] Resolved g_pGameRules global @ %p\n", (void *)s_pGameRulesGlobal);
    else
        Msg("[ins_dm] WARNING: failed to resolve g_pGameRules\n");

    return s_pGameRulesGlobal != NULL;
}

void *DM_GetGameRules()
{
    if (!ResolveGameRulesGlobal()) return NULL;
    return *s_pGameRulesGlobal;
}

void *DM_GetRunningMode()
{
    void *rules = DM_GetGameRules();
    if (!rules) return NULL;
    int modeIdx = *(int *)((char *)rules + INSDM_RULES_MODE_INDEX_OFFSET);
    if (modeIdx != 2) return NULL;
    return *(void **)((char *)rules + INSDM_RULES_MODE_TABLE_OFFSET + 2 * (int)sizeof(void *));
}

bool DM_IsRunningModeActive()
{
    return DM_GetRunningMode() != NULL;
}

// ---- Recursive SendTable search --------------------------------------------
static int FindPropInSendTable(SendTable *pTable, const char *propName, int baseOffset)
{
    if (!pTable || !propName) return -1;
    int n = pTable->GetNumProps();
    for (int i = 0; i < n; i++)
    {
        SendProp *prop = pTable->GetProp(i);
        if (!prop) continue;
        const char *name = prop->GetName();
        if (name && strcmp(name, propName) == 0)
            return baseOffset + prop->GetOffset();
        if (prop->GetType() == DPT_DataTable && prop->GetDataTable())
        {
            int sub = FindPropInSendTable(prop->GetDataTable(), propName, baseOffset + prop->GetOffset());
            if (sub >= 0) return sub;
        }
    }
    return -1;
}

static int FindArrayInSendTable(SendTable *pTable, const char *propName, int baseOffset, int *outCount)
{
    if (!pTable || !propName) return -1;
    int n = pTable->GetNumProps();
    for (int i = 0; i < n; i++)
    {
        SendProp *prop = pTable->GetProp(i);
        if (!prop) continue;
        const char *name = prop->GetName();
        if (name && strcmp(name, propName) == 0 && prop->GetType() == DPT_DataTable && prop->GetDataTable())
        {
            if (outCount) *outCount = prop->GetDataTable()->GetNumProps();
            return baseOffset + prop->GetOffset();
        }
        if (prop->GetType() == DPT_DataTable && prop->GetDataTable())
        {
            int sub = FindArrayInSendTable(prop->GetDataTable(), propName, baseOffset + prop->GetOffset(), outCount);
            if (sub >= 0) return sub;
        }
    }
    return -1;
}

int DM_FindSendPropOffset(const char *serverClassName, const char *propName)
{
    if (!g_pEngine || !serverClassName || !propName) return -1;
    int maxEnts = g_pEngine->GetEntityCount();
    for (int i = 1; i < maxEnts; i++)
    {
        edict_t *ed = g_pEngine->PEntityOfEntIndex(i);
        if (!ed || ed->IsFree()) continue;
        IServerNetworkable *net = ed->GetNetworkable();
        if (!net) continue;
        ServerClass *sc = net->GetServerClass();
        if (!sc || !sc->GetName()) continue;
        if (strcmp(sc->GetName(), serverClassName) == 0)
            return FindPropInSendTable(sc->m_pTable, propName, 0);
    }
    return -1;
}

static SendProp *FindSendPropPtrInTable(SendTable *pTable, const char *propName)
{
    if (!pTable || !propName) return NULL;
    int n = pTable->GetNumProps();
    for (int i = 0; i < n; i++)
    {
        SendProp *prop = pTable->GetProp(i);
        if (!prop) continue;
        const char *name = prop->GetName();
        if (name && strcmp(name, propName) == 0)
            return prop;
        if (prop->GetType() == DPT_DataTable && prop->GetDataTable())
        {
            SendProp *sub = FindSendPropPtrInTable(prop->GetDataTable(), propName);
            if (sub) return sub;
        }
    }
    return NULL;
}

SendProp *DM_FindSendProp(const char *serverClassName, const char *propName)
{
    if (!g_pEngine || !propName) return NULL;
    int maxEnts = g_pEngine->GetEntityCount();
    for (int i = 1; i < maxEnts; i++)
    {
        edict_t *ed = g_pEngine->PEntityOfEntIndex(i);
        if (!ed || ed->IsFree()) continue;
        IServerNetworkable *net = ed->GetNetworkable();
        if (!net) continue;
        ServerClass *sc = net->GetServerClass();
        if (!sc || !sc->m_pTable) continue;
        if (serverClassName)
        {
            const char *scName = sc->GetName();
            const char *dtName = sc->m_pTable->GetName();
            if ((!scName || strcmp(scName, serverClassName) != 0) &&
                (!dtName || strcmp(dtName, serverClassName) != 0))
                continue;
        }
        SendProp *found = FindSendPropPtrInTable(sc->m_pTable, propName);
        if (found)
            return found;
    }
    return NULL;
}

void DM_MarkRulesProxyChanged()
{
    if (!g_pEngine) return;
    int maxEnts = g_pEngine->GetEntityCount();
    for (int i = 1; i < maxEnts; i++)
    {
        edict_t *ed = g_pEngine->PEntityOfEntIndex(i);
        if (!ed || ed->IsFree()) continue;
        IServerNetworkable *net = ed->GetNetworkable();
        if (!net) continue;
        ServerClass *sc = net->GetServerClass();
        if (!sc || !sc->m_pTable) continue;
        if (FindSendPropPtrInTable(sc->m_pTable, "running_status") != NULL)
        {
            DM_MarkEdictChanged(ed);
            return;
        }
    }
}

void DM_SyncPlayerScoreboardKD(int client, int kills, int deaths)
{
    CBaseEntity *pPlayer = DM_GetBaseEntity(client);
    if (!pPlayer) return;
    if (kills < 0) kills = 0;
    if (deaths < 0) deaths = 0;

    char *stats = (char *)pPlayer + INSDM_PLAYER_STATS_OFFSET;
    char *masked = (char *)pPlayer + INSDM_PLAYER_MASKED_STATS_OFFSET;

    *(int *)(stats + INSDM_GAME_STATS_KILLS_OFFSET) = kills;
    *(int *)(stats + INSDM_GAME_STATS_FKILLS_OFFSET) = 0;
    *(int *)(stats + INSDM_GAME_STATS_DEATHS_OFFSET) = deaths;

    // Mirror m_Stats -> m_MaskedStats so CPlayerResource::UpdatePlayerData()
    // networks live m_iKills even while the player is alive.
    memcpy(masked, stats, INSDM_GAME_STATS_SIZE);
}

void DM_SetPlayerRenderAlpha(int client, bool translucent, int alpha)
{
    edict_t *ed = DM_GetPlayerEdict(client);
    CBaseEntity *pPlayer = DM_GetBaseEntity(client);
    if (!ed || !pPlayer) return;

    if (s_off_Player_RenderMode < 0)
        s_off_Player_RenderMode = DM_FindSendPropOffset("CINSPlayer", "m_nRenderMode");
    if (s_off_Player_ClrRender < 0)
        s_off_Player_ClrRender = DM_FindSendPropOffset("CINSPlayer", "m_clrRender");
    if (s_off_Player_RenderMode < 0 || s_off_Player_ClrRender < 0)
        return;

    if (alpha < 0) alpha = 0;
    if (alpha > 255) alpha = 255;

    // kRenderNormal = 0, kRenderTransColor = 1 (standard Source 2006 translucent studio model mode)
    unsigned char wantMode = (translucent && alpha < 255) ? 1 : 0;
    unsigned char wantClr[4] = { 255, 255, 255, (translucent && alpha < 255) ? (unsigned char)alpha : (unsigned char)255 };

    unsigned char *pMode = (unsigned char *)pPlayer + s_off_Player_RenderMode;
    unsigned char *pClr = (unsigned char *)pPlayer + s_off_Player_ClrRender;

    bool dirty = false;
    if (*pMode != wantMode)
    {
        *pMode = wantMode;
        dirty = true;
    }
    if (memcmp(pClr, wantClr, 4) != 0)
    {
        memcpy(pClr, wantClr, 4);
        dirty = true;
    }

    if (dirty)
        DM_MarkEdictChanged(ed);
}

static float s_flAllowWaveUntil[3] = { 0.0f, 0.0f, 0.0f };

void DM_ResetCachedOffsets()
{
    memset(s_flAllowWaveUntil, 0, sizeof(s_flAllowWaveUntil));
    s_off_PlayTeam_TeamNum = -1;
    s_off_PlayTeam_StartReinforce = -1;
    s_off_PlayTeam_ReinforcementsLeft = -1;
    s_off_PlayTeam_Score = -1;
    s_off_Player_Health = -1;
    s_off_Player_LifeState = -1;
    s_off_Player_TeamNum = -1;
    s_off_Player_ActiveWeapon = -1;
    s_off_Player_NextAttack = -1;
    s_off_Player_Squad = -1;
    s_off_Player_Slot = -1;
    s_off_Player_RenderMode = -1;
    s_off_Player_ClrRender = -1;
    s_off_Weapon_TimeIdle = -1;
    s_off_Weapon_NextPrimaryAttack = -1;
    s_off_Weapon_NextSecondaryAttack = -1;
    s_off_Weapon_NextTertiaryAttack = -1;
    s_off_Weapon_HolsterTime = -1;
    s_off_Obj_Hidden = -1;
    s_off_Obj_OrdersAllowed = -1;
    s_off_Obj_CaptureBlocked = -1;
}

void DM_RefreshCachedOffsets()
{
    if (!g_pEngine) return;

    if (s_off_PlayTeam_StartReinforce < 0)
    {
        s_off_PlayTeam_TeamNum = DM_FindSendPropOffset("CPlayTeam", "m_iTeamNum");
        s_off_PlayTeam_StartReinforce = DM_FindSendPropOffset("CPlayTeam", "m_flStartReinforcementTime");
        s_off_PlayTeam_ReinforcementsLeft = DM_FindSendPropOffset("CPlayTeam", "m_iReinforcementsLeft");
        s_off_PlayTeam_Score = DM_FindSendPropOffset("CPlayTeam", "m_iScore");
#ifdef _LINUX
        if (s_off_PlayTeam_TeamNum < 0) s_off_PlayTeam_TeamNum = INSDM_LINUX_M_I_TEAM_NUM;
        if (s_off_PlayTeam_StartReinforce < 0) s_off_PlayTeam_StartReinforce = INSDM_LINUX_M_FL_START_REINFORCE;
        if (s_off_PlayTeam_ReinforcementsLeft < 0) s_off_PlayTeam_ReinforcementsLeft = INSDM_LINUX_M_I_REINFORCEMENTS_LEFT;
#endif
    }

    if (s_off_Player_Health < 0)
    {
        s_off_Player_Health = DM_FindSendPropOffset("CINSPlayer", "m_iHealth");
        s_off_Player_LifeState = DM_FindSendPropOffset("CINSPlayer", "m_lifeState");
        s_off_Player_TeamNum = DM_FindSendPropOffset("CINSPlayer", "m_iTeamNum");
        s_off_Player_ActiveWeapon = DM_FindSendPropOffset("CINSPlayer", "m_hActiveWeapon");
        s_off_Player_NextAttack = DM_FindSendPropOffset("CINSPlayer", "m_flNextAttack");
        s_off_Player_Squad = DM_FindSendPropOffset("CINSPlayer", "m_iSquad");
        s_off_Player_Slot = DM_FindSendPropOffset("CINSPlayer", "m_iSlot");
        s_off_Player_RenderMode = DM_FindSendPropOffset("CINSPlayer", "m_nRenderMode");
        s_off_Player_ClrRender = DM_FindSendPropOffset("CINSPlayer", "m_clrRender");
    }
}

// ---- Player & entity queries -----------------------------------------------
edict_t *DM_GetPlayerEdict(int client)
{
    if (!g_pEngine || !g_pGlobals) return NULL;
    if (client < 1 || client > g_pGlobals->maxClients) return NULL;
    edict_t *ed = g_pEngine->PEntityOfEntIndex(client);
    if (!ed || ed->IsFree()) return NULL;
    return ed;
}

CBaseEntity *DM_GetBaseEntity(int entIndex)
{
    if (!g_pEngine || entIndex <= 0) return NULL;
    edict_t *ed = g_pEngine->PEntityOfEntIndex(entIndex);
    if (!ed || ed->IsFree()) return NULL;
    IServerUnknown *unk = ed->GetUnknown();
    return unk ? unk->GetBaseEntity() : NULL;
}

int DM_EntIndexOfBaseEntity(CBaseEntity *pEnt)
{
    if (!pEnt || !g_pEngine || !g_pGlobals) return -1;
    int maxEnts = g_pEngine->GetEntityCount();
    // Fast path: check players first (most callers pass CINSPlayer*)
    int maxCli = g_pGlobals->maxClients;
    for (int i = 1; i <= maxCli; i++)
    {
        edict_t *ed = g_pEngine->PEntityOfEntIndex(i);
        if (!ed || ed->IsFree()) continue;
        IServerUnknown *unk = ed->GetUnknown();
        if (unk && unk->GetBaseEntity() == pEnt) return i;
    }
    for (int i = maxCli + 1; i < maxEnts; i++)
    {
        edict_t *ed = g_pEngine->PEntityOfEntIndex(i);
        if (!ed || ed->IsFree()) continue;
        IServerUnknown *unk = ed->GetUnknown();
        if (unk && unk->GetBaseEntity() == pEnt) return i;
    }
    return -1;
}

int DM_FindClientByUserId(int userid)
{
    if (!g_pEngine || !g_pGlobals || userid <= 0) return -1;
    for (int i = 1; i <= g_pGlobals->maxClients; i++)
    {
        edict_t *ed = DM_GetPlayerEdict(i);
        if (!ed) continue;
        if (g_pEngine->GetPlayerUserId(ed) == userid)
            return i;
    }
    return -1;
}

bool DM_IsClientInGame(int client)
{
    edict_t *ed = DM_GetPlayerEdict(client);
    if (!ed || !g_pPlayerInfoManager) return false;
    IPlayerInfo *info = g_pPlayerInfoManager->GetPlayerInfo(ed);
    return info && info->IsConnected();
}

bool DM_IsClientBot(int client)
{
    edict_t *ed = DM_GetPlayerEdict(client);
    if (!ed || !g_pPlayerInfoManager) return false;
    IPlayerInfo *info = g_pPlayerInfoManager->GetPlayerInfo(ed);
    return info && info->IsFakeClient();
}

bool DM_IsPlayerAlive(int client)
{
    edict_t *ed = DM_GetPlayerEdict(client);
    if (!ed || !g_pPlayerInfoManager) return false;
    IPlayerInfo *info = g_pPlayerInfoManager->GetPlayerInfo(ed);
    if (!info || !info->IsConnected() || info->IsDead()) return false;
    if (s_off_Player_LifeState >= 0)
    {
        CBaseEntity *ent = DM_GetBaseEntity(client);
        if (ent && *(unsigned char *)((char *)ent + s_off_Player_LifeState) != 0)
            return false;
    }
    return info->GetHealth() > 0;
}

int DM_GetPlayerTeam(int client)
{
    edict_t *ed = DM_GetPlayerEdict(client);
    if (!ed || !g_pPlayerInfoManager) return INS_TEAM_UNASSIGNED;
    IPlayerInfo *info = g_pPlayerInfoManager->GetPlayerInfo(ed);
    if (!info || !info->IsConnected()) return INS_TEAM_UNASSIGNED;
    return info->GetTeamIndex();
}

int DM_GetPlayerHealth(int client)
{
    edict_t *ed = DM_GetPlayerEdict(client);
    if (!ed || !g_pPlayerInfoManager) return 0;
    IPlayerInfo *info = g_pPlayerInfoManager->GetPlayerInfo(ed);
    return (info && info->IsConnected()) ? info->GetHealth() : 0;
}

void DM_SetPlayerHealth(int client, int hp)
{
    if (s_off_Player_Health < 0) return;
    CBaseEntity *ent = DM_GetBaseEntity(client);
    if (!ent) return;
    *(int *)((char *)ent + s_off_Player_Health) = hp;
}

bool DM_GetPlayerOrigin(int client, Vector &out)
{
    edict_t *ed = DM_GetPlayerEdict(client);
    if (!ed || !g_pPlayerInfoManager) return false;
    IPlayerInfo *info = g_pPlayerInfoManager->GetPlayerInfo(ed);
    if (!info || !info->IsConnected()) return false;
    out = info->GetAbsOrigin();
    return true;
}

const char *DM_GetPlayerName(int client)
{
    edict_t *ed = DM_GetPlayerEdict(client);
    if (!ed || !g_pPlayerInfoManager) return "Player";
    IPlayerInfo *info = g_pPlayerInfoManager->GetPlayerInfo(ed);
    const char *nm = (info && info->IsConnected()) ? info->GetName() : NULL;
    return (nm && nm[0]) ? nm : "Player";
}

int DM_GetPlayerUserId(int client)
{
    edict_t *ed = DM_GetPlayerEdict(client);
    return (ed && g_pEngine) ? g_pEngine->GetPlayerUserId(ed) : -1;
}

bool DM_PlayerHasSquadSlot(int client)
{
    CBaseEntity *ent = DM_GetBaseEntity(client);
    if (!ent) return false;
    if (s_off_Player_Squad >= 0 && s_off_Player_Slot >= 0)
    {
        int sq = *(int *)((char *)ent + s_off_Player_Squad);
        int sl = *(int *)((char *)ent + s_off_Player_Slot);
        return sq >= 0 && sl >= 0;
    }
    int team = DM_GetPlayerTeam(client);
    return team == INS_TEAM_ONE || team == INS_TEAM_TWO;
}

int DM_GetTeamPlayerCount(int team)
{
    if (!g_pGlobals) return 0;
    int count = 0;
    for (int i = 1; i <= g_pGlobals->maxClients; i++)
    {
        if (DM_IsClientInGame(i) && DM_GetPlayerTeam(i) == team)
            count++;
    }
    return count;
}

// ---- CPlayTeam helpers -----------------------------------------------------
static edict_t *FindPlayTeamEdict(int teamNum, CBaseEntity **outEnt)
{
    if (outEnt) *outEnt = NULL;
    if (!g_pEngine || s_off_PlayTeam_TeamNum < 0) return NULL;
    int maxEnts = g_pEngine->GetEntityCount();
    for (int i = 1; i < maxEnts; i++)
    {
        edict_t *ed = g_pEngine->PEntityOfEntIndex(i);
        if (!ed || ed->IsFree()) continue;
        IServerNetworkable *net = ed->GetNetworkable();
        if (!net) continue;
        ServerClass *sc = net->GetServerClass();
        if (!sc || !sc->GetName()) continue;
        if (strcmp(sc->GetName(), "CPlayTeam") != 0 && strcmp(sc->GetName(), "CINSTeam") != 0)
            continue;
        IServerUnknown *unk = ed->GetUnknown();
        CBaseEntity *ent = unk ? unk->GetBaseEntity() : NULL;
        if (!ent) continue;
        int t = *(int *)((char *)ent + s_off_PlayTeam_TeamNum);
        if (t == teamNum)
        {
            if (outEnt) *outEnt = ent;
            return ed;
        }
    }
    return NULL;
}

CBaseEntity *DM_FindPlayTeamEntity(int teamNum)
{
    CBaseEntity *ent = NULL;
    FindPlayTeamEdict(teamNum, &ent);
    return ent;
}

void DM_MarkEdictChanged(edict_t *ed)
{
    if (ed && !ed->IsFree())
        ed->m_fStateFlags |= FL_EDICT_CHANGED | FL_FULL_EDICT_CHANGED;
}

void DM_ForceTeamReinforcementWave(int teamNum)
{
    if (!g_pGlobals || s_off_PlayTeam_StartReinforce <= 0) return;
    CBaseEntity *teamEnt = NULL;
    edict_t *ed = FindPlayTeamEdict(teamNum, &teamEnt);
    if (!ed || !teamEnt) return;
    if (teamNum >= 0 && teamNum < 3)
        s_flAllowWaveUntil[teamNum] = g_pGlobals->curtime + 0.25f;
    *(float *)((char *)teamEnt + s_off_PlayTeam_StartReinforce) = g_pGlobals->curtime - 9999.0f;
    if (s_off_PlayTeam_ReinforcementsLeft > 0)
    {
        int *pLeft = (int *)((char *)teamEnt + s_off_PlayTeam_ReinforcementsLeft);
        pLeft[0] = 99;
        pLeft[1] = 99;
    }
    DM_MarkEdictChanged(ed);
}

void DM_KeepTeamReinforcementsFull()
{
    if (s_off_PlayTeam_ReinforcementsLeft <= 0 && s_off_PlayTeam_StartReinforce <= 0)
        return;

    float now = g_pGlobals ? g_pGlobals->curtime : 0.0f;
    for (int t = INS_TEAM_ONE; t <= INS_TEAM_TWO; t++)
    {
        CBaseEntity *teamEnt = NULL;
        edict_t *ed = FindPlayTeamEdict(t, &teamEnt);
        if (!ed || !teamEnt) continue;

        bool changed = false;

        // Keep both squad reinforcement counters topped up so CheckDeathRoundWin
        // never ends the round while DM is running.
        if (s_off_PlayTeam_ReinforcementsLeft > 0)
        {
            int *pLeft = (int *)((char *)teamEnt + s_off_PlayTeam_ReinforcementsLeft);
            for (int sq = 0; sq < 2; sq++)
            {
                if (pLeft[sq] < 50)
                {
                    pLeft[sq] = 99;
                    changed = true;
                }
            }
        }

        // Suppress stock timed team reinforcement waves (m_flStartReinforcementTime != 0)
        // unless a last-resort fallback wave was intentionally armed. This prevents
        // CPlayTeam::CheckReinforcements() -> DoReinforcement() -> SendReinforcementMsg()
        // from spamming "Reinforcements Deployed!" in the top-right HUD and pulling dead
        // players out of their individual DM respawn delay early.
        if (s_off_PlayTeam_StartReinforce > 0)
        {
            float allowUntil = (g_pGlobals != NULL && t >= 0 && t < 3) ? s_flAllowWaveUntil[t] : 0.0f;
            float *pStart = (float *)((char *)teamEnt + s_off_PlayTeam_StartReinforce);
            if (DM_ShouldClearReinforcementTimer(*pStart, now, allowUntil))
            {
                *pStart = 0.0f;
                changed = true;
            }

            bool allowFallback = (allowUntil > 0.0f && now < allowUntil);
            unsigned char *pEmerg = (unsigned char *)teamEnt + s_off_PlayTeam_StartReinforce
                                    + INSDM_PLAYTEAM_EMERGENCY_REINFORCE_DELTA;
            if (!allowFallback && *pEmerg != 0)
            {
                *pEmerg = 0;
                changed = true;
            }
        }

        if (changed)
            DM_MarkEdictChanged(ed);
    }
}

void DM_SetTeamScore(int teamNum, int score)
{
    if (s_off_PlayTeam_Score < 0) return;
    CBaseEntity *teamEnt = NULL;
    edict_t *ed = FindPlayTeamEdict(teamNum, &teamEnt);
    if (!ed || !teamEnt) return;
    int *pScore = (int *)((char *)teamEnt + s_off_PlayTeam_Score);
    if (*pScore != score)
    {
        *pScore = score;
        DM_MarkEdictChanged(ed);
    }
}

// ---- Objective HUD visibility & capture/order suppression ------------------
void DM_ResetSavedObjectives()
{
    memset(s_savedObjectives, 0, sizeof(s_savedObjectives));
    s_savedObjectiveCount = 0;
    s_bSavedUsingObj = false;
    s_origUsingObj = 1;
}

void DM_ClearAllSquadObjOrders(bool forceBroadcast)
{
    if (!g_pEngine) return;
    int maxEnts = g_pEngine->GetEntityCount();
    bool clearedAny = false;

    for (int i = 1; i < maxEnts; i++)
    {
        edict_t *ed = g_pEngine->PEntityOfEntIndex(i);
        if (!ed || ed->IsFree()) continue;
        IServerNetworkable *net = ed->GetNetworkable();
        if (!net) continue;
        ServerClass *sc = net->GetServerClass();
        if (!sc || !sc->GetName() || strcmp(sc->GetName(), "CINSSquad") != 0)
            continue;

        IServerUnknown *unk = ed->GetUnknown();
        CBaseEntity *ent = unk ? unk->GetBaseEntity() : NULL;
        if (!ent) continue;

        void **pObj = (void **)((char *)ent + INSDM_SQUAD_OBJ_ORDER_OFFSET);
        if (*pObj != NULL)
        {
            *pObj = NULL;
            clearedAny = true;
        }
    }

    if (clearedAny || forceBroadcast)
        DM_SendClearObjOrder(0);
}

void DM_SetCommanderPromotionsSuppressed(bool suppress)
{
    if (!g_pEngine) return;
    int maxEnts = (g_pGlobals && g_pGlobals->maxEntities > 0)
        ? g_pGlobals->maxEntities
        : g_pEngine->GetEntityCount();

    for (int i = 1; i < maxEnts; i++)
    {
        edict_t *ed = g_pEngine->PEntityOfEntIndex(i);
        if (!ed || ed->IsFree()) continue;
        IServerNetworkable *net = ed->GetNetworkable();
        if (!net) continue;
        ServerClass *sc = net->GetServerClass();
        if (!sc || !sc->GetName() || strcmp(sc->GetName(), "CINSSquad") != 0)
            continue;

        IServerUnknown *unk = ed->GetUnknown();
        CBaseEntity *ent = unk ? unk->GetBaseEntity() : NULL;
        if (!ent) continue;

        // Non-networked CINSSquad promotion state (not in DT_INSSquad):
        // holding m_bWaitingForPromoResponse=1 with m_hPendingCommander=INVALID
        // makes SelectNewCommander(), CmdrPromotionThink(), RemovePlayer(), and
        // PromotionResponse() short-circuit cleanly without emitting PromotionResponse.
        unsigned int  *pPendingHandle = (unsigned int *)((char *)ent + INSDM_SQUAD_PENDING_CMDR_HANDLE_OFFSET);
        unsigned char *pPromoPending  = (unsigned char *)((char *)ent + INSDM_SQUAD_PROMO_PENDING_OFFSET);
        float         *pNoCmdrTimer   = (float *)((char *)ent + INSDM_SQUAD_NO_CMDR_TIMER_OFFSET);

        DM_ApplyCommanderPromoSuppression(suppress, pPendingHandle, pPromoPending, pNoCmdrTimer);
    }
}

void DM_ClearAllPlayerCurrentObjectives()
{
    if (!g_pGlobals || !g_pEngine) return;
    int maxCli = g_pGlobals->maxClients;
    if (maxCli > INSDM_MAX_PLAYERS) maxCli = INSDM_MAX_PLAYERS;

    for (int i = 1; i <= maxCli; i++)
    {
        if (!DM_IsClientInGame(i)) continue;
        edict_t *ed = DM_GetPlayerEdict(i);
        CBaseEntity *pPlayer = DM_GetBaseEntity(i);
        if (!ed || !pPlayer) continue;

        void **pCurObj = (void **)((char *)pPlayer + INSDM_PLAYER_CURRENT_OBJ_OFFSET);
        int *pStatusType = (int *)((char *)pPlayer + INSDM_PLAYER_STATUS_TYPE_OFFSET);
        int *pStatusId = (int *)((char *)pPlayer + INSDM_PLAYER_STATUS_ID_OFFSET);

        bool dirty = false;
        if (*pCurObj != NULL)
        {
            *pCurObj = NULL;
            dirty = true;
        }
        if (*pStatusType != 0 || *pStatusId != 0)
        {
            *pStatusType = 0;
            *pStatusId = 0;
            dirty = true;
        }
        if (dirty)
        {
            DM_MarkEdictChanged(ed);
            if (!DM_IsClientBot(i))
                DM_SendClearPlayerStatus(i);
        }
    }
}

static SavedObjectiveState *FindOrSaveObjective(int entIndex, CBaseEntity *ent)
{
    for (int i = 0; i < s_savedObjectiveCount; i++)
    {
        if (s_savedObjectives[i].valid && s_savedObjectives[i].entIndex == entIndex)
            return &s_savedObjectives[i];
    }
    if (s_savedObjectiveCount >= 32) return NULL;
    SavedObjectiveState &st = s_savedObjectives[s_savedObjectiveCount++];
    st.entIndex = entIndex;
    st.origHidden = (s_off_Obj_Hidden >= 0) ? *(unsigned char *)((char *)ent + s_off_Obj_Hidden) : 0;
    st.origOrdersAllowed = (s_off_Obj_OrdersAllowed >= 0) ? *(unsigned char *)((char *)ent + s_off_Obj_OrdersAllowed) : 1;
    st.origCaptureBlocked = (s_off_Obj_CaptureBlocked >= 0) ? *(unsigned char *)((char *)ent + s_off_Obj_CaptureBlocked) : 0;
    st.valid = true;
    return &st;
}

void DM_SetObjectivesHidden(bool hide)
{
    if (!g_pEngine) return;
    int maxEnts = g_pEngine->GetEntityCount();
    int changedCount = 0;

    for (int i = 1; i < maxEnts; i++)
    {
        edict_t *ed = g_pEngine->PEntityOfEntIndex(i);
        if (!ed || ed->IsFree()) continue;
        const char *cn = ed->GetClassName();
        if (!cn || strcmp(cn, "ins_objective") != 0) continue;

        IServerNetworkable *net = ed->GetNetworkable();
        IServerUnknown *unk = ed->GetUnknown();
        CBaseEntity *ent = unk ? unk->GetBaseEntity() : NULL;
        if (!net || !ent) continue;

        if (s_off_Obj_Hidden < 0)
        {
            ServerClass *sc = net->GetServerClass();
            if (sc && sc->m_pTable)
            {
                s_off_Obj_Hidden = FindPropInSendTable(sc->m_pTable, "m_bHidden", 0);
                s_off_Obj_OrdersAllowed = FindPropInSendTable(sc->m_pTable, "m_bOrdersAllowed", 0);
                s_off_Obj_CaptureBlocked = FindPropInSendTable(sc->m_pTable, "m_bCaptureBlocked", 0);
            }
        }
        if (s_off_Obj_Hidden < 0) continue;

        SavedObjectiveState *saved = FindOrSaveObjective(i, ent);
        unsigned char wantHidden = hide ? 1 : (saved ? saved->origHidden : 0);
        unsigned char wantOrders = hide ? 0 : (saved ? saved->origOrdersAllowed : 1);
        unsigned char wantBlocked = hide ? 1 : (saved ? saved->origCaptureBlocked : 0);

        bool dirty = false;
        unsigned char *pHidden = (unsigned char *)((char *)ent + s_off_Obj_Hidden);
        if (*pHidden != wantHidden) { *pHidden = wantHidden; dirty = true; }

        if (s_off_Obj_OrdersAllowed >= 0)
        {
            unsigned char *pOrders = (unsigned char *)((char *)ent + s_off_Obj_OrdersAllowed);
            if (*pOrders != wantOrders) { *pOrders = wantOrders; dirty = true; }
        }
        if (s_off_Obj_CaptureBlocked >= 0)
        {
            unsigned char *pBlocked = (unsigned char *)((char *)ent + s_off_Obj_CaptureBlocked);
            if (*pBlocked != wantBlocked) { *pBlocked = wantBlocked; dirty = true; }
        }

        if (dirty)
        {
            DM_MarkEdictChanged(ed);
            changedCount++;
        }
    }

    if (changedCount > 0)
        Msg("[ins_dm] %s %d map objectives on HUD\n", hide ? "Hid" : "Restored", changedCount);

    // Also toggle CINSRules::m_bUsingObjectives (+0x10) so CINSObjective::TouchHook /
    // IsCapturable() stops setting CINSPlayer::m_pCurrentObjective (which drives
    // the client CHUDActionBar "captured Objective ..." progress bar) and
    // DefaultOrderRollout() stops re-assigning "Attack Objective ..." squad orders.
    void *rules = DM_GetGameRules();
    if (rules)
    {
        unsigned char *pUsingObj = (unsigned char *)((char *)rules + INSDM_RULES_USING_OBJECTIVES_OFFSET);
        if (hide)
        {
            if (!s_bSavedUsingObj)
            {
                s_origUsingObj = *pUsingObj;
                s_bSavedUsingObj = true;
            }
            if (*pUsingObj != 0)
                *pUsingObj = 0;
        }
        else if (s_bSavedUsingObj)
        {
            *pUsingObj = s_origUsingObj;
            s_bSavedUsingObj = false;
        }
    }

    if (hide)
    {
        DM_ClearAllPlayerCurrentObjectives();
        DM_ClearAllSquadObjOrders(false);
    }
}

const char *DM_GetTeamDisplayName(int teamNum)
{
    if (teamNum >= 0 && teamNum < 4)
        return s_szTeamName[teamNum];
    return "Team";
}

void DM_GetGameDir(char *out, size_t outSize)
{
    if (!out || outSize == 0) return;
    out[0] = 0;
    if (g_pEngine)
        g_pEngine->GetGameDir(out, (int)outSize);
}

void DM_LoadTeamNamesFromImc(const char *mapName)
{
    strncpy(s_szTeamName[INS_TEAM_ONE], "Team 1", sizeof(s_szTeamName[1]) - 1);
    strncpy(s_szTeamName[INS_TEAM_TWO], "Team 2", sizeof(s_szTeamName[2]) - 1);

    if (!mapName || !mapName[0]) return;
    char gamedir[512];
    DM_GetGameDir(gamedir, sizeof(gamedir));
    if (!gamedir[0]) return;

    char path[640];
    _snprintf(path, sizeof(path), "%s/maps/%s.imc2", gamedir, mapName);
    path[sizeof(path) - 1] = 0;

    FILE *fp = fopen(path, "rb");
    if (!fp) return;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0 || sz > 512000) { fclose(fp); return; }

    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(fp); return; }
    size_t got = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[got] = 0;

    // Parse TeamOne and TeamTwo "type" ("TEAM_USMC" / "TEAM_IRAQI")
    const char *t1 = strstr(buf, "TeamOne");
    const char *t2 = strstr(buf, "TeamTwo");
    if (t1)
    {
        const char *end = (t2 && t2 > t1) ? t2 : (buf + got);
        const char *usmc = strstr(t1, "TEAM_USMC");
        const char *iraq = strstr(t1, "TEAM_IRAQI");
        if (usmc && usmc < end)
            strncpy(s_szTeamName[INS_TEAM_ONE], "USMC", sizeof(s_szTeamName[1]) - 1);
        else if (iraq && iraq < end)
            strncpy(s_szTeamName[INS_TEAM_ONE], "Insurgents", sizeof(s_szTeamName[1]) - 1);
    }
    if (t2)
    {
        const char *usmc = strstr(t2, "TEAM_USMC");
        const char *iraq = strstr(t2, "TEAM_IRAQI");
        if (usmc)
            strncpy(s_szTeamName[INS_TEAM_TWO], "USMC", sizeof(s_szTeamName[2]) - 1);
        else if (iraq)
            strncpy(s_szTeamName[INS_TEAM_TWO], "Insurgents", sizeof(s_szTeamName[2]) - 1);
    }

    free(buf);
}

// ---- Player & entity virtual calls -----------------------------------------
const char *DM_GetEntityTargetName(CBaseEntity *pEnt)
{
    if (!pEnt) return "";
    const char *name = *(const char *const *)((const char *)pEnt + INSDM_ENTITY_NAME_OFFSET);
    return name ? name : "";
}

bool DM_AcceptInput(CBaseEntity *pEnt, const char *szInput)
{
    if (!pEnt || !szInput) return false;
    variant_t val;
    memset(&val, 0, sizeof(val));
#ifdef _LINUX
    typedef bool (*AcceptInputFn)(void *, const char *, CBaseEntity *, CBaseEntity *, variant_t, int);
    void **vt = *(void ***)pEnt;
    if (!vt) return false;
    AcceptInputFn fn = (AcceptInputFn)vt[INSDM_VT_PLAYER_ACCEPT_INPUT];
    return fn ? fn(pEnt, szInput, NULL, NULL, val, 0) : false;
#else
    typedef bool (__thiscall *AcceptInputFn)(void *, const char *, CBaseEntity *, CBaseEntity *, variant_t, int);
    void **vt = *(void ***)pEnt;
    if (!vt) return false;
    AcceptInputFn fn = (AcceptInputFn)vt[INSDM_VT_PLAYER_ACCEPT_INPUT];
    return fn ? fn(pEnt, szInput, NULL, NULL, val, 0) : false;
#endif
}

bool DM_PlayerSpawn(CBaseEntity *pPlayer)
{
    if (!pPlayer) return false;
    void **vt = *(void ***)pPlayer;
    if (!vt) return false;

    if (s_off_PlayTeam_StartReinforce < 0)
        DM_RefreshCachedOffsets();

    // Temporarily mark the player's CPlayTeam as deploying (m_bIsDeploying = 1)
    // so CINSRules::PlayerSpawnType() returns PSPAWN_ALIVE (0) instead of
    // PSPAWN_OBSERVER (2) after the first wave. That allows CINSPlayer::Spawn()
    // to revive the individual player directly without falling back to
    // CPlayTeam::DoReinforcement() (which emits "ReinforceMsg" ->
    // "Reinforcements Deployed!" in the top-right HUD).
    unsigned char *pDeploying = NULL;
    unsigned char origDeploying = 0;
    if (s_off_PlayTeam_StartReinforce > 0)
    {
        int cli = DM_EntIndexOfBaseEntity(pPlayer);
        int team = (cli > 0) ? DM_GetPlayerTeam(cli) : 0;
        if (team == INS_TEAM_ONE || team == INS_TEAM_TWO)
        {
            CBaseEntity *teamEnt = DM_FindPlayTeamEntity(team);
            if (teamEnt)
            {
                pDeploying = (unsigned char *)teamEnt + s_off_PlayTeam_StartReinforce
                             + INSDM_PLAYTEAM_IS_DEPLOYING_DELTA;
                origDeploying = *pDeploying;
                *pDeploying = 1;
            }
        }
    }

#ifdef _LINUX
    typedef void (*SpawnFn)(void *);
    SpawnFn fn = (SpawnFn)vt[INSDM_VT_PLAYER_SPAWN];
    if (!fn)
    {
        if (pDeploying) *pDeploying = origDeploying;
        return false;
    }
    fn(pPlayer);
    if (pDeploying) *pDeploying = origDeploying;
    return true;
#else
    typedef void (__thiscall *SpawnFn)(void *);
    SpawnFn fn = (SpawnFn)vt[INSDM_VT_PLAYER_SPAWN];
    if (!fn)
    {
        if (pDeploying) *pDeploying = origDeploying;
        return false;
    }
    fn(pPlayer);
    if (pDeploying) *pDeploying = origDeploying;
    return true;
#endif
}

bool DM_PlayerTeleport(CBaseEntity *pPlayer, const Vector *pos, const QAngle *ang, const Vector *vel)
{
    if (!pPlayer) return false;
    void **vt = *(void ***)pPlayer;
    if (!vt) return false;
#ifdef _LINUX
    typedef void (*TeleportFn)(void *, const Vector *, const QAngle *, const Vector *);
    TeleportFn fn = (TeleportFn)vt[INSDM_VT_PLAYER_TELEPORT];
    if (!fn) return false;
    fn(pPlayer, pos, ang, vel);
    return true;
#else
    typedef void (__thiscall *TeleportFn)(void *, const Vector *, const QAngle *, const Vector *);
    TeleportFn fn = (TeleportFn)vt[INSDM_VT_PLAYER_TELEPORT];
    if (!fn) return false;
    fn(pPlayer, pos, ang, vel);
    return true;
#endif
}

void DM_PlayerRemoveAllWeapons(CBaseEntity *pPlayer)
{
    if (!pPlayer) return;
    void **vt = *(void ***)pPlayer;
    if (!vt) return;
#ifdef _LINUX
    typedef void (*VoidFn)(void *);
    VoidFn rmItems = (VoidFn)vt[INSDM_VT_PLAYER_REMOVE_ALL_ITEMS];
    VoidFn rmWpns  = (VoidFn)vt[INSDM_VT_PLAYER_REMOVE_ALL_WEAPONS];
    if (rmItems) rmItems(pPlayer);
    if (rmWpns)  rmWpns(pPlayer);
#else
    typedef void (__thiscall *VoidFn)(void *);
    VoidFn rmItems = (VoidFn)vt[INSDM_VT_PLAYER_REMOVE_ALL_ITEMS];
    VoidFn rmWpns  = (VoidFn)vt[INSDM_VT_PLAYER_REMOVE_ALL_WEAPONS];
    if (rmItems) rmItems(pPlayer);
    if (rmWpns)  rmWpns(pPlayer);
#endif
}

static int WeaponGetAmmoCount(CBaseEntity *pWeapon)
{
    if (!pWeapon) return -1;
    void **vt = *(void ***)pWeapon;
    if (!vt) return -1;
#ifdef _LINUX
    typedef int (*GetAmmoFn)(void *);
    GetAmmoFn fn = (GetAmmoFn)vt[INSDM_VT_WEAPON_GET_AMMO_COUNT];
    return fn ? fn(pWeapon) : -1;
#else
    typedef int (__thiscall *GetAmmoFn)(void *);
    GetAmmoFn fn = (GetAmmoFn)vt[INSDM_VT_WEAPON_GET_AMMO_COUNT];
    return fn ? fn(pWeapon) : -1;
#endif
}

static void WeaponGiveClip(CBaseEntity *pWeapon, int clips)
{
    if (!pWeapon || clips <= 0) return;
    void **vt = *(void ***)pWeapon;
    if (!vt) return;
#ifdef _LINUX
    typedef void (*GiveFn)(void *, int);
    GiveFn fn = (GiveFn)vt[INSDM_VT_WEAPON_GIVE_CLIP];
    if (fn) fn(pWeapon, clips);
#else
    typedef void (__thiscall *GiveFn)(void *, int);
    GiveFn fn = (GiveFn)vt[INSDM_VT_WEAPON_GIVE_CLIP];
    if (fn) fn(pWeapon, clips);
#endif
}

static void WeaponGiveAmmo(CBaseEntity *pWeapon, int ammo)
{
    if (!pWeapon || ammo <= 0) return;
    void **vt = *(void ***)pWeapon;
    if (!vt) return;
#ifdef _LINUX
    typedef void (*GiveFn)(void *, int);
    GiveFn fn = (GiveFn)vt[INSDM_VT_WEAPON_GIVE_AMMO];
    if (fn) fn(pWeapon, ammo);
#else
    typedef void (__thiscall *GiveFn)(void *, int);
    GiveFn fn = (GiveFn)vt[INSDM_VT_WEAPON_GIVE_AMMO];
    if (fn) fn(pWeapon, ammo);
#endif
}

static void WeaponSetAmmo(CBaseEntity *pWeapon, int ammo)
{
    if (!pWeapon || ammo < 0) return;
    void **vt = *(void ***)pWeapon;
    if (!vt) return;
#ifdef _LINUX
    typedef void (*SetFn)(void *, int);
    SetFn fn = (SetFn)vt[INSDM_VT_WEAPON_SET_AMMO];
    if (fn) fn(pWeapon, ammo);
#else
    typedef void (__thiscall *SetFn)(void *, int);
    SetFn fn = (SetFn)vt[INSDM_VT_WEAPON_SET_AMMO];
    if (fn) fn(pWeapon, ammo);
#endif
}

static bool WeaponIsReloading(CBaseEntity *pWeapon)
{
    if (!pWeapon) return false;
    void **vt = *(void ***)pWeapon;
    if (!vt) return false;
#ifdef _LINUX
    typedef bool (*ReloadingFn)(void *);
    ReloadingFn fn = (ReloadingFn)vt[INSDM_VT_WEAPON_IS_RELOADING];
    return fn ? fn(pWeapon) : false;
#else
    typedef bool (__thiscall *ReloadingFn)(void *);
    ReloadingFn fn = (ReloadingFn)vt[INSDM_VT_WEAPON_IS_RELOADING];
    return fn ? fn(pWeapon) : false;
#endif
}

static void WeaponFinishReload(CBaseEntity *pWeapon)
{
    if (!pWeapon) return;
    void **vt = *(void ***)pWeapon;
    if (!vt) return;
#ifdef _LINUX
    typedef void (*FinishFn)(void *);
    FinishFn fn = (FinishFn)vt[INSDM_VT_WEAPON_FINISH_RELOAD];
    if (fn) fn(pWeapon);
#else
    typedef void (__thiscall *FinishFn)(void *);
    FinishFn fn = (FinishFn)vt[INSDM_VT_WEAPON_FINISH_RELOAD];
    if (fn) fn(pWeapon);
#endif
}

int DM_GetWeaponId(CBaseEntity *pWeapon)
{
    if (!pWeapon) return -1;
    void **vt = *(void ***)pWeapon;
    if (!vt) return -1;
#ifdef _LINUX
    typedef int (*GetIdFn)(void *);
    GetIdFn fn = (GetIdFn)vt[INSDM_VT_WEAPON_GET_WEAPON_ID];
    return fn ? fn(pWeapon) : -1;
#else
    typedef int (__thiscall *GetIdFn)(void *);
    GetIdFn fn = (GetIdFn)vt[INSDM_VT_WEAPON_GET_WEAPON_ID];
    return fn ? fn(pWeapon) : -1;
#endif
}

CBaseEntity *DM_PlayerCreateWeapon(CBaseEntity *pPlayer, int weaponId, int clips, int ammo)
{
    if (!pPlayer || weaponId < 0) return NULL;

#ifdef _LINUX
    typedef CBaseEntity *(*CreateWeaponFn)(void *, int);
    static CreateWeaponFn s_pfnCreate = NULL;
    static bool s_searched = false;
    if (!s_searched)
    {
        s_searched = true;
        s_pfnCreate = (CreateWeaponFn)ResolveLinuxServerSymbol("_ZN10CINSPlayer12CreateWeaponEi");
    }
    if (s_pfnCreate)
    {
        CBaseEntity *wpn = s_pfnCreate(pPlayer, weaponId);
        if (wpn)
        {
            if (clips > 0) WeaponGiveClip(wpn, clips);
            if (ammo > 0)  WeaponGiveAmmo(wpn, ammo);
        }
        return wpn;
    }
    // Fallback to virtual AddWeapon(id, clips, ammo)
    void **vt = *(void ***)pPlayer;
    typedef int (*AddWeaponFn)(void *, int, int, int);
    AddWeaponFn addFn = vt ? (AddWeaponFn)vt[INSDM_VT_PLAYER_ADD_WEAPON] : NULL;
    if (addFn) addFn(pPlayer, weaponId, clips, ammo);
    return NULL;
#else
    typedef CBaseEntity *(__thiscall *CreateWeaponFn)(void *, int);
    static CreateWeaponFn s_pfnCreate = NULL;
    static bool s_searched = false;
    if (!s_searched)
    {
        s_searched = true;
        // Verified in server.dll @ 0x1010dcd0:
        // 53 8B 5C 24 08 56 57 53 8B F9 E8 ?? ?? ?? ?? 8B F0 83 C4 04 85 F6 74 4C 53 8B CF
        static const unsigned char sig[] = {
            0x53, 0x8B, 0x5C, 0x24, 0x08, 0x56, 0x57, 0x53,
            0x8B, 0xF9, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x8B,
            0xF0, 0x83, 0xC4, 0x04, 0x85, 0xF6, 0x74, 0x4C,
            0x53, 0x8B, 0xCF
        };
        static const char mask[] = "xxxxxxxxxxx????xxxxxxxxxxxx";
        s_pfnCreate = (CreateWeaponFn)DM_FindWindowsTextPattern(sig, mask, sizeof(sig));
        if (s_pfnCreate)
            Msg("[ins_dm] Resolved Windows CINSPlayer::CreateWeapon @ %p\n", (void *)s_pfnCreate);
    }
    if (s_pfnCreate)
    {
        CBaseEntity *wpn = s_pfnCreate(pPlayer, weaponId);
        if (wpn)
        {
            if (clips > 0) WeaponGiveClip(wpn, clips);
            if (ammo > 0)  WeaponGiveAmmo(wpn, ammo);
        }
        return wpn;
    }
    // Fallback: secondary subobject at +2644, vtable[0] = AddWeapon(id, clips, ammo)
    void *subObj = (char *)pPlayer + INSDM_WIN_PLAYER_WEAPON_SUBOBJ_OFFSET;
    void **subVt = *(void ***)subObj;
    typedef bool (__thiscall *AddWeaponFn)(void *, int, int, int);
    AddWeaponFn addFn = subVt ? (AddWeaponFn)subVt[0] : NULL;
    if (addFn) addFn(subObj, weaponId, clips, ammo);
    return NULL;
#endif
}

bool DM_PlayerSwitchWeapon(CBaseEntity *pPlayer, CBaseEntity *pWeapon)
{
    if (!pPlayer || !pWeapon) return false;
    void **vt = *(void ***)pPlayer;
    if (!vt) return false;
#ifdef _LINUX
    typedef bool (*SwitchFn)(void *, CBaseEntity *, int);
    SwitchFn fn = (SwitchFn)vt[INSDM_VT_PLAYER_WEAPON_SWITCH];
    return fn ? fn(pPlayer, pWeapon, 0) : false;
#else
    typedef bool (__thiscall *SwitchFn)(void *, CBaseEntity *, int);
    SwitchFn fn = (SwitchFn)vt[INSDM_VT_PLAYER_WEAPON_SWITCH];
    return fn ? fn(pPlayer, pWeapon, 0) : false;
#endif
}

void DM_WeaponPreChamber(CBaseEntity *pWeapon)
{
    if (!pWeapon) return;
    void **vt = *(void ***)pWeapon;
    if (!vt) return;
    // CWeaponINSBase::OnDeployReady() runs CWeaponBallisticBase::Cock() on
    // ballistic weapons (sets m_bChamberedRound=1, m_bHammerDown=0, StripRound)
    // and CWeaponLoadableBase::Load() on RPG-7 (m_bLoaded=1, StripAmmo),
    // while safely no-oping on grenades/melee.
#ifdef _LINUX
    typedef void (*ReadyFn)(void *);
    ReadyFn fn = (ReadyFn)vt[INSDM_VT_WEAPON_ON_DEPLOY_READY];
    if (fn) fn(pWeapon);
#else
    typedef void (__thiscall *ReadyFn)(void *);
    ReadyFn fn = (ReadyFn)vt[INSDM_VT_WEAPON_ON_DEPLOY_READY];
    if (fn) fn(pWeapon);
#endif
}

static void ResolveWeaponTimerOffsetsFromEdict(edict_t *wpnEd)
{
    if (!wpnEd || s_off_Weapon_TimeIdle >= 0) return;
    IServerNetworkable *net = wpnEd->GetNetworkable();
    if (!net) return;
    ServerClass *sc = net->GetServerClass();
    if (!sc || !sc->m_pTable) return;

    s_off_Weapon_TimeIdle = FindPropInSendTable(sc->m_pTable, "m_flTimeWeaponIdle", 0);
    s_off_Weapon_NextPrimaryAttack = FindPropInSendTable(sc->m_pTable, "m_flNextPrimaryAttack", 0);
    s_off_Weapon_NextSecondaryAttack = FindPropInSendTable(sc->m_pTable, "m_flNextSecondaryAttack", 0);
    s_off_Weapon_NextTertiaryAttack = FindPropInSendTable(sc->m_pTable, "m_flNextTertiaryAttack", 0);
    s_off_Weapon_HolsterTime = FindPropInSendTable(sc->m_pTable, "m_flHolsterTime", 0);
}

void DM_FinishWeaponEquipInstant(CBaseEntity *pPlayer, CBaseEntity *pWeapon)
{
    if (!pPlayer || !pWeapon || !g_pGlobals) return;
    float now = g_pGlobals->curtime;

    // 1. Clear CBasePlayer::m_flNextAttack so firing/ADS unlocks immediately
    //    (DefaultDeploy sets m_flNextAttack = curtime + SequenceDuration()).
    int playerIdx = DM_EntIndexOfBaseEntity(pPlayer);
    edict_t *playerEd = (playerIdx > 0 && g_pEngine) ? g_pEngine->PEntityOfEntIndex(playerIdx) : NULL;
    if (s_off_Player_NextAttack < 0 && playerEd)
    {
        IServerNetworkable *net = playerEd->GetNetworkable();
        ServerClass *sc = net ? net->GetServerClass() : NULL;
        if (sc && sc->m_pTable)
            s_off_Player_NextAttack = FindPropInSendTable(sc->m_pTable, "m_flNextAttack", 0);
    }
    if (s_off_Player_NextAttack >= 0)
    {
        *(float *)((char *)pPlayer + s_off_Player_NextAttack) = now;
        if (playerEd) DM_MarkEdictChanged(playerEd);
    }

    // 2. Ensure weapon attack/idle timers are at curtime so WeaponIdle() runs
    //    unconditionally and shooting is unblocked on frame 1.
    int wpnIdx = DM_EntIndexOfBaseEntity(pWeapon);
    edict_t *wpnEd = (wpnIdx > 0 && g_pEngine) ? g_pEngine->PEntityOfEntIndex(wpnIdx) : NULL;
    if (wpnEd)
        ResolveWeaponTimerOffsetsFromEdict(wpnEd);

    bool wpnDirty = false;
    if (s_off_Weapon_HolsterTime >= 0)
    {
        *(float *)((char *)pWeapon + s_off_Weapon_HolsterTime) = 0.0f;
        wpnDirty = true;
    }
    if (s_off_Weapon_NextPrimaryAttack >= 0)
    {
        *(float *)((char *)pWeapon + s_off_Weapon_NextPrimaryAttack) = now;
        wpnDirty = true;
    }
    if (s_off_Weapon_NextSecondaryAttack >= 0)
    {
        *(float *)((char *)pWeapon + s_off_Weapon_NextSecondaryAttack) = now;
        wpnDirty = true;
    }
    if (s_off_Weapon_NextTertiaryAttack >= 0)
    {
        *(float *)((char *)pWeapon + s_off_Weapon_NextTertiaryAttack) = now;
        wpnDirty = true;
    }
    if (s_off_Weapon_TimeIdle >= 0)
    {
        *(float *)((char *)pWeapon + s_off_Weapon_TimeIdle) = now;
        wpnDirty = true;
    }
    if (wpnDirty && wpnEd)
        DM_MarkEdictChanged(wpnEd);

    // 3. Snap weapon & networked CBaseViewModel directly to idle sequence
    //    before the tick snapshot is sent so the client never sees ACT_VM_DRAW.
    void **vt = *(void ***)pWeapon;
    if (!vt) return;
#ifdef _LINUX
    typedef void (*IdleFn)(void *);
    IdleFn idleFn = (IdleFn)vt[INSDM_VT_WEAPON_IDLE];
    if (idleFn) idleFn(pWeapon);
#else
    typedef void (__thiscall *IdleFn)(void *);
    IdleFn idleFn = (IdleFn)vt[INSDM_VT_WEAPON_IDLE];
    if (idleFn) idleFn(pWeapon);
#endif
}

static bool RefillLoadableWeapon(int client, edict_t *wpnEd, CBaseEntity *pWpn,
                                 ServerClass *wpnSc, bool isActive)
{
    if (!wpnEd || !pWpn || !wpnSc || !wpnSc->m_pTable) return false;
    int offLoaded = FindPropInSendTable(wpnSc->m_pTable, "m_bLoaded", 0);
    int offAmmo = FindPropInSendTable(wpnSc->m_pTable, "m_iAmmoCount", 0);
    if (offLoaded < 0 || offAmmo < 0) return false;

    bool loadedBefore = (*(unsigned char *)((char *)pWpn + offLoaded) != 0);
    int reserveBefore = *(int *)((char *)pWpn + offAmmo);
    bool wasReloading = WeaponIsReloading(pWpn);
    int targetReserve = DM_ComputeLoadableRefillReserve(reserveBefore, INSDM_MAX_REFILL_LOADABLE_AMMO);

    bool needsLoad = (!loadedBefore || wasReloading);
    if (needsLoad)
    {
        // CWeaponRPGBase::FinishReload() clears m_bInReload/m_bInEmptyReload,
        // sets m_bLoaded=1, calls StripAmmo(), and updates the "projectile"
        // worldmodel bodygroup. Immediately restore exact target reserve count.
        WeaponFinishReload(pWpn);
        if (targetReserve >= 0)
            WeaponSetAmmo(pWpn, targetReserve);
    }
    else if (targetReserve != reserveBefore && targetReserve >= 0)
    {
        WeaponSetAmmo(pWpn, targetReserve);
    }

    if (isActive && needsLoad && g_pGlobals)
    {
        ResolveWeaponTimerOffsetsFromEdict(wpnEd);
        float now = g_pGlobals->curtime;
        if (wasReloading)
        {
            // Cancel remaining reload lock so the player can fire right away.
            // Leaving m_flTimeWeaponIdle = now (without calling WeaponIdle()
            // out-of-band) lets both server and client prediction trigger
            // WeaponIdle() -> ACT_VM_IDLE in lockstep on the very next tick,
            // restoring the warhead in the tube.
            if (s_off_Weapon_NextPrimaryAttack >= 0)
                *(float *)((char *)pWpn + s_off_Weapon_NextPrimaryAttack) = now;
            if (s_off_Weapon_NextSecondaryAttack >= 0)
                *(float *)((char *)pWpn + s_off_Weapon_NextSecondaryAttack) = now;
            if (s_off_Weapon_NextTertiaryAttack >= 0)
                *(float *)((char *)pWpn + s_off_Weapon_NextTertiaryAttack) = now;
            if (s_off_Weapon_TimeIdle >= 0)
                *(float *)((char *)pWpn + s_off_Weapon_TimeIdle) = now;
        }
        else if (s_off_Weapon_TimeIdle >= 0)
        {
            // SetIdealActivity only pushes m_flTimeWeaponIdle upward, so after
            // rpg7_idle (12.5s) a shot leaves m_flTimeWeaponIdle far in the
            // future and freezes the viewmodel in the empty fire/idle state.
            // Clamp m_flTimeWeaponIdle to max(now, m_flNextPrimaryAttack) so
            // both server and client prediction run WeaponIdle() -> loaded idle
            // as soon as firing recoil ends (or immediately if already done).
            float nextPrimary = (s_off_Weapon_NextPrimaryAttack >= 0)
                ? *(float *)((char *)pWpn + s_off_Weapon_NextPrimaryAttack)
                : now;
            float targetIdle = (nextPrimary > now) ? nextPrimary : now;
            *(float *)((char *)pWpn + s_off_Weapon_TimeIdle) = targetIdle;
        }
    }

    DM_MarkEdictChanged(wpnEd);

    if (insdm_debug.GetBool())
        Msg("[ins_dm] Refill on kill (loadable): client=%d wpnId=%d loaded=%d->1 reserve=%d->%d active=%d wasReload=%d\n",
            client, DM_GetWeaponId(pWpn), loadedBefore ? 1 : 0,
            reserveBefore, targetReserve, isActive ? 1 : 0, wasReloading ? 1 : 0);

    return true;
}

static bool ResolveWeaponFromHandle(unsigned int handle, edict_t **outEd,
                                    CBaseEntity **outEnt, ServerClass **outSc)
{
    if (handle == 0xFFFFFFFFu || !g_pEngine) return false;
    int entIdx = (int)(handle & 0xFFFu);
    if (entIdx <= 0) return false;
    edict_t *ed = g_pEngine->PEntityOfEntIndex(entIdx);
    if (!ed || ed->IsFree()) return false;
    IServerUnknown *unk = ed->GetUnknown();
    CBaseEntity *ent = unk ? unk->GetBaseEntity() : NULL;
    IServerNetworkable *net = ed->GetNetworkable();
    ServerClass *sc = net ? net->GetServerClass() : NULL;
    if (!ent || !sc || !sc->m_pTable) return false;
    *outEd = ed;
    *outEnt = ent;
    *outSc = sc;
    return true;
}

bool DM_RefillActiveWeaponClip(int client, int maxClipFallback, bool isProjectileKill)
{
    edict_t *playerEd = DM_GetPlayerEdict(client);
    CBaseEntity *pPlayer = DM_GetBaseEntity(client);
    if (!playerEd || !pPlayer) return false;

    if (s_off_Player_ActiveWeapon < 0 || s_off_Player_MyWeapons < 0)
    {
        IServerNetworkable *pNet = playerEd->GetNetworkable();
        ServerClass *pSc = pNet ? pNet->GetServerClass() : NULL;
        if (pSc && pSc->m_pTable)
        {
            if (s_off_Player_ActiveWeapon < 0)
                s_off_Player_ActiveWeapon = FindPropInSendTable(pSc->m_pTable, "m_hActiveWeapon", 0);
            if (s_off_Player_MyWeapons < 0)
                s_off_Player_MyWeapons = FindArrayInSendTable(pSc->m_pTable, "m_hMyWeapons", 0, &s_nPlayer_MyWeaponsCount);
        }
    }
    if (s_off_Player_ActiveWeapon < 0)
        return false;

    unsigned int activeHandle = *(unsigned int *)((char *)pPlayer + s_off_Player_ActiveWeapon);
    edict_t *wpnEd = NULL;
    CBaseEntity *pWpn = NULL;
    ServerClass *wpnSc = NULL;
    bool hasActive = ResolveWeaponFromHandle(activeHandle, &wpnEd, &pWpn, &wpnSc);

    // 1. Loadable weapons (CWeaponLoadableBase / RPG-7) when actively held.
    if (hasActive && RefillLoadableWeapon(client, wpnEd, pWpn, wpnSc, true))
        return true;

    // 2. Projectile kill (e.g. RPG-7 rocket) while the player swapped to another
    //    weapon in flight: refill their carried unloaded RPG-7 instead.
    if (isProjectileKill && s_off_Player_MyWeapons >= 0 && s_nPlayer_MyWeaponsCount > 0)
    {
        int slots = s_nPlayer_MyWeaponsCount;
        if (slots > 16) slots = 16;
        for (int s = 0; s < slots; s++)
        {
            unsigned int h = *(unsigned int *)((char *)pPlayer + s_off_Player_MyWeapons + s * (int)sizeof(unsigned int));
            if (h == 0xFFFFFFFFu || h == activeHandle) continue;
            edict_t *cEd = NULL;
            CBaseEntity *cWpn = NULL;
            ServerClass *cSc = NULL;
            if (!ResolveWeaponFromHandle(h, &cEd, &cWpn, &cSc)) continue;
            int offLoaded = FindPropInSendTable(cSc->m_pTable, "m_bLoaded", 0);
            int offAmmo = FindPropInSendTable(cSc->m_pTable, "m_iAmmoCount", 0);
            if (offLoaded >= 0 && offAmmo >= 0 && *(unsigned char *)((char *)cWpn + offLoaded) == 0)
                return RefillLoadableWeapon(client, cEd, cWpn, cSc, false);
        }
    }

    if (!hasActive) return false;

    // 3. Ballistic magazine weapons (CWeaponBallisticBase): resolve SendProps
    //    directly from the active weapon's concrete ServerClass. Non-ballistic
    //    weapons (knife, grenades) lack m_iClip and exit cleanly.
    int offClip = FindPropInSendTable(wpnSc->m_pTable, "m_iClip", 0);
    if (offClip < 0) return false;

    int activeWpnId = DM_GetWeaponId(pWpn);
    int maxClip = DM_ResolveActiveWeaponClipCap(activeWpnId, maxClipFallback);
    if (maxClip <= 0) return false;

    bool dirty = false;
    int *pClip = (int *)((char *)pWpn + offClip);
    int beforeClip = *pClip;
    if (*pClip < maxClip)
    {
        *pClip = maxClip;
        dirty = true;
    }

    // Re-chamber and recock if the kill used the last chambered round
    // (m_iClip==0 && m_bChamberedRound==0), so firing works immediately.
    int offChamber = FindPropInSendTable(wpnSc->m_pTable, "m_bChamberedRound", 0);
    if (offChamber >= 0)
    {
        unsigned char *pChamber = (unsigned char *)pWpn + offChamber;
        if (*pChamber == 0)
        {
            *pChamber = 1;
            dirty = true;
        }
    }
    int offHammer = FindPropInSendTable(wpnSc->m_pTable, "m_bHammerDown", 0);
    if (offHammer >= 0)
    {
        unsigned char *pHammer = (unsigned char *)pWpn + offHammer;
        if (*pHammer != 0)
        {
            *pHammer = 0;
            dirty = true;
        }
    }

    // Grant 1 spare magazine so killstreaks don't run dry, capped below
    // DT_LocalBallisticWeaponData's 15-element "carray" SendProp array limit.
    int spareBefore = WeaponGetAmmoCount(pWpn);
    bool gaveSpare = false;
    if (DM_ShouldGrantSpareClip(spareBefore, INSDM_MAX_REFILL_SPARE_CLIPS))
    {
        WeaponGiveClip(pWpn, 1);
        gaveSpare = true;
        dirty = true;
    }

    if (dirty)
        DM_MarkEdictChanged(wpnEd);

    if (insdm_debug.GetBool())
        Msg("[ins_dm] Refill on kill: client=%d wpnId=%d clip=%d->%d spare=%d%s\n",
            client, activeWpnId, beforeClip, *pClip, spareBefore,
            gaveSpare ? "+1" : " (capped)");

    return true;
}

// ---- Native Source 2006 UserMessage recipient filter & senders -------------
class CDMRecipientFilter : public IRecipientFilter
{
public:
    CDMRecipientFilter() : m_count(0), m_reliable(true) {}
    void AddClient(int client)
    {
        if (m_count < INSDM_MAX_PLAYERS && DM_IsClientInGame(client) && !DM_IsClientBot(client))
            m_clients[m_count++] = client;
    }
    void AddAllHumans()
    {
        if (!g_pGlobals) return;
        for (int i = 1; i <= g_pGlobals->maxClients; i++)
            AddClient(i);
    }
    virtual bool IsReliable() const { return m_reliable; }
    virtual bool IsInitMessage() const { return false; }
    virtual int  GetRecipientCount() const { return m_count; }
    virtual int  GetRecipientIndex(int slot) const
    {
        return (slot >= 0 && slot < m_count) ? m_clients[slot] : -1;
    }
private:
    int  m_clients[INSDM_MAX_PLAYERS];
    int  m_count;
    bool m_reliable;
};

void DM_ResolveUserMessages()
{
    // Exact registration indices verified in both server_i486.so
    // (_Z20RegisterUserMessagesv) and server.dll (sub_101353F0) / client.dll (sub_101580B0).
    s_umSayText      = 0;
    s_umTextMsg      = 1;
    s_umHudMsg       = 3;
    s_umShowMenu     = 4;
    s_umVGUIMenu     = 9;
    s_umHintText     = 15;
    s_umObjOrder     = 25;
    s_umPlayerStatus = 33;
    Msg("[ins_dm] UserMessages ready: SayText=%d TextMsg=%d HudMsg=%d ShowMenu=%d VGUIMenu=%d HintText=%d ObjOrder=%d PlayerStatus=%d\n",
        s_umSayText, s_umTextMsg, s_umHudMsg, s_umShowMenu, s_umVGUIMenu, s_umHintText, s_umObjOrder, s_umPlayerStatus);
}

static void SendTextMsgDest(int clientOrZeroForAll, int dest, const char *msg)
{
    if (!g_pEngine || s_umTextMsg < 0 || !msg || !msg[0]) return;
    CDMRecipientFilter filter;
    if (clientOrZeroForAll > 0) filter.AddClient(clientOrZeroForAll);
    else filter.AddAllHumans();
    if (filter.GetRecipientCount() <= 0) return;

    bf_write *bf = g_pEngine->UserMessageBegin(&filter, s_umTextMsg);
    if (!bf) return;
    bf->WriteByte(dest);
    bf->WriteString(msg);
    bf->WriteString("");
    bf->WriteString("");
    bf->WriteString("");
    bf->WriteString("");
    g_pEngine->MessageEnd();
}

void DM_SendChat(int clientOrZeroForAll, const char *msg)
{
    if (!g_pEngine || !msg || !msg[0]) return;
    if (s_umSayText >= 0)
    {
        CDMRecipientFilter filter;
        if (clientOrZeroForAll > 0) filter.AddClient(clientOrZeroForAll);
        else filter.AddAllHumans();
        if (filter.GetRecipientCount() <= 0) return;

        bf_write *bf = g_pEngine->UserMessageBegin(&filter, s_umSayText);
        if (!bf) return;
        bf->WriteByte(0); // SAYTYPE_SERVER (verified in UTIL_SayText)
        bf->WriteString(msg);
        g_pEngine->MessageEnd();
        return;
    }
    SendTextMsgDest(clientOrZeroForAll, 3, msg); // fallback HUD_PRINTTALK
}

void DM_SendCenterText(int clientOrZeroForAll, const char *msg)
{
    SendTextMsgDest(clientOrZeroForAll, 4, msg); // HUD_PRINTCENTER
}

void DM_SendHintText(int clientOrZeroForAll, const char *msg)
{
    if (!g_pEngine || s_umHintText < 0 || !msg || !msg[0]) return;
    CDMRecipientFilter filter;
    if (clientOrZeroForAll > 0) filter.AddClient(clientOrZeroForAll);
    else filter.AddAllHumans();
    if (filter.GetRecipientCount() <= 0) return;

    bf_write *bf = g_pEngine->UserMessageBegin(&filter, s_umHintText);
    if (!bf) return;
    bf->WriteByte(-1);
    bf->WriteString(msg);
    g_pEngine->MessageEnd();
}

void DM_SendHudMsg(int clientOrZeroForAll, int channel,
                   float x, float y,
                   int r, int g, int b, int a,
                   float fadeIn, float fadeOut, float holdTime,
                   const char *msg)
{
    if (!g_pEngine || s_umHudMsg < 0 || !msg || !msg[0]) return;
    CDMRecipientFilter filter;
    if (clientOrZeroForAll > 0) filter.AddClient(clientOrZeroForAll);
    else filter.AddAllHumans();
    if (filter.GetRecipientCount() <= 0) return;

    bf_write *bf = g_pEngine->UserMessageBegin(&filter, s_umHudMsg);
    if (!bf) return;
    bf->WriteByte(channel & 0xFF);
    bf->WriteFloat(x);
    bf->WriteFloat(y);
    bf->WriteByte(r & 0xFF);
    bf->WriteByte(g & 0xFF);
    bf->WriteByte(b & 0xFF);
    bf->WriteByte(a & 0xFF);
    bf->WriteByte(255); // r2
    bf->WriteByte(255); // g2
    bf->WriteByte(255); // b2
    bf->WriteByte(a & 0xFF);
    bf->WriteByte(0);   // effect = 0 (fade)
    bf->WriteFloat(fadeIn);
    bf->WriteFloat(fadeOut);
    bf->WriteFloat(holdTime);
    bf->WriteFloat(0.0f); // fxTime
    bf->WriteString(msg);
    g_pEngine->MessageEnd();
}

void DM_SendShowMenu(int client, int validSlotsMask, int displayTimeSec, bool needMore, const char *text)
{
    if (!g_pEngine || s_umShowMenu < 0 || client <= 0 || !text) return;
    CDMRecipientFilter filter;
    filter.AddClient(client);
    if (filter.GetRecipientCount() <= 0) return;

    bf_write *bf = g_pEngine->UserMessageBegin(&filter, s_umShowMenu);
    if (!bf) return;
    bf->WriteShort(validSlotsMask);
    bf->WriteChar(displayTimeSec);
    bf->WriteByte(needMore ? 1 : 0);
    bf->WriteString(text);
    g_pEngine->MessageEnd();
}

void DM_SendVGUIMenu(int client, const char *panelName, bool show)
{
    if (!g_pEngine || s_umVGUIMenu < 0 || client <= 0 || !panelName || !panelName[0]) return;
    CDMRecipientFilter filter;
    filter.AddClient(client);
    if (filter.GetRecipientCount() <= 0) return;

    bf_write *bf = g_pEngine->UserMessageBegin(&filter, s_umVGUIMenu);
    if (!bf) return;
    bf->WriteString(panelName);
    bf->WriteByte(show ? 1 : 0);
    bf->WriteByte(0);
    g_pEngine->MessageEnd();
}

void DM_SendClearObjOrder(int clientOrZeroForAll)
{
    if (!g_pEngine || s_umObjOrder < 0) return;
    CDMRecipientFilter filter;
    if (clientOrZeroForAll > 0) filter.AddClient(clientOrZeroForAll);
    else filter.AddAllHumans();
    if (filter.GetRecipientCount() <= 0) return;

    bf_write *bf = g_pEngine->UserMessageBegin(&filter, s_umObjOrder);
    if (!bf) return;
    bf->WriteByte(0xFF); // -1 = no objective order (clears "Attack Objective X" in CHUDHeader)
    g_pEngine->MessageEnd();
}

void DM_SendClearPlayerStatus(int clientOrZeroForAll)
{
    if (!g_pEngine || s_umPlayerStatus < 0) return;
    CDMRecipientFilter filter;
    if (clientOrZeroForAll > 0) filter.AddClient(clientOrZeroForAll);
    else filter.AddAllHumans();
    if (filter.GetRecipientCount() <= 0) return;

    bf_write *bf = g_pEngine->UserMessageBegin(&filter, s_umPlayerStatus);
    if (!bf) return;
    bf->WriteByte(0);
    bf->WriteByte(0);
    g_pEngine->MessageEnd();
}

// ---- Saved ConVar management -----------------------------------------------
struct SavedConVar
{
    char name[64];
    int  origInt;
    bool active;
};

static SavedConVar s_savedConVars[16];
static int         s_savedConVarCount = 0;

int DM_GetConVarInt(const char *name, int defaultVal)
{
    if (!g_pCVar || !name || !name[0]) return defaultVal;
    ConVar *cv = g_pCVar->FindVar(name);
    return cv ? cv->GetInt() : defaultVal;
}

void DM_SetSavedConVarInt(const char *name, int value)
{
    if (!g_pCVar || !name || !name[0]) return;
    ConVar *cv = g_pCVar->FindVar(name);
    if (!cv) return;

    int idx = -1;
    for (int i = 0; i < s_savedConVarCount; i++)
    {
        if (strcmp(s_savedConVars[i].name, name) == 0)
        {
            idx = i;
            break;
        }
    }
    if (idx < 0 && s_savedConVarCount < 16)
    {
        idx = s_savedConVarCount++;
        strncpy(s_savedConVars[idx].name, name, sizeof(s_savedConVars[idx].name) - 1);
        s_savedConVars[idx].name[sizeof(s_savedConVars[idx].name) - 1] = 0;
        s_savedConVars[idx].origInt = cv->GetInt();
        s_savedConVars[idx].active = true;
    }
    if (cv->GetInt() != value)
        cv->SetValue(value);
}

void DM_RestoreAllSavedConVars()
{
    if (!g_pCVar) return;
    for (int i = 0; i < s_savedConVarCount; i++)
    {
        if (!s_savedConVars[i].active) continue;
        ConVar *cv = g_pCVar->FindVar(s_savedConVars[i].name);
        if (cv) cv->SetValue(s_savedConVars[i].origInt);
        s_savedConVars[i].active = false;
    }
    s_savedConVarCount = 0;
}

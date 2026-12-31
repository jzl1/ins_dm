// ============================================================================
// test_dm_logic.cpp - Native unit tests for ins_dm spawn parsing/scoring,
//                     weapon catalog, and TDM/FFA match state logic.
// ============================================================================
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define TESTING_NATIVE 1
#include "dm_offsets.h"
#include "dm_spawns.h"
#include "dm_loadout.h"
#include "dm_match.h"
#include "dm_hooks.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (cond) { g_pass++; } \
    else { g_fail++; printf("FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); } \
} while (0)

static void TestConfigSpawns()
{
    const char *cfg =
        "# comment\n"
        "// another comment\n"
        "spawn 100.5 -200.0 64.0 90.0\n"
        "spawn 300 400 72\n"
        "500 600 80 180\n";
    DMSpawnPoint pts[16];
    int n = DM_ParseConfigSpawnsFromText(cfg, pts, 16);
    CHECK(n == 3, "parsed 3 custom config spawns");
    CHECK(fabs(pts[0].x - 100.5f) < 0.01f && pts[0].hasYaw && fabs(pts[0].yaw - 90.0f) < 0.01f, "spawn 0 coords+yaw");
    CHECK(fabs(pts[1].z - 72.0f) < 0.01f && !pts[1].hasYaw, "spawn 1 no-yaw flag");
    CHECK(pts[2].source == DMSPAWN_CONFIG && fabs(pts[2].yaw - 180.0f) < 0.01f, "spawn 2 raw format");
}

struct NavBufBuilder
{
    unsigned char data[2048];
    size_t len;

    NavBufBuilder() : len(0) {}
    void Put(const void *src, size_t n) { memcpy(data + len, src, n); len += n; }
    void U32(unsigned int v)   { Put(&v, 4); }
    void U16(unsigned short v) { Put(&v, 2); }
    void U8(unsigned char v)   { Put(&v, 1); }
    void F32(float v)          { Put(&v, 4); }

    void AddV9Area(unsigned int id, unsigned short attr,
                   float loX, float loY, float loZ,
                   float hiX, float hiY, float hiZ)
    {
        U32(id);
        U16(attr);
        F32(loX); F32(loY); F32(loZ);
        F32(hiX); F32(hiY); F32(hiZ);
        F32(loZ); F32(hiZ); // neZ, swZ
        for (int d = 0; d < 4; d++) U32(0); // 4-dir connections
        U8(0);  // hiding spots
        U8(0);  // approach areas
        U32(0); // encounter paths
        U16(0); // place index (v5+)
        U32(0); U32(0); // ladders up/down (v7+)
        F32(0.0f); F32(0.0f); // earliest occupy times (v8+)
    }
};

static void TestSyntheticNavParsing()
{
    NavBufBuilder nb;
    nb.U32(0xFEEDFACEu); // magic
    nb.U32(9u);          // version 9
    nb.U32(12345u);      // bsp size
    nb.U16(0u);          // place count
    nb.U32(5u);          // area count

    // 1. Valid open area -> accepted at (50, 50, 12)
    nb.AddV9Area(1, 0x00, 0.0f, 0.0f, 0.0f, 100.0f, 100.0f, 0.0f);
    // 2. Crouch-only area -> filtered out
    nb.AddV9Area(2, 0x01, 300.0f, 0.0f, 0.0f, 400.0f, 100.0f, 0.0f);
    // 3. Too-small area (20x20 < 48) -> filtered out
    nb.AddV9Area(3, 0x00, 600.0f, 0.0f, 0.0f, 620.0f, 20.0f, 0.0f);
    // 4. Valid area too close to area 1 (center 110,50 -> dist 60 < 160) -> deduplicated
    nb.AddV9Area(4, 0x00, 60.0f, 0.0f, 0.0f, 160.0f, 100.0f, 0.0f);
    // 5. Distant valid area -> accepted at (450, 450, 22)
    nb.AddV9Area(5, 0x00, 400.0f, 400.0f, 10.0f, 500.0f, 500.0f, 10.0f);

    DMSpawnPoint pts[16];
    int n = DM_ParseNavSpawnsFromBuffer(nb.data, nb.len, pts, 16, 160.0f);
    CHECK(n == 2, "synthetic v9 .nav yields 2 filtered & spaced spawns");
    CHECK(n >= 1 && fabs(pts[0].x - 50.0f) < 0.01f && fabs(pts[0].y - 50.0f) < 0.01f && fabs(pts[0].z - 12.0f) < 0.01f,
          "synthetic spawn 0 center + 12u lift");
    CHECK(n >= 2 && fabs(pts[1].x - 450.0f) < 0.01f && fabs(pts[1].y - 450.0f) < 0.01f && fabs(pts[1].z - 22.0f) < 0.01f,
          "synthetic spawn 1 center + 12u lift");
    CHECK(n >= 1 && pts[0].source == DMSPAWN_NAV, "synthetic nav spawn source tag");
}

static void TestRealNavParsing()
{
    const char *paths[] = {
        "F:/claude/navmesh/ins_baghdad.nav",
        "F:/claude/navmesh/ins_sinjar.nav",
        "F:/claude/navmesh/ins_haditha.nav"
    };
    int tested = 0;
    for (int i = 0; i < 3; i++)
    {
        FILE *fp = fopen(paths[i], "rb");
        if (!fp) continue;
        fseek(fp, 0, SEEK_END);
        long sz = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        unsigned char *buf = (unsigned char *)malloc((size_t)sz);
        size_t got = fread(buf, 1, (size_t)sz, fp);
        fclose(fp);

        DMSpawnPoint pts[INSDM_MAX_SPAWNS];
        int n = DM_ParseNavSpawnsFromBuffer(buf, got, pts, INSDM_MAX_SPAWNS, 160.0f);
        free(buf);
        printf("  [nav] %s -> %d spawns\n", paths[i], n);
        CHECK(n >= 30, "real .nav yields >= 30 spaced spawns");
        CHECK(pts[0].source == DMSPAWN_NAV, "nav spawn source tag");
        tested++;
    }
    if (tested == 0)
        printf("  [nav] local navmesh fixtures not present; skipping real .nav check\n");
}

static void TestSpawnScoring()
{
    DMSpawnPoint safeIdeal = { 950.0f, 0.0f, 0.0f, 0.0f, false, DMSPAWN_NAV, -999.0f };
    DMSpawnPoint exposed   = { 950.0f, 0.0f, 0.0f, 0.0f, false, DMSPAWN_NAV, -999.0f };
    DMSpawnPoint tooClose  = { 150.0f, 0.0f, 0.0f, 0.0f, false, DMSPAWN_NAV, -999.0f };
    DMSpawnPoint recent    = { 950.0f, 0.0f, 0.0f, 0.0f, false, DMSPAWN_NAV, 99.5f };

    DMEnemySample eNoLos  = { 0.0f, 0.0f, 0.0f, false };
    DMEnemySample eHasLos = { 0.0f, 0.0f, 0.0f, true };

    float sSafe    = DM_ScoreSpawnPoint(safeIdeal, &eNoLos,  1, 100.0f, 400.0f, 950.0f);
    float sExposed = DM_ScoreSpawnPoint(exposed,   &eHasLos, 1, 100.0f, 400.0f, 950.0f);
    float sClose   = DM_ScoreSpawnPoint(tooClose,  &eNoLos,  1, 100.0f, 400.0f, 950.0f);
    float sRecent  = DM_ScoreSpawnPoint(recent,    &eNoLos,  1, 100.0f, 400.0f, 950.0f);

    CHECK(sSafe > sExposed + 10000.0f, "hidden spawn strongly beats LOS-exposed spawn");
    CHECK(sSafe > sClose + 3000.0f,    "ideal-dist spawn strongly beats too-close spawn");
    CHECK(sSafe > sRecent + 1000.0f,   "fresh spawn beats recently used spawn");
}

static void TestWeaponCatalog()
{
    const DMWeaponDef *ak = DM_FindWeaponByName("weapon_ak47");
    CHECK(ak && ak->id == 14 && ak->clipSize == 30, "weapon_ak47 lookup");
    const DMWeaponDef *m4 = DM_FindWeaponByName("M4");
    CHECK(m4 && m4->id == 4 && m4->slot == DMWPN_PRIMARY, "case-insensitive m4 lookup");
    const DMWeaponDef *pistol = DM_FindWeaponByName("1911");
    CHECK(pistol && pistol->id == 7 && pistol->slot == DMWPN_SECONDARY, "1911 sidearm lookup");

    const DMWeaponDef *listNoExp[32];
    const DMWeaponDef *listWithExp[32];
    int nNoExp = DM_CollectAllowedWeapons(DMWPN_PRIMARY, false, listNoExp, 32);
    int nWithExp = DM_CollectAllowedWeapons(DMWPN_PRIMARY, true, listWithExp, 32);
    CHECK(nNoExp == 14, "14 non-explosive primaries");
    CHECK(nWithExp == 16, "16 primaries when explosives enabled (m16m203 + rpg7)");

    // Weighted bot loadout picker: verify explosives excluded when disabled,
    // rifles dominate distribution, and snipers/shotguns/LMGs still appear.
    int rifleCount = 0, heavyOrSpecCount = 0, expCount = 0;
    for (unsigned int r = 0; r < 1000; r++)
    {
        const DMWeaponDef *w = DM_PickWeightedWeapon(DMWPN_PRIMARY, false, r * 37u + 11u);
        CHECK(w != NULL && !w->isExplosive, "weighted pick never returns explosive when disabled");
        if (w)
        {
            if (w->id == 4 || w->id == 5 || w->id == 2 || w->id == 14 || w->id == 24
                || w->id == 18 || w->id == 8 || w->id == 19)
                rifleCount++;
            else
                heavyOrSpecCount++;
        }
        const DMWeaponDef *wExp = DM_PickWeightedWeapon(DMWPN_PRIMARY, true, r * 29u + 3u);
        if (wExp && wExp->isExplosive)
            expCount++;
    }
    CHECK(rifleCount > heavyOrSpecCount * 2, "weighted distribution favors rifles/carbines over specialists");
    CHECK(heavyOrSpecCount > 100, "specialists (LMGs/snipers/shotguns) still appear regularly");
    CHECK(expCount > 0, "explosive primaries appear when allowExplosives=true");

    const DMWeaponDef *sec = DM_PickWeightedWeapon(DMWPN_SECONDARY, false, 42u);
    CHECK(sec && sec->slot == DMWPN_SECONDARY, "weighted secondary pick returns valid pistol");
}

static void TestTDMAndFFAMatchLogic()
{
    // TDM: Team 1 vs Team 2
    DMMatchState tdm;
    DM_MatchStateInit(tdm, DM_MODE_TDM, 10.0f, 0.0f);
    CHECK(tdm.phase == DM_PHASE_LIVE, "TDM immediate live start when warmup=0");
    DM_MatchStateRecordKill(tdm, 1, 2, INS_TEAM_ONE, INS_TEAM_TWO);
    DM_MatchStateRecordKill(tdm, 1, 3, INS_TEAM_ONE, INS_TEAM_TWO);
    CHECK(tdm.teamScore[INS_TEAM_ONE] == 2 && tdm.kills[1] == 2 && tdm.deaths[2] == 1, "TDM kill scoring");
    // Friendly fire TK deducts team score
    DM_MatchStateRecordKill(tdm, 1, 4, INS_TEAM_ONE, INS_TEAM_ONE);
    CHECK(tdm.teamScore[INS_TEAM_ONE] == 1, "TDM TK deducts team score");
    // Hit limit 2
    DM_MatchStateRecordKill(tdm, 1, 2, INS_TEAM_ONE, INS_TEAM_TWO);
    int win = DM_MatchStateEvaluateWin(tdm, 16, 2, 30, 20.0f, 900.0f);
    CHECK(win == 1 && tdm.phase == DM_PHASE_ENDED && tdm.winnerId == INS_TEAM_ONE, "TDM Team 1 wins at scorelimit");

    // FFA: same-team kills count as valid kills!
    DMMatchState ffa;
    DM_MatchStateInit(ffa, DM_MODE_FFA, 50.0f, 0.0f);
    DM_MatchStateRecordKill(ffa, 2, 3, INS_TEAM_ONE, INS_TEAM_ONE); // same underlying team!
    DM_MatchStateRecordKill(ffa, 2, 4, INS_TEAM_ONE, INS_TEAM_TWO);
    DM_MatchStateRecordKill(ffa, 3, 2, INS_TEAM_ONE, INS_TEAM_ONE);
    DM_MatchStateRecordKill(ffa, 3, 4, INS_TEAM_ONE, INS_TEAM_TWO);
    // Suicide does not increment kills
    DM_MatchStateRecordKill(ffa, 3, 3, INS_TEAM_ONE, INS_TEAM_ONE);
    CHECK(ffa.kills[2] == 2 && ffa.deaths[2] == 1, "FFA player 2 stats");
    CHECK(ffa.kills[3] == 2 && ffa.deaths[3] == 2, "FFA player 3 stats (suicide ignored for kills)");

    // Top players tie-break: player 2 (2K/1D) beats player 3 (2K/2D)
    DMScoreEntry top[3];
    int nTop = DM_MatchStateGetTopPlayers(ffa, 16, NULL, top, 3);
    CHECK(nTop == 3 && top[0].client == 2 && top[1].client == 3, "FFA top-3 sorts kills desc, deaths asc");

    // Timelimit win picks player 2 on tie-breaker
    int twin = DM_MatchStateEvaluateWin(ffa, 16, 75, 10, 960.0f, 900.0f);
    CHECK(twin == 2 && ffa.winnerId == 2, "FFA timelimit tie-breaker picks fewer deaths");

    // Map change curtime reset rebasing (previous map curtime=908s -> new map curtime=0.5s)
    DMMatchState rebased;
    DM_MatchStateInit(rebased, DM_MODE_FFA, 908.0f, 0.0f);
    DM_MatchStateRebaseClock(rebased, 0.5f);
    CHECK(rebased.phase == DM_PHASE_LIVE && rebased.matchStartTime == 0.5f && rebased.phaseStartTime == 0.5f,
          "Live match clock rebases cleanly after curtime reset");
    CHECK(DM_MatchStateEvaluateWin(rebased, 16, 75, 30, 899.0f, 900.0f) == 0,
          "Rebased live match does not end before timelimit");
    CHECK(DM_MatchStateEvaluateWin(rebased, 16, 75, 30, 900.5f, 900.0f) == 2,
          "Rebased live match ends accurately at timelimit");

    DMMatchState warmupRebased;
    DM_MatchStateInit(warmupRebased, DM_MODE_TDM, 908.0f, 15.0f);
    DM_MatchStateRebaseClock(warmupRebased, 0.5f);
    CHECK(warmupRebased.phase == DM_PHASE_WARMUP && warmupRebased.phaseStartTime == 0.5f && warmupRebased.matchStartTime == 0.0f,
          "Warmup clock rebases phaseStartTime without setting matchStartTime");
}

static void TestMapBarrierActions()
{
    // Global barriers on any map
    CHECK(strcmp(DM_GetMapBarrierAction("ins_hillah", "ins_spawnprotection", ""), "Kill") == 0,
          "global ins_spawnprotection -> Kill");
    CHECK(strcmp(DM_GetMapBarrierAction("ins_karam", "ins_minefield", ""), "Kill") == 0,
          "global ins_minefield -> Kill");

    // ins_karkar progression + profile blockades
    CHECK(strcmp(DM_GetMapBarrierAction("ins_karkar", "func_door", "capdoor"), "KillHierarchy") == 0,
          "karkar capdoor -> KillHierarchy");
    CHECK(strcmp(DM_GetMapBarrierAction("ins_karkar", "func_wall_toggle", "tunnelclosedstrike1"), "Kill") == 0,
          "karkar tunnelclosedstrike1 -> Kill");
    CHECK(strcmp(DM_GetMapBarrierAction("ins_karkar", "prop_dynamic", "tunnel2blockadeprop"), "Kill") == 0,
          "karkar tunnel2blockadeprop -> Kill");
    // Cross-map safety: karkar's normal door6 must NOT be touched!
    CHECK(DM_GetMapBarrierAction("ins_karkar", "func_door_rotating", "door6") == NULL,
          "karkar normal door6 untouched");

    // ins_baghdad progression doors
    CHECK(strcmp(DM_GetMapBarrierAction("ins_baghdad", "func_door", "spawnunlock"), "KillHierarchy") == 0,
          "baghdad spawnunlock -> KillHierarchy");
    CHECK(strcmp(DM_GetMapBarrierAction("ins_baghdad", "func_door", "spawnunlock2"), "KillHierarchy") == 0,
          "baghdad spawnunlock2 -> KillHierarchy");

    // ins_karam progression barriers, raised bridge, and 4 team-locked doors
    CHECK(strcmp(DM_GetMapBarrierAction("ins_karam", "func_door", "rocksdoor"), "KillHierarchy") == 0,
          "karam rocksdoor -> KillHierarchy");
    CHECK(strcmp(DM_GetMapBarrierAction("ins_karam", "func_wall_toggle", "fencetoggle"), "Kill") == 0,
          "karam fencetoggle -> Kill");
    CHECK(strcmp(DM_GetMapBarrierAction("ins_karam", "func_door", "spawnbridge"), "Close") == 0,
          "karam spawnbridge -> Close (raise bridge)");
    CHECK(strcmp(DM_GetMapBarrierAction("ins_karam", "ins_trigger", ""), "Kill") == 0,
          "karam ins_trigger -> Kill");
    CHECK(strcmp(DM_GetMapBarrierAction("ins_karam", "func_door_rotating", "v2d1"), "KillHierarchy") == 0,
          "karam v2d1 -> KillHierarchy");
    CHECK(strcmp(DM_GetMapBarrierAction("ins_karam", "func_door_rotating", "door6"), "KillHierarchy") == 0,
          "karam door6 -> KillHierarchy");
    CHECK(strcmp(DM_GetMapBarrierAction("ins_karam", "func_door_rotating", "d1v2"), "KillHierarchy") == 0,
          "karam d1v2 -> KillHierarchy");
    CHECK(strcmp(DM_GetMapBarrierAction("ins_karam", "func_door_rotating", "door16"), "KillHierarchy") == 0,
          "karam door16 -> KillHierarchy");
    CHECK(DM_GetMapBarrierAction("ins_karam", "func_door_rotating", "door1") == NULL,
          "karam normal door1 untouched");

    // Edge cases: NULL/empty inputs, case-insensitivity, cross-map isolation
    CHECK(DM_GetMapBarrierAction(NULL, NULL, NULL) == NULL, "all-NULL inputs return NULL");
    CHECK(DM_GetMapBarrierAction("ins_karkar", "", "capdoor") == NULL, "empty classname returns NULL");
    CHECK(DM_GetMapBarrierAction(NULL, "ins_spawnprotection", NULL) != NULL &&
          strcmp(DM_GetMapBarrierAction(NULL, "ins_spawnprotection", NULL), "Kill") == 0,
          "global barrier works even with NULL mapName/targetname");
    CHECK(DM_GetMapBarrierAction("", "func_door", "capdoor") == NULL, "empty mapName does not match map-specific barrier");
    CHECK(DM_GetMapBarrierAction("ins_karkar", "func_door", NULL) == NULL, "NULL targetname does not crash or match capdoor");
    CHECK(strcmp(DM_GetMapBarrierAction("INS_KARKAR", "func_door", "CapDoor"), "KillHierarchy") == 0,
          "case-insensitive mapName and targetname match");
    CHECK(strcmp(DM_GetMapBarrierAction("INS_KARAM", "func_door", "SpawnBridge"), "Close") == 0,
          "case-insensitive ins_karam SpawnBridge match");
    CHECK(DM_GetMapBarrierAction("ins_baghdad", "func_door", "capdoor") == NULL,
          "cross-map isolation: capdoor ignored on ins_baghdad");
    CHECK(DM_GetMapBarrierAction("ins_karkar", "ins_trigger", "") == NULL,
          "cross-map isolation: ins_trigger ignored on ins_karkar");
}

static void TestSpawnProtectionVisualLogic()
{
    CHECK(DM_ClampSpawnProtectionAlpha(-50) == 0, "negative spawn_protection_alpha clamps to 0");
    CHECK(DM_ClampSpawnProtectionAlpha(0) == 0, "spawn_protection_alpha 0 stays 0");
    CHECK(DM_ClampSpawnProtectionAlpha(128) == 128, "spawn_protection_alpha 128 stays 128");
    CHECK(DM_ClampSpawnProtectionAlpha(255) == 255, "spawn_protection_alpha 255 stays 255");
    CHECK(DM_ClampSpawnProtectionAlpha(999) == 255, "spawn_protection_alpha > 255 clamps to 255");

    CHECK(!DM_ShouldApplySpawnProtectionVisual(0.0f, 128), "zero duration disables visual");
    CHECK(!DM_ShouldApplySpawnProtectionVisual(-1.0f, 128), "negative duration disables visual");
    CHECK(!DM_ShouldApplySpawnProtectionVisual(1.5f, 255), "alpha 255 disables visual");
    CHECK(!DM_ShouldApplySpawnProtectionVisual(1.5f, 300), "alpha > 255 disables visual");
    CHECK(DM_ShouldApplySpawnProtectionVisual(1.5f, 128), "positive duration + alpha 128 enables visual");
    CHECK(DM_ShouldApplySpawnProtectionVisual(1.5f, 0), "positive duration + alpha 0 enables visual");
}

static void TestReinforcementTimerSuppression()
{
    CHECK(!DM_ShouldClearReinforcementTimer(0.0f, 100.0f, 0.0f),
          "already-zero reinforcement timer needs no write");
    CHECK(DM_ShouldClearReinforcementTimer(95.0f, 100.0f, 0.0f),
          "active stock wave timer is cleared when no fallback is armed");
    CHECK(!DM_ShouldClearReinforcementTimer(-9899.0f, 100.0f, 100.25f),
          "fallback wave timer is preserved during grace window");
    CHECK(DM_ShouldClearReinforcementTimer(-9899.0f, 100.30f, 100.25f),
          "fallback wave timer is cleared once grace window expires");
}

static void TestCommanderPromoSuppression()
{
    unsigned int handle = INSDM_INVALID_EHANDLE_INDEX;
    unsigned char pending = 0;
    float timer = 30.0f;

    CHECK(!DM_ApplyCommanderPromoSuppression(true, NULL, &pending, &timer),
          "null handle pointer returns false");
    CHECK(!DM_ApplyCommanderPromoSuppression(true, &handle, NULL, &timer),
          "null pending pointer returns false");
    CHECK(!DM_ApplyCommanderPromoSuppression(true, &handle, &pending, NULL),
          "null timer pointer returns false");

    CHECK(DM_ApplyCommanderPromoSuppression(true, &handle, &pending, &timer),
          "enabling suppression from default squad state modifies fields");
    CHECK(handle == INSDM_INVALID_EHANDLE_INDEX && pending == 1 && timer == 0.0f,
          "suppressed squad holds invalid handle, pending=1, timer=0");

    CHECK(!DM_ApplyCommanderPromoSuppression(true, &handle, &pending, &timer),
          "re-applying suppression on already-suppressed squad is a no-op");

    // Simulate a live promotion already in flight when DM turns on
    handle = 0x00010002u;
    pending = 1;
    timer = 5.0f;
    CHECK(DM_ApplyCommanderPromoSuppression(true, &handle, &pending, &timer),
          "enabling suppression clears an in-flight pending commander handle");
    CHECK(handle == INSDM_INVALID_EHANDLE_INDEX && pending == 1 && timer == 0.0f,
          "in-flight promotion replaced with sentinel state");

    // Restore when DM switches off
    timer = 12.0f;
    CHECK(DM_ApplyCommanderPromoSuppression(false, &handle, &pending, &timer),
          "disabling suppression restores sentinel state back to stock");
    CHECK(handle == INSDM_INVALID_EHANDLE_INDEX && pending == 0 && timer == 0.0f,
          "restored squad has pending=0 and timer=0");

    CHECK(!DM_ApplyCommanderPromoSuppression(false, &handle, &pending, &timer),
          "disabling suppression when already restored is a no-op");

    // Genuine stock promotion in progress must not be clobbered by suppress=false
    handle = 0x00020003u;
    pending = 1;
    timer = 0.0f;
    CHECK(!DM_ApplyCommanderPromoSuppression(false, &handle, &pending, &timer),
          "disabling suppression leaves genuine stock promotion untouched");
    CHECK(handle == 0x00020003u && pending == 1,
          "stock promotion handle and flag preserved");
}

static void TestRefillOnKillLogic()
{
    CHECK(DM_ResolveActiveWeaponClipCap(14, 200) == 30, "AK-47 uses its own 30-round cap");
    CHECK(DM_ResolveActiveWeaponClipCap(18, 30) == 20, "FN FAL uses its own 20-round cap");
    CHECK(DM_ResolveActiveWeaponClipCap(9, 30) == 200, "M249 uses its own 200-round cap");
    CHECK(DM_ResolveActiveWeaponClipCap(6, 200) == 15, "M9 sidearm uses 15-round cap, not primary fallback");
    CHECK(DM_ResolveActiveWeaponClipCap(7, 30) == 7, "M1911 sidearm uses 7-round cap");
    CHECK(DM_ResolveActiveWeaponClipCap(17, 30) == 10, "Makarov sidearm uses 10-round cap");
    CHECK(DM_ResolveActiveWeaponClipCap(10, 30) == 7, "M1014 shotgun uses 7-shell cap");
    CHECK(DM_ResolveActiveWeaponClipCap(20, 30) == 6, "TOZ shotgun uses 6-shell cap");
    CHECK(DM_ResolveActiveWeaponClipCap(0, 30) == 0, "M67 frag grenade skipped");
    CHECK(DM_ResolveActiveWeaponClipCap(13, 30) == 0, "RGD-5 frag grenade skipped");
    CHECK(DM_ResolveActiveWeaponClipCap(1, 30) == 0, "M18 smoke grenade skipped");
    CHECK(DM_ResolveActiveWeaponClipCap(16, 30) == 0, "RPG-7 launcher skipped");
    CHECK(DM_ResolveActiveWeaponClipCap(999, 25) == 25, "unknown weapon ID falls back to provided cap");
    CHECK(DM_ResolveActiveWeaponClipCap(-1, 0) == 0, "unknown weapon ID with zero fallback returns 0");

    CHECK(DM_ShouldGrantSpareClip(0, INSDM_MAX_REFILL_SPARE_CLIPS), "0 spare clips grants +1");
    CHECK(DM_ShouldGrantSpareClip(5, INSDM_MAX_REFILL_SPARE_CLIPS), "5 spare clips grants +1");
    CHECK(DM_ShouldGrantSpareClip(11, INSDM_MAX_REFILL_SPARE_CLIPS), "11 spare clips grants +1 up to 12");
    CHECK(!DM_ShouldGrantSpareClip(12, INSDM_MAX_REFILL_SPARE_CLIPS), "12 spare clips hits cap");
    CHECK(!DM_ShouldGrantSpareClip(15, INSDM_MAX_REFILL_SPARE_CLIPS), "15 spare clips never overflows carray");
    CHECK(!DM_ShouldGrantSpareClip(-1, INSDM_MAX_REFILL_SPARE_CLIPS), "negative/error count does not grant");

    // Loadable launcher (RPG-7) reserve ammo refill (3-bit signed m_iAmmoCount cap = 3)
    CHECK(DM_ComputeLoadableRefillReserve(0, INSDM_MAX_REFILL_LOADABLE_AMMO) == 1, "RPG 0 reserve grants +1 -> 1");
    CHECK(DM_ComputeLoadableRefillReserve(1, INSDM_MAX_REFILL_LOADABLE_AMMO) == 2, "RPG 1 reserve grants +1 -> 2");
    CHECK(DM_ComputeLoadableRefillReserve(2, INSDM_MAX_REFILL_LOADABLE_AMMO) == 3, "RPG 2 reserve grants +1 -> 3");
    CHECK(DM_ComputeLoadableRefillReserve(3, INSDM_MAX_REFILL_LOADABLE_AMMO) == 3, "RPG 3 reserve stays capped at 3 (3-bit signed limit)");
    CHECK(DM_ComputeLoadableRefillReserve(4, INSDM_MAX_REFILL_LOADABLE_AMMO) == 4, "RPG above-cap reserve is not incremented");
    CHECK(DM_ComputeLoadableRefillReserve(-1, INSDM_MAX_REFILL_LOADABLE_AMMO) == -1, "RPG negative/error reserve untouched");
}

static void TestTeamMenuSkipAndAutoSlotLogic()
{
    // Role ID picker always returns a valid encoded (squad in 0..1, slot in 0..7)
    for (unsigned int r = 0; r < 64; r++)
    {
        int enc = DM_PickRandomRoleId(r);
        int squad = (enc & 3) - 1;
        int slot = ((enc >> 2) & 0xF) - 1;
        CHECK(squad >= 0 && squad <= 1 && slot >= 0 && slot <= 7,
              "DM_PickRandomRoleId yields valid SquadData_t encoding");
    }

    // Auto-slot team arg mapping (0 = Team 1, 1 = Team 2; never 2 = AutoAssign)
    CHECK(DM_AutoSlotTeamArg(0, 0) == 0, "equal counts pick Team 1 (arg 0)");
    CHECK(DM_AutoSlotTeamArg(2, 5) == 0, "smaller Team 1 picks Team 1 (arg 0)");
    CHECK(DM_AutoSlotTeamArg(5, 2) == 1, "smaller Team 2 picks Team 2 (arg 1)");

    // Feature off or DM mode off -> passthrough
    DMTeamMenuDecision d = DM_DecideTeamMenuAction(DM_MODE_OFF, true, -1, INS_TEAM_UNASSIGNED, false, 0, 0, false, 0);
    CHECK(d.action == DMTEAM_PASSTHROUGH, "DM_MODE_OFF passes pteamsetup through");
    d = DM_DecideTeamMenuAction(DM_MODE_TDM, false, -1, INS_TEAM_UNASSIGNED, false, 0, 0, false, 0);
    CHECK(d.action == DMTEAM_PASSTHROUGH, "skip_class_menu=0 passes pteamsetup through");

    // Spectate (+3) and positive pteamsetup args pass through untouched
    d = DM_DecideTeamMenuAction(DM_MODE_TDM, true, 3, INS_TEAM_UNASSIGNED, false, 0, 0, false, 0);
    CHECK(d.action == DMTEAM_PASSTHROUGH, "pteamsetup 3 (spectate) passes through");
    d = DM_DecideTeamMenuAction(DM_MODE_TDM, true, 0, INS_TEAM_UNASSIGNED, false, 0, 0, false, 0);
    CHECK(d.action == DMTEAM_PASSTHROUGH, "positive pteamsetup 0 passes through");
    d = DM_DecideTeamMenuAction(DM_MODE_FFA, true, 1, INS_TEAM_UNASSIGNED, false, 0, 0, false, 0);
    CHECK(d.action == DMTEAM_PASSTHROUGH, "positive pteamsetup 1 passes through");

    // Fresh joiner (Unassigned) picking Team 1 in TDM -> full setup + immediate deploy, no FFA fallback
    d = DM_DecideTeamMenuAction(DM_MODE_TDM, true, -1, INS_TEAM_UNASSIGNED, false, 3, 3, false, 0);
    CHECK(d.action == DMTEAM_FULL_SETUP && d.desiredTeam == INS_TEAM_ONE && d.setupTeamArg == 0 &&
          d.immediateDeploy && !d.allowFfaFallback,
          "TDM unassigned -> Team 1 full setup + immediate deploy");

    // Fresh joiner (Spectator) picking Team 2 in FFA -> full setup + immediate deploy + FFA fallback
    d = DM_DecideTeamMenuAction(DM_MODE_FFA, true, -2, INS_TEAM_SPECTATOR, false, 4, 4, false, 0);
    CHECK(d.action == DMTEAM_FULL_SETUP && d.desiredTeam == INS_TEAM_TWO && d.setupTeamArg == 1 &&
          d.immediateDeploy && d.allowFfaFallback,
          "FFA spectator -> Team 2 full setup + immediate deploy + FFA fallback");

    // Mid-match team switch (Team 1 -> Team 2) in TDM & FFA -> no immediate deploy (respects respawn_delay)
    d = DM_DecideTeamMenuAction(DM_MODE_TDM, true, -2, INS_TEAM_ONE, true, 4, 4, false, 0);
    CHECK(d.action == DMTEAM_FULL_SETUP && d.desiredTeam == INS_TEAM_TWO && d.setupTeamArg == 1 &&
          !d.immediateDeploy && !d.allowFfaFallback,
          "TDM mid-match Team 1 -> Team 2 uses respawn_delay (no immediate deploy)");
    d = DM_DecideTeamMenuAction(DM_MODE_FFA, true, -1, INS_TEAM_TWO, true, 4, 4, false, 0);
    CHECK(d.action == DMTEAM_FULL_SETUP && d.desiredTeam == INS_TEAM_ONE && d.setupTeamArg == 0 &&
          !d.immediateDeploy && !d.allowFfaFallback,
          "FFA mid-match Team 2 -> Team 1 uses respawn_delay and does not bounce back to old team");

    // Clicking your own current team when already slotted -> close menu only
    d = DM_DecideTeamMenuAction(DM_MODE_TDM, true, -1, INS_TEAM_ONE, true, 5, 1, true, 1);
    CHECK(d.action == DMTEAM_CLOSE_ONLY && !d.immediateDeploy,
          "clicking own team while slotted closes menu without disturbing player");

    // Clicking your own current team when NOT yet slotted -> assign slot only + immediate deploy
    d = DM_DecideTeamMenuAction(DM_MODE_TDM, true, -2, INS_TEAM_TWO, false, 1, 5, true, 1);
    CHECK(d.action == DMTEAM_ASSIGN_SLOT_ONLY && d.immediateDeploy,
          "clicking own team while unslotted assigns random slot + immediate deploy");

    // mp_forceautoassign blocks joining the larger team, allows equal/smaller team
    d = DM_DecideTeamMenuAction(DM_MODE_TDM, true, -1, INS_TEAM_UNASSIGNED, false, 4, 3, true, 0);
    CHECK(d.action == DMTEAM_BLOCK_KEEP_MENU, "mp_forceautoassign blocks larger Team 1");
    d = DM_DecideTeamMenuAction(DM_MODE_TDM, true, -2, INS_TEAM_UNASSIGNED, false, 4, 3, true, 0);
    CHECK(d.action == DMTEAM_FULL_SETUP && d.desiredTeam == INS_TEAM_TWO,
          "mp_forceautoassign allows smaller Team 2");

    // mp_limitteams blocks joining when (desired - other) >= limitTeams
    d = DM_DecideTeamMenuAction(DM_MODE_TDM, true, -1, INS_TEAM_UNASSIGNED, false, 4, 2, false, 2);
    CHECK(d.action == DMTEAM_BLOCK_KEEP_MENU, "mp_limitteams=2 blocks 4v2 -> Team 1");
    d = DM_DecideTeamMenuAction(DM_MODE_TDM, true, -1, INS_TEAM_UNASSIGNED, false, 3, 2, false, 2);
    CHECK(d.action == DMTEAM_FULL_SETUP && d.desiredTeam == INS_TEAM_ONE,
          "mp_limitteams=2 allows 3v2 -> Team 1");
}

int main()
{
    printf("Running ins_dm native unit tests...\n");
    TestConfigSpawns();
    TestSyntheticNavParsing();
    TestRealNavParsing();
    TestSpawnScoring();
    TestWeaponCatalog();
    TestTDMAndFFAMatchLogic();
    TestMapBarrierActions();
    TestSpawnProtectionVisualLogic();
    TestReinforcementTimerSuppression();
    TestCommanderPromoSuppression();
    TestRefillOnKillLogic();
    TestTeamMenuSkipAndAutoSlotLogic();
    printf("Result: %d passed, %d failed\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}

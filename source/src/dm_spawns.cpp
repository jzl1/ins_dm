// ============================================================================
// dm_spawns.cpp - Hybrid spawn loading (.cfg -> .nav -> ins_spawnpoint) and
//                 LOS/clearance/distance-scored spawn selection.
// ============================================================================
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "dm_spawns.h"

#ifndef TESTING_NATIVE
#include "tier0/dbg.h"
#include "eiface.h"
#include "edict.h"
#include "iserverunknown.h"
#include "engine/ICollideable.h"
#include "engine/IEngineTrace.h"
#include "gametrace.h"
#include "bspflags.h"
#include "dm_offsets.h"
#include "dm_engine.h"
#include "cfgvar.h"

extern CfgVar insdm_spawn_min_dist;
extern CfgVar insdm_spawn_ideal_dist;
extern CfgVar insdm_debug;
#endif

// ---- Lightweight Source v4..v9 .nav binary reader --------------------------
#define DM_NAV_MAGIC        0xFEEDFACEu
#define DM_NAVATTR_CROUCH   0x01u
#define DM_NAVATTR_JUMP     0x02u
#define DM_NAVATTR_AVOID    0x80u

struct NavBinReader
{
    const unsigned char *p;
    const unsigned char *end;
    bool ok;

    NavBinReader(const unsigned char *data, size_t len)
        : p(data), end(data + len), ok(data != NULL && len > 0) {}

    bool Get(void *dst, size_t n)
    {
        if (!ok || (size_t)(end - p) < n) { ok = false; return false; }
        memcpy(dst, p, n);
        p += n;
        return true;
    }
    unsigned int   U32() { unsigned int v = 0;   Get(&v, 4); return v; }
    unsigned short U16() { unsigned short v = 0; Get(&v, 2); return v; }
    unsigned char  U8()  { unsigned char v = 0;  Get(&v, 1); return v; }
    float          F32() { float v = 0.0f;       Get(&v, 4); return v; }
    void           Skip(size_t n) { if ((size_t)(end - p) < n) ok = false; else p += n; }
};

int DM_ParseNavSpawnsFromBuffer(const unsigned char *buf, size_t len,
                                DMSpawnPoint *out, int maxOut,
                                float minSpacing)
{
    if (!buf || len < 16 || !out || maxOut <= 0) return 0;

    NavBinReader r(buf, len);
    if (r.U32() != DM_NAV_MAGIC) return 0;
    unsigned int version = r.U32();
    if (version < 4 || version > 9) return 0;

    r.U32(); // bsp file size

    if (version >= 5)
    {
        unsigned short placeCount = r.U16();
        for (unsigned short i = 0; i < placeCount && r.ok; i++)
        {
            unsigned short slen = r.U16();
            r.Skip(slen);
        }
    }

    unsigned int areaCount = r.U32();
    if (!r.ok || areaCount == 0 || areaCount > 250000) return 0;

    float minSpacingSq = minSpacing * minSpacing;
    int count = 0;

    for (unsigned int i = 0; i < areaCount && r.ok; i++)
    {
        r.U32(); // area id
        unsigned short attr = (version <= 8) ? (unsigned short)r.U8() : r.U16();

        float loX = r.F32(), loY = r.F32(), loZ = r.F32();
        float hiX = r.F32(), hiY = r.F32(), hiZ = r.F32();
        r.F32(); // neZ
        r.F32(); // swZ

        // Skip 4-direction connections
        for (int d = 0; d < 4 && r.ok; d++)
        {
            unsigned int c = r.U32();
            if (c > 10000) { r.ok = false; break; }
            r.Skip((size_t)c * 4);
        }

        // Skip hiding spots
        unsigned char hides = r.U8();
        r.Skip((size_t)hides * (4 + 12 + 1));

        // Skip approach areas
        unsigned char approaches = r.U8();
        r.Skip((size_t)approaches * (4 + 4 + 1 + 4 + 1));

        // Skip encounter paths
        unsigned int enc = r.U32();
        if (enc > 10000) { r.ok = false; break; }
        for (unsigned int e = 0; e < enc && r.ok; e++)
        {
            r.Skip(4 + 1 + 4 + 1);
            unsigned char spots = r.U8();
            r.Skip((size_t)spots * (4 + 1));
        }

        if (version >= 5) r.U16(); // place index

        if (version >= 7)
        {
            for (int d = 0; d < 2 && r.ok; d++)
            {
                unsigned int lc = r.U32();
                if (lc > 10000) { r.ok = false; break; }
                r.Skip((size_t)lc * 4);
            }
        }

        if (version >= 8) r.Skip(8); // earliest occupy times

        if (!r.ok || count >= maxOut) continue;

        // Filter out crouch-only, jump-only, avoid areas, and tiny/steep ledges
        if (attr & (DM_NAVATTR_CROUCH | DM_NAVATTR_JUMP | DM_NAVATTR_AVOID))
            continue;

        float dx = (float)fabs((double)(hiX - loX));
        float dy = (float)fabs((double)(hiY - loY));
        float dz = (float)fabs((double)(hiZ - loZ));
        if (dx < 48.0f || dy < 48.0f || dz > 48.0f)
            continue;

        float cx = (loX + hiX) * 0.5f;
        float cy = (loY + hiY) * 0.5f;
        float cz = (loZ + hiZ) * 0.5f + 12.0f;

        bool tooClose = false;
        for (int k = 0; k < count; k++)
        {
            float sx = out[k].x - cx;
            float sy = out[k].y - cy;
            float sz = out[k].z - cz;
            if (sx * sx + sy * sy + sz * sz < minSpacingSq)
            {
                tooClose = true;
                break;
            }
        }
        if (tooClose) continue;

        out[count].x = cx;
        out[count].y = cy;
        out[count].z = cz;
        out[count].yaw = 0.0f;
        out[count].hasYaw = false;
        out[count].source = DMSPAWN_NAV;
        out[count].lastUsedTime = -999.0f;
        count++;
    }

    return count;
}

int DM_ParseConfigSpawnsFromText(const char *text, DMSpawnPoint *out, int maxOut)
{
    if (!text || !out || maxOut <= 0) return 0;
    int count = 0;
    const char *p = text;
    while (*p && count < maxOut)
    {
        const char *eol = strchr(p, '\n');
        size_t lineLen = eol ? (size_t)(eol - p) : strlen(p);
        char line[256];
        if (lineLen >= sizeof(line)) lineLen = sizeof(line) - 1;
        memcpy(line, p, lineLen);
        line[lineLen] = 0;

        // Trim leading whitespace
        char *s = line;
        while (*s == ' ' || *s == '\t' || *s == '\r') s++;
        if (*s && *s != '#' && !(s[0] == '/' && s[1] == '/'))
        {
            float x = 0, y = 0, z = 0, yaw = 0;
            int got = 0;
            if (strncmp(s, "spawn", 5) == 0 && (s[5] == ' ' || s[5] == '\t'))
                got = sscanf(s + 5, "%f %f %f %f", &x, &y, &z, &yaw);
            else
                got = sscanf(s, "%f %f %f %f", &x, &y, &z, &yaw);

            if (got >= 3)
            {
                out[count].x = x;
                out[count].y = y;
                out[count].z = z;
                out[count].yaw = (got >= 4) ? yaw : 0.0f;
                out[count].hasYaw = (got >= 4);
                out[count].source = DMSPAWN_CONFIG;
                out[count].lastUsedTime = -999.0f;
                count++;
            }
        }

        if (!eol) break;
        p = eol + 1;
    }
    return count;
}

float DM_ScoreSpawnPoint(const DMSpawnPoint &cand,
                         const DMEnemySample *enemies, int enemyCount,
                         float nowTime, float minSafeDist, float idealDist)
{
    float score = 0.0f;

    // Penalize recently used spawns so two players don't stack on the same spot
    float sinceUsed = nowTime - cand.lastUsedTime;
    if (sinceUsed >= 0.0f && sinceUsed < 3.5f)
        score -= 4000.0f * (1.0f - sinceUsed / 3.5f);

    if (!enemies || enemyCount <= 0)
        return score;

    float nearestDist = 999999.0f;
    int losCount = 0;

    for (int i = 0; i < enemyCount; i++)
    {
        float dx = enemies[i].x - cand.x;
        float dy = enemies[i].y - cand.y;
        float dz = enemies[i].z - cand.z;
        float dist = (float)sqrt((double)(dx * dx + dy * dy + dz * dz));

        if (dist < nearestDist)
            nearestDist = dist;

        if (dist < 72.0f)
            score -= 100000.0f; // practically colliding
        else if (dist < minSafeDist)
            score -= 12000.0f * (1.0f - dist / minSafeDist);

        if (enemies[i].hasLOS && dist < 1600.0f)
        {
            losCount++;
            score -= 50000.0f;
        }
    }

    // Sweet-spot engagement distance curve: peaks around idealDist (e.g. 950u)
    if (nearestDist < 999998.0f)
    {
        float diff = (float)fabs((double)(nearestDist - idealDist));
        score += 1500.0f - diff * 0.55f;
    }

    (void)losCount;
    return score;
}

// ============================================================================
// Engine-integrated spawn management
// ============================================================================
#ifndef TESTING_NATIVE

static DMSpawnPoint s_spawns[INSDM_MAX_SPAWNS];
static int          s_spawnCount = 0;
static int          s_spawnSource = DMSPAWN_NONE;
static char         s_spawnMapName[64] = {0};
static Vector       s_mapCentroid(0, 0, 0);

static void RecomputeCentroid()
{
    if (s_spawnCount <= 0)
    {
        s_mapCentroid = Vector(0, 0, 0);
        return;
    }
    double sx = 0, sy = 0, sz = 0;
    for (int i = 0; i < s_spawnCount; i++)
    {
        sx += s_spawns[i].x;
        sy += s_spawns[i].y;
        sz += s_spawns[i].z;
    }
    s_mapCentroid.x = (float)(sx / s_spawnCount);
    s_mapCentroid.y = (float)(sy / s_spawnCount);
    s_mapCentroid.z = (float)(sz / s_spawnCount);
}

static bool LoadFileAll(const char *path, unsigned char **outBuf, size_t *outLen)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0 || sz > 32 * 1024 * 1024) { fclose(fp); return false; }
    unsigned char *buf = (unsigned char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(fp); return false; }
    size_t got = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[got] = 0;
    *outBuf = buf;
    *outLen = got;
    return true;
}

static int LoadEntityFallbackSpawns()
{
    if (!g_pEngine) return 0;
    int count = 0;
    int maxEnts = g_pEngine->GetEntityCount();
    for (int i = 1; i < maxEnts && count < INSDM_MAX_SPAWNS; i++)
    {
        edict_t *ed = g_pEngine->PEntityOfEntIndex(i);
        if (!ed || ed->IsFree()) continue;
        const char *cn = ed->GetClassName();
        if (!cn) continue;
        if (strcmp(cn, "ins_spawnpoint") != 0 && strcmp(cn, "info_player_start") != 0)
            continue;
        ICollideable *col = ed->GetCollideable();
        if (!col) continue;
        const Vector &org = col->GetCollisionOrigin();
        if (org.x == 0.0f && org.y == 0.0f && org.z == 0.0f) continue;

        const QAngle &ang = col->GetCollisionAngles();
        s_spawns[count].x = org.x;
        s_spawns[count].y = org.y;
        s_spawns[count].z = org.z + 10.0f;
        s_spawns[count].yaw = ang.y;
        s_spawns[count].hasYaw = true;
        s_spawns[count].source = DMSPAWN_ENTITY;
        s_spawns[count].lastUsedTime = -999.0f;
        count++;
    }
    return count;
}

void DM_SpawnsReset()
{
    s_spawnCount = 0;
    s_spawnSource = DMSPAWN_NONE;
    s_spawnMapName[0] = 0;
    s_mapCentroid = Vector(0, 0, 0);
}

void DM_SpawnsLoadForMap(const char *mapName)
{
    DM_SpawnsReset();
    if (!mapName || !mapName[0]) return;
    strncpy(s_spawnMapName, mapName, sizeof(s_spawnMapName) - 1);
    s_spawnMapName[sizeof(s_spawnMapName) - 1] = 0;

    char gamedir[512];
    DM_GetGameDir(gamedir, sizeof(gamedir));

    // 1. Per-map custom spawn config: <gamedir>/cfg/ins_dm/<map>.cfg
    if (gamedir[0])
    {
        char cfgPath[640];
        _snprintf(cfgPath, sizeof(cfgPath), "%s/cfg/ins_dm/%s.cfg", gamedir, mapName);
        cfgPath[sizeof(cfgPath) - 1] = 0;
        unsigned char *buf = NULL;
        size_t len = 0;
        if (LoadFileAll(cfgPath, &buf, &len))
        {
            s_spawnCount = DM_ParseConfigSpawnsFromText((const char *)buf, s_spawns, INSDM_MAX_SPAWNS);
            free(buf);
            if (s_spawnCount > 0)
            {
                s_spawnSource = DMSPAWN_CONFIG;
                RecomputeCentroid();
                Msg("[ins_dm] Loaded %d custom spawns from %s\n", s_spawnCount, cfgPath);
                return;
            }
        }
    }

    // 2. Existing .nav mesh (checks insbots_nav and maps/ directories)
    if (gamedir[0])
    {
        const char *navPatterns[3] = {
            "%s/addons/insbots_nav/%s.nav",
            "%s/maps/%s.nav",
            "%s/navmesh/%s.nav"
        };
        for (int p = 0; p < 3; p++)
        {
            char navPath[640];
            _snprintf(navPath, sizeof(navPath), navPatterns[p], gamedir, mapName);
            navPath[sizeof(navPath) - 1] = 0;
            unsigned char *buf = NULL;
            size_t len = 0;
            if (LoadFileAll(navPath, &buf, &len))
            {
                s_spawnCount = DM_ParseNavSpawnsFromBuffer(buf, len, s_spawns, INSDM_MAX_SPAWNS, 160.0f);
                free(buf);
                if (s_spawnCount >= 4)
                {
                    s_spawnSource = DMSPAWN_NAV;
                    RecomputeCentroid();
                    Msg("[ins_dm] Sampled %d map-wide spawns from %s\n", s_spawnCount, navPath);
                    return;
                }
            }
        }
    }

    // 3. Map entity fallback (ins_spawnpoint / info_player_start)
    s_spawnCount = LoadEntityFallbackSpawns();
    if (s_spawnCount > 0)
    {
        s_spawnSource = DMSPAWN_ENTITY;
        RecomputeCentroid();
        Msg("[ins_dm] Loaded %d fallback spawns from map ins_spawnpoint entities\n", s_spawnCount);
    }
    else
    {
        Msg("[ins_dm] WARNING: no custom, .nav, or entity spawns found for %s\n", mapName);
    }
}

int DM_SpawnsCount()  { return s_spawnCount; }
int DM_SpawnsSource() { return s_spawnSource; }

class CSpawnTraceFilter : public CTraceFilter
{
public:
    virtual bool ShouldHitEntity(IHandleEntity *pEntity, int contentsMask)
    {
        (void)pEntity;
        (void)contentsMask;
        return false; // world/brushes only for fast LOS & geometry hull check
    }
};

static bool IsHullClearAt(const Vector &pos)
{
    if (!g_pEngineTrace) return true;
    Ray_t ray;
    Vector mins(-16.0f, -16.0f, 0.0f);
    Vector maxs(16.0f, 16.0f, 72.0f);
    ray.Init(pos, pos, mins, maxs);
    CSpawnTraceFilter filter;
    trace_t tr;
    g_pEngineTrace->TraceRay(ray, MASK_PLAYERSOLID_BRUSHONLY, &filter, &tr);
    return !tr.startsolid && !tr.allsolid;
}

static bool HasWorldLOS(const Vector &a, const Vector &b)
{
    if (!g_pEngineTrace) return false;
    Ray_t ray;
    ray.Init(a, b);
    CSpawnTraceFilter filter;
    trace_t tr;
    g_pEngineTrace->TraceRay(ray, MASK_SOLID_BRUSHONLY, &filter, &tr);
    return tr.fraction >= 0.98f;
}

bool DM_RelocatePlayerToBestSpawn(int client, int mode)
{
    if (s_spawnCount <= 0 || !g_pGlobals) return false;
    CBaseEntity *pPlayer = DM_GetBaseEntity(client);
    if (!pPlayer) return false;

    int myTeam = DM_GetPlayerTeam(client);
    float now = g_pGlobals->curtime;

    // Collect living players: separate enemies for scoring, and all players for anti-stacking
    Vector allAlive[INSDM_MAX_PLAYERS];
    int allAliveCount = 0;
    DMEnemySample enemies[INSDM_MAX_PLAYERS];
    int enemyCount = 0;

    for (int i = 1; i <= g_pGlobals->maxClients && i <= INSDM_MAX_PLAYERS; i++)
    {
        if (i == client || !DM_IsPlayerAlive(i)) continue;
        Vector org;
        if (!DM_GetPlayerOrigin(i, org)) continue;

        allAlive[allAliveCount++] = org;

        int theirTeam = DM_GetPlayerTeam(i);
        bool isEnemy = (mode == DM_MODE_FFA) || (theirTeam != myTeam);
        if (isEnemy && enemyCount < INSDM_MAX_PLAYERS)
        {
            enemies[enemyCount].x = org.x;
            enemies[enemyCount].y = org.y;
            enemies[enemyCount].z = org.z;
            enemies[enemyCount].hasLOS = false;
            enemyCount++;
        }
    }

    float minSafeDist = insdm_spawn_min_dist.GetFloat();
    float idealDist   = insdm_spawn_ideal_dist.GetFloat();
    if (minSafeDist < 100.0f) minSafeDist = 100.0f;
    if (idealDist < minSafeDist) idealDist = minSafeDist + 300.0f;

    // Evaluate up to 40 candidates (random stride when pool is large)
    int sampleLimit = (s_spawnCount > 40) ? 40 : s_spawnCount;
    int bestIdx = -1;
    float bestScore = -1e9f;

    int startOff = (s_spawnCount > 0) ? (rand() % s_spawnCount) : 0;
    int stride = (s_spawnCount > 40) ? (s_spawnCount / 40) : 1;
    if (stride < 1) stride = 1;

    for (int s = 0; s < sampleLimit; s++)
    {
        int idx = (startOff + s * stride) % s_spawnCount;
        const DMSpawnPoint &cand = s_spawns[idx];
        Vector pos(cand.x, cand.y, cand.z);

        // Quick check against stacking on any living player
        bool blocked = false;
        for (int a = 0; a < allAliveCount; a++)
        {
            float dx = allAlive[a].x - pos.x;
            float dy = allAlive[a].y - pos.y;
            float dz = allAlive[a].z - pos.z;
            if (dx * dx + dy * dy + dz * dz < 64.0f * 64.0f)
            {
                blocked = true;
                break;
            }
        }
        if (blocked) continue;
        if (!IsHullClearAt(pos)) continue;

        // Compute world LOS for nearby enemies
        Vector candEye(pos.x, pos.y, pos.z + 60.0f);
        for (int e = 0; e < enemyCount; e++)
        {
            float dx = enemies[e].x - pos.x;
            float dy = enemies[e].y - pos.y;
            float dz = enemies[e].z - pos.z;
            float d2 = dx * dx + dy * dy + dz * dz;
            if (d2 < 1600.0f * 1600.0f)
            {
                Vector enemyEye(enemies[e].x, enemies[e].y, enemies[e].z + 60.0f);
                enemies[e].hasLOS = HasWorldLOS(candEye, enemyEye);
            }
            else
            {
                enemies[e].hasLOS = false;
            }
        }

        float sc = DM_ScoreSpawnPoint(cand, enemies, enemyCount, now, minSafeDist, idealDist);
        // Tiny tie-breaker jitter so spawns vary organically
        sc += (float)(rand() % 60);

        if (sc > bestScore)
        {
            bestScore = sc;
            bestIdx = idx;
        }
    }

    if (bestIdx < 0)
        bestIdx = rand() % s_spawnCount;

    DMSpawnPoint &chosen = s_spawns[bestIdx];
    chosen.lastUsedTime = now;

    Vector dst(chosen.x, chosen.y, chosen.z);
    float yaw = chosen.yaw;
    if (!chosen.hasYaw)
    {
        // Face toward map centroid so player doesn't stare into a perimeter wall
        float dx = s_mapCentroid.x - chosen.x;
        float dy = s_mapCentroid.y - chosen.y;
        yaw = (float)(atan2((double)dy, (double)dx) * (180.0 / 3.14159265358979323846));
    }
    QAngle ang(0.0f, yaw, 0.0f);
    Vector zeroVel(0.0f, 0.0f, 0.0f);

    bool ok = DM_PlayerTeleport(pPlayer, &dst, &ang, &zeroVel);
    if (insdm_debug.GetBool())
        Msg("[ins_dm] Spawned client %d at idx=%d (%.0f, %.0f, %.0f) score=%.1f ok=%d\n",
            client, bestIdx, dst.x, dst.y, dst.z, bestScore, ok ? 1 : 0);
    return ok;
}

bool DM_AddCustomSpawnAt(float x, float y, float z, float yaw)
{
    if (s_spawnSource != DMSPAWN_CONFIG)
    {
        s_spawnCount = 0;
        s_spawnSource = DMSPAWN_CONFIG;
    }
    if (s_spawnCount >= INSDM_MAX_SPAWNS) return false;
    s_spawns[s_spawnCount].x = x;
    s_spawns[s_spawnCount].y = y;
    s_spawns[s_spawnCount].z = z + 8.0f;
    s_spawns[s_spawnCount].yaw = yaw;
    s_spawns[s_spawnCount].hasYaw = true;
    s_spawns[s_spawnCount].source = DMSPAWN_CONFIG;
    s_spawns[s_spawnCount].lastUsedTime = -999.0f;
    s_spawnCount++;
    RecomputeCentroid();
    return true;
}

bool DM_SaveCustomSpawnsForCurrentMap(char *outPath, size_t outPathSize)
{
    if (!s_spawnMapName[0] || s_spawnCount <= 0) return false;
    char gamedir[512];
    DM_GetGameDir(gamedir, sizeof(gamedir));
    if (!gamedir[0]) return false;

    char path[640];
    _snprintf(path, sizeof(path), "%s/cfg/ins_dm/%s.cfg", gamedir, s_spawnMapName);
    path[sizeof(path) - 1] = 0;

    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    fprintf(fp, "# ins_dm custom spawns for %s\n", s_spawnMapName);
    for (int i = 0; i < s_spawnCount; i++)
    {
        fprintf(fp, "spawn %.1f %.1f %.1f %.1f\n",
                s_spawns[i].x, s_spawns[i].y, s_spawns[i].z, s_spawns[i].yaw);
    }
    fclose(fp);
    if (outPath && outPathSize > 0)
    {
        strncpy(outPath, path, outPathSize - 1);
        outPath[outPathSize - 1] = 0;
    }
    return true;
}
#endif

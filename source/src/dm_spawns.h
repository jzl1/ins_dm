// ============================================================================
// dm_spawns.h - Hybrid spawn pool (per-map cfg -> .nav mesh -> ins_spawnpoint)
//               and clearance / enemy-LOS / engagement-distance spawn scorer.
// ============================================================================
#pragma once

#include <stddef.h>

#define INSDM_MAX_SPAWNS 512

enum DMSpawnSource
{
    DMSPAWN_NONE = 0,
    DMSPAWN_CONFIG = 1,
    DMSPAWN_NAV = 2,
    DMSPAWN_ENTITY = 3
};

struct DMSpawnPoint
{
    float x, y, z;
    float yaw;
    bool  hasYaw;
    int   source;
    float lastUsedTime;
};

struct DMEnemySample
{
    float x, y, z;
    bool  hasLOS;
};

// Pure testable parsers & scoring math (usable under TESTING_NATIVE)
int   DM_ParseNavSpawnsFromBuffer(const unsigned char *buf, size_t len,
                                  DMSpawnPoint *out, int maxOut,
                                  float minSpacing = 160.0f);
int   DM_ParseConfigSpawnsFromText(const char *text, DMSpawnPoint *out, int maxOut);
float DM_ScoreSpawnPoint(const DMSpawnPoint &cand,
                         const DMEnemySample *enemies, int enemyCount,
                         float nowTime, float minSafeDist, float idealDist);

#ifndef TESTING_NATIVE
void DM_SpawnsReset();
void DM_SpawnsLoadForMap(const char *mapName);
int  DM_SpawnsCount();
int  DM_SpawnsSource();

// Pick best spawn for client and teleport them there (returns true if relocated)
bool DM_RelocatePlayerToBestSpawn(int client, int mode);

// Admin authoring helpers (`ins_dm addspawn` / `ins_dm savespawns`)
bool DM_AddCustomSpawnAt(float x, float y, float z, float yaw);
bool DM_SaveCustomSpawnsForCurrentMap(char *outPath, size_t outPathSize);
#endif

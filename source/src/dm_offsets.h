// ============================================================================
// dm_offsets.h - Verified Windows (server.dll) & Linux (server_i486.so)
//                vtable indices, struct offsets, and engine constants for
//                Insurgency: Modern Infantry Combat (Source 2006 / Ep1).
//
// All indices verified against:
//   - F:\claude\re\server.i64       (PE32 x86, MSVC thiscall)
//   - F:\claude\re\server_i486.i64  (ELF32 i386, GCC cdecl)
// ============================================================================
#pragma once

// ---- Insurgency MIC team IDs -----------------------------------------------
#define INS_TEAM_UNASSIGNED  0
#define INS_TEAM_ONE         1
#define INS_TEAM_TWO         2
#define INS_TEAM_SPECTATOR   3

// ---- Game modes controlled via `ins_dm set mode <0|1|2>` -------------------
#define DM_MODE_OFF          0
#define DM_MODE_TDM          1
#define DM_MODE_FFA          2

// ---- CINSRules::PlayerRelationship return values ---------------------------
// Verified in server_i486.i64 (0x4097e8) & server.i64 (0x1000abd0):
// returns (OnSameTeam(a, b) == 0) -> 0 = teammate, 1 = not teammate (enemy)
#define INS_REL_TEAMMATE     0
#define INS_REL_NOTTEAMMATE  1

// ---- CINSRules vtable slot indices -----------------------------------------
#ifdef _LINUX
  #define INSDM_VT_RULES_FPLAYER_CAN_TAKE_DAMAGE   21
  #define INSDM_VT_RULES_PLAYER_SPAWN              34
  #define INSDM_VT_RULES_PLAYER_KILLED             37
  #define INSDM_VT_RULES_PLAYER_RELATIONSHIP       38
  #define INSDM_VT_RULES_OBJ_CAPTURE_ALLOWED       43
#else
  #define INSDM_VT_RULES_FPLAYER_CAN_TAKE_DAMAGE   20
  #define INSDM_VT_RULES_PLAYER_SPAWN              33
  #define INSDM_VT_RULES_PLAYER_KILLED             36
  #define INSDM_VT_RULES_PLAYER_RELATIONSHIP       37
  #define INSDM_VT_RULES_OBJ_CAPTURE_ALLOWED       42
#endif

// ---- CINSPlayer vtable slot indices ----------------------------------------
#ifdef _LINUX
  #define INSDM_VT_PLAYER_SPAWN                    23
  #define INSDM_VT_PLAYER_ACCEPT_INPUT             35
  #define INSDM_VT_PLAYER_TELEPORT                 92
  #define INSDM_VT_PLAYER_REMOVE_ALL_ITEMS         213
  #define INSDM_VT_PLAYER_WEAPON_SWITCH            218
  #define INSDM_VT_PLAYER_REMOVE_ALL_WEAPONS       227
  #define INSDM_VT_PLAYER_BUMP_WEAPON              262
  #define INSDM_VT_PLAYER_NOTE_WEAPON_FIRED        277
  #define INSDM_VT_PLAYER_CHANGE_TEAM              281
  #define INSDM_VT_PLAYER_ADD_WEAPON               302
#else
  #define INSDM_VT_PLAYER_SPAWN                    22
  #define INSDM_VT_PLAYER_ACCEPT_INPUT             34
  #define INSDM_VT_PLAYER_TELEPORT                 91
  #define INSDM_VT_PLAYER_REMOVE_ALL_ITEMS         212
  #define INSDM_VT_PLAYER_WEAPON_SWITCH            217
  #define INSDM_VT_PLAYER_REMOVE_ALL_WEAPONS       226
  #define INSDM_VT_PLAYER_BUMP_WEAPON              261
  #define INSDM_VT_PLAYER_NOTE_WEAPON_FIRED        276
  #define INSDM_VT_PLAYER_CHANGE_TEAM              280
  // On Windows MSVC, AddWeapon is vtable[0] on secondary subobject at +2644,
  // or we call CreateWeapon via verified .text signature directly on CINSPlayer*.
  #define INSDM_WIN_PLAYER_WEAPON_SUBOBJ_OFFSET    2644
#endif

// ---- CBaseEntity member field offsets --------------------------------------
// Verified in server_i486.i64 (CBaseEntity::m_DataDesc @ 0x8751E4) &
// server.i64 (sub_100317E0 @ 0x10031FF3): string_t m_iName (const char *)
#ifdef _LINUX
  #define INSDM_ENTITY_NAME_OFFSET                 0xAC
#else
  #define INSDM_ENTITY_NAME_OFFSET                 0x98
#endif

// ---- CINSPlayer member field offsets ---------------------------------------
// Verified in server_i486.i64 & server.i64 (consistent +20B Linux vs Windows delta):
//   int           m_iStatusType       (SetStatus @ 0x6bde08 / 0x1010c3c0)
//   int           m_iStatusID         (SetStatus @ 0x6bde08 / 0x1010c3c0)
//   CINSObjective *m_pCurrentObjective (SetCurrentObjective @ 0x6be006 / 0x1010f640)
//   CGamePlayerStats m_Stats          (GetStats @ 0x51ddb4 / sub_1010C6C0, 32 bytes)
//   CGamePlayerStats m_MaskedStats    (GetUpdateStats @ 0x6beb52 / sub_1010C6C0, 32 bytes)
//   float         m_flNextFFMessage   (CanSendFFMessage @ 0x6bebde / 0x1010c6e0)
#ifdef _LINUX
  #define INSDM_PLAYER_STATUS_TYPE_OFFSET          0xB30
  #define INSDM_PLAYER_STATUS_ID_OFFSET            0xB34
  #define INSDM_PLAYER_CURRENT_OBJ_OFFSET          0xB38
  #define INSDM_PLAYER_STATS_OFFSET                0xBD8
  #define INSDM_PLAYER_MASKED_STATS_OFFSET         0xBF8
  #define INSDM_PLAYER_NEXT_FF_MSG_OFFSET          0x10E8
#else
  #define INSDM_PLAYER_STATUS_TYPE_OFFSET          0xB1C
  #define INSDM_PLAYER_STATUS_ID_OFFSET            0xB20
  #define INSDM_PLAYER_CURRENT_OBJ_OFFSET          0xB24
  #define INSDM_PLAYER_STATS_OFFSET                0xBC4
  #define INSDM_PLAYER_MASKED_STATS_OFFSET         0xBE4
  #define INSDM_PLAYER_NEXT_FF_MSG_OFFSET          0x10D4
#endif

// CGamePlayerStats layout (32 bytes / 8 dwords, verified in CPlayerResource::UpdatePlayerData):
//   +4 = m_iKills, +12 = m_iFriendlyKills, +16 = m_iDeaths, +28 = m_iObjCaptures
#define INSDM_GAME_STATS_SIZE                      32
#define INSDM_GAME_STATS_KILLS_OFFSET              4
#define INSDM_GAME_STATS_FKILLS_OFFSET             12
#define INSDM_GAME_STATS_DEATHS_OFFSET             16

// ---- CINSSquad member field offsets ----------------------------------------
// Verified in server_i486.i64 (CINSSquad::Init @ 0x535828, CmdrPromotionThink @
// 0x535D9C, SelectNewCommander @ 0x536172, ResetObjOrders @ 0x536972) and
// server.i64 (sub_10019D00, sub_1001A230, sub_10019A90):
//   CHandle<CBaseEntity> m_hPendingCommander
//   bool                 m_bWaitingForPromoResponse
//   float                m_flNoCmdrTimer
//   CObjOrder            m_ObjOrders (CINSObjective * pointer)
#ifdef _LINUX
  #define INSDM_SQUAD_PENDING_CMDR_HANDLE_OFFSET   0x360
  #define INSDM_SQUAD_PROMO_PENDING_OFFSET         0x364
  #define INSDM_SQUAD_NO_CMDR_TIMER_OFFSET         0x36C
  #define INSDM_SQUAD_OBJ_ORDER_OFFSET             0x43C
#else
  #define INSDM_SQUAD_PENDING_CMDR_HANDLE_OFFSET   0x34C
  #define INSDM_SQUAD_PROMO_PENDING_OFFSET         0x350
  #define INSDM_SQUAD_NO_CMDR_TIMER_OFFSET         0x358
  #define INSDM_SQUAD_OBJ_ORDER_OFFSET             0x428
#endif
#define INSDM_INVALID_EHANDLE_INDEX                0xFFFFFFFFu

// ---- CWeaponBallisticBase / CBaseCombatWeapon vtable slots -----------------
#ifdef _LINUX
  #define INSDM_VT_WEAPON_GET_WEAPON_ID            180
  #define INSDM_VT_WEAPON_GET_AMMO_COUNT           186
  #define INSDM_VT_WEAPON_GIVE_CLIP                187
  #define INSDM_VT_WEAPON_SET_CLIP_COUNT           188
  #define INSDM_VT_WEAPON_GIVE_AMMO                189
  #define INSDM_VT_WEAPON_SET_AMMO                 190
  #define INSDM_VT_WEAPON_REMOVE_CLIPS             191
  #define INSDM_VT_WEAPON_IDLE                     201
  #define INSDM_VT_WEAPON_FINISH_RELOAD            228
  #define INSDM_VT_WEAPON_IS_RELOADING             235
  #define INSDM_VT_WEAPON_ON_DEPLOY_READY          241
#else
  #define INSDM_VT_WEAPON_GET_WEAPON_ID            179
  #define INSDM_VT_WEAPON_GET_AMMO_COUNT           185
  #define INSDM_VT_WEAPON_GIVE_CLIP                186
  #define INSDM_VT_WEAPON_SET_CLIP_COUNT           187
  #define INSDM_VT_WEAPON_GIVE_AMMO                188
  #define INSDM_VT_WEAPON_SET_AMMO                 189
  #define INSDM_VT_WEAPON_REMOVE_CLIPS             190
  #define INSDM_VT_WEAPON_IDLE                     200
  #define INSDM_VT_WEAPON_FINISH_RELOAD            227
  #define INSDM_VT_WEAPON_IS_RELOADING             234
  #define INSDM_VT_WEAPON_ON_DEPLOY_READY          240
#endif

// DT_LocalBallisticWeaponData's "carray" SendProp array has a hard 15-element
// limit while SendProxyArrayLength_ClipArray returns m_Clips.Count() unclamped.
#define INSDM_MAX_REFILL_SPARE_CLIPS               12

// DT_LocalAmmoWeaponData's "m_iAmmoCount" is networked as SendPropInt with
// nBits=3, flags=0 (3-bit signed integer: valid positive range is 0..3).
// Exceeding 3 wraps negative on the client HUD/prediction.
#define INSDM_MAX_REFILL_LOADABLE_AMMO             3

// ---- CINSRules / CRunningMode field offsets --------------------------------
// Verified in server_i486.i64 (CINSRules::GetMode @ 0x409a40, CurrentMode @ 0x409a90,
// InitRules @ 0x519e98, CRunningMode::Think @ 0x521e54) and server.i64
// (CurrentMode @ 0x1000acb0, InitRules @ 0x10007ba0, CRunningMode::Think @ 0x1000d410):
//   +0x10  bool       m_bUsingObjectives
//   +0xD8  int        m_iCurrentMode  (0=Idle, 1=Squad, 2=Running)
//   +0xDC  int        m_iLastMode
//   +0xE0  CINSMode*  m_pModes[3]
#define INSDM_RULES_USING_OBJECTIVES_OFFSET        0x10
#define INSDM_RULES_MODE_INDEX_OFFSET              0xD8
#define INSDM_RULES_MODE_TABLE_OFFSET              0xE0

// CRunningMode fields (verified in CRunningMode::Think & UpdateConsoleValues):
//   +4   bool  m_bObjectivesEnabled
//   +48  int   m_iTimerType (0 = off, 1 = roundtimer, 2 = imc roundlength)
//   +52  float m_flRoundStartTime
//   +56  int   m_iRoundLength
//   +60  bool  m_bRoundExtended
#define INSDM_RMODE_OBJ_ENABLED_OFFSET             4
#define INSDM_RMODE_TIMER_TYPE_OFFSET              48
#define INSDM_RMODE_ROUND_START_OFFSET             52
#define INSDM_RMODE_ROUND_LENGTH_OFFSET            56
#define INSDM_RMODE_ROUND_EXTENDED_OFFSET          60
#define INSDM_RMODE_STATUS_ENDING_BIT              4

// ---- CPlayTeam field deltas & Linux fallback SendProp offsets --------------
// Verified in server_i486.i64 (IsDeploying=0x3B6, StartReinforce=0x3BC,
// Emergency=0x3C0, ReinforcementsLeft=0x3C8) and server.i64
// (IsDeploying=0x3A2, StartReinforce=0x3A8, Emergency=0x3AC,
// ReinforcementsLeft=0x3B4): both deltas are identical on Linux & Windows.
#define INSDM_PLAYTEAM_IS_DEPLOYING_DELTA          (-6)
#define INSDM_PLAYTEAM_EMERGENCY_REINFORCE_DELTA   (4)

#define INSDM_LINUX_M_I_TEAM_NUM                   0x270
#define INSDM_LINUX_M_FL_START_REINFORCE           0x3BC
#define INSDM_LINUX_M_I_REINFORCEMENTS_LEFT        0x3C8

// ---- Engine constants ------------------------------------------------------
#define INSDM_MAX_PLAYERS                          64
#ifndef INSDM_VERSION_NUM
  #define INSDM_VERSION_NUM                        "0.1.0"
#endif
#ifndef INSDM_VERSION_SUFFIX
  #define INSDM_VERSION_SUFFIX                     ""
#endif
#ifdef BUILD_TIMESTAMP
  #define INSDM_VERSION INSDM_VERSION_NUM INSDM_VERSION_SUFFIX " (" BUILD_TIMESTAMP ")"
#else
  #define INSDM_VERSION INSDM_VERSION_NUM INSDM_VERSION_SUFFIX " (" __DATE__ " " __TIME__ ")"
#endif

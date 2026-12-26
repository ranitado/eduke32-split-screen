//-------------------------------------------------------------------------
/*
Copyright (C) 2026 EDuke32 developers and contributors

This file is part of EDuke32.

EDuke32 is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License version 2
as published by the Free Software Foundation.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.
*/
//-------------------------------------------------------------------------

// Survival: ten waves of enemies on a DukeMatch map.
//
// This is the Survival mode of the Duke Nukem 64 split-screen mod (its survival.cpp), with the same
// rules, waves and balance. A map's number here is episode * MAXLEVELS + level, from 0 (E4L2: 193).
//
// Waves. Each wave is a list of enemy kinds (table s_waves; some maps have their own, s_mapWaves),
// scaled by the number of players and the difficulty. Enemies come in battalions of
// one kind of mover (walkers, flyers, a boss): each battalion picks a spawn point that no player
// can see and that is at least 20 m from everyone by the way, then its members walk out of it one
// after the other. All battalions start within the first seconds of the wave; past the limit of
// enemies alive at once, the rest wait and come in as reinforcements. A battalion whose spot stays
// blocked moves to another one, and a wave with enemies still to come but none alive for 10 s is
// planned again.
//
// Chasing. The game's own AI walks an enemy toward the last place it saw a player (actor.lastv)
// and gives up when it can't see anybody. Here every enemy gets a path instead: for each living
// player and each kind of mover (walkers, flyers, full size bosses) a reverse Dijkstra over
// the sector graph gives, for every sector, the opening to go through to get closer. Each enemy
// chases the player nearest to it by that path; when it can't see them, lastv and its angle are
// set to the opening (or to a corner on the way, inside a sector). Enemies never fall asleep,
// open the doors in their way, and move a quarter faster than in the campaign. When one gets
// stuck the opening is penalized, so the way goes round. Nobody is moved: one with no way to any
// player waits as near them as it gets, and the wave waits with it. The only exception is the
// safety net: an enemy where players can't get to and it can't get out of (a pit),
// unseen for a while, leaves and comes again later.
//
// Lives are shared. A dead player can wait for the end of the wave (free) or respawn at once for
// one life; when everybody is down, the first one comes back by itself for a life after 10 s.
// Once the first wave has started, joining (or coming back after leaving) costs a life too.
// Damage that enemies deal to players is scaled down (the HUD still shows 100 health).

#include "duke3d.h"
#include "osd.h"
#include "premap.h"
#include "menus.h"
#include "screens.h"
#include "screenshot.h"
#include "cmdline.h"
#include "dukematch.h"
#include "input.h"
#include "arena.h"
#include "splitscreen.h"
#include "splitscreen_input.h"
#include "survival.h"
#include "survival_spots.h"
#include "testmode.h"

int32_t g_survivalMode = 0;
int32_t g_survivalLog  = 0;

#define SV_LEVEL(episode, level) (((episode) - 1) * MAXLEVELS + (level) - 1)
#define SV_LEVEL_ID (ud.volume_number * MAXLEVELS + ud.level_number)

SurvivalOptions_t g_survivalOptions = { 1, SV_LEVEL(1, 1), 1, 0, 1 };

#define SVLOG(level, ...) do { if (g_survivalLog >= (level)) OSD_Printf("SV: " __VA_ARGS__); } while (0)

#define SV_TICS              REALGAMETICSPERSEC
#define SV_MAX_HUMANS        4
#define SV_MAX_ENEMIES       128   // tracked at once (the alive limit is lower, s_maxAlive)
#define SV_MAX_QUEUE         256
#define SV_MAX_BATTALIONS    16
#define SV_MAX_CANDIDATES    896   // spawn points: the automatic ones (768 at most), then the map's own (svspots)
#define SV_MAX_AUTO_CANDIDATES 768
#define SV_UNREACHABLE       0x3fffffff
#define SV_METER             358   // build units in a metre (eye height 1.7 m = 608 units)
#define SV_MIN_SPAWN_DIST    (20 * SV_METER)
#define SV_PREGAME_SECONDS   10
#define SV_REST_SECONDS      38
#define SV_SKIP_FROM_SECONDS 1     // the break can be cut short once "WAVE n CLEARED" has been up this long...
#define SV_SKIP_COUNTDOWN    5     // ...and then the wave starts this many seconds later ("WAVE 4 IN 5" and what it brings)
#define SV_END_SECONDS       7
#define SV_START_LIVES       3
#define SV_MAX_LIVES         6
#define SV_ALL_DOWN_SECONDS  10    // everybody down: the first one comes back for a life after this

static int32_t s_maxAlive = 96;  // sv_maxalive

// The maps, in the order a menu offers them.
static int32_t const s_survivalLevels[] = {
    SV_LEVEL(4, 2),  // Duke-Burger
    SV_LEVEL(1, 1),  // Hollywood Holocaust
    SV_LEVEL(3, 8),  // Hotel Hell
    SV_LEVEL(1, 2),  // Red Light District
    SV_LEVEL(3, 5),  // Movie Set
};

//////////////////////////////////////////////////////////////////////////////
// Randomness (kept apart from the game's random seed)
//////////////////////////////////////////////////////////////////////////////

static uint32_t s_seed = 0x6C8E9CF5u;
static uint32_t s_fixedSeed;  // -svseed: the same spawns every run (tests)

static uint32_t Sv_Rand(void)
{
    s_seed ^= s_seed << 13;
    s_seed ^= s_seed >> 17;
    s_seed ^= s_seed << 5;
    return s_seed;
}

static int32_t Sv_RandRange(int32_t const n)
{
    return n > 0 ? (int32_t)(Sv_Rand() % (uint32_t)n) : 0;
}

//////////////////////////////////////////////////////////////////////////////
// Enemy kinds and waves
//////////////////////////////////////////////////////////////////////////////

enum SvClass_t
{
    SV_CLASS_WALK,  // troopers, pig cops: they walk, and climb up ledges on each other's backs
    SV_CLASS_JUMP,  // enforcers and protector drones: they walk, and jump up ledges with their own jump
    SV_CLASS_FLY,   // octabrains, sentry drones, commanders
    SV_CLASS_BIG,   // full size Battlelord and Overlord
    SV_CLASS_SMALLBOSS,  // small bosses: they walk as the walkers do, but climb up no ledge (Sv_ClimbLink)
    SV_CLASSES
};

enum SvKind_t
{
    SVK_TROOPER,
    SVK_CAPTAIN,
    SVK_PIGCOP,
    SVK_ENFORCER,
    SVK_OCTABRAIN,
    SVK_DRONE,
    SVK_PROTECTOR,
    SVK_COMMANDER,
    SVK_MINILORD,
    SVK_BATTLELORD,
    SVK_MINIOVERLORD,
    SVK_OVERLORD,
    SVK_EMPEROR,
    SVK_RECON,
    SVK_COUNT
};

struct SvKindInfo_t
{
    char const *name;
    uint8_t     cls;
    uint8_t     pal;
    uint8_t     boss;      // not multiplied by the player count; announced
    uint8_t     big;       // full size: needs room (on Hollywood Holocaust and Red Light District its small self comes)
    int16_t     health;      // before scaling (a big boss's small self on those maps keeps the big one's)
};

static SvKindInfo_t const s_kinds[SVK_COUNT] = {
    { "Assault Trooper",   SV_CLASS_WALK, 0,  0, 0, 30 },
    { "Assault Captain",   SV_CLASS_WALK, 21, 0, 0, 60 },
    { "Pig Cop",           SV_CLASS_WALK, 0,  0, 0, 100 },
    { "Enforcer",          SV_CLASS_JUMP, 0,  0, 0, 100 },  // walks with a trooper's width (A_MoveSprite)
    { "Octabrain",         SV_CLASS_FLY,  0,  0, 0, 175 },
    { "Sentry Drone",      SV_CLASS_FLY,  0,  0, 0, 150 },
    { "Protector Drone",   SV_CLASS_JUMP, 0,  0, 0, 300 },
    { "Assault Commander", SV_CLASS_FLY,  0,  0, 0, 350 },
    { "Mini Battlelord",   SV_CLASS_SMALLBOSS, 21, 1, 0, 1000 },
    { "Battlelord",        SV_CLASS_BIG,  0,  1, 1, 2500 },
    { "Mini Overlord",     SV_CLASS_SMALLBOSS, 21, 1, 0, 2000 },
    { "Overlord",          SV_CLASS_BIG,  0,  1, 1, 4500 },
    { "Cycloid Emperor",   SV_CLASS_BIG,  0,  1, 1, 6000 },
    { "Recon Patrol Vehicle", SV_CLASS_FLY, 0, 0, 0, 130 },  // flies by its own code (Sv_SteerRecon)
};

// The Pig Cop's tile as the scripts have it (Sv_FindScriptParts): Nuclear Winter's is not PIGCOP,
// which is its Santa robot there.
static int32_t s_pigCopTile;

static int32_t Sv_KindTile(int32_t const kind)
{
    switch (kind)
    {
        case SVK_TROOPER:
        case SVK_CAPTAIN: return LIZTROOP;
        case SVK_PIGCOP: return s_pigCopTile;
        case SVK_ENFORCER: return LIZMAN;
        case SVK_OCTABRAIN: return OCTABRAIN;
        case SVK_DRONE: return DRONE;
        case SVK_PROTECTOR: return NEWBEAST;
        case SVK_COMMANDER: return COMMANDER;
        case SVK_MINILORD:
        case SVK_BATTLELORD: return BOSS1;
        case SVK_MINIOVERLORD:
        case SVK_OVERLORD: return BOSS3;
        case SVK_EMPEROR: return BOSS2;
        case SVK_RECON: return RECON;
    }
    return LIZTROOP;
}

struct SvWaveEntry_t
{
    uint8_t kind;
    uint8_t count;
};

struct SvWaveDef_t
{
    char const   *name;
    SvWaveEntry_t entries[9];
    uint8_t       extraLife;  // an extra life shows up on the map during the rest after this wave
};

// Base counts (before the difficulty and player count factors, see Sv_CountPercent), from Let's
// Rock up (Piece Of Cake: s_easyWaves). The waves grow step by step: wave 5 brings the first
// boss and Assault Commanders; wave 6 has no boss but Protector Drones and more enemies than
// wave 5 (in all its enemies' health: about halfway to wave 7 on Damn I'm Good with 2 to 4
// players, near wave 5 with 1, near wave 7 below Damn I'm Good); waves 8 to 10 are the toughest.
// Pig Cops and Enforcers carry most waves from wave 4 on; each wave keeps its own kind of enemy
// at its heart, and the last one brings a few Protector Drones and a Commander in place of some
// of its other enemies (the same number of enemies after the factors, a little harder).
static SvWaveDef_t const s_waves[SURVIVAL_WAVES] = {
    { "RECON SQUAD",   { { SVK_TROOPER, 10 } }, 0 },
    { "PIG PATROL",    { { SVK_PIGCOP, 7 }, { SVK_TROOPER, 6 } }, 0 },
    { "AIR RAID",      { { SVK_OCTABRAIN, 5 }, { SVK_DRONE, 4 }, { SVK_RECON, 1 }, { SVK_TROOPER, 6 } }, 1 },
    { "LIZARD PACK",   { { SVK_ENFORCER, 11 }, { SVK_CAPTAIN, 4 }, { SVK_PIGCOP, 3 } }, 0 },
    { "HEAVY METAL",   { { SVK_MINILORD, 1 }, { SVK_PIGCOP, 8 }, { SVK_ENFORCER, 4 }, { SVK_TROOPER, 7 }, { SVK_COMMANDER, 2 } }, 0 },
    { "SWARM",         { { SVK_PIGCOP, 7 }, { SVK_ENFORCER, 6 }, { SVK_CAPTAIN, 3 }, { SVK_TROOPER, 3 }, { SVK_DRONE, 2 }, { SVK_PROTECTOR, 4 } }, 1 },
    { "COMMAND POST",  { { SVK_COMMANDER, 3 }, { SVK_OCTABRAIN, 4 }, { SVK_ENFORCER, 7 }, { SVK_PIGCOP, 4 }, { SVK_TROOPER, 3 }, { SVK_RECON, 1 } }, 0 },
    { "PROTECTORS",    { { SVK_PROTECTOR, 6 }, { SVK_PIGCOP, 9 }, { SVK_ENFORCER, 5 }, { SVK_CAPTAIN, 2 }, { SVK_TROOPER, 3 } }, 0 },
    { "OVERLORD",      { { SVK_OVERLORD, 1 }, { SVK_COMMANDER, 3 }, { SVK_PIGCOP, 7 }, { SVK_ENFORCER, 5 }, { SVK_TROOPER, 10 } }, 1 },
    { "FINAL ASSAULT", { { SVK_BATTLELORD, 1 }, { SVK_OVERLORD, 1 }, { SVK_PIGCOP, 7 }, { SVK_ENFORCER, 7 }, { SVK_TROOPER, 6 }, { SVK_CAPTAIN, 1 }, { SVK_OCTABRAIN, 2 },
                         { SVK_PROTECTOR, 3 }, { SVK_COMMANDER, 1 } }, 0 },
};

// Piece Of Cake keeps the waves it had up to 0.12.0.14: smaller from wave 3 on, and wave 6 a
// breather (fewer and weaker enemies than wave 5, see Sv_CountPercent).
static SvWaveDef_t const s_easyWaves[SURVIVAL_WAVES] = {
    { "RECON SQUAD",   { { SVK_TROOPER, 10 } }, 0 },
    { "PIG PATROL",    { { SVK_PIGCOP, 7 }, { SVK_TROOPER, 6 } }, 0 },
    { "AIR RAID",      { { SVK_OCTABRAIN, 5 }, { SVK_DRONE, 4 }, { SVK_RECON, 1 }, { SVK_TROOPER, 4 } }, 1 },
    { "LIZARD PACK",   { { SVK_ENFORCER, 8 }, { SVK_CAPTAIN, 4 } }, 0 },
    { "HEAVY METAL",   { { SVK_MINILORD, 1 }, { SVK_PIGCOP, 7 }, { SVK_ENFORCER, 3 }, { SVK_TROOPER, 5 } }, 0 },
    { "SWARM",         { { SVK_TROOPER, 8 }, { SVK_CAPTAIN, 2 }, { SVK_DRONE, 2 } }, 1 },
    { "COMMAND POST",  { { SVK_COMMANDER, 3 }, { SVK_OCTABRAIN, 3 }, { SVK_ENFORCER, 6 }, { SVK_RECON, 1 } }, 0 },
    { "PROTECTORS",    { { SVK_PROTECTOR, 5 }, { SVK_PIGCOP, 7 }, { SVK_ENFORCER, 4 } }, 0 },
    { "OVERLORD",      { { SVK_OVERLORD, 1 }, { SVK_COMMANDER, 2 }, { SVK_TROOPER, 10 } }, 1 },
    { "FINAL ASSAULT", { { SVK_BATTLELORD, 1 }, { SVK_OVERLORD, 1 }, { SVK_PIGCOP, 6 }, { SVK_ENFORCER, 6 }, { SVK_TROOPER, 4 } }, 0 },
};
#define SV_BREATHER_WAVE 6

// Some maps have waves of their own, on every difficulty, with the enemies that suit them.
struct SvMapWaves_t
{
    int16_t     level;
    SvWaveDef_t waves[SURVIVAL_WAVES];
};

static SvMapWaves_t const s_mapWaves[] = {
    // Hollywood Holocaust, double feature: small bosses, often in pairs (full size never fits here).
    { 0, {
        { "OPENING NIGHT",       { { SVK_TROOPER, 7 }, { SVK_PIGCOP, 1 } }, 0 },
        { "ATTACK OF THE BRAINS", { { SVK_OCTABRAIN, 3 }, { SVK_TROOPER, 6 } }, 0 },
        { "STUNTMEN",            { { SVK_ENFORCER, 8 }, { SVK_CAPTAIN, 3 }, { SVK_RECON, 1 }, { SVK_PIGCOP, 3 }, { SVK_TROOPER, 3 } }, 1 },
        { "DOUBLE FEATURE",      { { SVK_MINILORD, 2 }, { SVK_PIGCOP, 4 }, { SVK_ENFORCER, 3 } }, 0 },
        { "PREMIERE",            { { SVK_PIGCOP, 8 }, { SVK_ENFORCER, 5 }, { SVK_OCTABRAIN, 3 }, { SVK_TROOPER, 6 }, { SVK_CAPTAIN, 2 } }, 0 },
        { "INTERMISSION",        { { SVK_TROOPER, 8 }, { SVK_PIGCOP, 6 }, { SVK_CAPTAIN, 3 }, { SVK_OCTABRAIN, 2 }, { SVK_DRONE, 2 }, { SVK_ENFORCER, 2 } }, 1 },
        { "THE SEQUEL",          { { SVK_MINIOVERLORD, 1 }, { SVK_MINILORD, 1 }, { SVK_PIGCOP, 6 }, { SVK_ENFORCER, 5 }, { SVK_OCTABRAIN, 3 }, { SVK_TROOPER, 4 } }, 0 },
        { "CREATURE FEATURE",    { { SVK_PROTECTOR, 5 }, { SVK_OCTABRAIN, 4 }, { SVK_PIGCOP, 7 }, { SVK_ENFORCER, 4 }, { SVK_TROOPER, 4 } }, 0 },
        { "BLOCKBUSTER",         { { SVK_MINIOVERLORD, 2 }, { SVK_COMMANDER, 3 }, { SVK_PIGCOP, 7 }, { SVK_ENFORCER, 5 }, { SVK_TROOPER, 8 }, { SVK_RECON, 1 } }, 1 },
        { "FINAL CUT",           { { SVK_MINIOVERLORD, 2 }, { SVK_MINILORD, 2 }, { SVK_PIGCOP, 9 }, { SVK_ENFORCER, 8 }, { SVK_OCTABRAIN, 3 }, { SVK_PROTECTOR, 2 }, { SVK_TROOPER, 4 } }, 0 },
    } },
    // Red Light District, police raid: Pig Cops in every wave, patrol vehicles, Protector Drones from
    // wave 3, small bosses only. A little lighter: its enemies hit more often.
    { 1, {
        { "ON THE BEAT",         { { SVK_PIGCOP, 2 }, { SVK_TROOPER, 4 } }, 0 },
        { "PATROL CARS",         { { SVK_RECON, 1 }, { SVK_PIGCOP, 5 }, { SVK_TROOPER, 5 } }, 0 },
        { "STREET GANG",         { { SVK_PROTECTOR, 1 }, { SVK_ENFORCER, 6 }, { SVK_PIGCOP, 5 }, { SVK_TROOPER, 4 }, { SVK_CAPTAIN, 2 } }, 1 },
        { "RIOT SQUAD",          { { SVK_PIGCOP, 10 }, { SVK_CAPTAIN, 3 }, { SVK_ENFORCER, 3 }, { SVK_TROOPER, 3 } }, 0 },
        { "HEAVY ARTILLERY",     { { SVK_MINILORD, 1 }, { SVK_PIGCOP, 7 }, { SVK_ENFORCER, 5 }, { SVK_RECON, 1 }, { SVK_TROOPER, 5 } }, 0 },
        { "HAPPY HOUR",          { { SVK_PIGCOP, 6 }, { SVK_ENFORCER, 5 }, { SVK_CAPTAIN, 3 }, { SVK_DRONE, 3 }, { SVK_TROOPER, 3 } }, 1 },
        { "HOT PURSUIT",         { { SVK_RECON, 1 }, { SVK_PIGCOP, 7 }, { SVK_ENFORCER, 6 }, { SVK_PROTECTOR, 2 }, { SVK_COMMANDER, 2 }, { SVK_OCTABRAIN, 2 }, { SVK_TROOPER, 3 } }, 0 },
        { "PROTECTION RACKET",   { { SVK_PROTECTOR, 6 }, { SVK_PIGCOP, 8 }, { SVK_ENFORCER, 5 }, { SVK_CAPTAIN, 2 }, { SVK_TROOPER, 3 } }, 0 },
        { "MOB BOSSES",          { { SVK_MINIOVERLORD, 1 }, { SVK_MINILORD, 2 }, { SVK_COMMANDER, 3 }, { SVK_PIGCOP, 7 }, { SVK_ENFORCER, 5 }, { SVK_TROOPER, 8 } }, 1 },
        { "LAST CALL",           { { SVK_MINIOVERLORD, 2 }, { SVK_MINILORD, 1 }, { SVK_PIGCOP, 9 }, { SVK_ENFORCER, 8 }, { SVK_RECON, 1 }, { SVK_PROTECTOR, 3 }, { SVK_CAPTAIN, 3 } }, 0 },
    } },
};

// Piece Of Cake on those maps: each wave's counts scaled by this percent, about as much smaller as
// s_easyWaves' are than s_waves' (on top of the breather wave's player rule, see Sv_CountPercent).
static int32_t const s_easyMapPercent[SURVIVAL_WAVES] = { 100, 100, 97, 63, 82, 35, 75, 76, 39, 57 };

// Damn I'm Good: the big aliens come from earlier waves, one at a time (bosses: not multiplied by
// the player count). "replaces": that wave's own boss comes as this one (HEAVY METAL's Mini
// Battlelord full size).
struct SvHardBoss_t
{
    uint8_t wave;
    uint8_t kind;
    uint8_t replaces;  // SVK_COUNT: none, it comes as well
};

static SvHardBoss_t const s_hardBosses[] = {
    { 4, SVK_MINILORD, SVK_COUNT },
    { 5, SVK_BATTLELORD, SVK_MINILORD },
    { 7, SVK_MINIOVERLORD, SVK_COUNT },
    { 9, SVK_BATTLELORD, SVK_COUNT },
};

// Difficulty 0..3 (the game's four skills). Piece Of Cake is what it was up to 0.12.0.14 on
// Stadium (with its own waves, s_easyWaves; the other maps scale their own waves by
// s_easyMapPercent); from Let's Rock up, each one is about 2 to 3 times the one before
// in enemies x health x damage x hits (to Come Get Some 2.6, to Damn I'm Good 1.8 and its early
// bosses). Come Get Some is what Damn I'm Good was up to 0.12.0.14; Damn I'm Good brings a third
// more enemies, a little tougher and hitting harder, and the big aliens from wave 4 (s_hardBosses).
static int32_t const s_countPercent[4]  = { 70, 125, 170, 230 };
static int32_t const s_healthPercent[4] = { 70, 115, 145, 160 };
static int32_t const s_damagePercent[4] = { 25, 65, 90, 110 };
static int32_t const s_aimPercent[4]    = { 200, 115, 100, 100 };  // enemy bullet spread: wider is easier
static char const   *s_difficultyNames[4] = { "Piece Of Cake", "Let's Rock", "Come Get Some", "Damn I'm Good" };
static char const   *s_difficultyHud[4] = { "PIECE OF CAKE", "LET'S ROCK", "COME GET SOME", "DAMN I'M GOOD" };

// Enemy count by number of players (percent of the base counts). One or two players get more
// enemies than a plain "one per player" scale (and take a little less damage, see
// s_smallTeamDamage); three or four players get fewer each (on Piece Of Cake, fewer but tougher
// ones in a big wave: see Sv_StartWave).
static int32_t const s_playersCountPercent[SV_MAX_HUMANS] = { 140, 210, 230, 250 };
#define SV_EASY_CAP_34 60  // Piece Of Cake, three or four players: at most this many ordinary enemies, the rest as health
static int32_t const s_smallTeamDamage = 80;  // percent of the difficulty's damage for 1-2 players

// Sounds, by the numbers DEFS.CON gives them.
static int32_t const s_soundSpawn = 70;      // TELEPORTER: enemies "teleport in", the extra life shows up
static int32_t const s_soundWaveStart = 83;  // END_OF_LEVEL_WARN, the nuke button's alarm
static int32_t const s_soundVictory = 332;   // YIPPEE1, "Yippee ki-yay"
static int32_t const s_soundGameOver = 211;  // DUKE_LONGTERM_PAIN
static int32_t const s_soundTick = 0;        // KICK_HIT, the bonus screen's tick: the last seconds before a wave
// Duke's lines after a kill (the script's own list, JIBBED_ACTOR1 to 13): one when a wave is cleared.
static int16_t const s_soundTaunts[] = { 222, 223, 224, 226, 227, 265, 266, 267, 268, 269, 263 };
// The roar each boss gives when it sees a player (the small ones have their own).
static int32_t Sv_BossRoar(int32_t const kind)
{
    switch (kind)
    {
        case SVK_EMPEROR: return 102;       // BOS2_RECOG
        case SVK_OVERLORD: return 151;      // BOS3_RECOG
        case SVK_MINIOVERLORD: return 284;  // RIPHEADNECK
        case SVK_BATTLELORD: return 97;     // BOS1_RECOG
        case SVK_MINILORD: return 294;      // WHIPYOURASS
    }
    return 0;
}

//////////////////////////////////////////////////////////////////////////////
// State
//////////////////////////////////////////////////////////////////////////////

enum SvState_t
{
    SV_STATE_OFF,
    SV_STATE_PREGAME,
    SV_STATE_WAVE,
    SV_STATE_REST,
    SV_STATE_VICTORY,
    SV_STATE_GAMEOVER,
    SV_STATE_ENDED,  // waiting for the results screen
};

static int32_t s_state;
static int32_t s_stateTics;
static int32_t s_tic;              // game tics since the level started
static int32_t s_shotVolleys[SVK_COUNT];  // enemy shots this wave, by kind (log): volleys, not pellets
static int32_t s_sightTics[SVK_COUNT];    // ... and the tics they saw a player
static int32_t s_shotTic[MAXSPRITES];     // the tic an enemy last shot (pellets of one volley count once)
static int32_t s_noSteer;                 // sv_nosteer (tests): the game's own steering only
static int32_t s_noSight;                 // sv_nosight (tests): no places in sight (Sv_SightWaypoint)
static int32_t s_sightUses;               // ... and how often an enemy was sent to one (reach report)
static int32_t s_wave;             // 1..10 (0 before the first)
static int32_t s_startWave = 1;
static int32_t s_difficulty = 1;
static int32_t s_level = SV_LEVEL(1, 1);
static int32_t s_lives;
static int32_t s_kills;
static int32_t s_lastRespawnTic;   // a player came back: the walkers' ways may all change
static int8_t  s_hitBy[MAXSPRITES];       // the last player who hurt this sprite (-1: none) ...
static int32_t s_hitTic[MAXSPRITES];      // ... and when: a kill within 5 s of it is theirs
static int16_t s_countedPic[MAXSPRITES];  // tile of an enemy whose death was counted (-1: none): never twice
static int32_t s_markHalfH[MAXSPRITES];   // the height its mark goes over it (eased; 0: none yet)
static int16_t s_zeroPic[MAXSPRITES];     // an untracked enemy seen standing at 0 health a second ago
static int32_t s_stuckEvents;
// This game's skills (the log: the wave cleared and status lines). Jumps are
// s_jumpCount and s_jumpMisses (Sv_JumpUpLedge).
static int32_t s_svHops, s_svHopMisses;      // hops up a step too high to walk, and those that fell short
static int32_t s_svClimbs, s_svClimbMisses;  // climbs up a ledge on an ally, and those that fell short
static int32_t s_svLost;                     // enemies sealed away from every player
static int32_t s_wavesCleared;
static int32_t s_lastStatusSecond;
static int32_t s_endRequested;
static int32_t s_announcedLastEnemies;
static int32_t s_victory;          // all ten waves cleared
static int32_t s_firstWaveTic;     // when the first wave started (the results screen's time)
static int32_t s_endTic;           // when the game was won or lost
static int32_t s_noneAliveTics;    // tics in a wave with enemies to come but none alive
static int32_t s_allDownTic;       // when the last player standing went down (0: somebody is up)
static int32_t s_lastKillTic;
static int32_t s_waveDamage;       // what the enemies' hits on players came to this wave (log)
static int32_t s_lastSeenTic;      // the last tic a player had an enemy in view
static int32_t s_waveHealthBonus;  // percent: on Piece Of Cake, 3-4 players get fewer, tougher enemies in big waves
static int32_t s_spawnFailures;    // spawns the engine refused this wave (out of sprites)
static int32_t s_reserveNotBefore; // reinforcements wait after a refused spawn
static int32_t s_killAllUntil;     // sv_killall: enemies are hit until this tic, then taken off
static int16_t s_killAllSpare[4];   // sv_killall <n>: the n enemies farthest by the way are left alone
static int32_t s_killAllSpareCount;

static int32_t s_deathTic[MAXPLAYERS];
static int32_t s_wasAlive[MAXPLAYERS];
static int32_t s_freeRespawn[MAXPLAYERS];
static int32_t s_damageRemainder[MAXPLAYERS];
static int32_t s_protectUntil[MAXPLAYERS];   // came back in a wave: nobody can hurt them until then (or until they fire)
static int32_t s_protectHeld[MAXPLAYERS];    // Fire / Quick Kick bits held at that moment: only a new press ends it
static uint8_t s_noGod[MAXPLAYERS];          // sv_killplayer under god: no refill until the player is back
static int8_t s_watching[MAXPLAYERS];        // a dead player watches this team mate's view (-1: nobody)
static uint8_t s_watchFireDown[MAXPLAYERS];
// A down player's camera (Survival_DownCamera), changed with LB / RB, the weapon buttons (no weapons
// while down): behind the Duke they watch (where a game starts), cinematic, first person. The choice
// stays for the player's next time down. The camera behind turns round him and up or down with the
// right stick (the mouse), as a living player looks round (G_DrawRooms: the tangent of its height over
// his eyes, times 128, from just over them to about 56 degrees), and stays where it is left while they
// watch the same Duke.
#define SV_CAMS 3
#define SV_CAMTILT_START 53
#define SV_CAMTILT_MIN   6
#define SV_CAMTILT_MAX   190
static int8_t  s_downCam[MAXPLAYERS];     // 0 behind, 1 cinematic, 2 first person
static int8_t  s_downCamKey[MAXPLAYERS];  // -1 / 1: LB / RB held at the last tic (a press counts once)
static int8_t  s_testCam[MAXPLAYERS];     // sv_camera: a pretend LB / RB press (tests)
static int32_t s_camYaw[MAXPLAYERS][2];   // the camera behind: turned round him (q16 angle), this tic and the last
static int32_t s_camTilt[MAXPLAYERS][2];  // and its height (q16), this tic and the last
static int8_t  s_camTarget[MAXPLAYERS];   // the Duke it turns round (-1: their own body; -2: none)
static int32_t s_camNameTic[MAXPLAYERS];  // the camera's name shows in the corner from this tic
static int8_t  s_testShot[MAXPLAYERS];    // sv_camshot: the cinematic camera's only kind of shot (tests)
static int32_t s_parked[MAXPLAYERS];  // joined after the first wave started: view stays black until they pay a life
static int32_t s_testOpen[MAXPLAYERS]; // sv_open: a pretend Open press (tests)
static int32_t s_autoRespawn[MAXPLAYERS];  // everybody down: this one comes back by itself (for a life)
static vec3_t  s_deathPos[MAXPLAYERS];
static int32_t s_playerKills[MAXPLAYERS];
static int32_t s_playerDeaths[MAXPLAYERS];      // the results screen's per player rows
static int32_t s_playerLivesFound[MAXPLAYERS];  // extra lives this player picked up
static int32_t s_playerBestStreak[MAXPLAYERS];  // MAX COMBO: the most kills in one of their streaks
static int32_t s_departedKills;  // kills of players who left: in s_kills, in no column, not BY ENEMIES

// The kill streak, a number at the top left of each player's view (Survival_HudStreak): their
// kills, each no more than SV_STREAK_SECONDS after the one before. On screen it counts up to them
// a step a tic; once the streak is over its last number stays SV_STREAK_LINGER_SECONDS more,
// fading out in its last tics. A kill while it is still there starts the next streak at once.
// It shows from the first kill.
#define SV_STREAK_SECONDS        2
#define SV_STREAK_LINGER_SECONDS 2
#define SV_STREAK_FADE_TICS      (SV_TICS / 5)
static int32_t s_streakKills[MAXPLAYERS];  // kills in the player's streak (0: none going)
static int32_t s_streakTic[MAXPLAYERS];    // ... the tic of the last one
static int32_t s_streakShown[MAXPLAYERS];  // the number on screen, counting up to s_streakKills
static int32_t s_streakStepTic[MAXPLAYERS];  // ... the tic it last went up (its pop)

static int32_t Sv_StreakOnScreen(int32_t const playerNum)
{
    return s_streakShown[playerNum] > 0
           && s_tic - s_streakTic[playerNum] <= (SV_STREAK_SECONDS + SV_STREAK_LINGER_SECONDS) * SV_TICS;
}

// The extra life: a lifebuoy with "+1" over it, on the map after waves 3, 6 and 9 (SV_LIFE_TILE).
static int32_t s_extraLifeSprite = -1;
static int32_t s_lifeLabel[2] = { -1, -1 };  // its "+" and "1"
static int32_t s_lifeSightUntil[SV_MAX_HUMANS];  // each player's mark on it shows until this tic (Survival_HudMarkers)
static int32_t s_extraLifePending;
static int32_t s_extraLivesTaken;

// Weapons dropped by dead players (the oldest go when there are too many).
#define SV_MAX_DROPPED 64
static int16_t s_dropped[SV_MAX_DROPPED];
static int16_t s_droppedTile[SV_MAX_DROPPED];
static int32_t s_droppedNext;

// A log line that would repeat every couple of seconds: once in that many seconds (a new game
// starts over).
static int32_t s_noSpotLogTic = INT32_MIN / 2;
static int32_t Sv_LogEvery(int32_t &lastTic, int32_t const seconds)
{
    if (s_tic - lastTic < seconds * SV_TICS && s_tic >= lastTic)
        return 0;
    lastTic = s_tic;
    return 1;
}

// Banner shown in the middle of every view. A new one waits until the current one has been up
// for 2 seconds ("urgent" ones replace at once). A few can wait in line; a banner may come with
// a sound played as it shows (the boss roar).
#define SV_BANNER_QUEUE 4
struct SvBanner_t
{
    char    line1[40];
    char    line2[40];
    int32_t seconds;
    int32_t sound;
    int32_t livesLine;  // line 2 is the lives left, as they are when it shows
    int32_t lifeMask;   // "PLAYER 2 USED A LIFE": who (a bit a player; Sv_LifeUsedBanner)
};
static SvBanner_t s_bannerQueue[SV_BANNER_QUEUE];
static int32_t    s_bannerQueued;
static char       s_banner1[40];
static char       s_banner2[40];
static int32_t    s_bannerLivesLine;
static int32_t    s_bannerLifeMask;
static int32_t    s_bannerUntil;
static int32_t    s_bannerStart;

static void Sv_ShowBanner(char const *const line1, char const *const line2, int32_t const seconds, int32_t const sound, int32_t const livesLine = 0,
                          int32_t const lifeMask = 0)
{
    Bstrncpyz(s_banner1, line1 ? line1 : "", sizeof(s_banner1));
    Bstrncpyz(s_banner2, line2 ? line2 : "", sizeof(s_banner2));
    s_bannerLivesLine = livesLine;
    s_bannerLifeMask = lifeMask;
    s_bannerStart = s_tic;
    s_bannerUntil = s_tic + seconds * SV_TICS;
    if (sound > 0)
        S_PlaySound(sound);
    SVLOG(2, "banner: %s / %s\n", s_banner1, livesLine ? "(lives)" : s_banner2);
}

static void Sv_Banner(char const *const line1, char const *const line2, int32_t const seconds, int32_t const urgent = 0, int32_t const sound = 0,
                      int32_t const livesLine = 0, int32_t const lifeMask = 0)
{
    if (urgent)
        s_bannerQueued = 0;
    else if (s_bannerQueued > 0 || (s_tic < s_bannerUntil && s_tic - s_bannerStart < 2 * SV_TICS))
    {
        if (s_bannerQueued == SV_BANNER_QUEUE)  // the oldest waiting one goes
        {
            memmove(&s_bannerQueue[0], &s_bannerQueue[1], sizeof(SvBanner_t) * (SV_BANNER_QUEUE - 1));
            --s_bannerQueued;
        }
        SvBanner_t &b = s_bannerQueue[s_bannerQueued++];
        Bstrncpyz(b.line1, line1 ? line1 : "", sizeof(b.line1));
        Bstrncpyz(b.line2, line2 ? line2 : "", sizeof(b.line2));
        b.seconds = seconds;
        b.sound = sound;
        b.livesLine = livesLine;
        b.lifeMask = lifeMask;
        return;
    }
    Sv_ShowBanner(line1, line2, seconds, sound, livesLine, lifeMask);
}

static void Sv_UpdateBanner(void)
{
    if (s_bannerQueued > 0 && (s_tic >= s_bannerUntil || s_tic - s_bannerStart >= 2 * SV_TICS))
    {
        SvBanner_t const b = s_bannerQueue[0];
        memmove(&s_bannerQueue[0], &s_bannerQueue[1], sizeof(SvBanner_t) * (SV_BANNER_QUEUE - 1));
        --s_bannerQueued;
        Sv_ShowBanner(b.line1, b.line2, b.seconds, b.sound, b.livesLine, b.lifeMask);
    }
}

// "PLAYER 4 USED A LIFE"; lives used close together share one banner: "P2 AND P4 USED A LIFE".
static void Sv_LifeBannerText(int32_t const mask, char *const out, int32_t const size)
{
    int32_t who[4], n = 0;
    for (int32_t p = 0; p < 4; ++p)
        if (mask & (1 << p))
            who[n++] = p + 1;
    if (n <= 1)
        Bsnprintf(out, size, "PLAYER %d USED A LIFE", n ? who[0] : 1);
    else if (n == 2)
        Bsnprintf(out, size, "P%d AND P%d USED A LIFE", who[0], who[1]);
    else if (n == 3)
        Bsnprintf(out, size, "P%d, P%d AND P%d USED A LIFE", who[0], who[1], who[2]);
    else
        Bstrncpyz(out, "ALL 4 PLAYERS USED A LIFE", size);
}

static void Sv_LifeUsedBanner(int32_t const playerNum)
{
    int32_t const bit = 1 << (playerNum & 3);
    // One showing: it names this player too, and stays up 2 s more.
    if (s_bannerLifeMask && s_tic < s_bannerUntil)
    {
        s_bannerLifeMask |= bit;
        Sv_LifeBannerText(s_bannerLifeMask, s_banner1, sizeof(s_banner1));
        s_bannerStart = s_tic;
        s_bannerUntil = max(s_bannerUntil, s_tic + 2 * SV_TICS);
        return;
    }
    for (int32_t q = 0; q < s_bannerQueued; ++q)
    {
        SvBanner_t &b = s_bannerQueue[q];
        if (b.lifeMask)
        {
            b.lifeMask |= bit;
            Sv_LifeBannerText(b.lifeMask, b.line1, sizeof(b.line1));
            return;
        }
    }
    char line1[40];
    Sv_LifeBannerText(bit, line1, sizeof(line1));
    Sv_Banner(line1, "", 2, 0, 0, 1, bit);
}

// Per player: the last tic an enemy was close or in view (arrows to the others appear after a while).
static int32_t s_enemyNearTic[MAXPLAYERS];

//////////////////////////////////////////////////////////////////////////////
// Players
//////////////////////////////////////////////////////////////////////////////

static inline int32_t Sv_HumanCount(void)
{
    return clamp<int32_t>(G_GetSplitScreenPlayerCount(), 1, SV_MAX_HUMANS);
}

// (The slots can have gaps: player 2 leaves, players 3 and 4 stay where they are.)
static inline int32_t Sv_PlayerValid(int32_t const playerNum)
{
    return (unsigned)playerNum < SV_MAX_HUMANS && G_IsSplitScreenPlayerActive(playerNum) && g_player[playerNum].ps != nullptr
           && (unsigned)g_player[playerNum].ps->i < MAXSPRITES;
}

// A player standing in that sector (-1: none).
static int32_t Sv_PlayerInSector(int32_t const sectNum)
{
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
        if (Sv_PlayerValid(p) && sprite[g_player[p].ps->i].sectnum == sectNum)
            return p;
    return -1;
}

// Players in the game (not waiting to enter): what waves, health and damage are sized for.
static int32_t Sv_ActiveHumanCount(void)
{
    int32_t n = 0;
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
        n += Sv_PlayerValid(p) && !s_parked[p];
    return clamp<int32_t>(n, 1, Sv_HumanCount());
}

static inline int32_t Sv_PlayerAlive(int32_t const playerNum);

// Swimming or diving.
static int32_t Sv_PlayerInWater(int32_t const playerNum)
{
    if (!Sv_PlayerAlive(playerNum))
        return 0;
    int32_t const sectNum = sprite[g_player[playerNum].ps->i].sectnum;
    return (unsigned)sectNum < (unsigned)numsectors
           && (sector[sectNum].lotag == ST_1_ABOVE_WATER || sector[sectNum].lotag == ST_2_UNDERWATER);
}

static inline int32_t Sv_PlayerAlive(int32_t const playerNum)
{
    if (!Sv_PlayerValid(playerNum))
        return 0;

    DukePlayer_t const *const ps = g_player[playerNum].ps;
    spritetype const *const   s  = &sprite[ps->i];
    return s->extra > 0 && ps->dead_flag == 0 && s->statnum != MAXSTATUS && (s->cstat & 32768) == 0;
}

static int32_t Sv_AlivePlayers(void)
{
    int32_t count = 0;
    for (int32_t i = 0; i < SV_MAX_HUMANS; ++i)
        count += Sv_PlayerAlive(i);
    return count;
}

//////////////////////////////////////////////////////////////////////////////
// Navigation: sector graph and flow fields
//////////////////////////////////////////////////////////////////////////////

struct SvClassInfo_t
{
    int32_t radius;   // clip distance used by A_MoveSprite
    int32_t halfW;    // half the width its widest member is drawn (the empty edges of its tile left out)
    int32_t halfH;    // half the sprite height (A_MoveSprite clips at the middle): the tallest member's, for headroom
    int32_t stepH;    // the shortest member's: the steps every member of the class can walk up
    int32_t hopH;     // how far its members rise to hop up a step too high to walk up (Sv_Hop; 0: they don't)
    int32_t jumpH;    // the highest ledge its members jump onto with their own jump (0: none)
    int32_t fly;
};

static SvClassInfo_t s_classInfo[SV_CLASSES];
static int32_t s_emperorHalfH;  // the Cycloid Emperor's; its clip distance is a full size boss's

// The highest ledge the jumpers' way leads up: a player's jump (3.7 m). The game's own jump lifts
// their feet about 2 m (11456: the move's damping, and at Survival's skill they take off only on its
// 4th tic), onto a ledge up to about 2.9 m. The jump up a ledge on their way takes off at once and
// harder (SV_JUMP_TAKEOFF): their feet rise about 3.3 m, onto ledges this high with room to spare.
#define SV_JUMP_RISE (83 << 8)

// The upward speed a jump up a ledge on their way takes off with (Sv_JumpUpLedge), for the game's
// jump, gravity and ceiling to carry on from.
#define SV_JUMP_TAKEOFF 640

// How far the walkers and jumpers rise to hop up a step a little too high to walk up (0.67 m): a
// trooper or a pig cop gets up 1.54 m that way.
#define SV_HOP_RISE (15 << 8)

// What a ledge the walkers climb up on each other's backs costs their way (Sv_ClimbLink): about
// 12 m more walking, so that they go that way only when there's no shorter one.
#define SV_CLIMB_COST (12 * SV_METER)

// Parts of the enemies' and items' scripts, found by their names in GAME.CON (Sv_FindScriptParts).
// 0: not there, or not what it is in the game's own script (a CON mod): that skill stays off.
static int32_t s_aiEnforcerJump, s_aiEnforcerWalk, s_aiEnforcerFlee, s_aiProtectorJump;
static int32_t s_aiTrooperJetpack, s_aiTrooperWalk, s_aiTrooperHide, s_moveItemTaken;
static int32_t s_aiBattlelordWalk, s_aiBattlelordRun, s_aiBattlelordShoot;
static int32_t s_actionPigLying, s_actionBossDead[3];

static int32_t Sv_ScriptLabel(char const *const name)
{
    int32_t const i = hash_find(&h_labels, name);
    return i >= 0 && labelcode[i] > 0 && labelcode[i] < g_scriptSize - 3 ? labelcode[i] : 0;
}

// An ai of the script with these movement flags (its action, move and flags, one after the other).
static int32_t Sv_ScriptAi(char const *const name, int32_t const flags)
{
    int32_t const ai = Sv_ScriptLabel(name);
    if (!ai || (apScript[ai + 2] & flags) != flags)
        return 0;
    for (int32_t k = 0; k < 2; ++k)
        if (apScript[ai + k] <= 0 || apScript[ai + k] >= g_scriptSize - ACTION_PARAM_COUNT)
            return 0;
    return ai;
}

static void Sv_FindScriptParts(void)
{
    int32_t const pigCop = Sv_ScriptLabel("PIGCOP");
    s_pigCopTile = pigCop > 0 && pigCop < MAXTILES && G_TileHasActor(pigCop) ? pigCop : PIGCOP;
    s_aiEnforcerJump   = Sv_ScriptAi("AILIZJUMPENEMY", jumptoplayer_bits);
    s_aiEnforcerWalk   = Sv_ScriptAi("AILIZGETENEMY", seekplayer);
    s_aiEnforcerFlee   = Sv_ScriptAi("AILIZFLEENEMY", fleeenemy);
    s_aiProtectorJump  = Sv_ScriptAi("AINEWBEASTJUMPENEMY", jumptoplayer_bits);
    s_aiTrooperJetpack = Sv_ScriptAi("AITROOPJETPACK", 0);
    s_aiTrooperWalk    = Sv_ScriptAi("AITROOPSEEKENEMY", seekplayer);
    s_aiTrooperHide    = Sv_ScriptAi("AITROOPHIDE", 0);
    s_aiBattlelordWalk  = Sv_ScriptAi("AIBOSS1SEEKENEMY", seekplayer);
    s_aiBattlelordRun   = Sv_ScriptAi("AIBOSS1RUNENEMY", face_player);
    s_aiBattlelordShoot = Sv_ScriptAi("AIBOSS1SHOOTENEMY", face_player);
    s_moveItemTaken    = Sv_ScriptLabel("RESPAWN_ACTOR_FLAG");
    s_actionPigLying    = Sv_ScriptLabel("APIGDIVESHOOT");
    s_actionBossDead[0] = Sv_ScriptLabel("ABOSS1DEAD");
    s_actionBossDead[1] = Sv_ScriptLabel("ABOSS2DEAD");
    s_actionBossDead[2] = Sv_ScriptLabel("ABOSS3DEAD");
    OSD_Printf("SV: script parts: Enforcer jump %d walk %d flee %d, Protector Drone jump %d, trooper jetpack %d walk %d cloak %d, taken items %d\n",
               s_aiEnforcerJump, s_aiEnforcerWalk, s_aiEnforcerFlee, s_aiProtectorJump, s_aiTrooperJetpack, s_aiTrooperWalk, s_aiTrooperHide, s_moveItemTaken);
}

// The ai of a kind's own jump (it jumps at random, or to dodge, toward the player it faces:
// jumptoplayer, then lands and walks on). 0: none.
static int32_t Sv_JumpAi(int32_t const kind)
{
    return kind == SVK_ENFORCER ? s_aiEnforcerJump : kind == SVK_PROTECTOR ? s_aiProtectorJump : 0;
}

static int16_t s_teleDest[MAXSECTORS];    // sector a transporter in this sector leads to
static int16_t s_waterSurface[MAXSECTORS]; // under water: the surface sector above it (SE7 water pair)
static vec2_t  s_waterOffset[MAXSECTORS];  // from the under water copy to the surface
static vec2_t  s_waterPoint[MAXSECTORS];   // a point of that surface (where the pair's sprite is)
static int32_t s_waterRootSect = -1;       // the flow search being made is rooted on this water surface
static int32_t s_lowRootSect = -1;         // ... or in a crawlspace too low for the class (they come to its way in)
static int32_t s_noClimbs;                 // the search being made leaves out the ledges walkers climb on an ally's back
static int16_t s_teleSprite[MAXSECTORS];  // that transporter
static int16_t s_leaf[64];                // the swinging doors: each stands inside the sector it opens into (s_islandOf)
static int32_t s_leafCount;
static int16_t s_islandOf[MAXSECTORS];    // a sector standing inside another one only (a rug, a platform): that one (-1: none)
static int16_t s_platformOf[MAXSECTORS];  // one of a few sectors side by side standing inside another one only: that one (-1: none)
static uint8_t s_steepPlatform[MAXSECTORS];  // ... with a step up from it to another of them a class doesn't walk up (bit per class)
static uint8_t s_tight[MAXSECTORS];       // no room anywhere in it for the middle of a walker or a jumper, or a flyer too (Sv_FindTightSectors)
#define SV_TIGHT_WALK 1
#define SV_TIGHT_FLY 2
static int32_t s_deckZ[MAXSECTORS];       // the top of a walkway of blocking flat sprites high over its floor (Sv_FindDecks); INT32_MIN: none
// Two corners of what stops a body (Sv_ClipsBody) closer than twice its clip distance along x and
// along y, with the sector's floor between them: clipmove grows each corner into a square box of
// that half size, the boxes meet, and nothing gets between them (Sv_FindPinches). Walls for
// walking straight (Sv_WalkClear), per class (walkers' sizes) and sector.
struct SvPinch_t { vec2_t a, b; };
#define SV_MAX_PINCHES 8192
static SvPinch_t s_pinch[SV_MAX_PINCHES];
static int32_t   s_pinchFirst[SV_CLASSES][MAXSECTORS];
static uint8_t   s_pinchCount[SV_CLASSES][MAXSECTORS];
// A bit per class (as for the pinches): a drop off this red wall, back up too high for the body to
// walk, into a strip too narrow for it all along the wall (Sv_FindDropPockets, Sv_EdgePassable).
static uint8_t s_dropPocket[MAXWALLS];
static int16_t s_deckGroup[MAXSECTORS];   // ... the walkway it is part of (-1: none)
#define SV_MAX_DECK_WALLS 256
static int16_t s_deckWall[SV_MAX_DECK_WALLS];  // openings of those sectors onto a floor level with the walkway: who comes in there lands on it
static int16_t s_deckWallSect[SV_MAX_DECK_WALLS];
static int32_t s_deckWallCount;
static uint8_t s_onDeckWall[MAXWALLS];    // 1: one of them
#define SV_MAX_DECK_SECTS 256
static int16_t s_deckSect[SV_MAX_DECK_SECTS];  // the sectors with a walkway
static int32_t s_deckSectCount;
static int16_t s_deckIndex[MAXSECTORS];   // ... a sector's place in that list (-1: none)
static int32_t s_deckDist[SV_MAX_DECK_WALLS][SV_MAX_DECK_WALLS];  // from opening to opening along the walkway (Sv_DeckDists; INT32_MAX: none)

// Feet at z in this sector: up on its walkway (Sv_FindDecks)?
static inline int32_t Sv_OnDeck(int32_t const sectNum, int32_t const z)
{
    return (unsigned)sectNum < (unsigned)numsectors && s_deckZ[sectNum] != INT32_MIN && z <= s_deckZ[sectNum] + 1024;
}

static inline int32_t Sv_PlayerOnDeck(int32_t const p)
{
    DukePlayer_t const *const ps = g_player[p].ps;
    return Sv_OnDeck(sprite[ps->i].sectnum, sprite[ps->i].z);
}

// The way through this opening (s_flowNext) goes up onto a walkway. It goes on along the walkway
// (Sv_FlowRelax), but the sector's own s_flowNext is the way from its floor below: whoever follows
// the way sector by sector stops there (else it goes round in a loop: Mall's markers said 1800 m).
static inline int32_t Sv_OntoDeck(int32_t const cls, int32_t const wallNum)
{
    int32_t const back = wall[wallNum].nextwall;
    return !s_classInfo[cls].fly && (unsigned)back < (unsigned)numwalls && s_onDeckWall[back];
}

static uint8_t s_hazard[MAXSECTORS];
static int32_t s_doorNextTic[MAXSECTORS]; // enemies don't operate the same door again before this

static int16_t s_wallPenalty[SV_CLASSES][MAXWALLS];  // openings enemies got stuck at
static int32_t s_penaltyEpoch;                       // changes whenever a penalty does
static int32_t s_sectPenaltyTic[MAXSECTORS];         // an opening of this sector got one then

static int32_t s_flowCost[SV_MAX_HUMANS][SV_CLASSES][MAXSECTORS];
static int16_t s_flowNext[SV_MAX_HUMANS][SV_CLASSES][MAXSECTORS];  // wall to go through; <= -2: transporter -(n+2); -1: none
static int16_t s_flowRoot[SV_MAX_HUMANS][SV_CLASSES];
static int32_t s_flowTic[SV_MAX_HUMANS][SV_CLASSES];
static int32_t s_flowValid[SV_MAX_HUMANS][SV_CLASSES];
static uint8_t s_flowLowRoot[SV_MAX_HUMANS][SV_CLASSES];  // that player is in a crawlspace this class can't get into
static int32_t s_dryTic[SV_MAX_HUMANS];     // last tic each player was out of the water and out of a crawlspace
static uint8_t s_outOfReach[SV_MAX_HUMANS]; // in there for a minute while another player is out: walkers stop waiting (Sv_UpdateFlowFields)
static int32_t s_classUsed[SV_CLASSES];  // enemies of this class alive or coming
// Where an enemy cut off from every player waits (Sv_BuildWaitField): for each sector, the way
// through its own part of the map to where it gets nearest a player.
static int32_t s_waitCost[SV_CLASSES][MAXSECTORS];
static int16_t s_waitNext[SV_CLASSES][MAXSECTORS];  // wall to go through; -1: it waits in this sector
static int32_t s_waitTic[SV_CLASSES];
static uint8_t s_waitValid[SV_CLASSES];
static uint8_t s_waitUsed[SV_CLASSES];  // an enemy of this class has no way to any player
static int32_t s_flowSearches;

static vec2_t s_searchEntry[MAXSECTORS];
static uint8_t s_searchClosed[MAXSECTORS];

struct SvHeapNode_t
{
    int32_t cost;
    int16_t sect;
};

static SvHeapNode_t s_heap[MAXWALLS + MAXSECTORS];
static int32_t      s_heapSize;

static void SvHeap_Push(int32_t const cost, int16_t const sect)
{
    if (s_heapSize >= (int32_t)ARRAY_SIZE(s_heap))
        return;

    int32_t i = s_heapSize++;
    while (i > 0)
    {
        int32_t const parent = (i - 1) >> 1;
        if (s_heap[parent].cost <= cost)
            break;
        s_heap[i] = s_heap[parent];
        i = parent;
    }
    s_heap[i].cost = cost;
    s_heap[i].sect = sect;
}

static SvHeapNode_t SvHeap_Pop(void)
{
    SvHeapNode_t const top  = s_heap[0];
    SvHeapNode_t const last = s_heap[--s_heapSize];

    int32_t i = 0;
    for (;;)
    {
        int32_t child = 2 * i + 1;
        if (child >= s_heapSize)
            break;
        if (child + 1 < s_heapSize && s_heap[child + 1].cost < s_heap[child].cost)
            ++child;
        if (s_heap[child].cost >= last.cost)
            break;
        s_heap[i] = s_heap[child];
        i = child;
    }
    if (s_heapSize > 0)
        s_heap[i] = last;

    return top;
}

static inline int32_t Sv_IsDoorLotag(int32_t const lotag)
{
    switch (lotag & 0xff)
    {
        case ST_9_SLIDING_ST_DOOR:
        case ST_20_CEILING_DOOR:
        case ST_21_FLOOR_DOOR:
        case ST_22_SPLITTING_DOOR:
        case ST_23_SWINGING_DOOR:
        case ST_25_SLIDING_DOOR:
        case ST_26_SPLITTING_ST_DOOR:
        case ST_29_TEETH_DOOR:
            return 1;
    }
    return 0;
}

// A door enemies may open themselves: an up/down door that is not locked.
static int32_t Sv_DoorEnemyOpenable(int32_t const sectNum)
{
    int32_t const lotag = sector[sectNum].lotag;
    if (lotag & (16384 | 32768))
        return 0;

    switch (lotag & 0xff)
    {
        case ST_20_CEILING_DOOR:
        case ST_21_FLOOR_DOOR:
        case ST_22_SPLITTING_DOOR:
            break;
        default:
            return 0;
    }

    for (int32_t SPRITES_OF_SECT(sectNum, j))
        if (sprite[j].picnum == LOCKSWITCH1)
            return 0;

    return 1;
}

static int32_t Sv_SectorIsHazard(int32_t const sectNum)
{
    sectortype const *const sec = &sector[sectNum];

    switch (tileGetMapping(sec->floorpicnum))
    {
        case HURTRAIL__:
        case FLOORSLIME__:
        case FLOORPLASMA__:
            return 1;
    }

    if (sec->floorpicnum == PURPLELAVA || sec->ceilingpicnum == PURPLELAVA)
        return 1;

    if (G_CheckForSpaceFloor(sectNum) || G_CheckForSpaceCeiling(sectNum))
        return 1;

    return 0;
}

static inline vec2_t Sv_WallMid(int32_t const wallNum)
{
    walltype const *const w = &wall[wallNum];
    vec2_t const mid = { (w->x + wall[w->point2].x) >> 1, (w->y + wall[w->point2].y) >> 1 };
    return mid;
}

// The floor a body of this class stands on against this wall of sectNum, a step back from its middle
// (clipmove stops it about its clip distance off the wall and tests the step from its middle there,
// cliptestsector): on a floor sloping up to the wall that is lower than at the wall. Mall's shop 92:
// the display stand's ramp ends 0.80 m under its top, 0.96 m where a pig cop stops.
static int32_t Sv_FootFloor(int32_t const cls, int32_t const sectNum, int32_t const wallNum)
{
    vec2_t const mid = Sv_WallMid(wallNum);
    int32_t const floorZ = getflorzofslope(sectNum, mid.x, mid.y);
    if (!(sector[sectNum].floorstat & 2))
        return floorZ;  // (a flat floor: as high where it stands; no inside() for every wall of every walk test)
    walltype const *const w = &wall[wallNum];
    int32_t const dx = wall[w->point2].x - w->x, dy = wall[w->point2].y - w->y;
    int32_t const len = max<int32_t>(1, FindDistance2D(dx, dy));
    // (Nearer the wall in a sector narrower than that: 92's ramp is 224 deep.)
    for (int32_t back = s_classInfo[cls].radius + 64; back >= 64; back >>= 1)
    {
        vec2_t const d = { (int32_t)((int64_t)dy * back / len), -(int32_t)((int64_t)dx * back / len) };
        vec2_t stand = { mid.x + d.x, mid.y + d.y };
        if (inside(stand.x, stand.y, sectNum) != 1)
            stand = { mid.x - d.x, mid.y - d.y };
        if (inside(stand.x, stand.y, sectNum) == 1)
            return max(floorZ, getflorzofslope(sectNum, stand.x, stand.y));
    }
    return floorZ;
}

static int32_t Sv_PrevWall(int32_t const sectNum, int32_t const wallNum)
{
    int32_t prev = wallNum - 1;
    if (prev < sector[sectNum].wallptr || wall[prev].point2 != wallNum)
    {
        prev = wallNum;
        int32_t guard = 0;
        while (wall[prev].point2 != wallNum && ++guard < 4096)
            prev = wall[prev].point2;
    }
    return prev;
}

static int32_t Sv_OpeningBlocked(int32_t const cls, int32_t const fromSect, int32_t const wallNum);
static int32_t Sv_RoomBlocked(int32_t cls, int32_t sectNum);

// How far a point is from a wall, measured as clipmove does: it grows a wall by a square box (its
// clip distance along x and along y), so this is the largest of the two, not a straight line.
static double Sv_BoxDist(int32_t const px, int32_t const py, int32_t const wallNum)
{
    walltype const *const a = &wall[wallNum], *const b = &wall[a->point2];
    double const dx = b->x - a->x, dy = b->y - a->y, ex = px - a->x, ey = py - a->y;
    double ts[6] = { 0, 1 };
    int32_t n = 2;
    if (dx != 0) ts[n++] = ex / dx;
    if (dy != 0) ts[n++] = ey / dy;
    if (dx != dy) ts[n++] = (ex - ey) / (dx - dy);
    if (dx != -dy) ts[n++] = (ex + ey) / (dx + dy);
    double best = 1e30;
    for (int32_t i = 0; i < n; ++i)
    {
        double const t = clamp(ts[i], 0.0, 1.0);
        best = min(best, max(fabs(ex - t * dx), fabs(ey - t * dy)));
    }
    return best;
}

// Room for a jump up a ledge, a jumper's width and a bit from the lip on each side. Behind it,
// the floor it takes off from (not the top of a crate: Piracy's 42). In front, room to stand
// where the ledge goes on (its own floor, sloped or not: Stadium's stands), or a floor it walks
// onto or drops to (over a low wall: Hollywood Holocaust's 141), not a higher one (past the top
// of a post: Piracy's 106).
static int32_t Sv_JumpLanding(int32_t const wallNum, int32_t const fromSect, int32_t const fromFloor, int32_t const toSect,
                              int32_t const toFloor, SvClassInfo_t const &ci)
{
    int32_t const halfH = ci.halfH, radius = ci.radius;
    walltype const *const w = &wall[wallNum];
    int32_t const dx = wall[w->point2].x - w->x, dy = wall[w->point2].y - w->y;
    int32_t const len = FindDistance2D(dx, dy);
    if (len <= 0)
        return 0;

    // (The sector a wall belongs to is on its right: the next one on its left.)
    vec2_t const mid = Sv_WallMid(wallNum);
    int32_t nx = (int32_t)((int64_t)dy * 1024 / len), ny = (int32_t)((int64_t)-dx * 1024 / len);
    if (inside(mid.x + (nx >> 6), mid.y + (ny >> 6), toSect) != 1)
        nx = -nx, ny = -ny;
    int32_t const dist = 2 * radius + 64;

    int32_t const bx = mid.x - nx * dist / 1024, by = mid.y - ny * dist / 1024;
    int16_t back = fromSect;
    updatesector(bx, by, &back);
    if (back < 0 || (back != fromSect && klabs(getflorzofslope(back, bx, by) - fromFloor) > 1024))
        return 0;

    int32_t const px = mid.x + nx * dist / 1024, py = mid.y + ny * dist / 1024;
    int16_t sect = toSect;
    updatesector(px, py, &sect);
    if (sect < 0)
        return 0;
    int32_t const floorZ = getflorzofslope(sect, px, py);
    if (floorZ - getceilzofslope(sect, px, py) < 2 * halfH)
        return 0;
    return sect == toSect || floorZ >= toFloor - max(1024, ci.stepH - 1280);
}

// A ledge the class jumps onto (Enforcers, Protector Drones) through this red wall of fromSect:
// too high to walk up, no higher than their jump, room to stand on it, and somewhere to land
// (Sv_JumpLanding). Their jump can't take their feet within 66<<8 of the ceiling while they rise
// (VM_Move): room for that above the jump and over the ledge. Not a door, nor the way in of a
// crawlspace (no room to stand). Sv_EdgePassable's tests.
static int32_t Sv_JumpLink(int32_t const cls, int32_t const fromSect, int32_t const wallNum)
{
    SvClassInfo_t const &ci = s_classInfo[cls];
    int32_t const toSect = wall[wallNum].nextsector;
    if (ci.fly || ci.jumpH <= 0 || (unsigned)toSect >= (unsigned)numsectors || Sv_IsDoorLotag(sector[toSect].lotag))
        return 0;

    vec2_t const mid = Sv_WallMid(wallNum);
    int32_t const fromFloor = getflorzofslope(fromSect, mid.x, mid.y);
    int32_t const fromCeil  = getceilzofslope(fromSect, mid.x, mid.y);
    int32_t const toFloor   = getflorzofslope(toSect, mid.x, mid.y);
    int32_t const toCeil    = getceilzofslope(toSect, mid.x, mid.y);
    int32_t const margin    = 256;
    int32_t const midZ      = fromFloor - ci.halfH;
    int32_t const toGap     = toFloor - toCeil;
    int32_t const jumpRoom  = (66 << 8) + 512;

    int32_t const tooHigh = toFloor < fromFloor - ci.stepH + 1024 + margin;
    int32_t const noRoom  = (toCeil > midZ - 1024 - margin) || (toGap < ci.halfH + 1024 + margin);
    return tooHigh && !noRoom && fromFloor - toFloor <= ci.jumpH && toGap >= jumpRoom && fromCeil + jumpRoom <= toFloor
           && Sv_JumpLanding(wallNum, fromSect, fromFloor, toSect, toFloor, ci);
}

// How far an enemy whose middle is h above its feet rises to hop up a step this high: until its
// middle (where A_MoveSprite clips it, 1024 up and down) is 512 over the step's top, at most hopH.
static int32_t Sv_HopRise(int32_t const step, int32_t const h, int32_t const hopH)
{
    return clamp(step - h + 1024 + 512, 0, hopH);
}

// The floor a hop up through this red wall at p (on it) lands its body on: the one behind it, or a
// higher one next to that within a body's width (it clips there too). Mall's stage 704 is a rim 32
// wide round 705, 0.09 m higher: hops that only cleared the rim left the pig cops at the lip; 606
// is a rim 8 wide round a block 2.3 m high.
static int32_t Sv_HopFloor(int32_t const cls, int32_t const wallNum, vec2_t const p)
{
    walltype const *const w = &wall[wallNum];
    int32_t const toSect = w->nextsector, fromSect = sectorofwall(wallNum);
    int32_t floorZ = getflorzofslope(toSect, p.x, p.y);
    int32_t const dx = wall[w->point2].x - w->x, dy = wall[w->point2].y - w->y;
    int32_t const len = max<int32_t>(1, FindDistance2D(dx, dy)), r = s_classInfo[cls].radius;
    vec2_t const mid = Sv_WallMid(wallNum);
    // (Away from its own sector: 606's rim is narrower than a step off the wall.)
    int32_t const t = inside(mid.x + (int32_t)((int64_t)dy * 16 / len), mid.y - (int32_t)((int64_t)dx * 16 / len), fromSect) == 1 ? -1 : 1;
    vec2_t const q = { p.x + (int32_t)((int64_t)dy * r * t / len), p.y - (int32_t)((int64_t)dx * r * t / len) };
    for (int32_t k = sector[toSect].wallptr, end = k + sector[toSect].wallnum; k < end; ++k)
    {
        int32_t const n = wall[k].nextsector;
        if ((unsigned)n < (unsigned)numsectors && n != fromSect && inside(q.x, q.y, n) == 1)
            floorZ = min(floorZ, getflorzofslope(n, q.x, q.y));
    }
    return floorZ;
}

// A step up through this red wall of fromSect that the class hops up (Sv_Hop: Mall 674's 1.16 m
// into 704, Castle 216's 1.07 m into 63): too high to walk up, no higher than its step and its hop,
// room up there for the tallest of them (as for a step they walk up), and under the lower ceiling
// at the lip, room for the head of the shortest of them, which rises the most, at the top of its
// hop. Not a door, nor the way into a crawlspace. Sv_EdgePassable's tests.
static int32_t Sv_HopLink(int32_t const cls, int32_t const fromSect, int32_t const wallNum)
{
    SvClassInfo_t const &ci = s_classInfo[cls];
    int32_t const toSect = wall[wallNum].nextsector;
    if (ci.fly || ci.hopH <= 0 || (unsigned)toSect >= (unsigned)numsectors || Sv_IsDoorLotag(sector[toSect].lotag))
        return 0;

    vec2_t const mid = Sv_WallMid(wallNum);
    int32_t const fromFloor = getflorzofslope(fromSect, mid.x, mid.y);
    int32_t const footFloor = Sv_FootFloor(cls, fromSect, wallNum);  // (the step: from where it stands)
    int32_t const fromCeil  = getceilzofslope(fromSect, mid.x, mid.y);
    int32_t const toFloor   = getflorzofslope(toSect, mid.x, mid.y);
    int32_t const toCeil    = getceilzofslope(toSect, mid.x, mid.y);
    int32_t const margin    = 256;
    int32_t const midZ      = fromFloor - ci.halfH;
    int32_t const toGap     = toFloor - toCeil;

    int32_t const tooHigh = toFloor < footFloor - ci.stepH + 1024 + margin;
    int32_t const noRoom  = (toCeil > midZ - 1024 - margin) || (toGap < ci.halfH + 1024 + margin);
    int32_t const reach   = footFloor - ci.stepH - ci.hopH + 1024 + margin;  // (the highest floor it hops onto)
    // (Where its body lands: looked for past a rim it might hop onto only, as it is never lower than the rim.)
    int32_t const land    = tooHigh && !noRoom && toFloor >= reach ? Sv_HopFloor(cls, wallNum, mid) : toFloor;
    int32_t const rise    = Sv_HopRise(footFloor - land, ci.stepH, ci.hopH);
    return tooHigh && !noRoom && land >= reach
           && max(fromCeil, toCeil) <= fromFloor - 2 * ci.stepH - rise - 512;
}

// How far a walker whose middle is h above its feet rises to climb up a ledge this high beside an
// ally whose head is allyTop above its feet (Sv_Climb): until its middle (where A_MoveSprite clips
// it, 1024 up and down) is 512 over the ledge's top and 256 over the ally's head, so that it moves
// over both.
static int32_t Sv_ClimbRise(int32_t const ledge, int32_t const h, int32_t const allyTop)
{
    return max(ledge - h + 1024 + 512, allyTop - h + 1024 + 256);
}

// The floor of sectNum under the middle of a body of this radius standing against its wall
// wallNum (its radius and a bit back from the wall's middle; the wall's own floor if that is not in
// sectNum). On a sloped floor it is not the floor at the wall.
static int32_t Sv_StandFloor(int32_t const sectNum, int32_t const wallNum, int32_t const radius)
{
    vec2_t const mid = Sv_WallMid(wallNum);
    if (!(sector[sectNum].floorstat & 2))
        return getflorzofslope(sectNum, mid.x, mid.y);  // (a flat one is as high everywhere: no need to look for where it stands, which costs)
    walltype const *const w = &wall[wallNum];
    int32_t const dx = wall[w->point2].x - w->x, dy = wall[w->point2].y - w->y;
    int32_t const len = max<int32_t>(1, FindDistance2D(dx, dy)), back = radius + 64;
    vec2_t stand = { mid.x + (int32_t)((int64_t)dy * back / len), mid.y - (int32_t)((int64_t)dx * back / len) };
    if (inside(stand.x, stand.y, sectNum) != 1)
        stand = { mid.x - (int32_t)((int64_t)dy * back / len), mid.y + (int32_t)((int64_t)dx * back / len) };
    if (inside(stand.x, stand.y, sectNum) != 1)
        stand = mid;
    return getflorzofslope(sectNum, stand.x, stand.y);
}

// A ledge up through this red wall of fromSect that the walkers climb up on each other's backs
// (Sv_Climb): above their hop, and no higher than a trooper or a pig cop gets with its feet on the
// head of another as tall (Trooper on Trooper: about 3.1 m). Room for the climber's head up there
// at the foot and the lip (about 4.5 m), room to stand on top for the tallest of the class, and
// somewhere to land past the lip (Sv_JumpLanding). Not a door. Sv_EdgePassable's tests.
static int32_t Sv_ClimbLink(int32_t const cls, int32_t const fromSect, int32_t const wallNum)
{
    SvClassInfo_t const &ci = s_classInfo[cls];
    int32_t const toSect = wall[wallNum].nextsector;
    if (cls != SV_CLASS_WALK || ci.hopH <= 0 || (unsigned)toSect >= (unsigned)numsectors || Sv_IsDoorLotag(sector[toSect].lotag))
        return 0;

    // Measured where they stand, against the wall: on a sloped floor that can be lower than at the wall.
    vec2_t const mid = Sv_WallMid(wallNum);
    int32_t const fromFloor = max(getflorzofslope(fromSect, mid.x, mid.y), Sv_StandFloor(fromSect, wallNum, ci.radius));
    int32_t const fromCeil  = getceilzofslope(fromSect, mid.x, mid.y);
    int32_t const toFloor   = getflorzofslope(toSect, mid.x, mid.y);
    int32_t const toCeil    = getceilzofslope(toSect, mid.x, mid.y);
    int32_t const margin    = 256;
    int32_t const h         = ci.stepH;  // (a trooper's or a pig cop's middle: on another of its height)
    int32_t const ledge     = fromFloor - toFloor;
    int32_t const rise      = Sv_ClimbRise(ledge, h, 2 * h);

    return ledge > ci.stepH + ci.hopH - 1024 - margin && rise <= 2 * h + 512 - margin
           && max(fromCeil, toCeil) <= fromFloor - rise - 2 * h - 512 && toFloor - toCeil >= ci.halfH + 1024 + margin
           && Sv_JumpLanding(wallNum, fromSect, fromFloor, toSect, toFloor, ci);
}

// Can an enemy of this class go from fromSect through its red wall wallNum? Adds the cost of
// the step (doors, hazards, learned penalties) to *pPenalty.
static int32_t Sv_EdgePassable(int32_t const cls, int32_t const fromSect, int32_t const wallNum, int32_t *const pPenalty)
{
    walltype const *const w = &wall[wallNum];
    int32_t const toSect = w->nextsector;
    SvClassInfo_t const &ci = s_classInfo[cls];

    *pPenalty = s_wallPenalty[cls][wallNum];

    if ((unsigned)toSect >= (unsigned)numsectors)
        return 0;

    if (w->cstat & 1)
        return 0;

    if (!Arena_SectorAllowed(toSect))  // Hollywood Holocaust / Gun Crazy: outside the arena
        return 0;

    sectortype const *const to = &sector[toSect];
    sectortype const *const from = &sector[fromSect];

    // Water: walkers keep out of water surfaces and nobody goes under water.
    if (to->lotag == ST_2_UNDERWATER || from->lotag == ST_2_UNDERWATER)
        return 0;
    if (to->lotag == ST_1_ABOVE_WATER && !ci.fly && toSect != s_waterRootSect)
        return 0;  // (walkers go to the edge of the water a player is in: they stop there)

    // No room for its middle in there (Sv_FindTightSectors; flyers are as wide), but in the one
    // the player is in: they come to its way in, as to a crawlspace (s_lowRootSect).
    if ((s_tight[toSect] & (ci.fly ? SV_TIGHT_FLY : SV_TIGHT_WALK)) && cls != SV_CLASS_BIG && toSect != s_lowRootSect)
        return 0;

    int32_t const toDoor = Sv_IsDoorLotag(to->lotag);

    // Width: an opening made of a single short red wall between solid walls is too narrow. The
    // solid walls at its ends may be on either side of it: the walls of the sector behind count
    // too (Noctis' tunnel 11, no wider than its mouth in the hole 16 above it). So is a longer one
    // where the solid wall at one end comes nearer the corner at the other end than the body is
    // wide, as clipmove measures it (Sv_BoxDist): Castle's hall 112 narrows toward its way out 749
    // (1492 long) to 826 between the corner at 15360,24576 and the wall 750, and its way out 979
    // into 155 to 999 between the corner at 15360,13824 and the wall 996, where a full size boss
    // needs 1024: it went round in circles between them.
    if (!toDoor && !Sv_IsDoorLotag(from->lotag))
    {
        int32_t const wallLen = FindDistance2D(wall[w->point2].x - w->x, wall[w->point2].y - w->y);
        int32_t const back = w->nextwall;
        // (The solid walls at its start A and at its end B, on this side and behind; -1: none.)
        auto solid = [](int32_t const k) { return k >= 0 && wall[k].nextsector < 0 ? k : -1; };
        int32_t const a1 = solid(Sv_PrevWall(fromSect, wallNum)), a2 = solid(back >= 0 ? wall[back].point2 : -1);
        int32_t const b1 = solid(w->point2), b2 = solid(back >= 0 ? Sv_PrevWall(toSect, back) : -1);
        int32_t const jambA = a1 >= 0 || a2 >= 0, jambB = b1 >= 0 || b2 >= 0;
        if (wallLen < 2 * ci.radius + 48)
        {
            if (jambA && jambB)
                return 0;
            *pPenalty += 256;
        }
        else if (jambA && jambB)
        {
            auto nearer = [&](walltype const *const p, int32_t const k) { return k >= 0 && Sv_BoxDist(p->x, p->y, k) < 2 * ci.radius; };
            walltype const *const b = &wall[w->point2];
            if (nearer(w, b1) || nearer(w, b2) || nearer(b, a1) || nearer(b, a2))
                return 0;
        }
    }

    vec2_t const mid = Sv_WallMid(wallNum);
    int32_t const fromFloor = getflorzofslope(fromSect, mid.x, mid.y);
    int32_t const fromCeil  = getceilzofslope(fromSect, mid.x, mid.y);
    int32_t const toFloor   = getflorzofslope(toSect, mid.x, mid.y);
    int32_t const toCeil    = getceilzofslope(toSect, mid.x, mid.y);
    int32_t const margin    = 256;

    if (ci.fly)
    {
        int32_t const gap = min(fromFloor, toFloor) - max(fromCeil, toCeil);
        if (gap < 2 * ci.halfH + margin)
        {
            if (toDoor && Sv_DoorEnemyOpenable(toSect))
                *pPenalty += 768;
            else if (toSect == s_lowRootSect)
                *pPenalty += 512;
            else
                return 0;
        }
    }
    else
    {
        // A_MoveSprite clips at the middle of the sprite, 4 units up and down. A step is as high
        // as the shortest member of the class walks up (a taller one would lead the others up
        // steps they can't climb); the room above it is the tallest one's. The step from where it
        // stands against the wall (Sv_FootFloor). A full size boss is so wide that on a steep ramp
        // its middle stands much lower or higher than the floor at the wall: both are measured at
        // the worse of the two (Sv_StandFloor). Noctis' pit 13: up into 14 the lip is 2.8 m at the
        // wall, 4.3 m for it; down into the tunnel 9 its middle is above the tunnel's ceiling.
        int32_t const standFloor = cls == SV_CLASS_BIG ? Sv_StandFloor(fromSect, wallNum, ci.radius) : fromFloor;
        int32_t const midZ = min(fromFloor, standFloor) - ci.halfH;
        int32_t const stepZ = max(Sv_FootFloor(cls, fromSect, wallNum), standFloor) - ci.stepH;
        int32_t const toGap = toFloor - toCeil;
        int32_t const tooHigh = toFloor < stepZ + 1024 + margin;
        int32_t const noRoom = (toCeil > midZ - 1024 - margin) || (toGap < ci.halfH + 1024 + margin);

        if (tooHigh || noRoom)
        {
            // A closed door: the floor of a ceiling door is low enough to walk on once it opens.
            if (toDoor && Sv_DoorEnemyOpenable(toSect) && !tooHigh)
                *pPenalty += 768;
            else if (toSect == s_lowRootSect)
                *pPenalty += 512;  // (the way in of the crawlspace the player is in: they stop there)
            else if (Sv_HopLink(cls, fromSect, wallNum) || Sv_JumpLink(cls, fromSect, wallNum))
                *pPenalty += 384;
            else if (!s_noClimbs && Sv_ClimbLink(cls, fromSect, wallNum))
                *pPenalty += SV_CLIMB_COST;  // (one alone at its foot waits there and fights)
            else
                return 0;
        }

        if (toFloor - fromFloor > (64 << 8))
            *pPenalty += 1024;  // a long drop: fine, but not the first choice

        // A drop into a strip too narrow for the body, with no way back up (Sv_FindDropPockets).
        if (s_dropPocket[wallNum] >> cls & 1)
            return 0;

        // Posts or crates standing across the opening (Piracy's balcony, sector 117) leave
        // no way through it for this body (into the room the player is in: they come to its way in).
        if (toSect != s_lowRootSect && Sv_OpeningBlocked(cls, fromSect, wallNum))
            return 0;

        // The edge of the water a player swims in: only from a low shore (a ledge high above it
        // is no place to wait), and the higher, the less wanted.
        if (to->lotag == ST_1_ABOVE_WATER && toSect == s_waterRootSect)
        {
            int32_t const drop = toFloor - fromFloor;
            if (drop > (6 * SV_METER) << 4)
                return 0;
            if (drop > 0)
                *pPenalty += drop >> 3;  // twice the drop, in map units
        }
    }

    if (s_hazard[toSect])
        *pPenalty += 16384;

    return 1;
}

static inline int32_t Sv_ReachIsLift(int32_t const lotag)
{
    switch (lotag & 0xff)
    {
        case ST_15_WARP_ELEVATOR:
        case ST_16_PLATFORM_DOWN:
        case ST_17_PLATFORM_UP:
        case ST_18_ELEVATOR_DOWN:
        case ST_19_ELEVATOR_UP:
            return 1;
    }
    return 0;
}

// The climb a player needs to go from fromSect through its red wall w: 0 a walk (step 20<<8), 1 a
// bot's jump (40<<8), 2 a player's jump (about 21406: the jump plus the step, see ARENA_SPEC), 3 a
// jetpack; -1: no way (the bots' rules, DukeMatch's Nav_EdgePassable). Doors and lifts pass at any
// height (players work them), but a door Survival keeps shut (arena.cpp) is a wall.
static int32_t Sv_ReachPlayerStep(int32_t const fromSect, int32_t const w)
{
    walltype const *const wl = &wall[w];
    int32_t const toSect = wl->nextsector;
    if ((unsigned)toSect >= (unsigned)numsectors || (wl->cstat & 1) || !Arena_SectorAllowed(toSect) || !Arena_SectorAllowed(fromSect))
        return -1;
    int32_t const len = FindDistance2D(wall[wl->point2].x - wl->x, wall[wl->point2].y - wl->y);
    if (len < 96)
        return -1;
    if (len < 340)
    {
        int32_t const prev = Sv_PrevWall(fromSect, w);
        if (wall[prev].nextsector < 0 && wall[wl->point2].nextsector < 0)
            return -1;
    }
    int32_t const toLotag = sector[toSect].lotag, fromLotag = sector[fromSect].lotag;
    if ((toLotag == ST_2_UNDERWATER) != (fromLotag == ST_2_UNDERWATER))
        return -1;
    vec2_t const mid = Sv_WallMid(w);
    int32_t const fromFloor = getflorzofslope(fromSect, mid.x, mid.y), fromCeil = getceilzofslope(fromSect, mid.x, mid.y);
    int32_t const toFloor = getflorzofslope(toSect, mid.x, mid.y), toCeil = getceilzofslope(toSect, mid.x, mid.y);
    int32_t const gap = min(fromFloor, toFloor) - max(fromCeil, toCeil);
    int32_t const lift = Sv_ReachIsLift(toLotag) || Sv_ReachIsLift(fromLotag);
    if (gap < (26 << 8))
    {
        if (Sv_IsDoorLotag(toLotag) || Sv_IsDoorLotag(fromLotag) || lift)
            return 0;  // (a closed door, into it or out of it)
        return -1;
    }
    int32_t const up = fromFloor - toFloor;
    if (up <= (20 << 8) || lift)
        return 0;
    if (up <= (40 << 8))
        return 1;
    if (up <= 21406)
        return 2;
    return 3;
}

// The safety net's map (Sv_BuildPlayable, once a level). Playable: a player gets there from a start
// and back to one, walking or jumping (no jetpack). Can leave: an enemy of that class gets from
// there into a playable sector on its own (no leg-up: that needs an ally).
static uint8_t s_playable[MAXSECTORS];
static uint8_t s_canLeave[SV_CLASSES][MAXSECTORS];
static uint8_t s_walkOut[MAXSECTORS];  // a walker gets from there to a good player start on its own (no leg-up)
static uint8_t s_spawnPoor[MAXPLAYERS];  // a player start enemies hardly reach, or apart from the team's part (Sv_RateSpawns)

// A player flood from the starts (Sv_ReachPlayerStep up to a player's jump, arena sectors only):
// every sector a player gets to, or with reverse every sector a player gets back to a start from.
// The map's stacked-room links the way they lead, and the water's surface both ways: players dive
// and swim, so enemies under water wait for a diver (they are not lost).
static void Sv_PlayerFlood(uint8_t *const r, int32_t const reverse)
{
    static int16_t queue[MAXSECTORS];
    int32_t head = 0, tail = 0;
    auto join = [&](int32_t const sect) {
        if ((unsigned)sect < (unsigned)numsectors && !r[sect] && Arena_SectorAllowed(sect))
            r[sect] = 1, queue[tail++] = (int16_t)sect;
    };
    Bmemset(r, 0, MAXSECTORS);
    for (int32_t k = 0; k < g_playerSpawnCnt; ++k)
        join(g_playerSpawnPoints[k].sect);
    while (head < tail)
    {
        int32_t const sect = queue[head++];
        for (int32_t w = sector[sect].wallptr, end = w + sector[sect].wallnum; w < end; ++w)
        {
            int32_t const next = wall[w].nextsector, back = wall[w].nextwall;
            if ((unsigned)next >= (unsigned)numsectors || (unsigned)back >= (unsigned)numwalls || r[next])
                continue;
            int32_t const step = reverse ? Sv_ReachPlayerStep(next, back) : Sv_ReachPlayerStep(sect, w);
            if (step >= 0 && step <= 2)
                join(next);
        }
        join(s_waterSurface[sect]);
        for (int32_t s = 0; s < numsectors; ++s)
            if (s_waterSurface[s] == sect || (reverse && s_teleDest[s] == sect))
                join(s);
        if (!reverse)
            join(s_teleDest[sect]);
    }
}

// Built once a level, after the doors are set and the blockers known (none of it depends on where
// the players are, nor on where lifts and doors happen to be). Playable: both player floods.
// Can leave: a reverse flood per class from the playable sectors, through the openings it walks
// (Sv_EdgePassable, as no player's way is being searched; no ledge walkers climb on an ally's back:
// one alone can't), any opening of a door or a lift (but one Survival keeps shut), and the links
// walkers are taken by.
static void Sv_BuildPlayable(void)
{
    static uint8_t toStart[MAXSECTORS];
    static int16_t queue[MAXSECTORS];
    Sv_PlayerFlood(s_playable, 0);
    Sv_PlayerFlood(toStart, 1);
    int32_t playable = 0;
    for (int32_t i = 0; i < numsectors; ++i)
        playable += s_playable[i] &= toStart[i];

    s_waterRootSect = s_lowRootSect = -1;
    s_noClimbs = 1;
    int32_t stuck[SV_CLASSES] = {};
    auto flood = [&](int32_t const cls, uint8_t *const r, uint8_t const *const seed) {
        int32_t head = 0, tail = 0;
        auto join = [&](int32_t const sect) {
            if (!r[sect])
                r[sect] = 1, queue[tail++] = (int16_t)sect;
        };
        Bmemset(r, 0, MAXSECTORS);
        for (int32_t i = 0; i < numsectors; ++i)
            if (seed[i])
                join(i);
        while (head < tail)
        {
            int32_t const sect = queue[head++];
            for (int32_t w = sector[sect].wallptr, end = w + sector[sect].wallnum; w < end; ++w)
            {
                int32_t const from = wall[w].nextsector, back = wall[w].nextwall;
                int32_t pen;
                if ((unsigned)from >= (unsigned)numsectors || (unsigned)back >= (unsigned)numwalls || r[from])
                    continue;
                int32_t const doorOrLift = Sv_IsDoorLotag(sector[from].lotag) || Sv_IsDoorLotag(sector[sect].lotag)
                                           || Sv_ReachIsLift(sector[from].lotag) || Sv_ReachIsLift(sector[sect].lotag);
                if (doorOrLift ? !(wall[back].cstat & 1) && Arena_SectorAllowed(from) && Arena_SectorAllowed(sect) : Sv_EdgePassable(cls, from, back, &pen))
                    join(from);
            }
            for (int32_t s = 0; s < numsectors && cls != SV_CLASS_FLY; ++s)
                if (s_teleDest[s] == sect)
                    join(s);
        }
    };
    for (int32_t cls = 0; cls < SV_CLASSES; ++cls)
    {
        flood(cls, s_canLeave[cls], s_playable);
        for (int32_t i = 0; i < numsectors; ++i)
        {
            stuck[cls] += Arena_SectorAllowed(i) && !s_canLeave[cls][i];
        }
    }
    // Walkers come in only where each of them gets out alone (Sv_CandidateFits): E3L8's planter 8 is
    // 2.1 m deep, four troopers climbed out on each other's backs and the fifth stayed in there.
    static uint8_t starts[MAXSECTORS];
    Bmemset(starts, 0, sizeof(starts));
    for (int32_t k = 0; k < g_playerSpawnCnt; ++k)
        if (!s_spawnPoor[k] && (unsigned)g_playerSpawnPoints[k].sect < (unsigned)numsectors)
            starts[g_playerSpawnPoints[k].sect] = 1;
    flood(SV_CLASS_WALK, s_walkOut, starts);
    s_noClimbs = 0;
    SVLOG(1, "%d of %d sectors playable; sectors enemies can't leave (walkers, jumpers, flyers, full size bosses): %d, %d, %d, %d\n",
          playable, numsectors, stuck[SV_CLASS_WALK], stuck[SV_CLASS_JUMP], stuck[SV_CLASS_FLY], stuck[SV_CLASS_BIG]);
}

static void Sv_BuildNavData(void)
{
    // Islands: every wall leads into the same sector around them. Walking across one only leads
    // back into that sector, so it never counts as a wall in the way (Castle's sector 9 lies right
    // in front of a doorway).
    for (int32_t i = 0; i < MAXSECTORS; ++i)
        s_islandOf[i] = -1;
    int32_t islands = 0;
    for (int32_t i = 0; i < numsectors; ++i)
    {
        int32_t parent = -1;
        int32_t const start = sector[i].wallptr, end = start + sector[i].wallnum;
        for (int32_t w = start; w < end && parent != -2; ++w)
        {
            int32_t const next = wall[w].nextsector;
            if (next < 0 || (parent >= 0 && next != parent))
                parent = -2;
            else
                parent = next;
        }
        if (parent >= 0)
        {
            s_islandOf[i] = (int16_t)parent;
            ++islands;
        }
    }
    // A platform with a smaller one standing on it is one too (Mall's stage, sector 704 round 705).
    for (int32_t i = 0; i < numsectors; ++i)
    {
        if (s_islandOf[i] >= 0)
            continue;
        int32_t parent = -1;
        for (int32_t w = sector[i].wallptr, end = w + sector[i].wallnum; w < end && parent != -2; ++w)
        {
            int32_t const next = wall[w].nextsector;
            if (next >= 0 && s_islandOf[next] == i)
                continue;
            parent = (next < 0 || (parent >= 0 && next != parent)) ? -2 : next;
        }
        if (parent >= 0)
        {
            s_islandOf[i] = (int16_t)parent;
            ++islands;
        }
    }
    // A platform of a few sectors side by side, every wall of them leading into another of them or
    // into the one sector round them (Mall's shop 192: the dais 193-196, its way round by the east
    // end a body too narrow): its edges a walker hops up are walls to walk round, as an island's.
    int32_t platforms = 0;
    for (int32_t i = 0; i < MAXSECTORS; ++i)
        s_platformOf[i] = -1;
    for (int32_t i = 0; i < numsectors; ++i)
    {
        if (s_islandOf[i] >= 0 || s_platformOf[i] >= 0)
            continue;
        for (int32_t w0 = sector[i].wallptr, end0 = w0 + sector[i].wallnum; w0 < end0 && s_platformOf[i] < 0; ++w0)
        {
            int32_t const parent = wall[w0].nextsector;
            if (parent < 0)
                break;
            int16_t group[8];
            int32_t count = 1, ok = 1;
            group[0] = (int16_t)i;
            for (int32_t g = 0; g < count && ok; ++g)
                for (int32_t w = sector[group[g]].wallptr, end = w + sector[group[g]].wallnum; w < end && ok; ++w)
                {
                    int32_t const next = wall[w].nextsector;
                    int32_t known = (next == parent);
                    for (int32_t k = 0; k < count && !known; ++k)
                        known = (group[k] == next);
                    if (known)
                        continue;
                    if (next < 0 || count == ARRAY_SSIZE(group))
                        ok = 0;
                    else
                        group[count++] = (int16_t)next;
                }
            if (!ok || count < 2)
                continue;
            ++platforms;
            for (int32_t k = 0; k < count; ++k)
                s_platformOf[group[k]] = (int16_t)parent;
        }
    }
    s_leafCount = 0;
    for (int32_t i = 0; i < numsectors && s_leafCount < ARRAY_SSIZE(s_leaf); ++i)
        if (s_islandOf[i] >= 0 && (sector[i].lotag & 0xff) == ST_23_SWINGING_DOOR)
            s_leaf[s_leafCount++] = (int16_t)i;
    SVLOG(1, "%d island sector(s), %d platform(s) of several sectors, %d swinging door(s)\n", islands, platforms, s_leafCount);
    Bmemset(s_pinchCount, 0, sizeof(s_pinchCount));  // (Sv_FindPinches, once the rest is known)
    Bmemset(s_steepPlatform, 0, sizeof(s_steepPlatform));

    for (int32_t i = 0; i < MAXSECTORS; ++i)
    {
        s_teleDest[i]   = -1;
        s_waterSurface[i] = -1;
        s_teleSprite[i] = -1;
        s_hazard[i]     = 0;
        s_doorNextTic[i] = 0;
    }
    Bmemset(s_wallPenalty, 0, sizeof(s_wallPenalty));
    Bmemset(s_sectPenaltyTic, 0, sizeof(s_sectPenaltyTic));
    Bmemset(s_flowValid, 0, sizeof(s_flowValid));
    Bmemset(s_flowTic, 0, sizeof(s_flowTic));
    Bmemset(s_waitValid, 0, sizeof(s_waitValid));

    for (int32_t i = 0; i < numsectors; ++i)
        s_hazard[i] = Sv_SectorIsHazard(i);

    // Links between stacked rooms an enemy walking on the floor is taken by (G_MoveTransports: lotag 0
    // sectors, the SE7 off the floor); the water's surface for divers.
    for (int32_t spriteNum = headspritestat[STAT_TRANSPORT]; spriteNum >= 0; spriteNum = nextspritestat[spriteNum])
    {
        int32_t const owner = sprite[spriteNum].owner;
        if (owner == spriteNum || (unsigned)owner >= MAXSPRITES)
            continue;

        int32_t const sectNum = sprite[spriteNum].sectnum;
        int32_t const destSect = sprite[owner].sectnum;
        if ((unsigned)sectNum >= (unsigned)numsectors || (unsigned)destSect >= (unsigned)numsectors)
            continue;
        if (sector[sectNum].lotag == ST_2_UNDERWATER && sector[destSect].lotag == ST_1_ABOVE_WATER)
        {
            s_waterSurface[sectNum] = destSect;
            s_waterOffset[sectNum] = { sprite[owner].x - sprite[spriteNum].x, sprite[owner].y - sprite[spriteNum].y };
            s_waterPoint[sectNum] = { sprite[owner].x, sprite[owner].y };
            continue;
        }
        if (sector[sectNum].lotag != 0)
            continue;

        // A teleporter pad (the SE7 on the floor) does nothing in Survival (G_MoveTransports): no way
        // goes through it. Its tile stops on the last frame of its shimmer, so it looks switched off.
        if (actor[spriteNum].t_data[4])
        {
            auto still = [](int32_t const tile) -> int32_t {
                return (picanm[tile].sf & PICANM_ANIMTYPE_MASK) == PICANM_ANIMTYPE_FWD ? tile + picanm[tile].num : tile;
            };
            sector[sectNum].floorpicnum = still(sector[sectNum].floorpicnum);
            sector[sectNum].ceilingpicnum = still(sector[sectNum].ceilingpicnum);
            SVLOG(1, "teleporter pad in sect %d (to sect %d): off in Survival\n", sectNum, destSect);
            continue;
        }
        int32_t const floorZ = getflorzofslope(sectNum, sprite[spriteNum].x, sprite[spriteNum].y);
        if (klabs(sprite[spriteNum].z - floorZ) >= 4096 - 256)
            continue;

        s_teleDest[sectNum]   = destSect;
        s_teleSprite[sectNum] = spriteNum;
    }

    // Class sizes from the sprites themselves.
    auto halfHeight = [](int32_t const tile, int32_t const repeat) -> int32_t {
        return 2 * max<int32_t>(tilesiz[tile].y, 32) * repeat;
    };

    // Walkers: troopers, pig cops and the small bosses (taller: the room they need). Their steps
    // are the troopers' and pig cops' (78 px at repeat 40, about 0.87 m with the margin).
    int32_t const walkLow = min(halfHeight(LIZTROOP, 40), halfHeight(s_pigCopTile, 40));
    auto halfWidth = [](int32_t const tile, int32_t const repeat) -> int32_t { return tilesiz[tile].x * repeat / 10; };
    s_classInfo[SV_CLASS_WALK].radius = 192;
    s_classInfo[SV_CLASS_WALK].halfW  = max(halfWidth(LIZTROOP, 40), halfWidth(s_pigCopTile, 40));
    s_classInfo[SV_CLASS_WALK].halfH  = max(max(halfHeight(LIZTROOP, 40), halfHeight(s_pigCopTile, 40)), max(halfHeight(BOSS1, 40), halfHeight(BOSS3, 40)));
    s_classInfo[SV_CLASS_WALK].stepH  = walkLow;
    s_classInfo[SV_CLASS_WALK].hopH   = SV_HOP_RISE;
    s_classInfo[SV_CLASS_WALK].jumpH  = 0;
    s_classInfo[SV_CLASS_WALK].fly    = 0;
    // Small bosses: the walkers' sizes (their halfH is the small bosses' already), as their own
    // class only so that their way climbs up no ledge (Sv_ClimbLink: they never climb).
    s_classInfo[SV_CLASS_SMALLBOSS] = s_classInfo[SV_CLASS_WALK];
    s_classInfo[SV_CLASS_SMALLBOSS].halfW = max(halfWidth(BOSS1, 40), halfWidth(BOSS3, 40));
    // Jumpers: Enforcers (as wide as a trooper in Survival, A_MoveSprite) and Protector Drones.
    // Their scripts' own jump (Sv_JumpAi), taking off harder up a ledge on their way, gets them onto
    // ledges as high as a player's jump (3.7 m, see SV_JUMP_RISE), not only the ones the bots jump onto.
    s_classInfo[SV_CLASS_JUMP].radius = 192;
    s_classInfo[SV_CLASS_JUMP].halfW  = max(halfWidth(LIZMAN, 40), halfWidth(NEWBEAST, 40));
    s_classInfo[SV_CLASS_JUMP].halfH  = max(halfHeight(LIZMAN, 40), halfHeight(NEWBEAST, 40));
    s_classInfo[SV_CLASS_JUMP].stepH  = min(halfHeight(LIZMAN, 40), halfHeight(NEWBEAST, 40));
    s_classInfo[SV_CLASS_JUMP].hopH   = SV_HOP_RISE;
    s_classInfo[SV_CLASS_JUMP].jumpH  = (Sv_JumpAi(SVK_ENFORCER) && Sv_JumpAi(SVK_PROTECTOR)) ? SV_JUMP_RISE : 0;
    s_classInfo[SV_CLASS_JUMP].fly    = 0;
    s_classInfo[SV_CLASS_FLY].radius  = 192;
    s_classInfo[SV_CLASS_FLY].halfW   = max(max(halfWidth(OCTABRAIN, 40), halfWidth(DRONE, 40)), halfWidth(COMMANDER, 40));
    s_classInfo[SV_CLASS_FLY].halfH   = max(max(halfHeight(OCTABRAIN, 40), halfHeight(DRONE, 40)), halfHeight(COMMANDER, 40));
    s_classInfo[SV_CLASS_FLY].fly     = 1;
    s_classInfo[SV_CLASS_BIG].radius  = 512;  // Survival_EnemyClipDist
    s_classInfo[SV_CLASS_BIG].halfW   = max(halfWidth(BOSS1, 80), halfWidth(BOSS3, 80));
    s_classInfo[SV_CLASS_BIG].halfH   = max(halfHeight(BOSS1, 80), halfHeight(BOSS3, 80));
    s_classInfo[SV_CLASS_BIG].stepH   = min(halfHeight(BOSS1, 80), halfHeight(BOSS3, 80));
    s_classInfo[SV_CLASS_BIG].hopH    = 0;  // (full size bosses don't hop)
    s_classInfo[SV_CLASS_BIG].jumpH   = 0;
    s_classInfo[SV_CLASS_BIG].fly     = 0;
    s_emperorHalfH = halfHeight(BOSS2, 80);
    s_classInfo[SV_CLASS_FLY].stepH   = s_classInfo[SV_CLASS_FLY].halfH;
    s_classInfo[SV_CLASS_FLY].hopH    = 0;
    s_classInfo[SV_CLASS_FLY].jumpH   = 0;

    for (int32_t c = 0; c < SV_CLASSES; ++c)
        SVLOG(1, "class %d: radius %d, half height %d (%d<<8), steps up to %.2f m (hops up to %.2f m), jumps up to %.2f m\n", c,
              s_classInfo[c].radius, s_classInfo[c].halfH, s_classInfo[c].halfH >> 8, max(0, s_classInfo[c].stepH - 1280) / (16.0 * SV_METER),
              (s_classInfo[c].hopH > 0 ? s_classInfo[c].stepH + s_classInfo[c].hopH - 1280 : 0) / (16.0 * SV_METER), s_classInfo[c].jumpH / (16.0 * SV_METER));

    // Each enemy's height as drawn at repeat 40 (where the marks go): for the log.
    int32_t const drawnTiles[] = { LIZTROOP, s_pigCopTile, LIZMAN, OCTABRAIN, DRONE, COMMANDER, NEWBEAST, BOSS1, BOSS2, BOSS3, BOSS4 };
    for (int32_t const tile : drawnTiles)
        SVLOG(1, "tile %d: %d x %d, y offset %d: drawn %d z high at repeat 40\n", tile, tilesiz[tile].x, tilesiz[tile].y, picanm[tile].yofs,
              (tilesiz[tile].y + picanm[tile].yofs) * 40 * 4);
}

// From a point up on a walkway (Sv_FindDecks) in sectNum, how far each opening onto it is (out[k]
// for s_deckWall[k]), walked along it from sector to sector of it as Sv_DeckPathCost walks it
// (INT32_MAX: not on it). Not straight: Mall's walkway is a U round the atrium, and straight across
// the void its far side looked 26 m nearer than along it. The way from shop 92's doorway 110 went up
// onto it for that, and from up there, along it, back into the doorway: 16 enemies went round that
// loop for over an hour.
static void Sv_DeckDists(int32_t const sectNum, vec2_t const pos, int32_t *const out)
{
    static int32_t dist[SV_MAX_DECK_SECTS];
    static vec2_t entry[SV_MAX_DECK_SECTS];
    static uint8_t done[SV_MAX_DECK_SECTS];
    for (int32_t k = 0; k < s_deckWallCount; ++k)
        out[k] = INT32_MAX;
    int32_t const start = (unsigned)sectNum < (unsigned)numsectors ? s_deckIndex[sectNum] : -1;
    if (start < 0)
        return;
    for (int32_t i = 0; i < s_deckSectCount; ++i)
        dist[i] = INT32_MAX, done[i] = 0;
    dist[start] = 0, entry[start] = pos;
    int32_t const group = s_deckGroup[sectNum];
    for (;;)
    {
        int32_t u = -1;
        for (int32_t i = 0; i < s_deckSectCount; ++i)
            if (!done[i] && dist[i] < INT32_MAX && (u < 0 || dist[i] < dist[u]))
                u = i;
        if (u < 0)
            break;
        done[u] = 1;
        int32_t const s = s_deckSect[u];
        for (int32_t w = sector[s].wallptr, end = w + sector[s].wallnum; w < end; ++w)
        {
            int32_t const n = wall[w].nextsector;
            if ((unsigned)n >= (unsigned)numsectors || (wall[w].cstat & 1) || s_onDeckWall[w])
                continue;
            int32_t const v = s_deckGroup[n] == group ? s_deckIndex[n] : -1;
            vec2_t const mid = Sv_WallMid(w);
            int32_t const d = dist[u] + FindDistance2D(mid.x - entry[u].x, mid.y - entry[u].y);
            if (v >= 0 && !done[v] && d < dist[v])
                dist[v] = d, entry[v] = mid;
        }
    }
    for (int32_t k = 0; k < s_deckWallCount; ++k)
    {
        int32_t const u = s_deckIndex[s_deckWallSect[k]];
        if (u < 0 || dist[u] == INT32_MAX || (wall[s_deckWall[k]].cstat & 1))
            continue;
        vec2_t const mid = Sv_WallMid(s_deckWall[k]);
        out[k] = dist[u] + FindDistance2D(mid.x - entry[u].x, mid.y - entry[u].y);
    }
}

// The search itself, from the sectors already in the heap (with their cost and s_searchEntry): for
// each sector, the cost and the way to the nearest of them. Through transporters too (walkers
// only) if teleports.
static void Sv_FlowRelax(int32_t const cls, int32_t *const cost, int16_t *const next, int32_t const teleports)
{
    while (s_heapSize > 0)
    {
        SvHeapNode_t const node = SvHeap_Pop();
        int32_t const sectNum = node.sect;

        if (s_searchClosed[sectNum] || node.cost > cost[sectNum])
            continue;
        s_searchClosed[sectNum] = 1;

        vec2_t const entry = s_searchEntry[sectNum];
        int32_t const startWall = sector[sectNum].wallptr;
        int32_t const endWall   = startWall + sector[sectNum].wallnum;

        // Neighbours that can step into this sector.
        for (int32_t wallNum = startWall; wallNum < endWall; ++wallNum)
        {
            int32_t const nextSect = wall[wallNum].nextsector;
            int32_t const backWall = wall[wallNum].nextwall;
            if ((unsigned)nextSect >= (unsigned)numsectors || (unsigned)backWall >= (unsigned)numwalls || s_searchClosed[nextSect])
                continue;

            int32_t penalty;
            if ((s_onDeckWall[wallNum] && !s_classInfo[cls].fly) || !Sv_EdgePassable(cls, nextSect, backWall, &penalty))
                continue;  // (from a floor level with this sector's walkway: in there, it is on the walkway)

            vec2_t const mid = Sv_WallMid(wallNum);
            int32_t const newCost = node.cost + FindDistance2D(mid.x - entry.x, mid.y - entry.y) + penalty + 16;

            if (newCost < cost[nextSect])
            {
                cost[nextSect] = newCost;
                next[nextSect] = backWall;
                s_searchEntry[nextSect] = mid;
                SvHeap_Push(newCost, nextSect);
            }
        }

        // Along a walkway (Sv_FindDecks): from the others of its openings onto it to the one into here.
        // Not into a sector with no room for the body's middle (as Sv_EdgePassable: Sv_FindTightSectors),
        // but the one the player is in: Mall's shop 235 has only the doorway 242 between glass panes
        // 380 apart, and the way led the whole wave along the walkway to it.
        int32_t const intoTight = (s_tight[sectNum] & SV_TIGHT_WALK) && cls != SV_CLASS_BIG && sectNum != s_lowRootSect;
        for (int32_t wallNum = startWall; wallNum < endWall && !s_classInfo[cls].fly && !intoTight; ++wallNum)
        {
            int32_t const onto = wall[wallNum].nextwall;
            if ((unsigned)onto >= (unsigned)numwalls || !s_onDeckWall[onto])
                continue;
            vec2_t const off = Sv_WallMid(wallNum);
            int32_t const group = s_deckGroup[wall[wallNum].nextsector];
            int32_t kOnto = 0;
            while (kOnto < s_deckWallCount && s_deckWall[kOnto] != onto)
                ++kOnto;
            if (kOnto == s_deckWallCount)
                continue;
            for (int32_t k = 0; k < s_deckWallCount; ++k)
            {
                int32_t const w2 = s_deckWall[k], from = wall[w2].nextsector, back2 = wall[w2].nextwall;
                int32_t penalty;
                if (w2 == onto || s_deckGroup[s_deckWallSect[k]] != group || s_deckDist[kOnto][k] == INT32_MAX || s_searchClosed[from]
                    || !Sv_EdgePassable(cls, from, back2, &penalty))
                    continue;
                vec2_t const mid = Sv_WallMid(w2);
                // (Along the walkway, as whoever comes up there walks it: Sv_DeckDists.)
                int32_t const newCost = node.cost + FindDistance2D(off.x - entry.x, off.y - entry.y) + s_deckDist[kOnto][k] + penalty + 32;
                if (newCost < cost[from])
                {
                    cost[from] = newCost;
                    next[from] = back2;
                    s_searchEntry[from] = mid;
                    SvHeap_Push(newCost, from);
                }
            }
        }

        // Transporters that lead here (walkers only: G_MoveTransports leaves flyers alone).
        if (teleports && cls != SV_CLASS_FLY)
        {
            for (int32_t src = 0; src < numsectors; ++src)
            {
                if (s_teleDest[src] != sectNum || s_searchClosed[src])
                    continue;

                spritetype const *const tele = &sprite[s_teleSprite[src]];
                spritetype const *const dest = &sprite[tele->owner];
                // Nobody takes a transporter while a player stands on either pad: that way costs
                // a long walk (30 m) for as long as they stay there.
                int32_t const padTaken = (Sv_PlayerInSector(src) >= 0 || Sv_PlayerInSector(sectNum) >= 0) ? 30 * SV_METER : 0;
                int32_t const newCost = node.cost + FindDistance2D(dest->x - entry.x, dest->y - entry.y) + 512 + padTaken;

                if (newCost < cost[src])
                {
                    cost[src] = newCost;
                    next[src] = -(s_teleSprite[src] + 2);
                    s_searchEntry[src].x = tele->x;
                    s_searchEntry[src].y = tele->y;
                    SvHeap_Push(newCost, src);
                }
            }
        }
    }
}

// Reverse search from a point: for each sector, the cost and the way to that point.
// Up on a walkway (deck): from its openings, not from the floor below it.
static int32_t Sv_FlowSearch(int32_t const rootSect, vec2_t const rootPos, int32_t const cls, int32_t *const cost, int16_t *const next, int32_t const deck = 0)
{

    for (int32_t i = 0; i < numsectors; ++i)
    {
        cost[i] = SV_UNREACHABLE;
        next[i] = -1;
        s_searchClosed[i] = 0;
    }

    s_heapSize = 0;
    if (deck)
    {
        static int32_t along[SV_MAX_DECK_WALLS];
        Sv_DeckDists(rootSect, rootPos, along);  // (along the walkway, not straight)
        for (int32_t k = 0; k < s_deckWallCount; ++k)
        {
            int32_t const w = s_deckWall[k], from = wall[w].nextsector, back = wall[w].nextwall;
            int32_t penalty;
            if (s_deckGroup[s_deckWallSect[k]] != s_deckGroup[rootSect] || along[k] == INT32_MAX || !Sv_EdgePassable(cls, from, back, &penalty))
                continue;
            vec2_t const mid = Sv_WallMid(w);
            int32_t const c = along[k] + penalty + 16;
            if (c < cost[from])
            {
                cost[from] = c;
                next[from] = back;
                s_searchEntry[from] = mid;
                SvHeap_Push(c, from);
            }
        }
    }
    else
    {
        cost[rootSect] = 0;
        s_searchEntry[rootSect] = rootPos;
        SvHeap_Push(0, rootSect);
    }
    Sv_FlowRelax(cls, cost, next, 1);

    return 1;
}

// For each sector, the way to the player.
static void Sv_BuildFlowField(int32_t const playerNum, int32_t const cls)
{
    DukePlayer_t const *const ps = g_player[playerNum].ps;
    int32_t const playerSect = sprite[ps->i].sectnum;
    int32_t rootSect = playerSect;
    vec2_t rootPos = { ps->pos.x, ps->pos.y };

    // Under water: the way leads to the surface above (walkers stop at its edge).
    if ((unsigned)playerSect < (unsigned)numsectors && s_waterSurface[playerSect] >= 0)
    {
        rootSect = s_waterSurface[playerSect];
        rootPos.x += s_waterOffset[playerSect].x;
        rootPos.y += s_waterOffset[playerSect].y;
        if (inside(rootPos.x, rootPos.y, rootSect) != 1)
            rootPos = s_waterPoint[playerSect];
    }

    s_flowTic[playerNum][cls] = s_tic;
    s_flowRoot[playerNum][cls] = playerSect;
    s_flowValid[playerNum][cls] = 0;
    ++s_flowSearches;

    // A player in the water: walkers may take the last step to its edge (they stop there).
    // A player crawling where this class can't stand (Castle's vent, sector 69), or somewhere too
    // narrow for its middle (Sv_FindTightSectors), or past a thing it can't get round
    // (Sv_RoomBlocked): the same, at the way in. Not once they have
    // waited a minute for them while another player is out (s_outOfReach): then there is no way
    // to them.
    int32_t const waterRoot = (unsigned)rootSect < (unsigned)numsectors && sector[rootSect].lotag == ST_1_ABOVE_WATER;
    s_waterRootSect = waterRoot && !s_outOfReach[playerNum] ? rootSect : -1;
    s_lowRootSect = -1;
    int32_t lowRoot = 0;
    if (!waterRoot && (unsigned)rootSect < (unsigned)numsectors)
    {
        SvClassInfo_t const &ci = s_classInfo[cls];
        int32_t const gap = getflorzofslope(rootSect, rootPos.x, rootPos.y) - getceilzofslope(rootSect, rootPos.x, rootPos.y);
        lowRoot = gap < (ci.fly ? 2 * ci.halfH + 256 : ci.halfH + 1024 + 256) || ((s_tight[rootSect] & (ci.fly ? SV_TIGHT_FLY : SV_TIGHT_WALK)) && cls != SV_CLASS_BIG)
                  || (!ci.fly && Sv_RoomBlocked(cls, rootSect));
        if (lowRoot && !s_outOfReach[playerNum])
            s_lowRootSect = rootSect;
    }
    s_flowLowRoot[playerNum][cls] = lowRoot;
    int32_t const deck = rootSect == playerSect && !s_classInfo[cls].fly && Sv_PlayerOnDeck(playerNum);
    if (Sv_FlowSearch(rootSect, rootPos, cls, s_flowCost[playerNum][cls], s_flowNext[playerNum][cls], deck))
        s_flowValid[playerNum][cls] = 1;
    s_waterRootSect = -1;
    s_lowRootSect = -1;
}

static inline int32_t Sv_FlowCost(int32_t const playerNum, int32_t const cls, int32_t const sectNum)
{
    if ((unsigned)playerNum >= SV_MAX_HUMANS || !s_flowValid[playerNum][cls] || (unsigned)sectNum >= (unsigned)numsectors)
        return SV_UNREACHABLE;
    return s_flowCost[playerNum][cls][sectNum];
}

// From a point up on a walkway: along it (from sector to sector of it, it bends round the atrium)
// to that player up on it too, or to the opening off it nearest by the way. *pWall: the first wall
// to walk to, one between two of its sectors or that opening (-1: the player). SV_UNREACHABLE: none.
static int32_t Sv_DeckPathCost(int32_t const p, int32_t const cls, int32_t const sectNum, vec2_t const pos, int32_t *const pWall = nullptr)
{
    static int32_t dist[SV_MAX_DECK_SECTS];
    static int16_t first[SV_MAX_DECK_SECTS];
    static vec2_t entry[SV_MAX_DECK_SECTS];
    static uint8_t done[SV_MAX_DECK_SECTS];
    DukePlayer_t const *const ps = g_player[p].ps;
    int32_t const group = s_deckGroup[sectNum], playerSect = sprite[ps->i].sectnum;
    int32_t const playerUp = Sv_PlayerOnDeck(p) && s_deckGroup[playerSect] == group;
    int32_t const start = s_deckIndex[sectNum];
    if (pWall)
        *pWall = -1;
    if (start < 0)
        return SV_UNREACHABLE;
    for (int32_t i = 0; i < s_deckSectCount; ++i)
        dist[i] = INT32_MAX, done[i] = 0;
    dist[start] = 0, entry[start] = pos, first[start] = -1;

    int32_t best = SV_UNREACHABLE, bestWall = -1;
    for (;;)
    {
        int32_t u = -1;
        for (int32_t i = 0; i < s_deckSectCount; ++i)
            if (!done[i] && dist[i] < INT32_MAX && (u < 0 || dist[i] < dist[u]))
                u = i;
        if (u < 0 || dist[u] >= best)
            break;
        done[u] = 1;
        int32_t const s = s_deckSect[u];
        vec2_t const at = entry[u];
        if (playerUp && s == playerSect && dist[u] + FindDistance2D(ps->pos.x - at.x, ps->pos.y - at.y) < best)
            best = dist[u] + FindDistance2D(ps->pos.x - at.x, ps->pos.y - at.y), bestWall = first[u];
        for (int32_t w = sector[s].wallptr, end = w + sector[s].wallnum; w < end; ++w)
        {
            int32_t const n = wall[w].nextsector;
            if ((unsigned)n >= (unsigned)numsectors || (wall[w].cstat & 1))
                continue;
            vec2_t const mid = Sv_WallMid(w);
            int32_t const d = dist[u] + FindDistance2D(mid.x - at.x, mid.y - at.y);
            if (s_onDeckWall[w])
            {
                // (Not into a sector with no room for its middle, but the player's: as Sv_FlowRelax.)
                if ((s_tight[n] & SV_TIGHT_WALK) && cls != SV_CLASS_BIG && (n != playerSect || s_outOfReach[p]))
                    continue;
                int32_t const c = Sv_FlowCost(p, cls, n);
                if (c < SV_UNREACHABLE && c + d < best)
                    best = c + d, bestWall = first[u] >= 0 ? first[u] : w;
                continue;
            }
            int32_t const v = s_deckGroup[n] == group ? s_deckIndex[n] : -1;
            if (v < 0 || done[v] || d >= dist[v])
                continue;
            dist[v] = d, entry[v] = mid, first[v] = (int16_t)(first[u] >= 0 ? first[u] : w);
        }
    }
    if (pWall)
        *pWall = bestWall;
    return best;
}

// Path distance from a point to this living player for this class (SV_UNREACHABLE: none). Feet at
// z (an enemy's): up on a walkway, the way off it.
static int32_t Sv_PlayerPathCost(int32_t const p, int32_t const cls, int32_t const sectNum, vec2_t const pos, int32_t const z = INT32_MAX)
{
    if (!Sv_PlayerAlive(p))
        return SV_UNREACHABLE;
    if (z != INT32_MAX && !s_classInfo[cls].fly && Sv_OnDeck(sectNum, z))
        return Sv_DeckPathCost(p, cls, sectNum, pos);
    int32_t c = Sv_FlowCost(p, cls, sectNum);
    if (c >= SV_UNREACHABLE)
        return SV_UNREACHABLE;
    int32_t const nextWall = s_flowNext[p][cls][sectNum];
    if (nextWall >= 0)
    {
        vec2_t const mid = Sv_WallMid(nextWall);
        c += FindDistance2D(mid.x - pos.x, mid.y - pos.y);
    }
    else if (nextWall <= -2)
    {
        spritetype const *const tele = &sprite[-nextWall - 2];  // its way goes through this transporter
        c += FindDistance2D(tele->x - pos.x, tele->y - pos.y);
    }
    else
    {
        DukePlayer_t const *const ps = g_player[p].ps;
        c += FindDistance2D(ps->pos.x - pos.x, ps->pos.y - pos.y);
    }
    return c;
}

// Path distance from a point to the nearest living player for this class.
static int32_t Sv_NearestPathCost(int32_t const cls, int32_t const sectNum, vec2_t const pos, int32_t *const pPlayer, int32_t const z = INT32_MAX)
{
    int32_t best = SV_UNREACHABLE;
    if (pPlayer)
        *pPlayer = -1;

    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
    {
        int32_t const c = Sv_PlayerPathCost(p, cls, sectNum, pos, z);
        if (c >= SV_UNREACHABLE)
            continue;
        if (c < best)
        {
            best = c;
            if (pPlayer)
                *pPlayer = p;
        }
    }

    return best;
}

// Keep the fields of living players fresh: right away when a player changes sector, and every
// second anyway (doors open and close). A few searches per tic at most.
//
// A player who has stayed in the water, or in a crawlspace walkers can't get into, for a minute
// while another player is out on foot: the walkers have waited for them on the shore or at the
// way in long enough. Their fields lose that last step, so the enemies go for the players they
// can get to (those cut off from all of them wait as near as they get: Sv_WaitWaypoint). Flyers
// still go over the water. Alone, or with every other player in there too, the walkers wait as
// long as it takes.
static void Sv_UpdateFlowFields(void)
{
    int32_t budget = 3;

    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
        if (!Sv_PlayerAlive(p) || !(Sv_PlayerInWater(p) || s_flowLowRoot[p][SV_CLASS_WALK]) || s_dryTic[p] > s_tic)
            s_dryTic[p] = s_tic;
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
    {
        int32_t othersOut = 0;
        for (int32_t q = 0; q < SV_MAX_HUMANS; ++q)
            othersOut |= q != p && Sv_PlayerAlive(q) && s_dryTic[q] == s_tic;
        int32_t const outOfReach = Sv_PlayerAlive(p) && othersOut && s_tic - s_dryTic[p] >= 60 * SV_TICS;
        if (outOfReach == s_outOfReach[p])
            continue;
        if (outOfReach)
            SVLOG(1, "player %d has been %s for a minute while another player is out: walkers stop waiting for them\n", p + 1,
                  Sv_PlayerInWater(p) ? "in the water" : "in a crawlspace");
        else if (Sv_PlayerAlive(p))
            SVLOG(1, "player %d: walkers go for them again (%s)\n", p + 1, othersOut ? "out of there" : "nobody else is out");
        s_outOfReach[p] = outOfReach;
        for (int32_t c = 0; c < SV_CLASSES; ++c)
            s_flowValid[p][c] = 0;  // (built again at once)
    }

    for (int32_t pass = 0; pass < 2 && budget > 0; ++pass)
    {
        for (int32_t p = 0; p < SV_MAX_HUMANS && budget > 0; ++p)
        {
            if (!Sv_PlayerAlive(p))
            {
                for (int32_t c = 0; c < SV_CLASSES; ++c)
                    s_flowValid[p][c] = 0;
                continue;
            }

            int32_t const sectNum = sprite[g_player[p].ps->i].sectnum;

            for (int32_t c = 0; c < SV_CLASSES && budget > 0; ++c)
            {
                if (!s_classUsed[c])
                    continue;

                int32_t const stale = !s_flowValid[p][c] || s_flowRoot[p][c] != sectNum;
                int32_t const old = s_tic - s_flowTic[p][c] >= SV_TICS;

                if ((pass == 0 && stale) || (pass == 1 && old))
                {
                    Sv_BuildFlowField(p, c);
                    --budget;
                }
            }
        }
    }
}

//////////////////////////////////////////////////////////////////////////////
// Spawn points
//////////////////////////////////////////////////////////////////////////////

struct SvCandidate_t
{
    int32_t x, y, z;   // z: the floor
    int16_t sect;
    int16_t clearance; // distance to the nearest solid wall
    int32_t gap;       // floor to ceiling
    int32_t enclosed;  // higher: a small room or a spot by a door, rather than an open field
    int32_t lastUsedTic;
    uint8_t bigRoom;   // a full size boss has floor all around it
    uint8_t bigBarred; // a full size boss got stuck right after coming in here
    uint8_t leaky;     // enemies that came in here were seen at once: no second-rate spot any more
    uint8_t stucky;    // enemies that came in here got stuck at once, twice: not used any more
    uint8_t stuckSoon; // how many did
    uint8_t flyOnly;   // arenas: off the street level, only flyers come in here
    // The map's own spots (svspots), after the automatic ones.
    uint8_t curated;   // one of the map's own spots (spotIndex: where in its list)
    uint8_t exposed;   // never used: an automatic spot in open ground the map lists, or a dropped spot of its own
    uint8_t kind, classes, cover, zone, cap;  // as in SvSpotDef_t (classes: those that fit and reach the players)
    int16_t spotIndex;
    int16_t ang;
    uint16_t exposure;
    int32_t hiddenSince; // out of every player's sight since this tic (Sv_UpdateSpotSight; INT32_MAX: seen)
};

static SvCandidate_t s_cand[SV_MAX_CANDIDATES];
static int32_t s_candSeenTic[SV_CLASSES][SV_MAX_CANDIDATES];  // Sv_CandidateSeen, for this tic
static uint8_t s_candSeen[SV_CLASSES][SV_MAX_CANDIDATES];
static int32_t s_candCount;
static int32_t s_curatedFirst;  // the map's own spots: s_cand[s_curatedFirst .. s_candCount - 1]

// What earlier games on this map found out about its spawn points (this session): a full size
// boss got stuck at one, enemies were seen or got stuck as they came in. The next game starts
// with it.
enum { SV_SPOT_BIGBARRED = 1, SV_SPOT_LEAKY = 2, SV_SPOT_STUCKY = 4 };
static uint8_t s_spotMemory[SV_MAX_CANDIDATES];
static int32_t s_spotMemoryLevel = -1, s_spotMemoryCands = -1;

// Sectors known to be too tight for a full size boss even the first time: it comes in where its
// way doesn't lead through them (s_bigStuckSect).
static struct { int16_t level, sect; } const s_bigBossBadSect[] = {
    { 132, 73 },  // Movie Set: the bend of the street
};

static int32_t Sv_PointSegmentDist(int32_t const px, int32_t const py, int32_t const ax, int32_t const ay, int32_t const bx, int32_t const by)
{
    int64_t const dx = bx - ax, dy = by - ay;
    int64_t const len2 = dx * dx + dy * dy;
    int64_t t = 0;
    if (len2 > 0)
        t = clamp<int64_t>(((int64_t)(px - ax) * dx + (int64_t)(py - ay) * dy) * 1024 / len2, 0, 1024);
    int32_t const cx = ax + (int32_t)(dx * t / 1024);
    int32_t const cy = ay + (int32_t)(dy * t / 1024);
    return FindDistance2D(px - cx, py - cy);
}

// Each sector's distance from the nearest living player in a straight line, over the floor plan
// (0: a player is in it, or above or below it), and the middle of its wall nearest them (once a tic).
// A diver counts at the water's surface above them (Sv_PlayerSpot): the walkers wait on the shore.
static vec3_t Sv_PlayerSpot(int32_t playerNum);
static int32_t s_sectPlayerDist[MAXSECTORS];
static vec2_t  s_sectPlayerPoint[MAXSECTORS];
static int32_t s_sectPlayerDistTic = -1;
static void Sv_UpdateSectPlayerDist(void)
{
    if (s_sectPlayerDistTic == s_tic)
        return;
    s_sectPlayerDistTic = s_tic;
    vec3_t spot[SV_MAX_HUMANS];
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
        spot[p] = Sv_PlayerAlive(p) ? Sv_PlayerSpot(p) : vec3_t{ 0, 0, 0 };
    for (int32_t i = 0; i < numsectors; ++i)
    {
        int32_t best = INT32_MAX;
        vec2_t point = { 0, 0 };
        for (int32_t p = 0; p < SV_MAX_HUMANS && best > 0; ++p)
        {
            if (!Sv_PlayerAlive(p))
                continue;
            vec3_t const &pos = spot[p];
            if (inside(pos.x, pos.y, i) == 1)
            {
                best = 0;
                point = { pos.x, pos.y };
                break;
            }
            for (int32_t w = sector[i].wallptr, end = w + sector[i].wallnum; w < end; ++w)
            {
                int32_t const d = Sv_PointSegmentDist(pos.x, pos.y, wall[w].x, wall[w].y, wall[wall[w].point2].x, wall[wall[w].point2].y);
                if (d < best)
                {
                    best = d;
                    point = Sv_WallMid(w);
                }
            }
        }
        s_sectPlayerDist[i] = best;
        s_sectPlayerPoint[i] = point;
    }
}

// Where an enemy of this class with no way to any player waits (Sv_WaitWaypoint): for each sector,
// the way through its own part of the map (no transporters) to the place nearest a player in a
// straight line, the foot of their ledge or the shore. Every sector starts at 4 times its distance
// from them, so it walks up to 4 m round to get a metre nearer.
static void Sv_BuildWaitField(int32_t const cls)
{
    Sv_UpdateSectPlayerDist();
    int32_t *const cost = s_waitCost[cls];
    int16_t *const next = s_waitNext[cls];
    s_heapSize = 0;
    for (int32_t i = 0; i < numsectors; ++i)
    {
        int32_t const d = s_sectPlayerDist[i];
        cost[i] = d < SV_UNREACHABLE / 4 ? 4 * d : SV_UNREACHABLE;
        next[i] = -1;
        s_searchClosed[i] = 0;
        s_searchEntry[i] = s_sectPlayerPoint[i];
        if (cost[i] < SV_UNREACHABLE)
            SvHeap_Push(cost[i], i);
    }
    Sv_FlowRelax(cls, cost, next, 0);
    s_waitTic[cls] = s_tic;
    s_waitValid[cls] = 1;
}

// The wait fields of the classes with an enemy cut off from every player (Sv_UpdateEnemies): each
// once a second, one a tic.
static void Sv_UpdateWaitFields(void)
{
    int32_t built = 0;
    for (int32_t c = 0; c < SV_CLASSES; ++c)
    {
        if (!s_waitUsed[c])
            s_waitValid[c] = 0;
        else if (!built && (!s_waitValid[c] || (uint32_t)(s_tic - s_waitTic[c]) >= (uint32_t)SV_TICS))
        {
            Sv_BuildWaitField(c);
            built = 1;
        }
    }
}

// cansee never counts a sight line's crossing at its very end, so a point lying on a line of its
// sector reads as unseen from the sector on the other side. Sight tests use the point moved a
// little into its sector instead (8 or 16 units, the first way that lands inside and off every
// line). Returns how far it moved (0: not on a line, or no way in found).
static int32_t Sv_OffSectorLine(int32_t &x, int32_t &y, int32_t const sectNum)
{
    if ((unsigned)sectNum >= (unsigned)numsectors)
        return 0;
    int32_t const startWall = sector[sectNum].wallptr;
    int32_t const endWall = startWall + sector[sectNum].wallnum;
    auto nearLine = [&](int32_t const px, int32_t const py) {
        for (int32_t w = startWall; w < endWall; ++w)
            if (Sv_PointSegmentDist(px, py, wall[w].x, wall[w].y, wall[wall[w].point2].x, wall[wall[w].point2].y) < 4)
                return 1;
        return 0;
    };
    if (!nearLine(x, y))
        return 0;
    static int8_t const dirs[8][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 }, { 1, 1 }, { -1, 1 }, { 1, -1 }, { -1, -1 } };
    for (int32_t step = 8; step <= 16; step += 8)
        for (auto const &d : dirs)
        {
            int32_t const px = x + d[0] * step, py = y + d[1] * step;
            if (inside(px, py, sectNum) == 1 && !nearLine(px, py))
            {
                x = px, y = py;
                return step;
            }
        }
    return 0;
}

static int32_t Sv_Clearance(int32_t const sectNum, int32_t const x, int32_t const y)
{
    int32_t best = 32767;
    int32_t const startWall = sector[sectNum].wallptr;
    int32_t const endWall = startWall + sector[sectNum].wallnum;

    for (int32_t w = startWall; w < endWall; ++w)
    {
        int32_t const nextSect = wall[w].nextsector;
        int32_t solid = nextSect < 0 || (wall[w].cstat & 1);
        if (!solid)
        {
            // A step up a walker can't take counts as a wall too.
            int32_t const floorHere = getflorzofslope(sectNum, x, y);
            int32_t const floorThere = getflorzofslope(nextSect, wall[w].x, wall[w].y);
            if (floorHere - floorThere > (24 << 8) || sector[nextSect].floorz - sector[nextSect].ceilingz < (32 << 8))
                solid = 1;
        }
        if (solid)
            best = min(best, Sv_PointSegmentDist(x, y, wall[w].x, wall[w].y, wall[wall[w].point2].x, wall[wall[w].point2].y));
    }

    return best;
}

// The arenas (Hollywood Holocaust, Gun Crazy) have shelves and booths up against outer walls of the
// sectors next door: Gun Crazy's booth 272 lies 192 from wall 1818 of strip 297, and an Octabrain
// put there overlapped that wall and slipped through into the closed room behind. So on those maps
// the solid walls of the neighbouring sectors count too.
static int32_t Sv_ClearanceWithNeighbours(int32_t const sectNum, int32_t const x, int32_t const y)
{
    int32_t best = Sv_Clearance(sectNum, x, y);
    int32_t const startWall = sector[sectNum].wallptr;
    int32_t const endWall = startWall + sector[sectNum].wallnum;

    for (int32_t w = startWall; w < endWall; ++w)
    {
        int32_t const nextSect = wall[w].nextsector;
        if (nextSect < 0)
            continue;
        int32_t const nextStart = sector[nextSect].wallptr;
        int32_t const nextEnd = nextStart + sector[nextSect].wallnum;
        for (int32_t v = nextStart; v < nextEnd; ++v)
            if (wall[v].nextsector < 0 || (wall[v].cstat & 1))
                best = min(best, Sv_PointSegmentDist(x, y, wall[v].x, wall[v].y, wall[wall[v].point2].x, wall[wall[v].point2].y));
    }

    return best;
}

// A full size boss needs floor all around the point, not only no solid wall nearby: a narrow
// strip between two red walls has no wall near its middle either.
static int32_t Sv_BigRoom(int32_t const sectNum, int32_t const x, int32_t const y, int32_t const z)
{
    SvClassInfo_t const &ci = s_classInfo[SV_CLASS_BIG];

    for (int32_t k = 0; k < 8; ++k)
    {
        int32_t const ang = k * 256;
        for (int32_t d = ci.radius / 2; d <= ci.radius + 64; d += ci.radius / 2 + 32)
        {
            int32_t const px = x + mulscale14(d, sintable[(ang + 512) & 2047]);
            int32_t const py = y + mulscale14(d, sintable[ang & 2047]);
            int16_t sect = sectNum;
            updatesector(px, py, &sect);
            if (sect < 0)
                return 0;
            sectortype const *const sec = &sector[sect];
            if (sec->lotag == ST_1_ABOVE_WATER || sec->lotag == ST_2_UNDERWATER || s_hazard[sect])
                return 0;
            int32_t const floorZ = getflorzofslope(sect, px, py);
            if (klabs(floorZ - z) > (24 << 8) || floorZ - getceilzofslope(sect, px, py) < ci.halfH + 1024 + 512)
                return 0;
        }
    }

    return 1;
}

static void Sv_AddCandidate(int32_t const sectNum, int32_t const x, int32_t const y, int32_t const bonus)
{
    if (s_candCount >= SV_MAX_AUTO_CANDIDATES)
        return;
    if ((unsigned)sectNum >= (unsigned)numsectors || sector[sectNum].lotag == ST_1_ABOVE_WATER || sector[sectNum].lotag == ST_2_UNDERWATER
        || s_hazard[sectNum] || !Arena_SectorAllowed(sectNum))
        return;

    int16_t check = sectNum;
    updatesector(x, y, &check);
    if (check != sectNum)
        return;

    for (int32_t i = 0; i < s_candCount; ++i)
        if (s_cand[i].sect == sectNum && FindDistance2D(s_cand[i].x - x, s_cand[i].y - y) < 1024)
            return;

    int32_t const clearance = Arena_Active() ? Sv_ClearanceWithNeighbours(sectNum, x, y) : Sv_Clearance(sectNum, x, y);
    if (clearance < 256)
        return;

    // Enclosed: few openings, a door next to it, a small floor. But not right by a door (it can
    // close on whoever comes in), nor in a closet whose only ways out are doors.
    int32_t openings = 0, doors = 0;
    int32_t const startWall = sector[sectNum].wallptr;
    int32_t const endWall = startWall + sector[sectNum].wallnum;
    int32_t minX = INT32_MAX, minY = INT32_MAX, maxX = INT32_MIN, maxY = INT32_MIN;
    for (int32_t w = startWall; w < endWall; ++w)
    {
        minX = min<int32_t>(minX, wall[w].x); maxX = max<int32_t>(maxX, wall[w].x);
        minY = min<int32_t>(minY, wall[w].y); maxY = max<int32_t>(maxY, wall[w].y);
        if (wall[w].nextsector < 0)
            continue;
        ++openings;
        if (Sv_IsDoorLotag(sector[wall[w].nextsector].lotag))
        {
            ++doors;
            if (Sv_PointSegmentDist(x, y, wall[w].x, wall[w].y, wall[wall[w].point2].x, wall[wall[w].point2].y) < 2 * SV_METER)
                return;
        }
    }
    if (openings > 0 && doors == openings)
        return;

    SvCandidate_t &c = s_cand[s_candCount++];
    Bmemset(&c, 0, sizeof(c));
    c.spotIndex = -1;
    c.ang = -1;
    c.hiddenSince = s_tic;
    c.x = x;
    c.y = y;
    c.z = getflorzofslope(sectNum, x, y);
    c.sect = sectNum;
    c.clearance = clearance;
    c.gap = c.z - getceilzofslope(sectNum, x, y);
    c.lastUsedTic = -100000;
    c.bigRoom = (uint8_t)Sv_BigRoom(sectNum, x, y, c.z);
    c.bigBarred = 0;
    c.leaky = 0;
    c.stucky = 0;
    c.stuckSoon = 0;
    c.flyOnly = (uint8_t)!Arena_SectorAllowed(sectNum);
    for (auto const &bad : s_bigBossBadSect)
        if (bad.level == s_level && bad.sect == sectNum)
            c.bigBarred = 1;

    int64_t const area = (int64_t)(maxX - minX) * (maxY - minY);
    c.enclosed = bonus;
    if (openings <= 2)
        c.enclosed += 2;
    if (doors)
        c.enclosed += 2;
    if (area < (int64_t)4096 * 4096)
        c.enclosed += 1;
    if (area > (int64_t)12288 * 12288)
        c.enclosed -= 3;
}

static int32_t Sv_CandidateFits(SvCandidate_t const &c, int32_t const cls);

// Which bit of SvSpotDef_t::classes a class needs (Enforcers, Protector Drones and small bosses
// walk: SVS_WALK).
static inline int32_t Sv_ClassBit(int32_t const cls)
{
    static_assert(SVS_WALK == 1 << SV_CLASS_WALK && SVS_FLY == 1 << SV_CLASS_FLY && SVS_BIG == 1 << SV_CLASS_BIG, "svspots class bits");
    return cls == SV_CLASS_JUMP || cls == SV_CLASS_SMALLBOSS ? SVS_WALK : 1 << cls;
}

// The map's own spawn spots (svspots/), appended after the automatic ones so those keep their
// indices (and what earlier games here remember about them). The map's open ground loses its
// automatic spots. A board that doesn't match the list's guard keeps the automatic spots only.
#define SV_MAX_SPOT_DEFS 256
static SvSpotMap_t const *s_spotMap;               // this level's list, when it matches the board
static int16_t s_spotCand[SV_MAX_SPOT_DEFS];       // the candidate each listed spot became (-1: none)
static char const *s_spotDrop[SV_MAX_SPOT_DEFS];   // why it was dropped (sv_spotcheck)

static SvSpotMap_t const *Sv_FindSpotMap(void)
{
    for (SvSpotMap_t const *const map : s_spotMaps)
        if (map && map->level == s_level)
            return map;
    return nullptr;
}

// A listed spot as a candidate (c), or why it can't be one. Its classes keep only those with room.
static char const *Sv_SpotDefCandidate(SvSpotDef_t const &d, int32_t const index, SvCandidate_t &c)
{
    int32_t const sectNum = d.sect;
    Bmemset(&c, 0, sizeof(c));
    if ((unsigned)sectNum >= (unsigned)numsectors || inside(d.x, d.y, sectNum) != 1)
        return "not inside its sector";
    c.x = d.x;
    c.y = d.y;
    if (int32_t const moved = Sv_OffSectorLine(c.x, c.y, sectNum))
        SVLOG(1, "spawn spot %d of the map's list (sect %d) lies on a line of its sector: moved %d units in (%d, %d)\n", index, sectNum,
              moved, c.x, c.y);
    c.sect = (int16_t)sectNum;
    c.z = getflorzofslope(sectNum, d.x, d.y);
    c.gap = c.z - getceilzofslope(sectNum, d.x, d.y);
    c.clearance = (int16_t)min<int32_t>(32767, Arena_Active() ? Sv_ClearanceWithNeighbours(sectNum, d.x, d.y) : Sv_Clearance(sectNum, d.x, d.y));
    c.lastUsedTic = -100000;
    c.curated = 1;
    c.kind = d.kind;
    c.cover = (uint8_t)clamp<int32_t>(d.cover, 1, 3);
    c.zone = d.zone & 15;
    c.cap = (uint8_t)(d.cap ? min<int32_t>(d.cap, 8) : 8);
    c.spotIndex = (int16_t)index;
    c.ang = d.ang;
    c.exposure = d.exposure;
    c.hiddenSince = s_tic;
    c.enclosed = 2 + c.cover;
    c.bigRoom = (d.classes & SVS_BIG) && Sv_BigRoom(sectNum, d.x, d.y, c.z);
    for (auto const &bad : s_bigBossBadSect)
        if (bad.level == s_level && bad.sect == sectNum)
            c.bigBarred = 1;

    int16_t check = (int16_t)sectNum;
    updatesector(d.x, d.y, &check);
    if (check != sectNum)
        return "inside another sector too";
    sectortype const *const sec = &sector[sectNum];
    int32_t const lotag = sec->lotag & 0xff;
    if (sec->lotag == ST_1_ABOVE_WATER || sec->lotag == ST_2_UNDERWATER)
        return "in water";
    if (s_hazard[sectNum])
        return "on a hazard";
    if (Sv_IsDoorLotag(sec->lotag) || lotag == ST_15_WARP_ELEVATOR || (lotag >= ST_16_PLATFORM_DOWN && lotag <= ST_19_ELEVATOR_UP))
        return "in a door or a lift";
    if (s_teleDest[sectNum] >= 0)
        return "on a transporter";
    if (!Arena_SectorAllowed(sectNum))
        return "outside the arena";

    c.flyOnly = !(d.classes & SVS_WALK);
    c.classes = d.classes;
    uint8_t fits = 0;
    static int32_t const classes[] = { SV_CLASS_WALK, SV_CLASS_FLY, SV_CLASS_BIG };
    for (int32_t const cls : classes)
        if ((d.classes & Sv_ClassBit(cls)) && Sv_CandidateFits(c, cls))
            fits |= Sv_ClassBit(cls);
    c.classes = fits;
    c.flyOnly = !(fits & SVS_WALK);
    if (!fits)
        return "no room for the enemies it lists";
    return nullptr;
}

static void Sv_AddCuratedSpots(void)
{
    s_curatedFirst = s_candCount;
    s_spotMap = nullptr;
    for (int32_t k = 0; k < SV_MAX_SPOT_DEFS; ++k)
        s_spotCand[k] = -1, s_spotDrop[k] = nullptr;

    SvSpotMap_t const *const map = Sv_FindSpotMap();
    if (!map)
        return;
    if (map->numSectors != numsectors || map->numWalls != numwalls)
    {
        OSD_Printf("SV: level %d's spawn spot list is for a board of %d sectors and %d walls, not %d and %d: automatic spawn points only\n",
                   s_level, map->numSectors, map->numWalls, numsectors, numwalls);
        return;
    }
    s_spotMap = map;

    int32_t exposed = 0;
    for (int32_t k = 0; k < map->exposedCount; ++k)
        for (int32_t i = 0; i < s_candCount; ++i)
            if (s_cand[i].sect == map->exposedSect[k] && !s_cand[i].exposed)
                s_cand[i].exposed = 1, ++exposed;

    int32_t added = 0;
    for (int32_t k = 0; k < map->count && k < SV_MAX_SPOT_DEFS; ++k)
    {
        SvCandidate_t c;
        char const *const why = Sv_SpotDefCandidate(map->spots[k], k, c);
        if (why)
        {
            s_spotDrop[k] = why;
            SVLOG(1, "spawn spot %d of the map's list (sect %d) dropped: %s\n", k, (int32_t)map->spots[k].sect, why);
            continue;
        }
        if (s_candCount >= SV_MAX_CANDIDATES)
        {
            s_spotDrop[k] = "no room left in the candidate list";
            continue;
        }
        s_spotCand[k] = (int16_t)s_candCount;
        s_cand[s_candCount++] = c;
        ++added;
    }
    SVLOG(1, "%d of the map's %d spawn spots added; %d automatic spawn points in open ground are not used\n", added, map->count, exposed);
}

// After Sv_RateSpawns: each of the map's own spots must reach the players' part of the map (a good
// start) for each class it lists, lie 8 m or more from the good starts and be no more exposed than
// its kind allows. Otherwise it is dropped (never used).
static int32_t s_scratchCost[MAXSECTORS];
static int16_t s_scratchNext[MAXSECTORS];
static int32_t Sv_NearGoodStart(int32_t x, int32_t y, int32_t z);

// In tenths of a percent of the map's eye points. Coming in at a door or down a corridor in front
// of a player is fair; a spot much of the map sees is not.
static int32_t Sv_SpotExposureLimit(int32_t const kind)
{
    switch (kind)
    {
        case SVSPOT_DOOR:
        case SVSPOT_CORRIDOR:
            return 250;
        case SVSPOT_WINDOW:
        case SVSPOT_COVER:
        case SVSPOT_LEDGE:
        case SVSPOT_PAD:
            return 120;
        default:
            return 50;
    }
}

static void Sv_DropCurated(SvCandidate_t &c, char const *const why)
{
    c.classes = 0;
    c.exposed = 1;
    if ((unsigned)c.spotIndex < SV_MAX_SPOT_DEFS)
        s_spotDrop[c.spotIndex] = why;
    SVLOG(1, "spawn spot %d of the map's list (sect %d) dropped: %s\n", (int32_t)c.spotIndex, (int32_t)c.sect, why);
}

static void Sv_CheckCuratedSpots(void)
{
    if (s_curatedFirst >= s_candCount)
        return;

    // Which classes reach a good start from each spot.
    static uint8_t reached[SV_MAX_CANDIDATES];
    Bmemset(reached, 0, sizeof(reached));
    static int32_t const classes[] = { SV_CLASS_WALK, SV_CLASS_FLY, SV_CLASS_BIG };
    for (int32_t i = 0; i < g_playerSpawnCnt && i < MAXPLAYERS; ++i)
    {
        if (s_spawnPoor[i])
            continue;
        playerspawn_t const &sp = g_playerSpawnPoints[i];
        for (int32_t const cls : classes)
        {
            if (!Sv_FlowSearch(sp.sect, { sp.xyz.x, sp.xyz.y }, cls, s_scratchCost, s_scratchNext))
                continue;
            for (int32_t k = s_curatedFirst; k < s_candCount; ++k)
                if (s_scratchCost[s_cand[k].sect] < SV_UNREACHABLE)
                    reached[k] |= Sv_ClassBit(cls);
        }
    }

    int32_t used = 0;
    for (int32_t k = s_curatedFirst; k < s_candCount; ++k)
    {
        SvCandidate_t &c = s_cand[k];
        if (!c.classes)
            continue;
        c.classes &= reached[k];
        c.flyOnly = !(c.classes & SVS_WALK);
        if (!c.classes)
            Sv_DropCurated(c, "can't get to the players' part of the map");
        else if (Sv_NearGoodStart(c.x, c.y, c.z))
            Sv_DropCurated(c, "within 8 m of a good player start");
        else if (c.exposure > Sv_SpotExposureLimit(c.kind))
            Sv_DropCurated(c, Sv_SpotExposureLimit(c.kind) == 250   ? "seen from more than 25 % of the map"
                              : Sv_SpotExposureLimit(c.kind) == 120 ? "seen from more than 12 % of the map"
                                                                    : "seen from more than 5 % of the map");
        else
            ++used;
    }
    SVLOG(1, "%d of the map's spawn spots in use\n", used);
}

// The map's own spots, two a tic: since when each has been out of every player's sight (a squad
// comes in only at a spot nobody has seen for 2 s).
static int32_t s_spotSightNext;

static int32_t Sv_CandidateSeen(SvCandidate_t const &c, int32_t const cls);

static int32_t Sv_SpotSeenNow(SvCandidate_t const &c)
{
    return ((c.classes & SVS_WALK) && Sv_CandidateSeen(c, SV_CLASS_WALK)) || ((c.classes & SVS_FLY) && Sv_CandidateSeen(c, SV_CLASS_FLY))
           || ((c.classes & SVS_BIG) && Sv_CandidateSeen(c, SV_CLASS_BIG));
}

static void Sv_UpdateSpotSight(void)
{
    int32_t const n = s_candCount - s_curatedFirst;
    for (int32_t k = 0; k < 2 && n > 0; ++k)
    {
        SvCandidate_t &c = s_cand[s_curatedFirst + (s_spotSightNext++ & 0x7fffffff) % n];
        if (!c.classes)
            continue;
        if (Sv_SpotSeenNow(c))
            c.hiddenSince = INT32_MAX;
        else if (c.hiddenSince == INT32_MAX)
            c.hiddenSince = s_tic;
    }
}

static void Sv_BuildCandidates(void)
{
    s_candCount = 0;
    Bmemset(s_candSeenTic, -1, sizeof(s_candSeenTic));

    // The DukeMatch start spots: usually at the edges of the map.
    for (int32_t i = 0; i < g_playerSpawnCnt; ++i)
        Sv_AddCandidate(g_playerSpawnPoints[i].sect, g_playerSpawnPoints[i].xyz.x, g_playerSpawnPoints[i].xyz.y, 2);

    for (int32_t sectNum = 0; sectNum < numsectors; ++sectNum)
    {
        sectortype const *const sec = &sector[sectNum];
        if (sec->lotag == ST_1_ABOVE_WATER || sec->lotag == ST_2_UNDERWATER || Sv_IsDoorLotag(sec->lotag) || s_hazard[sectNum]
            || s_teleDest[sectNum] >= 0 || (sec->lotag & 0xff) == ST_15_WARP_ELEVATOR || ((sec->lotag & 0xff) >= ST_16_PLATFORM_DOWN && (sec->lotag & 0xff) <= ST_19_ELEVATOR_UP))
            continue;
        if (sec->floorz - sec->ceilingz < (48 << 8))
            continue;

        int32_t const startWall = sec->wallptr;
        int32_t const endWall = startWall + sec->wallnum;
        int64_t sx = 0, sy = 0;
        for (int32_t w = startWall; w < endWall; ++w)
            sx += wall[w].x, sy += wall[w].y;
        int32_t const cx = (int32_t)(sx / max<int32_t>(1, sec->wallnum));
        int32_t const cy = (int32_t)(sy / max<int32_t>(1, sec->wallnum));

        if (inside(cx, cy, sectNum) == 1)
        {
            Sv_AddCandidate(sectNum, cx, cy, 0);
            continue;
        }

        // Concave sector: try halfway to each corner.
        for (int32_t w = startWall; w < endWall; ++w)
        {
            int32_t const x = (cx + wall[w].x) >> 1, y = (cy + wall[w].y) >> 1;
            if (inside(x, y, sectNum) == 1)
            {
                Sv_AddCandidate(sectNum, x, y, 0);
                break;
            }
        }
    }

    Sv_AddCuratedSpots();

    int32_t big = 0;
    for (int32_t i = 0; i < s_candCount; ++i)
        big += s_cand[i].bigRoom && s_cand[i].clearance >= s_classInfo[SV_CLASS_BIG].radius + 64;
    SVLOG(1, "%d spawn candidates (%d with room for a full size boss)\n", s_candCount, big);

    if (s_spotMemoryLevel == s_level && s_spotMemoryCands == s_candCount)
    {
        int32_t remembered = 0;
        for (int32_t i = 0; i < s_candCount; ++i)
        {
            uint8_t const m = s_spotMemory[i];
            s_cand[i].bigBarred |= (m & SV_SPOT_BIGBARRED) != 0;
            s_cand[i].leaky |= (m & SV_SPOT_LEAKY) != 0;
            s_cand[i].stucky |= (m & SV_SPOT_STUCKY) != 0;
            remembered += m != 0;
        }
        if (remembered)
            SVLOG(1, "%d spawn point(s) remembered as bad from an earlier game here\n", remembered);
    }
    else
    {
        Bmemset(s_spotMemory, 0, sizeof(s_spotMemory));
        s_spotMemoryLevel = s_level;
        s_spotMemoryCands = s_candCount;
    }
}

static int32_t Sv_CandidateFits(SvCandidate_t const &c, int32_t const cls)
{
    SvClassInfo_t const &ci = s_classInfo[cls];
    if (c.curated && !(c.classes & Sv_ClassBit(cls)))
        return 0;
    if (c.clearance < ci.radius + 64 || (c.flyOnly && !ci.fly))
        return 0;
    // (No room for its middle anywhere in that sector, Sv_FindTightSectors: Mall's glass gap 242,
    // one coming in there slid into the shop 235 behind it and had no way out.)
    if (s_tight[c.sect] & (ci.fly ? SV_TIGHT_FLY : SV_TIGHT_WALK))
        return 0;
    if (cls == SV_CLASS_WALK && !s_walkOut[c.sect])
        return 0;
    if (cls == SV_CLASS_BIG && (!c.bigRoom || c.bigBarred))
        return 0;
    if (ci.fly)
        return c.gap >= 2 * ci.halfH + 512;
    return c.gap >= ci.halfH + 1024 + 512;
}

// The Cycloid Emperor: a full size boss's room, and its own height (A_MoveSprite clips it at
// s_emperorHalfH above its feet: lower ceilings stop it).
static int32_t Sv_EmperorFits(SvCandidate_t const &c)
{
    return Sv_CandidateFits(c, SV_CLASS_BIG) && c.gap >= s_emperorHalfH + 1024 + 512;
}

static int32_t Sv_PointSeenByPlayers(int32_t x, int32_t y, int32_t const z, int32_t const sectNum)
{
    Sv_OffSectorLine(x, y, sectNum);
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
    {
        if (!Sv_PlayerAlive(p))
            continue;
        DukePlayer_t const *const ps = g_player[p].ps;
        if (cansee(ps->pos.x, ps->pos.y, ps->pos.z, ps->cursectnum, x, y, z, sectNum))
            return 1;
    }
    return 0;
}

static inline int32_t Sv_CandidateEyeZ(SvCandidate_t const &c)
{
    return c.z - min<int32_t>(c.gap / 2, 40 << 8);
}

// The left and right sides of an enemy standing at x,y (its feet at floorZ), as each player sees it:
// past a door's jamb they show while its middle is hidden. Its edges, low and high, and halfway to them
// (an edge may be inside a wall).
static int32_t Sv_SidesSeenByPlayers(int32_t const x, int32_t const y, int32_t const floorZ, int32_t const ceilZ, int32_t const sectNum, int32_t const cls)
{
    SvClassInfo_t const &ci = s_classInfo[cls];
    int32_t const midZ = max(floorZ - ci.halfH, ceilZ);
    int32_t const heights[3] = { midZ, max(floorZ - (4 << 8), ceilZ), max(floorZ - 2 * ci.halfH + 1024, ceilZ) };
    int32_t const halfway[2] = { midZ, max(floorZ - ci.halfH * 4 / 3, ceilZ) };  // (a flyer is wide higher up too)
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
    {
        if (!Sv_PlayerAlive(p))
            continue;
        DukePlayer_t const *const ps = g_player[p].ps;
        int32_t const dx = x - ps->pos.x, dy = y - ps->pos.y;
        int32_t const len = max(FindDistance2D(dx, dy), 1);
        for (int32_t side = 0; side < 4; ++side)
        {
            int32_t const off = ((side & 1) ? ci.halfW : -ci.halfW) / ((side & 2) ? 2 : 1);
            int32_t const sx = x - (int32_t)((int64_t)dy * off / len), sy = y + (int32_t)((int64_t)dx * off / len);
            int16_t sideSect = (int16_t)sectNum;
            updatesector(sx, sy, &sideSect);
            if (sideSect < 0 || (sideSect != sectNum && !cansee(x, y, midZ, sectNum, sx, sy, midZ, sideSect)))
                continue;  // (inside a wall, or in the room behind it)
            for (int32_t k = 0; k < ((side & 2) ? (cls == SV_CLASS_FLY ? 2 : 1) : cls == SV_CLASS_BIG ? 3 : 2); ++k)
                if (cansee(ps->pos.x, ps->pos.y, ps->pos.z, ps->cursectnum, sx, sy, (side & 2) ? halfway[k] : heights[k], sideSect))
                    return 1;
        }
    }
    return 0;
}

// Would players see an enemy of this class standing here? Its feet, middle, head and sides are
// checked (a low wall hides only the feet, a door's top all but the feet); a full size boss shows
// above cover: its sides are checked there too.
static int32_t Sv_StandingSeen(SvCandidate_t const &c, int32_t const cls)
{
    int32_t const eyeZ = Sv_CandidateEyeZ(c);
    if (Sv_PointSeenByPlayers(c.x, c.y, eyeZ, c.sect))
        return 1;
    int32_t const halfH = s_classInfo[cls].halfH;
    int32_t const ceilZ = c.z - c.gap + 512;
    int32_t const heights[4] = { c.z - (4 << 8), c.z - (24 << 8), c.z - halfH, c.z - 2 * halfH };
    for (int32_t k = 0; k < 4; ++k)
        if (Sv_PointSeenByPlayers(c.x, c.y, max(heights[k], ceilZ), c.sect))
            return 1;
    if (Sv_SidesSeenByPlayers(c.x, c.y, c.z, ceilZ, c.sect, cls))
        return 1;
    if (cls == SV_CLASS_FLY)
    {
        // A flyer comes in up in the air (Sv_SpawnEnemy): seen up there?
        int32_t const flyZ = max<int32_t>(c.z - c.gap + 2 * halfH + 1024, c.z - (40 << 8));
        return Sv_PointSeenByPlayers(c.x, c.y, flyZ - halfH, c.sect) || Sv_PointSeenByPlayers(c.x, c.y, max(flyZ - 2 * halfH, ceilZ), c.sect)
               || Sv_SidesSeenByPlayers(c.x, c.y, flyZ, ceilZ, c.sect, cls);
    }
    if (cls != SV_CLASS_BIG)
        return 0;

    SvClassInfo_t const &ci = s_classInfo[SV_CLASS_BIG];
    int32_t const topZ = max<int32_t>(c.z - 2 * ci.halfH, c.z - c.gap + 1024);
    if (Sv_PointSeenByPlayers(c.x, c.y, topZ, c.sect))
        return 1;
    for (int32_t k = 0; k < 4; ++k)
    {
        int32_t const ang = k * 512;
        int32_t const px = c.x + mulscale14(ci.radius, sintable[(ang + 512) & 2047]);
        int32_t const py = c.y + mulscale14(ci.radius, sintable[ang & 2047]);
        int16_t sect = c.sect;
        updatesector(px, py, &sect);
        if (sect >= 0 && Sv_PointSeenByPlayers(px, py, (topZ + eyeZ) / 2, sect))
            return 1;
    }
    return 0;
}

// The same, each spawn point looked at once a tic at most (a wave's squads are planned in one).
static int32_t Sv_CandidateSeen(SvCandidate_t const &c, int32_t const cls)
{
    int32_t const i = (int32_t)(&c - s_cand);
    if ((unsigned)i >= (unsigned)s_candCount)
        return Sv_StandingSeen(c, cls);
    if (s_candSeenTic[cls][i] != s_tic)
    {
        s_candSeenTic[cls][i] = s_tic;
        s_candSeen[cls][i] = (uint8_t)Sv_StandingSeen(c, cls);
    }
    return s_candSeen[cls][i];
}

// Where a player counts as being: a diver is under the water's surface (the map keeps the under
// water part far away from it), so they count at that surface.
static vec3_t Sv_PlayerSpot(int32_t const playerNum)
{
    DukePlayer_t const *const ps = g_player[playerNum].ps;
    vec3_t pos = ps->pos;
    int32_t const sectNum = sprite[ps->i].sectnum;
    if ((unsigned)sectNum < (unsigned)numsectors && s_waterSurface[sectNum] >= 0)
    {
        int32_t const top = s_waterSurface[sectNum];
        pos.x += s_waterOffset[sectNum].x;
        pos.y += s_waterOffset[sectNum].y;
        if (inside(pos.x, pos.y, top) != 1)
            pos.x = s_waterPoint[sectNum].x, pos.y = s_waterPoint[sectNum].y;
        pos.z = getflorzofslope(top, pos.x, pos.y);
    }
    return pos;
}

// A diver sees the map's under water copy, far from its surface: anything above the water (in
// targetSect) shows in their view moved by this. Nothing for anybody else.
static vec3_t Sv_DiverShift(int32_t const playerNum, int32_t const targetSect)
{
    vec3_t shift = { 0, 0, 0 };
    DukePlayer_t const *const ps = g_player[playerNum].ps;
    int32_t const sectNum = sprite[ps->i].sectnum;
    if ((unsigned)sectNum >= (unsigned)numsectors || s_waterSurface[sectNum] < 0
        || ((unsigned)targetSect < (unsigned)numsectors && sector[targetSect].lotag == ST_2_UNDERWATER))
        return shift;
    // (The water's surface is the under water copy's ceiling.)
    vec3_t const spot = Sv_PlayerSpot(playerNum);
    shift.x = -s_waterOffset[sectNum].x;
    shift.y = -s_waterOffset[sectNum].y;
    shift.z = getceilzofslope(sectNum, ps->pos.x, ps->pos.y) - getflorzofslope(s_waterSurface[sectNum], spot.x, spot.y);
    return shift;
}

static int32_t Sv_NearestPlayerDist(int32_t const x, int32_t const y, int32_t const z)
{
    int32_t best = INT32_MAX;
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
    {
        if (!Sv_PlayerAlive(p))
            continue;
        vec3_t const pos = Sv_PlayerSpot(p);
        best = min(best, FindDistance3D(pos.x - x, pos.y - y, pos.z - z));  // (it scales the height itself)
    }
    return best;
}

// Nobody (enemy, player) standing on the spot. Only the sprites of that sector are looked at.
static int32_t Sv_SpotFree(int32_t const sectNum, vec2_t const pos, int32_t const radius)
{
    // Every body near the spot, whatever sector it stands in; an enemy that just came in counts
    // too (it does not block until its first move).
    int32_t const z = getflorzofslope(sectNum, pos.x, pos.y);
    static int32_t const lists[] = { STAT_ACTOR, STAT_ZOMBIEACTOR, STAT_PLAYER };
    for (int32_t const stat : lists)
        for (int32_t SPRITES_OF(stat, j))
        {
            spritetype const *const s = &sprite[j];
            int32_t const enemy = A_CheckEnemySprite(s);
            if ((s->cstat & 1) == 0 && !enemy)
                continue;
            if (klabs(s->z - z) > (64 << 8))
                continue;  // another floor
            int32_t const otherRadius = (s->xrepeat > 60 && enemy) ? s_classInfo[SV_CLASS_BIG].radius : 192;
            if (FindDistance2D(s->x - pos.x, s->y - pos.y) < radius + otherRadius + 128)
                return 0;
        }
    return 1;
}

// Does the way from this sector to that player (for this class) go through sector avoidSect?
static int32_t Sv_PathEnters(int32_t const playerNum, int32_t const cls, int32_t sectNum, int32_t const avoidSect)
{
    if ((unsigned)playerNum >= SV_MAX_HUMANS || !s_flowValid[playerNum][cls])
        return 0;

    for (int32_t step = 0; step < 128 && (unsigned)sectNum < (unsigned)numsectors; ++step)
    {
        if (sectNum == avoidSect)
            return 1;
        int32_t const next = s_flowNext[playerNum][cls][sectNum];
        if (next >= 0 && Sv_OntoDeck(cls, next))
            return wall[next].nextsector == avoidSect;  // (on along a walkway: not followed)
        if (next >= 0)
            sectNum = wall[next].nextsector;
        else if (next <= -2)
            sectNum = s_teleDest[sectNum];
        else
            break;
    }
    return 0;
}

// How long the way from this point to that player really is: opening to opening (the search's
// cost also counts doors, drops and penalties). SV_UNREACHABLE when there is none.
static int32_t Sv_WalkLength(int32_t const playerNum, int32_t const cls, int32_t sectNum, vec2_t pos)
{
    if ((unsigned)playerNum >= SV_MAX_HUMANS || !s_flowValid[playerNum][cls] || (unsigned)sectNum >= (unsigned)numsectors
        || s_flowCost[playerNum][cls][sectNum] >= SV_UNREACHABLE)
        return SV_UNREACHABLE;

    int32_t length = 0;
    for (int32_t step = 0; step < 256 && (unsigned)sectNum < (unsigned)numsectors; ++step)
    {
        int32_t const next = s_flowNext[playerNum][cls][sectNum];
        if (next >= 0)
        {
            vec2_t const mid = Sv_WallMid(next);
            length += FindDistance2D(mid.x - pos.x, mid.y - pos.y);
            pos = mid;
            sectNum = wall[next].nextsector;
            if (Sv_OntoDeck(cls, next))
                break;  // (up onto a walkway: from there straight to them)
        }
        else if (next <= -2)
        {
            spritetype const *const tele = &sprite[-next - 2];
            length += FindDistance2D(tele->x - pos.x, tele->y - pos.y);
            pos = { sprite[tele->owner].x, sprite[tele->owner].y };
            sectNum = s_teleDest[sectNum];
        }
        else
            break;
    }

    DukePlayer_t const *const ps = g_player[playerNum].ps;
    return length + FindDistance2D(ps->pos.x - pos.x, ps->pos.y - pos.y);
}

// The Cycloid Emperor walks only on its field (A_MoveSprite: Survival_EmperorMayEnter): the sectors
// of the points below, each naming the sector it lies in. It comes in wave 10 on every map with a
// field (Sv_WaveBosses). sv_emperorfield sets one for a test.
struct SvFieldPoint_t
{
    int16_t level;
    int32_t x, y;
};

static SvFieldPoint_t const s_emperorFields[] = {
    // Hollywood Holocaust: the street and the cinema's forecourt.
    { 0, 10636, 45996 }, { 0, 9216, 50560 }, { 0, 7539, 41312 }, { 0, 13536, 48256 }, { 0, 7680, 49318 }, { 0, 1696, 45363 }, { 0, 17800, 62700 },
    { 0, 7850, 47957 },
    // Red Light District: the building site and its pavements.
    { 1, 7577, 31488 }, { 1, 7424, 15001 }, { 1, 2304, 20160 },
    // Movie Set: the lot round the space set.
    { 132, 42547, 6912 }, { 132, 35788, -192 }, { 132, 38105, 17132 }, { 132, 40448, 16902 }, { 132, 37120, 9241 },
    // Hotel Hell: the street at the front and the one at the back.
    { 135, 41952, -58720 }, { 135, 45240, -56377 }, { 135, 36608, -59289 }, { 135, 38900, -61050 },
    { 135, 51520, -50432 }, { 135, 48057, -42752 }, { 135, 48723, -50876 }, { 135, 48012, -46374 },
    // Duke-Burger: the road round the restaurant, with the lines along its middle.
    { 193, 26355, 32224 }, { 193, 34131, 16384 }, { 193, 31820, 42496 }, { 193, 41830, 36544 }, { 193, 15360, 30617 }, { 193, 35737, 45056 },
    { 193, 40704, 14950 }, { 193, 41984, 20601 }, { 193, 39347, 33856 }, { 193, 31712, 40128 }, { 193, 26880, 17587 }, { 193, 28339, 16128 },
    { 193, 27161, 16870 }, { 193, 18000, 31744 }, { 193, 24448, 24000 }, { 193, 36864, 48000 }, { 193, 41472, 31424 },
    { 193, 27400, 38000 }, { 193, 26325, 41557 },
    { -1, 0, 0 },  // (the end)
};

#define SV_MAX_FIELD_POINTS 64
static vec2_t  s_fieldPoint[SV_MAX_FIELD_POINTS];      // this map's field: its points,
static int16_t s_fieldPointSect[SV_MAX_FIELD_POINTS];  // the sector each lies in (-1: none)
static int32_t s_fieldPointCount;
static uint8_t s_emperorField[MAXSECTORS];             // and its sectors

static void Sv_SetEmperorField(vec2_t const *const points, int32_t const count)
{
    Bmemset(s_emperorField, 0, sizeof(s_emperorField));
    s_fieldPointCount = 0;
    for (int32_t i = 0; i < count && s_fieldPointCount < SV_MAX_FIELD_POINTS; ++i)
    {
        // Where floors lie above one another (Starlight Mall's roof over its atrium, its garage
        // under the lot), the one with the most room there.
        int16_t sect = -1;
        int32_t bestGap = INT32_MIN;
        for (int32_t s = 0; s < numsectors; ++s)
            if (inside(points[i].x, points[i].y, s) == 1)
            {
                int32_t const gap = getflorzofslope(s, points[i].x, points[i].y) - getceilzofslope(s, points[i].x, points[i].y);
                if (gap > bestGap)
                    sect = (int16_t)s, bestGap = gap;
            }
        s_fieldPoint[s_fieldPointCount] = points[i];
        s_fieldPointSect[s_fieldPointCount++] = sect;
        if (sect >= 0)
            s_emperorField[sect] = 1;
        else
            OSD_Printf("SV: the Cycloid Emperor's field point %d,%d lies in no sector\n", points[i].x, points[i].y);
    }
}

// This map's field from the table (Survival_OnLevelEntered).
static void Sv_LoadEmperorField(void)
{
    vec2_t points[SV_MAX_FIELD_POINTS];
    int32_t count = 0;
    for (SvFieldPoint_t const &p : s_emperorFields)
        if (p.level == s_level && p.level >= 0 && count < SV_MAX_FIELD_POINTS)
            points[count++] = { p.x, p.y };
    Sv_SetEmperorField(points, count);
}

static int32_t Sv_EmperorSector(int32_t const sectNum)
{
    return (unsigned)sectNum < (unsigned)numsectors && s_emperorField[sectNum];
}

// The Cycloid Emperor comes in wave 10 here.
static int32_t Sv_HasEmperorField(void)
{
    for (int32_t i = 0; i < s_fieldPointCount; ++i)
        if (s_fieldPointSect[i] >= 0)
            return 1;
    return 0;
}

int32_t Survival_EmperorMayEnter(int32_t const sectNum)
{
    return Sv_EmperorSector(sectNum);
}

// Sectors where full size bosses got stuck (this level): spawn points for them avoid ways
// through these.
#define SV_MAX_BIG_STUCK 8
static int16_t s_bigStuckSect[SV_MAX_BIG_STUCK];
static int32_t s_bigStuckCount;

static void Sv_AddBigStuckSect(int32_t const sectNum)
{
    if ((unsigned)sectNum >= (unsigned)numsectors || Sv_PlayerInSector(sectNum) >= 0)
        return;
    for (int32_t i = 0; i < s_bigStuckCount; ++i)
        if (s_bigStuckSect[i] == sectNum)
            return;
    if (s_bigStuckCount < SV_MAX_BIG_STUCK)
    {
        s_bigStuckSect[s_bigStuckCount++] = (int16_t)sectNum;
        SVLOG(1, "sect %d stops full size bosses: their spawn points avoid it\n", sectNum);
    }
}

// What a spawn point must be: see Sv_PickCandidate.
struct SvPick_t
{
    int32_t cls;
    int32_t avoidX, avoidY;  // away from this point (the other battalions of the wave)
    int32_t maxPathCost;     // a way to a player no longer than this (0: any)
    int32_t maxRelax;        // how far the rules may bend (see Sv_PickCandidate)
    int32_t emperor;         // on the Cycloid Emperor's field
    int32_t exclude;         // not this candidate
    int32_t excludeSect;     // nor one in this sector
    int32_t avoidSect;       // nor one whose way to the players goes through this sector
    int32_t maxDist;         // nor one farther than this from everyone, in a straight line (0: any)
    int32_t boss;            // for a boss: 20 m or more by the way, never in sight, no second-rate spots
    int32_t bossCloset;      // ... and (last choice) a closet behind a transporter whose way out nobody sees
    int32_t avoidBusy;       // nor a spot right where a battalion of this wave still has to come in
    int32_t avoidStarts;     // nor one within 8 m of a good player start (a player who is down comes back there)
    int32_t curatedOnly;     // only the map's own spots (svspots)
    int32_t avoidCount;      // nor one within 10 m of these (the spots of the wave's other squads)
    vec2_t  avoid[SV_MAX_BATTALIONS];
    int32_t squad;           // a squad of a wave: other zones and other directions from the players preferred
    int32_t squadCount;      // ... how many squads the wave has
    int32_t squadSize;       // ... how many this one has (a spot that takes fewer at once is less wanted)
    int32_t midX, midY;      // ... the players' middle
    int32_t zoneMask;        // ... the zones the wave's other squads come from
    int32_t openGround;      // last resort: automatic spots in open ground too (Sv_PickSquadSpot)
    int32_t alsoCls;         // walkers with jumpers among them: room, sight and way for jumpers too (-1: none)
    int32_t squadRules;      // ordinary battalions: never relax 3 (spots enemies got stuck at), and the
                             // map's own spots only 20 m or more away (not at relax 2)
    int32_t relaxUsed;       // out: how far the rules had to bend
    int32_t seenUsed;        // out: the spot is in sight
};

static SvPick_t Sv_Pick(int32_t const cls)
{
    SvPick_t o;
    o.cls = cls;
    o.avoidX = o.avoidY = INT32_MIN;
    o.maxPathCost = 0;
    o.maxRelax = 5;
    o.emperor = 0;
    o.exclude = -1;
    o.excludeSect = -1;
    o.avoidSect = -1;
    o.maxDist = 0;
    o.boss = 0;
    o.bossCloset = 0;
    o.avoidBusy = 0;
    o.avoidStarts = 0;
    o.curatedOnly = 0;
    o.avoidCount = 0;
    o.squad = 0;
    o.squadCount = 0;
    o.squadSize = 0;
    o.midX = o.midY = 0;
    o.zoneMask = 0;
    o.squadRules = 0;
    o.openGround = 0;
    o.alsoCls = -1;
    o.relaxUsed = -1;
    o.seenUsed = 0;
    return o;
}

// The way to the players a spawn point picked with these rules keeps (when there is one): 20 m
// or more at every level (25 m at relax 0). Nothing comes in near a player by the way.
static inline int32_t Sv_RelaxMinPath(int32_t const relax)
{
    return relax == 0 ? SV_MIN_SPAWN_DIST + SV_MIN_SPAWN_DIST / 4 : SV_MIN_SPAWN_DIST;
}

// The far end of the transporter a closet's way out starts with (-1: not a closet).
static int32_t Sv_ClosetExit(int32_t const playerNum, int32_t const cls, int32_t sectNum)
{
    if ((unsigned)playerNum >= SV_MAX_HUMANS || !s_flowValid[playerNum][cls])
        return -1;
    for (int32_t step = 0; step < 3 && (unsigned)sectNum < (unsigned)numsectors; ++step)
    {
        int32_t const next = s_flowNext[playerNum][cls][sectNum];
        if (next <= -2)
            return sprite[-next - 2].owner;
        if (next < 0)
            return -1;
        sectNum = wall[next].nextsector;
    }
    return -1;
}

// A closet whose way out starts with a transporter: its enemies come out one at a time.
static int32_t Sv_LowFlowSpot(int32_t const playerNum, int32_t const cls, int32_t sectNum)
{
    if ((unsigned)playerNum >= SV_MAX_HUMANS || !s_flowValid[playerNum][cls])
        return 0;
    for (int32_t step = 0; step < 3 && (unsigned)sectNum < (unsigned)numsectors; ++step)
    {
        int32_t const next = s_flowNext[playerNum][cls][sectNum];
        if (next <= -2)
            return 1;
        if (next < 0)
            return 0;
        sectNum = wall[next].nextsector;
    }
    return 0;
}

static int32_t Sv_BattalionsNear(int32_t const x, int32_t const y, int32_t const lowFlowOnly);
static int32_t Sv_SpotBusy(int32_t x, int32_t y);
static inline int32_t Sv_RelaxMinDist(int32_t const relax);
static int32_t Sv_PointInViewCone(int32_t const x, int32_t const y, int32_t const z, int32_t const sectNum);

struct SvPickBest_t
{
    int32_t index, score, level, seen;
};

#define SV_RECENT_SPOTS 16
struct SvRecentSpot_t
{
    int32_t x, y, tic;
};
static SvRecentSpot_t s_recentSpot[SV_RECENT_SPOTS];
static int32_t s_pickAvoidBusy;  // Sv_PickBattalionSpot: no spot where a battalion still has to come in
static int32_t s_recentSpotNext;

static void Sv_SpotUsed(int32_t const cand)
{
    s_cand[cand].lastUsedTic = s_tic;
    s_recentSpot[s_recentSpotNext] = { s_cand[cand].x, s_cand[cand].y, s_tic };
    s_recentSpotNext = (s_recentSpotNext + 1) % SV_RECENT_SPOTS;
}

static int32_t Sv_NearGoodStart(int32_t x, int32_t y, int32_t z);

// One look over the spawn points at one relax level (see Sv_PickCandidate); the best so far
// stays in best. *pOneCluster: cleared when the spots found lie more than 10 m apart.
// sv_spotwhy: why Sv_PickPass passed each candidate over (SV_WHY_*; SV_WHY_OK: it was a choice).
enum
{
    SV_WHY_OK, SV_WHY_EXCLUDED, SV_WHY_NOFIT, SV_WHY_EXPOSED, SV_WHY_NOTLISTED, SV_WHY_SEENRECENTLY, SV_WHY_CROWDED, SV_WHY_NOWAY,
    SV_WHY_WAYSHORT, SV_WHY_CLOSE, SV_WHY_SECONDRATE, SV_WHY_TAKEN, SV_WHY_AVOIDSECT, SV_WHY_BIGSTUCK, SV_WHY_CLOSET, SV_WHY_BOSSWAY,
    SV_WHY_LEAKY, SV_WHY_STUCKY, SV_WHY_NEARSTART, SV_WHY_BUSY, SV_WHY_SEEN, SV_WHY_COUNT
};
static char const *const s_whyName[SV_WHY_COUNT] = { "ok", "excluded", "no room for the class", "open ground or dropped", "not a listed spot",
                                                      "seen in the last 2 s", "within 10 m of another squad", "no way to the players",
                                                      "too short a way", "too close", "second-rate", "somebody stands there",
                                                      "way through the avoided sector", "big boss got stuck on the way", "closet",
                                                      "boss: way under 20 m", "showed before", "enemies got stuck there", "near a good start",
                                                      "a battalion still comes there", "in sight" };
static uint8_t *s_pickWhy;
#define SV_SKIP(r) { if (s_pickWhy) s_pickWhy[i] = (r); continue; }

static void Sv_PickPass(SvPick_t const &o, int32_t const relax, int32_t const secondRate, SvPickBest_t &best, int32_t *const pOneCluster)
{
    SvClassInfo_t const &ci = s_classInfo[o.cls];
    int32_t const withRelax1 = relax == 0 && o.maxRelax >= 1;  // relax 1 spots (20-25 m of way) go with relax 0
    int32_t const minDist = Sv_RelaxMinDist(relax);
    int32_t const minPath = Sv_RelaxMinPath(withRelax1 ? 1 : relax);
    int32_t const allowUnreachable = relax >= 4;
    int32_t firstX = INT32_MIN, firstY = 0;

    for (int32_t i = 0; i < s_candCount; ++i)
    {
        SvCandidate_t const &c = s_cand[i];
        if (i == o.exclude || c.sect == o.excludeSect || (o.emperor && !Sv_EmperorSector(c.sect)))
            SV_SKIP(SV_WHY_EXCLUDED);
        if (!Sv_CandidateFits(c, o.cls) || (o.alsoCls >= 0 && !Sv_CandidateFits(c, o.alsoCls)) || (o.emperor && !Sv_EmperorFits(c)))
            SV_SKIP(SV_WHY_NOFIT);
        // Never open ground the map lists, nor one of its own spots dropped at load (but the
        // Emperor's field); of the map's own spots, only one nobody has seen for 2 s.
        if (c.exposed && !o.emperor && !(o.openGround && !c.curated))
            SV_SKIP(SV_WHY_EXPOSED);
        if (o.curatedOnly && !c.curated)
            SV_SKIP(SV_WHY_NOTLISTED);
        if (o.squadRules && c.curated && relax == 2)
            SV_SKIP(SV_WHY_CLOSE);  // (10-20 m: automatic spots only)
        if (c.curated && s_tic - c.hiddenSince < 2 * SV_TICS)
            SV_SKIP(SV_WHY_SEENRECENTLY);
        int32_t crowded = 0;
        for (int32_t k = 0; k < o.avoidCount && !crowded; ++k)
            crowded = FindDistance2D(c.x - o.avoid[k].x, c.y - o.avoid[k].y) < 10 * SV_METER;
        if (crowded)
            SV_SKIP(SV_WHY_CROWDED);

        vec2_t const pos = { c.x, c.y };
        int32_t target;
        int32_t pathCost = Sv_NearestPathCost(o.cls, c.sect, pos, &target);
        if ((pathCost >= SV_UNREACHABLE && !allowUnreachable) || (o.maxPathCost > 0 && pathCost > o.maxPathCost))
            SV_SKIP(SV_WHY_NOWAY);
        if (pathCost < minPath || (o.alsoCls >= 0 && Sv_NearestPathCost(o.alsoCls, c.sect, pos, nullptr) < minPath))
            SV_SKIP(SV_WHY_WAYSHORT);  // (through a transporter, a spot can be much closer than it looks)

        int32_t const dist = Sv_NearestPlayerDist(c.x, c.y, Sv_CandidateEyeZ(c));
        if (dist < minDist || (o.maxDist > 0 && dist > o.maxDist))
            SV_SKIP(SV_WHY_CLOSE);
        if (secondRate && dist >= SV_MIN_SPAWN_DIST && pathCost >= SV_MIN_SPAWN_DIST)
            SV_SKIP(SV_WHY_SECONDRATE);  // the first look had it
        if (!Sv_SpotFree(c.sect, pos, ci.radius))
            SV_SKIP(SV_WHY_TAKEN);
        if (o.avoidSect >= 0 && pathCost < SV_UNREACHABLE && Sv_PathEnters(target, o.cls, c.sect, o.avoidSect))
            SV_SKIP(SV_WHY_AVOIDSECT);
        if (o.cls == SV_CLASS_BIG && !o.emperor && pathCost < SV_UNREACHABLE)  // (the Emperor stays on its field)
        {
            int32_t blocked = 0;
            for (int32_t k = 0; k < s_bigStuckCount && !blocked; ++k)
                blocked = c.sect == s_bigStuckSect[k] || Sv_PathEnters(target, o.cls, c.sect, s_bigStuckSect[k]);
            if (blocked)
                SV_SKIP(SV_WHY_BIGSTUCK);
        }
        // A closet with a transporter for a door: one battalion at a time; a boss only as the last
        // choice, and only when nobody sees where it comes out.
        if (pathCost < SV_UNREACHABLE && Sv_LowFlowSpot(target, o.cls, c.sect))
        {
            if (Sv_BattalionsNear(c.x, c.y, 1) > 0)
                SV_SKIP(SV_WHY_CLOSET);
            if (o.boss)
            {
                int32_t const exitSprite = Sv_ClosetExit(target, o.cls, c.sect);
                if (!o.bossCloset || (unsigned)exitSprite >= MAXSPRITES
                    || Sv_PointSeenByPlayers(sprite[exitSprite].x, sprite[exitSprite].y, sprite[exitSprite].z - (40 << 8), sprite[exitSprite].sectnum))
                    SV_SKIP(SV_WHY_CLOSET);
            }
        }
        else if (o.bossCloset)
            SV_SKIP(SV_WHY_CLOSET);
        if (o.boss && (pathCost < SV_MIN_SPAWN_DIST || (pathCost >= SV_UNREACHABLE && !o.emperor)))
            SV_SKIP(SV_WHY_BOSSWAY);  // a boss: 20 m or more by the way (the Emperor, held on its field: no way too, as the last choice)
        if (relax >= 2 && c.leaky)
            SV_SKIP(SV_WHY_LEAKY);
        if (c.stucky && relax < 3)
            SV_SKIP(SV_WHY_STUCKY);
        if (o.avoidStarts && Sv_NearGoodStart(c.x, c.y, c.z))
            SV_SKIP(SV_WHY_NEARSTART);
        if (o.avoidBusy && Sv_SpotBusy(c.x, c.y))
            SV_SKIP(SV_WHY_BUSY);
        if (pathCost >= SV_UNREACHABLE)
            pathCost = dist;
        int32_t const seen = Sv_CandidateSeen(c, o.cls) || (o.alsoCls >= 0 && Sv_CandidateSeen(c, o.alsoCls));
        if (seen)  // (never in sight, whatever the relax level)
            SV_SKIP(SV_WHY_SEEN);
        if (s_pickWhy)
            s_pickWhy[i] = SV_WHY_OK;

        // Prefer 20-50 m of path, enclosed spots, spots not used a moment ago, away from the
        // other battalions of this wave (planned or coming in), out of everyone's view.
        int32_t const level = secondRate ? 2 : withRelax1 && pathCost < Sv_RelaxMinPath(0) ? 1 : relax;
        // The map's own spots first (the better hidden, the more), then enclosed automatic ones.
        int32_t score = (c.curated ? 20000 + c.cover * 2000 : c.enclosed * 3000) - (level == 1 ? 8000 : secondRate ? 16000 : 0)
                        - (c.leaky ? 6000 : 0);  // (seen before)
        if (pathCost > 50 * SV_METER)
            score -= (pathCost - 50 * SV_METER) / 4;
        if (level == 1 && dist < 30 * SV_METER)
            score -= 2000;
        if (level == 2)
            score += max<int32_t>(0, pathCost - 10 * SV_METER) * 300 / SV_METER;  // second-rate: the farther the better
        // A spot (or one within 10 m of it) used a moment ago: less wanted for a few seconds, less
        // than a second-rate spot is, so a good spot waits a moment rather than losing.
        for (int32_t k = 0; k < SV_RECENT_SPOTS; ++k)
        {
            int32_t const age = s_tic - s_recentSpot[k].tic;
            if (age < 4 * SV_TICS && FindDistance2D(c.x - s_recentSpot[k].x, c.y - s_recentSpot[k].y) < 10 * SV_METER)
            {
                score -= 12000 * (4 * SV_TICS - age) / (4 * SV_TICS);
                break;
            }
        }
        score -= Sv_BattalionsNear(c.x, c.y, 0) * 6000;
        // A wave's squads: from parts of the map and directions from the players no other squad
        // comes from, at a spot that takes the whole squad at once.
        if (o.squad)
        {
            if (c.curated && !(o.zoneMask & (1 << c.zone)))
                score += 6000;
            if (o.avoidCount > 0)
            {
                int32_t const bearing = getangle(c.x - o.midX, c.y - o.midY);
                int32_t closest = 1024;
                for (int32_t k = 0; k < o.avoidCount; ++k)
                    closest = min<int32_t>(closest, klabs(((bearing - getangle(o.avoid[k].x - o.midX, o.avoid[k].y - o.midY) + 1024) & 2047) - 1024));
                if (closest >= 2048 / (o.squadCount + 1))
                    score += 3000;
            }
            if (c.curated && c.cap < o.squadSize)
                score -= 2000 * (o.squadSize - c.cap);
        }
        if (o.avoidX != INT32_MIN)
        {
            int32_t const sep = FindDistance2D(c.x - o.avoidX, c.y - o.avoidY);
            if (sep < 4096)
                score -= (4096 - sep) * 4;
        }
        if (seen && Sv_PointInViewCone(c.x, c.y, Sv_CandidateEyeZ(c), c.sect))
            score -= 6000;
        score += Sv_RandRange(6000);

        if (pOneCluster)
        {
            if (firstX == INT32_MIN)
                firstX = c.x, firstY = c.y;
            else if (FindDistance2D(c.x - firstX, c.y - firstY) > 10 * SV_METER)
                *pOneCluster = 0;
        }

        if (score > best.score)
        {
            best.index = i;
            best.score = score;
            best.level = level;
            best.seen = seen;
        }
    }
}

// The distance from players a spawn point picked with these rules keeps.
static inline int32_t Sv_RelaxMinDist(int32_t const relax)
{
    return (relax < 2 || relax == 4) ? SV_MIN_SPAWN_DIST : SV_MIN_SPAWN_DIST / 2;
}

// Pick a spawn point for this class: unseen, 20 m or more from everyone, reachable, free, not
// crowded. When a map can't offer that, the rules bend one step at a time: relax 1 the same
// with less choice, 2 unseen 10 m away in a straight line (behind a wall), 3 the same at spots
// enemies got stuck at, 4 unreachable 20 m away, 5 unreachable 10 m away. Never in sight (but the
// Cycloid Emperor on its field), never closer than 10 m, and never under 20 m by the way at any
// level. Battalions stop at relax 2 (bosses 3; the Emperor, on its field, goes on): with nobody to
// reach, they wait (Sv_PickBattalionSpot).
static int32_t Sv_PickCandidate(SvPick_t &o)
{
    SvPickBest_t best = { -1, INT32_MIN, -1, 0 };

    // Relax 0 and 1 together. When every spot found lies in one place (one way into the
    // players' part of the map), unseen spots 10 m away behind a wall (still 20 m by the way) are a
    // second-rate choice for ordinary enemies, so a wave still comes from more than one side.
    int32_t oneCluster = 1;
    Sv_PickPass(o, 0, 0, best, &oneCluster);
    if (best.index >= 0 && oneCluster && !o.boss && o.maxRelax >= 2)
        Sv_PickPass(o, 2, 1, best, nullptr);
    for (int32_t relax = 2; relax <= o.maxRelax && best.index < 0; ++relax)
        if (relax != 3 || !o.squadRules)
            Sv_PickPass(o, relax, 0, best, nullptr);

    o.relaxUsed = best.index >= 0 ? best.level : -1;
    o.seenUsed = best.index >= 0 && best.seen;
    return best.index;
}

//////////////////////////////////////////////////////////////////////////////
// Enemies
//////////////////////////////////////////////////////////////////////////////

struct SvEnemy_t
{
    int16_t sprite;
    int16_t picnum;
    uint8_t kind;
    uint8_t cls;
    uint8_t direct;          // sees its target: the game's own AI steers
    uint8_t healthScaled;
    uint8_t testKilled;      // sv_testkill hit it already (testKillTic: when; hit again a second later if it lives)
    uint8_t noKill;          // its death was counted already (it came back somehow): not again
    int32_t fullHealth;      // its health when it came in
    int32_t waterWait;       // seconds it has waited at the water's edge for a swimmer
    int32_t healthBase;      // health before scaling (0: whatever the script set)
    int32_t spawnTic;
    int32_t pathUntil;       // follow the path even while seeing the target
    uint8_t detour;          // its way to its target is much longer than the straight line (stands, balconies): it follows the way
    uint8_t detourOff;       // checks in a row since the way stopped being a detour (it stops at 2)
    int32_t jumpTic;         // when it last jumped up a ledge on its way
    int32_t jumpWall;        // the opening it jumped toward then (-1 once it got through)
    int32_t stuck;           // seconds without progress
    int32_t unreachable;     // seconds without a path to anybody
    int32_t unseen;          // seconds nobody saw it
    vec2_t  checkPos;
    int32_t lastWall;        // the opening it was heading to (-1: none, inside the player's sector or a transporter)
    int32_t target;          // the player it chases: the nearest by the way (-1: none)
    int32_t targetTic;       // when that was decided
    int32_t targetSeenTic;   // the last sight check that found it seeing that player
    int32_t pathCost;        // the way to its target, at the last check
    int32_t bestCost;        // the shortest way to a player it has had (since the paths last changed)
    int32_t flowStamp;       // the paths bestCost was measured on
    int32_t noProgress;      // seconds without getting closer (by the way, not in a straight line)
    int32_t directBest;      // seeing its target far away: the closest it has got (straight line)
    int32_t spawnCost;       // its way to a player when it came in
    vec2_t  wp;              // where it crosses the next opening (or a corner on the way there)
    int32_t wpWall, wpSect, wpTic, wpCorner;
    int32_t wpOver;          // ... the edge of a platform across the way it goes over instead (Sv_IslandAcross; -1: none)
    vec2_t  badCorner;       // a corner it got stuck at, avoided for a while
    int32_t badCornerUntil;
    vec2_t  unstickPoint;    // a short walk away from what it is stuck against
    int32_t unstickUntil;
    int32_t lastCand;        // the spawn point it came in at
    int32_t placeTic;        // when that was
    int32_t unstickTries;    // steps aside tried since it last got going (Sv_StartUnstick)
    int32_t held;            // seconds held at the foot of a step, fighting close below the player
    int32_t hiddenRun;       // checks in a row at which nobody could see any of it (Sv_PointHiddenWell)
    int32_t trapped;         // 'D' cut off, 'B' too big to get through, 'E' can't move, 'F' going round in circles; 0: not trapped (Sv_UpdateTrapped)
    vec2_t  loopAnchor;      // where its last 30 s began, for "going round in circles"
    int32_t loopTic;
    int32_t loopFar;         // the farthest it has got from there since
    int32_t loopSects;       // the sectors it has entered since
    int32_t loopSect;
    uint8_t loopVoid;        // ... and it saw its target, or had none, at some check: that time says nothing
    uint8_t looping;         // the last 30 s it went round in circles
    uint8_t queued;          // at the last check: held up by others ahead of it that get on (Sv_Queued)
    uint8_t nearMask;        // the players it is close to or in front of (no arrow to it for them)
    int32_t testKillTic;
    vec3_t  lastPos;         // where it was at its last update (the report of a death no player caused)
    int32_t lastSect;
    int32_t squishTic;       // when a closing sector (a door) last caught it (0: never)
    int32_t squishSect;
    int16_t locator;         // a Recon Patrol Vehicle: the locator it flies to (Sv_SteerRecon); -1: none
    int32_t bumpTic;         // the last time Sv_HelpFire nudged it (the enemy fire rate block)
    int32_t plainTic[SV_MAX_HUMANS];  // the last check that found it in plain view of that player (markers)
    uint8_t plainRun[SV_MAX_HUMANS];  // ... and how many checks in a row did
    uint8_t shrinkHits;      // shrinker hits taken toward being shrunk (Survival_ShrinkHit)
    int32_t heldLogTic;      // its last "held up" line (Sv_LogHeldUp; 0: none yet)
    int32_t outsideRun;      // checks in a row its position was not inside its own sector (the log)
    vec2_t  heldPos;         // where it has kept within 4 m of since heldSince, while it could be held up (Sv_HeldUp)
    int32_t heldSince;       // (0: not measured yet)
    int32_t lostRun;         // checks in a row with no way to any living player from where it can't get out (s_canLeave)
    int32_t hopTic;          // when it last hopped up a step on its way (Sv_Hop; 0: never)
    int32_t hopWall;         // the opening it hopped at then (-1 once it got through)
    int32_t hopRise;         // in a hop: how far it rises (0: not hopping)
    int32_t hopZ;            // ... from where its feet were when it took off
    int32_t hopLast;         // ... the last tic it was lifted (one missed: the hop is over)
    vec2_t  hopAim;          // ... the point past the opening it hops toward
    vec2_t  jumpAim;         // in a jump (Sv_JumpUpLedge): the point past the opening it jumps toward
    int32_t backOffLogTic;   // its last "backs off" line (Sv_BackOff; 0: none yet)
    int32_t climbTic;        // when it last climbed up a ledge on an ally's back (Sv_Climb; 0: never)
    int32_t climbWall;       // the opening it climbed at then
    int32_t climbRise;       // in a climb: how far it rises (0: not climbing)
    int32_t climbZ;          // ... from where its feet were when it started
    int32_t climbLast;       // ... the last tic it was held up (one missed: the climb is over)
    int32_t climbAlly;       // ... the ally it climbs on (a sprite)
    vec2_t  climbAim;        // ... the point past the lip it goes for
    int32_t climbSect;       // ... and the sector of that point (the ledge's, or the floor past a rim)
    int32_t braceFor;        // the climber it braces for (a sprite) ...
    int32_t braceUntil;      // ... until then (Sv_Climb; 0: none)
    int32_t climbDrop;       // a climb that fell short: until then it drops straight back to the foot
    int32_t storeyLogTic;    // its last "another storey" line (Survival_OwnStorey; 0: none yet)
};

static SvEnemy_t s_enemy[SV_MAX_ENEMIES];
static int32_t   s_enemyCount;
static int16_t   s_enemySlot[MAXSPRITES];

struct SvBattalion_t
{
    uint8_t kinds[8];
    int32_t count;
    int32_t spawned;
    int32_t cand;
    int32_t nextTic;
    int32_t cls;          // the class every member moves as (and the spot was chosen for)
    int32_t minDist;      // how far from players the spot was when chosen: kept for every member
    uint8_t mixed;        // walkers with jumpers among them (moves as walkers, at a spot jumpers fit too)
    int32_t blockedTic;   // since when somebody has stood on the spot (0: free)
    uint8_t lowFlow;      // its spot is a closet behind a transporter
    uint8_t relax, seen;  // how far the spawn rules had to bend for its spot (log)
    int32_t way;          // its spot's way to the nearest player (log)
    int32_t planTic;      // when it was meant to start coming in: everybody is in within 10 s of it
    uint8_t rerouted;     // moved to another spot after 8 s (the rest come quickly)
    uint8_t nearStart;    // its spot is within 8 m of a good start while someone is down (the 30 s step
                          // had nothing else): its members still come
};

static SvBattalion_t s_battalion[SV_MAX_BATTALIONS];
static int32_t s_battalionCount;

// A battalion of this wave still has to come in right there (4 m).
static int32_t Sv_SpotBusy(int32_t const x, int32_t const y)
{
    for (int32_t b = 0; b < s_battalionCount; ++b)
    {
        SvBattalion_t const &bat = s_battalion[b];
        if (bat.spawned < bat.count && (unsigned)bat.cand < (unsigned)s_candCount
            && FindDistance2D(s_cand[bat.cand].x - x, s_cand[bat.cand].y - y) < 4 * SV_METER)
            return 1;
    }
    return 0;
}

static int32_t Sv_BattalionsNear(int32_t const x, int32_t const y, int32_t const lowFlowOnly)
{
    int32_t n = 0;
    for (int32_t b = 0; b < s_battalionCount; ++b)
    {
        SvBattalion_t const &bat = s_battalion[b];
        if (bat.spawned >= bat.count || (unsigned)bat.cand >= (unsigned)s_candCount || (lowFlowOnly && !bat.lowFlow))
            continue;
        n += FindDistance2D(s_cand[bat.cand].x - x, s_cand[bat.cand].y - y) < 10 * SV_METER;
    }
    return n;
}
static uint8_t s_reserve[SV_MAX_QUEUE];  // enemies of this wave still to come (reinforcements)
static int32_t s_reserveCount;

static inline int32_t Sv_MiniOf(int32_t const kind)
{
    return kind == SVK_BATTLELORD ? SVK_MINILORD : kind == SVK_OVERLORD ? SVK_MINIOVERLORD : kind;
}

// A boss as it comes on this map. Full size Battlelords and Overlords never fit on Hollywood
// Holocaust and Gun Crazy (see their waves): one of a wave there (Damn I'm Good's, s_hardBosses)
// always comes as its small self, announced so, with the big one's health (Sv_SpawnEnemy). So they
// do on a map where few places with room for a big one lead to the players' starts (Hotel Hell:
// two on its front street, where two players see both, and the last one waited in the back street
// with no way to them). Everywhere else a big boss always comes full size.
static int32_t s_smallBosses;  // Sv_RateBossRoom

static inline int32_t Sv_BossKindHere(int32_t const kind)
{
    return s_smallBosses ? Sv_MiniOf(kind) : kind;
}

static inline int32_t Sv_KindClass(int32_t kind)
{
    kind = Sv_BossKindHere(kind);
    return s_kinds[kind].big ? SV_CLASS_BIG : s_kinds[kind].cls;
}

// Alive, or frozen (pal 1, no health): the wave waits until somebody shatters it. A small Overlord
// never thaws, so it keeps its mark.
static inline int32_t Sv_Stands(spritetype const *const s)
{
    return s->extra > 0 || s->pal == 1;
}

static int32_t Sv_EnemyAlive(SvEnemy_t const &e)
{
    spritetype const *const s = &sprite[e.sprite];
    if (s->statnum != STAT_ACTOR && s->statnum != STAT_ZOMBIEACTOR)
        return 0;
    if (s->picnum != e.picnum)
        return 0;
    // A Recon Patrol Vehicle shot down falls, then crashes and its pilot comes out (a Pig Cop that
    // joins the wave, Survival_ReconPilot): it counts until then, so the wave doesn't end before.
    if (e.kind == SVK_RECON)
        return 1;
    return Sv_Stands(s);
}

static int32_t Sv_PendingEnemies(void)
{
    int32_t pending = s_reserveCount;
    for (int32_t b = 0; b < s_battalionCount; ++b)
        pending += s_battalion[b].count - s_battalion[b].spawned;
    return pending;
}

static int32_t Sv_EnemiesLeft(void)
{
    return s_enemyCount + Sv_PendingEnemies();
}

static void Sv_DropLocator(SvEnemy_t &e);

static void Sv_RemoveEnemy(int32_t const index)
{
    Sv_DropLocator(s_enemy[index]);
    s_enemySlot[s_enemy[index].sprite] = -1;
    s_enemy[index] = s_enemy[--s_enemyCount];
    if (index < s_enemyCount)
        s_enemySlot[s_enemy[index].sprite] = index;
}

// An enemy of this kind comes later, as a reinforcement.
static void Sv_ReserveKind(int32_t const kind)
{
    if (s_reserveCount < SV_MAX_QUEUE)
        s_reserve[s_reserveCount++] = (uint8_t)kind;
    else
        SVLOG(1, "no room left in the reserve: a %s is dropped\n", s_kinds[kind].name);
}

// From Let's Rock up, a boss has a quarter less health (Sv_StartWave gives part of it to the
// wave's other enemies).
static int32_t Sv_HealthPercent(int32_t const boss)
{
    int32_t const humans = Sv_ActiveHumanCount();
    int32_t const percent = s_healthPercent[s_difficulty] * (100 + 25 * (humans - 1)) / 100;
    if (boss)
        return s_difficulty >= 1 ? percent * 75 / 100 : percent;
    return percent * s_waveHealthBonus / 100;
}

static int32_t Sv_RoomAt(int32_t cls, int32_t sectNum, vec2_t p);
static int32_t Sv_WallBlocks(int32_t cls, int32_t sectNum, int32_t wallNum);
static int32_t Sv_ExtraLifePresent(void);

// The squad member coming in now (Sv_UpdateBattalions): as far from the players on a ring point as
// its spot had to be, in a straight line and by the way (0: no floor, anyone else).
static int32_t s_memberMinDist, s_memberMinWay;

// The spot at which a member of a battalion appears: the spawn point itself when nobody stands
// there, else a point on one of two rings around it (about 1.5 and 3 m out for a walker, far
// enough from a body on the spot; along a corridor the points across it drop out). A ring point
// lies in the spot's sector, in a straight line from the spot, clear of its walls, with nobody on
// it and, when asked, out of every player's sight at every height the spot itself is tested at
// (feet, middle, head, eyes; a flyer up in the air too). Members start round the ring at different
// places. 0 if there is no such point.
static int32_t Sv_SpawnSpot(SvCandidate_t const &c, int32_t const cls, int32_t const member, vec2_t *const pOut, int32_t const unseen = 0)
{
    SvClassInfo_t const &ci = s_classInfo[cls];
    vec2_t const centre = { c.x, c.y };
    if (Sv_SpotFree(c.sect, centre, ci.radius))
    {
        *pOut = centre;
        return 1;
    }

    int32_t const step = ci.radius + 2 * 192;  // Sv_SpotFree: radius + 192 + 128 from another body
    int32_t const midZ = c.z - min<int32_t>(ci.halfH, c.gap / 2);
    int32_t const first = (member * 683 + Sv_RandRange(96)) & 2047;
    int32_t const startWall = sector[c.sect].wallptr;
    int32_t const endWall = startWall + sector[c.sect].wallnum;

    for (int32_t ring = 1; ring <= 2; ++ring)
        for (int32_t k = 0; k < 12; ++k)
        {
            int32_t const ang = (first + k * 2048 / 12) & 2047;
            int32_t const r = ring * step;
            vec2_t const p = { c.x + mulscale14(r, sintable[(ang + 512) & 2047]), c.y + mulscale14(r, sintable[ang & 2047]) };
            if (inside(p.x, p.y, c.sect) != 1 || !Sv_RoomAt(cls, c.sect, p) || !Sv_SpotFree(c.sect, p, ci.radius))
                continue;
            int32_t nearWall = 0;
            for (int32_t w = startWall; w < endWall && !nearWall; ++w)
                nearWall = Sv_WallBlocks(cls, c.sect, w)
                           && Sv_PointSegmentDist(p.x, p.y, wall[w].x, wall[w].y, wall[wall[w].point2].x, wall[wall[w].point2].y) < ci.radius + 64;
            if (nearWall)
                continue;
            SvCandidate_t ringSpot = c;
            ringSpot.x = p.x, ringSpot.y = p.y;
            ringSpot.z = getflorzofslope(c.sect, p.x, p.y);
            ringSpot.gap = ringSpot.z - getceilzofslope(c.sect, p.x, p.y);
            if (klabs(ringSpot.z - c.z) > (24 << 8) || ringSpot.gap < ci.halfH * 2
                || !cansee(c.x, c.y, midZ, c.sect, p.x, p.y, ringSpot.z - min<int32_t>(ci.halfH, ringSpot.gap / 2), c.sect))
                continue;  // a step, a low ceiling or a bend of the sector in between
            if (unseen && Sv_CandidateSeen(ringSpot, cls))
                continue;
            if ((s_memberMinDist > 0 && Sv_NearestPlayerDist(p.x, p.y, Sv_CandidateEyeZ(ringSpot)) < s_memberMinDist)
                || (s_memberMinWay > 0 && Sv_NearestPathCost(cls, c.sect, p, nullptr) < s_memberMinWay))
                continue;  // (up to 3.2 m nearer the players than the spot itself)
            *pOut = p;
            return 1;
        }

    return 0;
}

// -1: the engine refused (out of sprites), -2: somebody stands on the spot.
// Survival keeps track of this enemy from now on.
static void Sv_TrackEnemy(int32_t const spriteNum, int32_t const kind, int32_t const cls, int32_t const healthBase, int32_t const candIndex)
{
    spritetype const *const s = &sprite[spriteNum];
    SvEnemy_t &e = s_enemy[s_enemyCount];
    Bmemset(&e, 0, sizeof(e));
    e.sprite = spriteNum;
    e.picnum = s->picnum;
    e.kind = kind;
    e.cls = cls;
    e.spawnTic = s_tic;
    e.healthBase = healthBase;
    e.checkPos.x = s->x;
    e.checkPos.y = s->y;
    e.lastWall = -1;
    e.target = -1;
    e.pathCost = SV_UNREACHABLE;
    e.bestCost = SV_UNREACHABLE;
    e.directBest = INT32_MAX;
    e.flowStamp = -1;
    e.wpWall = -1;
    e.wpOver = -1;
    e.lastCand = candIndex;
    e.placeTic = s_tic;
    e.lastPos = s->xyz;
    e.lastSect = s->sectnum;
    e.locator = -1;
    s_enemySlot[spriteNum] = s_enemyCount++;
    s_markHalfH[spriteNum] = 0;
    s_hitBy[spriteNum] = -1;
    s_countedPic[spriteNum] = -1;
    s_zeroPic[spriteNum] = -1;
}

//////////////////////////////////////////////////////////////////////////////
// The Recon Patrol Vehicle
//
// It flies by its own code (actors.cpp, as in the campaign), from locator to locator: the campaign
// maps lay out its route with locator sprites, and with none it vanishes on its first tic. That is
// why it never came in Survival (no Survival map has any). Here each one gets a locator of its own,
// which Survival moves ahead of it every tic along its way to the player it chases (the other
// flyers' way), at a height it can fly through. Its code does the rest as in the campaign: once it
// has flown 4 seconds and a player is within about 17 m, it stops to fire its lasers, or fires on
// the move; shot down, it falls, crashes and its pilot, a Pig Cop, comes out (Survival_ReconPilot).
//////////////////////////////////////////////////////////////////////////////
#define SV_RECON_TAG    16384  // its locator's tag: this plus its sprite number (fits a tag; the maps' own are small)
#define SV_RECON_REPEAT 40     // its size and clipdist 32: the campaign maps'
#define SV_RECON_AHEAD  2048   // the locator stays this far ahead of it (its code slows down within 1524)

static void Sv_DropLocator(SvEnemy_t &e)
{
    int32_t const l = e.locator;
    e.locator = -1;
    if (l >= 0 && sprite[l].statnum == STAT_LOCATOR && sprite[l].picnum == LOCATORS && sprite[l].lotag == SV_RECON_TAG + e.sprite)
        A_DeleteSprite(l);
}

// Its size and its own locator, right after A_Spawn (0: no sprite left for the locator).
static int32_t Sv_ReconSetUp(int32_t const spriteNum)
{
    spritetype *const s = &sprite[spriteNum];
    int32_t const l = A_InsertSprite(s->sectnum, s->x, s->y, s->z, LOCATORS, 0, 0, 0, 0, 0, 0, spriteNum, STAT_LOCATOR);
    if (l < 0)
        return 0;
    sprite[l].cstat = 32768;
    sprite[l].lotag = (int16_t)(SV_RECON_TAG + spriteNum);
    s->xrepeat = s->yrepeat = SV_RECON_REPEAT;
    s->clipdist = 32;
    s->hitag = sprite[l].lotag;
    s->owner = l;
    actor[spriteNum].t_data[5] = sprite[l].lotag;  // (its code goes back to this tag when the next is missing)
    return 1;
}

// A Recon Patrol Vehicle crashed (its code): the Pig Cop that flew it comes out, as in the
// campaign, and joins the wave with its health scaled as any Pig Cop's. (Spawned here: Survival
// keeps the maps' own enemies out with monsters_off, which would keep it out too.)
void Survival_ReconPilot(int32_t const reconSprite)
{
    if (!g_survivalMode || (unsigned)reconSprite >= MAXSPRITES || s_state != SV_STATE_WAVE)
        return;
    int32_t const savedMonstersOff = ud.monsters_off;
    ud.monsters_off = 0;
    int32_t const spriteNum = A_Spawn(reconSprite, s_pigCopTile);
    ud.monsters_off = savedMonstersOff;
    // (If it can't be counted here, Sv_AdoptStrays counts it.)
    if ((unsigned)spriteNum >= MAXSPRITES || s_enemySlot[spriteNum] >= 0 || s_enemyCount >= SV_MAX_ENEMIES)
        return;
    spritetype const *const s = &sprite[spriteNum];
    if (s->picnum != s_pigCopTile || (s->statnum != STAT_ACTOR && s->statnum != STAT_ZOMBIEACTOR))
        return;
    if (s->statnum == STAT_ZOMBIEACTOR)
        changespritestat(spriteNum, STAT_ACTOR);
    actor[spriteNum].timetosleep = 0;
    Sv_TrackEnemy(spriteNum, SVK_PIGCOP, Sv_KindClass(SVK_PIGCOP), 0, -1);
    SVLOG(1, "the Pig Cop that flew a Recon Patrol Vehicle (now sprite %d, sect %d) joins the wave\n", spriteNum, (int32_t)s->sectnum);
}

static int32_t Sv_EnemyVisibleToPlayers(spritetype const *s, int32_t halfH);
static int32_t Sv_SpawnEnemy(int32_t kind, int32_t const candIndex, int32_t const member, int32_t const unseen = 0)
{
    if (s_enemyCount >= SV_MAX_ENEMIES || Numsprites >= MAXSPRITES - 1024)
        return -1;

    SvCandidate_t const &c = s_cand[candIndex];
    // The table's health, not the script's (Duke 3D gives the small Overlord 1, say). A big boss on
    // a map where it comes as its small self keeps the big one's.
    int32_t const healthBase = s_kinds[kind].health;
    kind = Sv_BossKindHere(kind);

    int32_t const cls = Sv_KindClass(kind);
    vec2_t pos;
    if (!Sv_SpawnSpot(c, cls, member, &pos, unseen))
        return -2;

    int32_t const tile = Sv_KindTile(kind);
    int32_t z = getflorzofslope(c.sect, pos.x, pos.y);
    int32_t ang = 0;

    // Face the nearest player.
    {
        int32_t bestDist = INT32_MAX;
        for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
        {
            if (!Sv_PlayerAlive(p))
                continue;
            DukePlayer_t const *const ps = g_player[p].ps;
            int32_t const d = FindDistance2D(ps->pos.x - pos.x, ps->pos.y - pos.y);
            if (d < bestDist)
                bestDist = d, ang = getangle(ps->pos.x - pos.x, ps->pos.y - pos.y);
        }
    }

    int32_t const savedMonstersOff = ud.monsters_off;
    ud.monsters_off = 0;
    int32_t const spriteNum = A_InsertSprite(c.sect, pos.x, pos.y, z, tile, 0, 0, 0, ang, 0, 0, -1, STAT_DEFAULT);
    sprite[spriteNum].pal = s_kinds[kind].pal;
    A_Spawn(-1, spriteNum);
    ud.monsters_off = savedMonstersOff;

    spritetype *const s = &sprite[spriteNum];
    if (s->statnum != STAT_ZOMBIEACTOR && s->statnum != STAT_ACTOR)
    {
        A_DeleteSprite(spriteNum);
        return -1;
    }

    if (cls == SV_CLASS_FLY)
    {
        int32_t const ceilZ = getceilzofslope(c.sect, pos.x, pos.y);
        s->z = max<int32_t>(ceilZ + s_classInfo[SV_CLASS_FLY].halfH * 2 + 1024, z - (40 << 8));
    }
    if (kind == SVK_RECON && !Sv_ReconSetUp(spriteNum))
    {
        A_DeleteSprite(spriteNum);
        return -1;
    }

    changespritestat(spriteNum, STAT_ACTOR);
    actor[spriteNum].timetosleep = 0;
    actor[spriteNum].bpos = *(vec3_t *)s;
    A_PlayAlertSound(spriteNum);
    A_Spawn(spriteNum, TRANSPORTERSTAR);
    A_PlaySound(s_soundSpawn, spriteNum);

    Sv_TrackEnemy(spriteNum, kind, cls, healthBase, candIndex);
    if (kind == SVK_RECON)
        s_enemy[s_enemySlot[spriteNum]].locator = s->owner;  // (Sv_ReconSetUp)

    SVLOG(2, "spawned %s (sprite %d) at candidate sect %d (%d,%d)\n", s_kinds[kind].name, spriteNum, c.sect, pos.x, pos.y);
    if (g_survivalLog && Sv_EnemyVisibleToPlayers(s, s_classInfo[cls].halfH))
        OSD_Printf("SV: %s (sprite %d) came in in sight of a player, sect %d\n", s_kinds[kind].name, spriteNum, c.sect);
    return spriteNum;
}

// The kind of a live enemy sprite, -1 for one Survival never sends.
static int32_t Sv_KindOfSprite(spritetype const *const s)
{
    int32_t const smallOne = s->pal == s_kinds[SVK_CAPTAIN].pal;
    if (s->picnum == LIZTROOP)
        return smallOne ? SVK_CAPTAIN : SVK_TROOPER;
    if (s->picnum == BOSS1)
        return smallOne ? SVK_MINILORD : SVK_BATTLELORD;
    if (s->picnum == BOSS3)
        return smallOne ? SVK_MINIOVERLORD : SVK_OVERLORD;
    for (int32_t k = 0; k < SVK_COUNT; ++k)
        if (Sv_KindTile(k) == s->picnum)
            return k;
    return -1;
}

// An enemy Survival did not send (a script that brings one back, a boss that calls for help):
// during a wave it joins the count (arrows, "enemies left") once there is room; between waves it
// stays as the game made it and joins at the next wave. A kind Survival never sends stays the
// game's own, uncounted. Nobody is taken off the map.
static void Sv_AdoptStrays(void)
{
    static int16_t const stats[2] = { STAT_ACTOR, STAT_ZOMBIEACTOR };
    for (int32_t st = 0; st < 2; ++st)
    {
        int32_t i = headspritestat[stats[st]];
        while (i >= 0)
        {
            int32_t const next = nextspritestat[i];
            spritetype *const s = &sprite[i];
            if (s_enemySlot[i] >= 0 || s->picnum == APLAYER || !A_CheckEnemySprite(s))
            {
                i = next;
                continue;
            }

            // Standing (blocking) at exactly 0 health for a second: the script still treats it as
            // alive and it keeps fighting, so it belongs to the wave again (with 1 health).
            // (A dying one also stands at 0 for a moment, but it no longer wants to move.)
            int32_t const moveId = AC_MOVE_ID(actor[i].t_data);
            int32_t const zero = s->extra == 0 && (s->cstat & 1) && s->pal != 1 && moveId > 0 && moveId < g_scriptSize - 1 && apScript[moveId] > 0;
            int32_t const zeroAgain = zero && s_zeroPic[i] == s->picnum;
            s_zeroPic[i] = zero ? s->picnum : -1;

            if (s->extra > 0 || zeroAgain)
            {
                int32_t const kind = Sv_KindOfSprite(s);
                // Counted dead already (it came back somehow): it still has to die for the wave to
                // end, but its death is not counted twice.
                int32_t const counted = s_countedPic[i] == s->picnum;
                if (s_state == SV_STATE_WAVE && kind >= 0 && s_enemyCount < SV_MAX_ENEMIES)
                {
                    SVLOG(1, "an enemy nobody sent (%s, sprite %d, sect %d, tile %d, stat %d, health %d, pal %d%s) joins the wave\n",
                          s_kinds[kind].name, i, (int32_t)s->sectnum, (int32_t)s->picnum, (int32_t)s->statnum, (int32_t)s->extra,
                          (int32_t)s->pal, counted ? ", counted dead before" : "");
                    if (zeroAgain)
                        s->extra = 1;
                    if (s->statnum == STAT_ZOMBIEACTOR)
                        changespritestat(i, STAT_ACTOR);
                    actor[i].timetosleep = 0;
                    Sv_TrackEnemy(i, kind, Sv_KindClass(kind), 0, -1);
                    s_enemy[s_enemySlot[i]].healthScaled = 1;  // it keeps the health it has
                    s_enemy[s_enemySlot[i]].noKill = counted;
                }
            }
            i = next;
        }
    }
}

// A player is down (comes back soon, at a start): no enemy is sent next to the good starts.
static int32_t Sv_SomeoneDown(void)
{
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
        if (Sv_PlayerValid(p) && !Sv_PlayerAlive(p) && !s_parked[p])
            return 1;
    return 0;
}

// The wave being planned (Sv_PlanBattalions): its squads' spots so far and their zones, the
// players' middle, and which spots a squad may take now (Sv_PickSquadSpot).
struct SvSquadPlan_t
{
    int32_t active, count;
    int32_t curatedOnly, shared;  // only the map's own spots; another squad's spot allowed
    int32_t openGround;           // the last resort: open ground too (20 m, out of sight)
    int32_t midX, midY;
    int32_t zoneMask;
    int32_t spotCount;
    vec2_t  spot[SV_MAX_BATTALIONS];
};
static SvSquadPlan_t s_squadPlan;
static int32_t s_squadWaiting;  // the last plan had no spot for a squad: they wait (corner text)
// Per class of squad (walkers with their jumpers, jumpers alone, flyers; bosses last), see
// Sv_PickSquadSpot: since when its squads have found no spot by the usual rules (0: one has since,
// or a wave started), and since when none has come in at all but by the 30 s step.
static int32_t s_noSpotSince[SV_CLASSES + 1];
static int32_t s_noneInSince[SV_CLASSES + 1];
static int32_t s_lastWaitTic[SV_CLASSES + 1];  // when a squad of the class last found no spot at all
static int32_t s_openGroundSquads;  // squads sent to open ground as the last resort, this game
static int32_t s_escalatedSquads;   // squads that came in after waiting 30 s, this game
static int32_t s_farthestLogTic = INT32_MIN / 2;

// The middle of the players alive (0, 0 with nobody alive).
static void Sv_PlayersMiddle(int32_t *const pX, int32_t *const pY)
{
    int32_t alive = 0;
    int64_t sumX = 0, sumY = 0;
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
        if (Sv_PlayerAlive(p))
            sumX += g_player[p].ps->pos.x, sumY += g_player[p].ps->pos.y, ++alive;
    *pX = alive ? (int32_t)(sumX / alive) : 0;
    *pY = alive ? (int32_t)(sumY / alive) : 0;
}

// A battalion takes this spot. Each member checks again as it comes in that the spot is still out
// of sight, minDist or more away in a straight line and 20 m or more by the way (Sv_UpdateBattalions).
static void Sv_TakeSpot(SvBattalion_t &b, int32_t const cand, int32_t const minDist, int32_t const relax, int32_t const seen)
{
    b.cand = cand;
    b.minDist = minDist;
    b.relax = (uint8_t)max<int32_t>(relax, 0);
    b.seen = (uint8_t)seen;
    b.blockedTic = 0;
    Sv_SpotUsed(cand);
    SvCandidate_t const &c = s_cand[cand];
    vec2_t const pos = { c.x, c.y };
    int32_t target;
    b.way = Sv_NearestPathCost(b.cls, c.sect, pos, &target);
    b.lowFlow = b.way < SV_UNREACHABLE && Sv_LowFlowSpot(target, b.cls, c.sect);
    b.nearStart = Sv_SomeoneDown() && Sv_NearGoodStart(c.x, c.y, c.z);
}

// A spawn point for a battalion of this class. Bosses: see the steps below.
static int32_t Sv_PickBattalionSpot(SvBattalion_t &b, int32_t const avoidX, int32_t const avoidY, int32_t const exclude)
{
    SvPick_t o = Sv_Pick(b.cls);
    o.boss = s_kinds[b.kinds[0]].boss;
    o.avoidBusy = s_pickAvoidBusy;
    o.avoidStarts = Sv_SomeoneDown();
    o.avoidX = avoidX;
    o.avoidY = avoidY;
    o.exclude = exclude;
    o.openGround = s_squadPlan.active && s_squadPlan.openGround;
    o.alsoCls = b.mixed ? SV_CLASS_JUMP : -1;
    if (s_squadPlan.active && !o.boss)
    {
        o.squad = 1;
        o.squadCount = s_squadPlan.count;
        o.squadSize = b.count;
        o.midX = s_squadPlan.midX;
        o.midY = s_squadPlan.midY;
        o.zoneMask = s_squadPlan.zoneMask;
        o.curatedOnly = s_squadPlan.curatedOnly;
        if (!s_squadPlan.shared)
        {
            o.avoidCount = s_squadPlan.spotCount;
            for (int32_t k = 0; k < o.avoidCount; ++k)
                o.avoid[k] = s_squadPlan.spot[k];
        }
    }
    int32_t cand = -1;

    // The Emperor comes only on its field, out of sight like everyone and 20 m or more by the way.
    // Until there is such a spot it waits.
    if (b.kinds[0] == SVK_EMPEROR)
    {
        o.emperor = 1;
        cand = Sv_PickCandidate(o);
        o.emperor = 0;
    }

    if (cand < 0 && b.cls == SV_CLASS_BIG && b.kinds[0] != SVK_EMPEROR)
    {
        // A full size boss, always full size: 20 m or more by the way and out of sight, else from
        // a closet behind a transporter whose way out nobody sees (one at a time), else at a spot
        // retired because enemies got stuck there. Nothing like that: it comes a little later (after
        // 30 s at the farthest free spot nobody sees, Sv_PickSquadSpot). Only a wave that has gone on
        // for a minute bends that (out of sight, 10 m away in a straight line, still 20 m by the way).
        static int32_t const steps[4][3] = { { 2, 0, 1 }, { 2, 1, 1 }, { 3, 0, 1 }, { 2, 0, 0 } };
        int32_t const waveTics = s_state == SV_STATE_WAVE ? s_stateTics : 0;
        int32_t const lastStep = waveTics >= 60 * SV_TICS ? 4 : 3;
        for (int32_t k = 0; k < lastStep && cand < 0; ++k)
        {
            o.maxRelax = steps[k][0];
            o.bossCloset = steps[k][1];
            o.boss = steps[k][2];
            cand = Sv_PickCandidate(o);
        }
        if (cand >= 0 && !o.boss)
            SVLOG(1, "no spot 20 m away and unseen for the %s for %d s: it comes closer\n", s_kinds[b.kinds[0]].name, waveTics / SV_TICS);
        o.boss = 1;
        o.bossCloset = 0;
    }

    if (cand < 0 && b.cls != SV_CLASS_BIG)
    {
        // Ordinary enemies (and small bosses): 20 m or more by the way always, 10 m or more in a
        // straight line at worst, and the map's own spots 20 m or more; never a spot enemies got
        // stuck at (relax 3) nor one with no way to the players (relax 4 and 5): while nobody can
        // be reached (everyone up on a ledge, say), the squads wait.
        o.maxRelax = o.openGround ? 1 : 2;  // (open ground: 20 m)
        o.squadRules = 1;
        cand = Sv_PickCandidate(o);
        if (cand < 0 && avoidX != INT32_MIN)
        {
            o.avoidX = o.avoidY = INT32_MIN;
            cand = Sv_PickCandidate(o);
        }
    }

    if (cand >= 0)
    {
        // Every member checks again that the spot is unseen and far enough: in a straight line 15 m
        // for the map's own spots (hidden by measure), as far as the pick asked for automatic ones;
        // 20 m by the way.
        int32_t const minDist = s_cand[cand].curated ? 15 * SV_METER : Sv_RelaxMinDist(o.relaxUsed);
        Sv_TakeSpot(b, cand, minDist, o.relaxUsed, o.seenUsed);
    }
    return cand;
}

// When a battalion planned at this spot for this moment can come in: right after any battalion
// still to come at the same spot (no waiting at a blocked spot).
static int32_t Sv_ChainStart(SvBattalion_t const &b, int32_t const base)
{
    int32_t start = base;
    for (int32_t o2 = 0; o2 < s_battalionCount; ++o2)
    {
        SvBattalion_t const &prev = s_battalion[o2];
        if (&prev == &b || prev.spawned >= prev.count
            || FindDistance2D(s_cand[prev.cand].x - s_cand[b.cand].x, s_cand[prev.cand].y - s_cand[b.cand].y) >= 4 * SV_METER)
            continue;
        int32_t const end = max(prev.nextTic, s_tic) + (prev.count - prev.spawned) * (SV_TICS / 3 + SV_TICS / 4);
        start = max(start, end + SV_TICS * 3 / 2);
    }
    return start;
}

// The last step for a squad that has waited 30 s (Sv_PickSquadSpot): of the free spawn points
// nobody sees (open ground too, never one of the map's own spots dropped at load), the farthest from
// every player in a straight line, 20 m or more away straight and by the way. Never one with no way
// to the players (for each class of a mixed squad): while nobody can be reached, the squad waits.
// A full size boss alone: a spot with no way to the players too, but only where players can get to
// and back from (s_playable; after the others: it waits there and fights whoever comes), so no wave
// waits for ever because the players stand where it can't walk. First, while someone is down,
// those 8 m or more from the good starts (where they come back); then those with a way; then those
// no enemy was seen at as it came in; then those enemies never got stuck at.
static int32_t Sv_FarthestHidden(int32_t const cls, int32_t const alsoCls, int32_t const boss)
{
    SvClassInfo_t const &ci = s_classInfo[cls];
    int32_t const someoneDown = Sv_SomeoneDown();
    int32_t const big = cls == SV_CLASS_BIG;
    int32_t best = -1, bestTier = -1, bestDist = -1;
    for (int32_t i = 0; i < s_candCount; ++i)
    {
        SvCandidate_t const &c = s_cand[i];
        if ((c.exposed && c.curated) || !Sv_CandidateFits(c, cls) || (alsoCls >= 0 && !Sv_CandidateFits(c, alsoCls)))
            continue;
        if (c.curated && s_tic - c.hiddenSince < 2 * SV_TICS)
            continue;
        vec2_t const pos = { c.x, c.y };
        int32_t const dist = Sv_NearestPlayerDist(c.x, c.y, Sv_CandidateEyeZ(c));
        int32_t target;
        int32_t way = Sv_NearestPathCost(cls, c.sect, pos, &target);
        int32_t const reach = way < SV_UNREACHABLE;
        if (!reach && (!big || !s_playable[c.sect]))
            continue;  // (no way: a full size boss only, and only where players can get to it)
        if (alsoCls >= 0)
        {
            int32_t const alsoWay = Sv_NearestPathCost(alsoCls, c.sect, pos, nullptr);
            if (alsoWay >= SV_UNREACHABLE)
                continue;
            way = min(way, alsoWay);
        }
        if (dist < SV_MIN_SPAWN_DIST || way < SV_MIN_SPAWN_DIST)
            continue;
        if (!Sv_SpotFree(c.sect, pos, ci.radius) || Sv_SpotBusy(c.x, c.y))
            continue;
        if (reach && Sv_LowFlowSpot(target, cls, c.sect) && (boss || Sv_BattalionsNear(c.x, c.y, 1) > 0))
            continue;  // (a closet behind a transporter: one battalion at a time, never a boss)
        int32_t bigStuck = 0;
        for (int32_t k = 0; cls == SV_CLASS_BIG && k < s_bigStuckCount && !bigStuck; ++k)
            bigStuck = c.sect == s_bigStuckSect[k];
        if (bigStuck)
            continue;
        if (Sv_CandidateSeen(c, cls) || (alsoCls >= 0 && Sv_CandidateSeen(c, alsoCls)))
            continue;
        int32_t const nearStart = someoneDown && Sv_NearGoodStart(c.x, c.y, c.z);
        int32_t const tier = !nearStart * 8 + reach * 4 + !c.leaky * 2 + !c.stucky;
        if (tier > bestTier || (tier == bestTier && dist > bestDist))
            best = i, bestTier = tier, bestDist = dist;
    }
    return best;
}

static char const *Sv_SpotKindName(SvCandidate_t const &c)
{
    return c.curated ? "listed spot" : c.exposed ? "open ground" : "automatic spot";
}

// A squad's spot (Sv_PlanBattalions), in this order: one of the map's own spots 10 m or more from
// the wave's other squads; one another squad uses, when this squad can still start by latest
// (right after the other); an automatic spot 10 m or more from the others; any automatic spot.
// Never in sight, never in open ground (Sv_PickBattalionSpot). A boss (alone) takes its own steps.
//
// Squads always get in while the players can be reached. Squads of a class that has found no spot
// that way for a while bend the rules one step at a time, the longer they have waited, each step only
// when the ones before find nothing now:
//   5 s:  an automatic spot in open ground, 20 m or more away, straight and by the way;
//   30 s: the free spot farthest from every player that nobody sees, 20 m or more away, straight
//         and by the way (Sv_FarthestHidden; a full size boss: with no way if need be, where
//         players can get).
// Never in sight (whoever is looking where), never under 20 m by the way, never with no way to the
// players (but a full size boss after 30 s): while everyone is out of a class's reach (up on a
// ledge), its squads wait (the corner says ENEMIES ON THEIR WAY), however long it takes. The clocks are per class
// (walkers with their jumpers, jumpers alone, flyers, bosses). The 5 s one runs while the class's
// squads find no spot by the usual rules; the 30 s one while none of them comes in at all
// (squads still coming in by the 5 s step keep it at 0, one sent by the 30 s step does not: the rest
// of the class's squads then come without waiting again). Both stop when a squad of the class finds a
// spot by the usual rules, when none of its squads has been left waiting for 15 s (a waiting squad
// tries again within about 11 s while there's room for it), or when a wave starts. So a squad sent
// round or held back by the alive limit, planned later, waits the 5 and 30 s like the first.
static int32_t Sv_PickSquadSpot(SvBattalion_t &b, int32_t const base, int32_t const latest)
{
    static int32_t const order[4][2] = { { 1, 0 }, { 1, 1 }, { 0, 0 }, { 0, 1 } };  // the map's own spots only, shared
    int32_t const boss = s_kinds[b.kinds[0]].boss;
    int32_t const clock = boss ? SV_CLASSES : b.cls;
    if ((s_noSpotSince[clock] || s_noneInSince[clock]) && s_tic - s_lastWaitTic[clock] >= 15 * SV_TICS)
        s_noSpotSince[clock] = s_noneInSince[clock] = 0;
    int32_t cand = boss ? Sv_PickBattalionSpot(b, INT32_MIN, INT32_MIN, -1) : -1;  // (a boss: its own steps)
    for (int32_t k = 0; k < 4 && cand < 0 && !boss; ++k)
    {
        if (order[k][0] && !s_spotMap)
            continue;
        s_squadPlan.curatedOnly = order[k][0];
        s_squadPlan.shared = order[k][1];
        SvBattalion_t const saved = b;
        cand = Sv_PickBattalionSpot(b, INT32_MIN, INT32_MIN, -1);
        if (cand >= 0 && k == 1 && Sv_ChainStart(b, base) > latest)
        {
            b = saved;
            cand = -1;
        }
    }
    s_squadPlan.curatedOnly = s_squadPlan.shared = 0;

    if (cand >= 0)
    {
        s_noSpotSince[clock] = s_noneInSince[clock] = 0;
        return cand;
    }
    if (!s_noSpotSince[clock])
        s_noSpotSince[clock] = s_tic;
    if (!s_noneInSince[clock])
        s_noneInSince[clock] = s_tic;
    int32_t const waited = s_tic - s_noSpotSince[clock];
    int32_t const noneIn = s_tic - s_noneInSince[clock];

    // 5 s, the last resort on any map whose spots can't take a squad: an automatic spot in open
    // ground, out of sight now and 20 m or more from every player (straight and by the way; a boss
    // keeps its own steps).
    if (waited >= 5 * SV_TICS)
    {
        s_squadPlan.openGround = 1;
        cand = Sv_PickBattalionSpot(b, INT32_MIN, INT32_MIN, -1);
        s_squadPlan.openGround = 0;
        if (cand >= 0)
        {
            s_noneInSince[clock] = 0;
            ++s_openGroundSquads;
            SVLOG(1, "no hidden spot for %d s: a squad of %d %s comes in open ground at sect %d, out of sight, %d m away (last resort %d)\n",
                  waited / SV_TICS, b.count, s_kinds[b.kinds[0]].name, (int32_t)s_cand[cand].sect,
                  Sv_NearestPlayerDist(s_cand[cand].x, s_cand[cand].y, s_cand[cand].z) / SV_METER, s_openGroundSquads);
            return cand;
        }
    }
    // 30 s: the free spot farthest from every player that nobody sees, 20 m or more away straight
    // and by the way (a full size boss: with no way to the players if need be, where players can get).
    if (noneIn >= 30 * SV_TICS && b.kinds[0] != SVK_EMPEROR)  // (the Emperor never leaves its field)
    {
        cand = Sv_FarthestHidden(b.cls, b.mixed ? SV_CLASS_JUMP : -1, boss);
        if (cand >= 0)
        {
            Sv_TakeSpot(b, cand, SV_MIN_SPAWN_DIST, 2, 0);
            ++s_escalatedSquads;
            SVLOG(1, "no spot for %d s: a squad of %d %s comes at the farthest spot nobody sees, sect %d (%s), %d m away (%d m by the way; escalation %d)\n",
                  noneIn / SV_TICS, b.count, s_kinds[b.kinds[0]].name, (int32_t)s_cand[cand].sect,
                  Sv_SpotKindName(s_cand[cand]), Sv_NearestPlayerDist(s_cand[cand].x, s_cand[cand].y, s_cand[cand].z) / SV_METER,
                  b.way < SV_UNREACHABLE ? b.way / SV_METER : -1, s_escalatedSquads);
            return cand;
        }
        if (Sv_LogEvery(s_farthestLogTic, 10))
            SVLOG(1, "no free spot nobody sees 20 m away for a squad of %d %s after %d s: it waits\n", b.count, s_kinds[b.kinds[0]].name,
                  noneIn / SV_TICS);
    }
    s_lastWaitTic[clock] = s_tic;
    return -1;
}

// Turn the wave list into squads at spawn points; the rest waits as reinforcements. A squad holds
// one class of mover (walkers can't leave a flyer's pocket; jumpers go with walkers, at a spot both
// fit); bosses, small ones too, come alone. The others usually come as 4 to 8 squads (about 6 each,
// 8 at most, the Assault Captains spread out: one to a squad while there are 8 or fewer; past about
// 64 of them, as many squads of 8 as it takes, while the battalion slots last), at spots
// 10 m or more apart where the map has room and 20 m or more from every player by the way, from
// different parts of the map and different directions where it can (Sv_PickSquadSpot). The squads
// start within 3 s, members 0.3-0.4 s apart: a wave is in within about 7 s, and Sv_UpdateBattalions
// makes sure of 10.
static void Sv_PlanBattalions(uint8_t const *const kinds, int32_t const count, int32_t const startDelay)
{
    int32_t const room = max<int32_t>(0, s_maxAlive - s_enemyCount - (Sv_PendingEnemies() - s_reserveCount));
    int32_t const now = min(count, room);
    int32_t const slots = SV_MAX_BATTALIONS - s_battalionCount;

    static uint8_t byClass[SV_CLASSES][SV_MAX_QUEUE];
    int32_t classCount[SV_CLASSES] = {}, captains[SV_CLASSES] = {};
    for (int32_t i = 0; i < now; ++i)
    {
        // Bosses (small ones too) each come alone, as the full size ones: under their own rules
        // (Sv_PickSquadSpot). Jumpers go with the walkers (b.mixed).
        int32_t const own = Sv_KindClass(kinds[i]);
        int32_t const c = s_kinds[kinds[i]].boss ? SV_CLASS_BIG : own == SV_CLASS_JUMP ? SV_CLASS_WALK : own;
        byClass[c][classCount[c]++] = kinds[i];
    }
    // Captains first: squads are dealt their members in turn, so each gets one at most.
    for (int32_t c = 0; c < SV_CLASSES; ++c)
        for (int32_t i = 0; i < classCount[c]; ++i)
            if (byClass[c][i] == SVK_CAPTAIN)
            {
                byClass[c][i] = byClass[c][captains[c]];
                byClass[c][captains[c]++] = SVK_CAPTAIN;
            }

    // How many squads: 4 to 8 for the ordinary enemies, about 6 each, shared out between the
    // walkers (jumpers with them) and the flyers by their numbers (one at least each, and enough
    // that none has more than 8, nor two Assault Captains while there are 8 or fewer); fewer, bigger
    // ones (8 at most each) past 8 squads or when the battalion slots run short: past about 64
    // ordinary enemies there are more than 8 squads.
    int32_t groups[SV_CLASSES] = {}, formed[SV_CLASSES] = {}, total = 0, ordinary = 0;
    for (int32_t c = 0; c < SV_CLASSES; ++c)
        if (c != SV_CLASS_BIG)
            ordinary += classCount[c];
    int32_t const k = ordinary > 0 ? min<int32_t>(clamp<int32_t>((ordinary + 5) / 6, 4, 8), ordinary) : 0;
    for (int32_t c = 0; c < SV_CLASSES; ++c)
    {
        if (c == SV_CLASS_BIG)
            groups[c] = classCount[c];
        else if (classCount[c] > 0)
            groups[c] = min<int32_t>(classCount[c], max<int32_t>(max<int32_t>((k * classCount[c] + ordinary / 2) / ordinary, 1),
                                                                 max<int32_t>((classCount[c] + 7) / 8, min<int32_t>(captains[c], 8))));
        total += groups[c];
    }
    // At most 8 squads of ordinary enemies while none gets more than 8 (past about 64, as many squads
    // of 8 as it takes) and no more than the free slots: the class with the most squads gives one up
    // (keeping one captain to a squad but for the slots). What still doesn't fit comes later (below).
    int32_t ordinaryGroups = total - groups[SV_CLASS_BIG];
    while (total > slots || ordinaryGroups > 8)
    {
        int32_t most = -1;
        for (int32_t c = 0; c < SV_CLASSES; ++c)
            if (c != SV_CLASS_BIG && groups[c] > 1 && groups[c] > (classCount[c] + 7) / 8
                && (total > slots || groups[c] > min<int32_t>(captains[c], 8)) && (most < 0 || groups[c] > groups[most]))
                most = c;
        if (most < 0)
            break;
        --groups[most];
        --total;
        --ordinaryGroups;
    }

    // The players' middle: squads come from different directions around it.
    Bmemset(&s_squadPlan, 0, sizeof(s_squadPlan));
    s_squadPlan.active = 1;
    s_squadPlan.count = total;
    Sv_PlayersMiddle(&s_squadPlan.midX, &s_squadPlan.midY);

    int32_t planned = 0, made = 0, noSpot = 0;
    int32_t firstTic = INT32_MAX, lastTic = INT32_MIN;
    int32_t const latest = s_tic + startDelay + 4 * SV_TICS;  // a squad sharing a spot still starts by then

    // Round robin over the classes, so walkers and flyers come in at the same time.
    for (int32_t g = 0; g < SV_MAX_QUEUE && made < total && s_battalionCount < SV_MAX_BATTALIONS; ++g)
    {
        for (int32_t c = 0; c < SV_CLASSES && s_battalionCount < SV_MAX_BATTALIONS; ++c)
        {
            if (g >= groups[c])
                continue;

            SvBattalion_t &b = s_battalion[s_battalionCount];
            Bmemset(&b, 0, sizeof(b));
            // Dealt in turn: squad g of this class has members g, g + groups, g + 2 groups ...
            for (int32_t i = g; i < classCount[c] && b.count < (c == SV_CLASS_BIG ? 1 : 8); i += groups[c])
                b.kinds[b.count++] = byClass[c][i];
            // A boss moves as its own class. Walkers with jumpers among them move and pick their spot
            // as walkers, at one jumpers fit too (b.mixed); jumpers alone move as jumpers.
            b.cls = c;
            if (c == SV_CLASS_BIG && b.count > 0)
                b.cls = Sv_KindClass(b.kinds[0]);
            else if (c == SV_CLASS_WALK)
            {
                int32_t jumpers = 0;
                for (int32_t i = 0; i < b.count; ++i)
                    jumpers += Sv_KindClass(b.kinds[i]) == SV_CLASS_JUMP;
                if (b.count > 0 && jumpers == b.count)
                    b.cls = SV_CLASS_JUMP;
                b.mixed = jumpers > 0 && jumpers < b.count;
            }
            ++formed[c];
            ++made;
            if (!b.count)
                continue;

            int32_t const base = s_tic + startDelay + planned * 3 * SV_TICS / max<int32_t>(total, 1) + Sv_RandRange(SV_TICS / 2);
            if (Sv_PickSquadSpot(b, base, latest) < 0)
            {
                if (Sv_LogEvery(s_noSpotLogTic, 10))
                    SVLOG(1, "no spawn point for a squad of %d %s: they come later\n", b.count, s_kinds[b.kinds[0]].name);
                for (int32_t i = 0; i < b.count; ++i)
                    Sv_ReserveKind(b.kinds[i]);
                s_reserveNotBefore = s_tic + SV_TICS;
                noSpot = 1;
                continue;
            }

            SvCandidate_t const &spot = s_cand[b.cand];
            if (s_squadPlan.spotCount < SV_MAX_BATTALIONS)
                s_squadPlan.spot[s_squadPlan.spotCount++] = { spot.x, spot.y };
            if (spot.curated)
                s_squadPlan.zoneMask |= 1 << spot.zone;
            b.planTic = s_tic + startDelay;
            // A spot still busy long after the wave's start: the squads there come in as one stream.
            b.nextTic = min(Sv_ChainStart(b, base), max(base, s_tic + startDelay + 6 * SV_TICS));
            firstTic = min(firstTic, b.nextTic);
            lastTic = max(lastTic, b.nextTic + (b.count - 1) * (SV_TICS * 3 / 10 + 2));
            ++planned;
            ++s_battalionCount;

            char how[80] = "";
            if (b.relax > 0 || b.seen || b.lowFlow)
                Bsnprintf(how, sizeof(how), ", relax %d%s%s", b.relax, b.seen ? ", in sight" : "", b.lowFlow ? ", closet" : "");
            SVLOG(1, "battalion of %d (first: %s) at sect %d (%s), %d m away (%d m by the way)%s, in %.1f s\n", b.count,
                  s_kinds[Sv_BossKindHere(b.kinds[0])].name, spot.sect, spot.curated ? "listed spot" : "automatic spot",
                  Sv_NearestPlayerDist(spot.x, spot.y, spot.z) / SV_METER, b.way < SV_UNREACHABLE ? b.way / SV_METER : -1, how,
                  (b.nextTic - s_tic) / (double)SV_TICS);
        }
    }
    s_squadPlan.active = 0;
    s_squadWaiting = noSpot;

    if (planned > 1)
        SVLOG(1, "%d battalions come in over %.1f s\n", planned, (lastTic - firstTic) / (double)SV_TICS);

    // Whatever did not fit (the alive limit, no battalion slots, more than 8 to a squad) comes as
    // reinforcements.
    for (int32_t c = 0; c < SV_CLASSES; ++c)
        for (int32_t i = 0; i < classCount[c]; ++i)
            if (i % max<int32_t>(groups[c], 1) >= formed[c] || i / max<int32_t>(groups[c], 1) >= (c == SV_CLASS_BIG ? 1 : 8))
                Sv_ReserveKind(byClass[c][i]);
    for (int32_t i = now; i < count; ++i)
        Sv_ReserveKind(kinds[i]);
}

// The rest of a battalion goes to another spawn point (never in sight: Sv_PickBattalionSpot): like a
// squad being planned, 10 m or more from the other battalions still coming in and from another part
// of the map where it can (the map's own spots first), else any. 0 if there is none.
static int32_t Sv_MoveBattalion(SvBattalion_t &bat, char const *const why)
{
    int32_t const oldSect = s_cand[bat.cand].sect;
    int32_t picked = -1;
    if (!s_kinds[bat.kinds[0]].boss)
    {
        Bmemset(&s_squadPlan, 0, sizeof(s_squadPlan));
        Sv_PlayersMiddle(&s_squadPlan.midX, &s_squadPlan.midY);
        for (int32_t b = 0; b < s_battalionCount; ++b)
        {
            SvBattalion_t const &other = s_battalion[b];
            if (&other == &bat || other.spawned >= other.count || (unsigned)other.cand >= (unsigned)s_candCount)
                continue;
            SvCandidate_t const &spot = s_cand[other.cand];
            if (s_squadPlan.spotCount < SV_MAX_BATTALIONS)
                s_squadPlan.spot[s_squadPlan.spotCount++] = { spot.x, spot.y };
            if (spot.curated)
                s_squadPlan.zoneMask |= 1 << spot.zone;
        }
        s_squadPlan.count = s_squadPlan.spotCount + 1;
        s_squadPlan.active = 1;
        s_squadPlan.openGround = s_cand[bat.cand].exposed && !s_cand[bat.cand].curated;
        for (int32_t k = s_spotMap ? 0 : 1; k < 2 && picked < 0; ++k)
        {
            s_squadPlan.curatedOnly = k == 0;
            picked = Sv_PickBattalionSpot(bat, INT32_MIN, INT32_MIN, bat.cand);
        }
        s_squadPlan.active = 0;
        s_squadPlan.curatedOnly = 0;
    }
    if (picked < 0)
        picked = Sv_PickBattalionSpot(bat, INT32_MIN, INT32_MIN, bat.cand);
    if (picked < 0)
        return 0;
    char const *const ground = s_cand[bat.cand].exposed ? ", open ground" : "";
    if (bat.count - bat.spawned == 1)
        SVLOG(1, "battalion at sect %d (%s): the last one comes at sect %d (relax %d%s)\n", oldSect, why, s_cand[bat.cand].sect, bat.relax,
              ground);
    else
        SVLOG(1, "battalion at sect %d (%s): the other %d come at sect %d (relax %d%s)\n", oldSect, why, bat.count - bat.spawned,
              s_cand[bat.cand].sect, bat.relax, ground);
    bat.nextTic = s_tic + SV_TICS / 2;
    return 1;
}

// The rest of a battalion comes later, as reinforcements.
static void Sv_DisbandBattalion(SvBattalion_t &bat, char const *const why)
{
    if (bat.count - bat.spawned == 1)
        SVLOG(1, "battalion at sect %d (%s): the last one comes later\n", s_cand[bat.cand].sect, why);
    else
        SVLOG(1, "battalion at sect %d (%s): the other %d come later\n", s_cand[bat.cand].sect, why, bat.count - bat.spawned);
    for (int32_t k = bat.spawned; k < bat.count; ++k)
        Sv_ReserveKind(bat.kinds[k]);
    bat.count = bat.spawned;
}

// Enemies still to come but none alive for a while: plan all of them again.
static void Sv_Replan(char const *const why)
{
    uint8_t kinds[SV_MAX_QUEUE];
    int32_t count = 0;
    for (int32_t b = 0; b < s_battalionCount; ++b)
        for (int32_t k = s_battalion[b].spawned; k < s_battalion[b].count && count < SV_MAX_QUEUE; ++k)
            kinds[count++] = s_battalion[b].kinds[k];
    for (int32_t r = 0; r < s_reserveCount && count < SV_MAX_QUEUE; ++r)
        kinds[count++] = s_reserve[r];

    OSD_Printf("SV: %s with %d enemies to come: planning them again\n", why, count);
    s_battalionCount = 0;
    s_reserveCount = 0;
    s_reserveNotBefore = 0;
    Sv_PlanBattalions(kinds, count, 0);
}

static void Sv_UpdateBattalions(void)
{
    int32_t anyoneAlive = 0;
    for (int32_t p = 0; p < SV_MAX_HUMANS && !anyoneAlive; ++p)
        anyoneAlive = Sv_PlayerAlive(p);

    for (int32_t b = 0; b < s_battalionCount; ++b)
    {
        SvBattalion_t &bat = s_battalion[b];
        if (bat.spawned >= bat.count)
            continue;
        // Nobody alive, or the alive limit reached: nothing comes in, and the clock below waits.
        if (!anyoneAlive || s_enemyCount >= s_maxAlive)
        {
            ++bat.planTic;
            bat.nextTic = max(bat.nextTic, s_tic + 1);
            continue;
        }
        // Everybody in within 10 s: at 8 s the rest moves to another free spot nobody sees and comes
        // quickly; at 10 s whatever is left comes later, as reinforcements.
        int32_t const age = s_tic - bat.planTic;
        if (age >= 10 * SV_TICS)
        {
            Sv_DisbandBattalion(bat, "not in after 10 s");
            s_reserveNotBefore = max(s_reserveNotBefore, s_tic + SV_TICS);
            continue;
        }
        if (age >= 8 * SV_TICS && !bat.rerouted)
        {
            bat.rerouted = 1;
            s_pickAvoidBusy = 1;
            if (Sv_MoveBattalion(bat, "not in after 8 s"))
                bat.nextTic = s_tic;
            s_pickAvoidBusy = 0;
        }
        if (s_tic < bat.nextTic)
            continue;

        SvCandidate_t const &c = s_cand[bat.cand];
        int32_t const kind = bat.kinds[bat.spawned];
        int32_t const memberCls = Sv_KindClass(kind) == SV_CLASS_JUMP ? SV_CLASS_JUMP : bat.cls;

        // Every member checks the spot is still out of sight and far enough, in a straight line
        // and by the way (20 m), as it moves: players move.
        // A ring point, when somebody stands on the spot, keeps the same floor (Sv_SpawnSpot). While
        // someone is down, no member comes within 8 m of a good start (unless the spot was taken
        // there, the 30 s step having nothing else).
        s_memberMinDist = bat.minDist;
        s_memberMinWay = SV_MIN_SPAWN_DIST;
        {
            int32_t const tooClose = Sv_NearestPlayerDist(c.x, c.y, Sv_CandidateEyeZ(c)) < bat.minDist
                                     || Sv_NearestPathCost(memberCls, c.sect, { c.x, c.y }, nullptr) < SV_MIN_SPAWN_DIST;
            int32_t const nearStart = !bat.nearStart && Sv_SomeoneDown() && Sv_NearGoodStart(c.x, c.y, c.z);
            if (tooClose || nearStart || Sv_CandidateSeen(c, memberCls))
            {
                if (!Sv_MoveBattalion(bat, tooClose ? "a player came close" : nearStart ? "a player is down, a start is near" : "in sight"))
                    bat.nextTic = s_tic + SV_TICS;
                continue;
            }
        }

        int32_t const result = Sv_SpawnEnemy(kind, bat.cand, bat.spawned, 1);
        if (result == -2)
        {
            // Somebody stands there: try again shortly; after half a second the rest goes to a free
            // spot elsewhere (a narrow spot takes one at a time).
            if (!bat.blockedTic)
                bat.blockedTic = s_tic;
            int32_t moved = 0;
            if (s_tic - bat.blockedTic >= SV_TICS / 2)
            {
                s_pickAvoidBusy = 1;
                moved = Sv_MoveBattalion(bat, "the spot is taken");
                s_pickAvoidBusy = 0;
            }
            if (moved)
                bat.blockedTic = 0;
            else
                bat.nextTic = s_tic + 6;
            continue;
        }
        bat.blockedTic = 0;

        ++bat.spawned;
        if (result == -1)
        {
            // The engine refused (out of sprites): later, as a reinforcement.
            if (++s_spawnFailures <= 40)
                Sv_ReserveKind(kind);
            else
                OSD_Printf("SV: the engine keeps refusing new enemies: a %s is dropped\n", s_kinds[kind].name);
            s_reserveNotBefore = s_tic + 2 * SV_TICS;
            continue;
        }
        // The next one 0.3-0.4 s later (0.23 s once the squad was moved after 8 s).
        bat.nextTic = s_tic + (bat.rerouted ? 7 : SV_TICS * 3 / 10 + Sv_RandRange(4));
    }

    s_memberMinDist = s_memberMinWay = 0;

    // Drop finished battalions.
    int32_t out = 0;
    for (int32_t b = 0; b < s_battalionCount; ++b)
        if (s_battalion[b].spawned < s_battalion[b].count)
            s_battalion[out++] = s_battalion[b];
    s_battalionCount = out;

    // Reinforcements once there's room for a few (and somebody to fight them).
    if (anyoneAlive && s_reserveCount > 0 && s_battalionCount == 0 && s_tic >= s_reserveNotBefore
        && s_enemyCount <= s_maxAlive - min<int32_t>(4, s_reserveCount))
    {
        int32_t const count = min<int32_t>(s_reserveCount, s_maxAlive - s_enemyCount);
        uint8_t kinds[SV_MAX_QUEUE];
        Bmemcpy(kinds, s_reserve, count);
        Bmemmove(s_reserve, s_reserve + count, s_reserveCount - count);
        s_reserveCount -= count;
        Sv_PlanBattalions(kinds, count, 0);
    }
}

//////////////////////////////////////////////////////////////////////////////
// Steering
//////////////////////////////////////////////////////////////////////////////

// Its middle, then its knees and head (half of it showing over a low wall or a ledge counts).
static int32_t Sv_EnemyVisibleToPlayers(spritetype const *const s, int32_t const halfH)
{
    int32_t const ceilZ = (unsigned)s->sectnum < (unsigned)numsectors ? getceilzofslope(s->sectnum, s->x, s->y) + 512 : INT32_MIN;
    int32_t const heights[3] = { s->z - halfH, max(s->z - (24 << 8), ceilZ), max(s->z - 2 * halfH + 1024, ceilZ) };
    int32_t sx = s->x, sy = s->y;
    Sv_OffSectorLine(sx, sy, s->sectnum);
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
    {
        if (!Sv_PlayerAlive(p))
            continue;
        DukePlayer_t const *const ps = g_player[p].ps;
        for (int32_t k = 0; k < 3; ++k)
            if (cansee(ps->pos.x, ps->pos.y, ps->pos.z, ps->cursectnum, sx, sy, heights[k], s->sectnum))
                return 1;
    }
    return 0;
}

// Nobody sees any of an enemy of this class standing (feet) at x,y,z: its middle, knees and head
// as above, and its left and right edges at its middle, as each player sees it (across their line
// of sight to it). checkMiddle 0: the middle, knees and head were found hidden already.
static int32_t Sv_PointHiddenWell(int32_t const x, int32_t const y, int32_t const z, int32_t const sectNum, int32_t const cls,
                                  int32_t const checkMiddle = 1)
{
    if ((unsigned)sectNum >= (unsigned)numsectors)
        return 0;
    int32_t const halfH = s_classInfo[cls].halfH;
    int32_t const radius = s_classInfo[cls].radius;
    int32_t const ceilZ = getceilzofslope(sectNum, x, y) + 512;
    int32_t const heights[3] = { z - halfH, max(z - (24 << 8), ceilZ), max(z - 2 * halfH + 1024, ceilZ) };
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
    {
        if (!Sv_PlayerAlive(p))
            continue;
        DukePlayer_t const *const ps = g_player[p].ps;
        for (int32_t k = 0; k < 3 && checkMiddle; ++k)
            if (cansee(ps->pos.x, ps->pos.y, ps->pos.z, ps->cursectnum, x, y, heights[k], sectNum))
                return 0;
        int32_t const dx = x - ps->pos.x, dy = y - ps->pos.y;
        int32_t const len = FindDistance2D(dx, dy);
        if (len < 64)
            return 0;  // (right where the player stands)
        for (int32_t side = -1; side <= 1; side += 2)
        {
            int32_t const sx = x - side * (int32_t)((int64_t)dy * radius / len);
            int32_t const sy = y + side * (int32_t)((int64_t)dx * radius / len);
            int16_t sideSect = (int16_t)sectNum;
            updatesector(sx, sy, &sideSect);
            if (sideSect >= 0 && cansee(ps->pos.x, ps->pos.y, ps->pos.z, ps->cursectnum, sx, sy, heights[0], sideSect))
                return 0;
        }
    }
    return 1;
}

// Steering between sectors. The flow field gives the opening (red wall) to go through; the point
// to walk to on it is chosen so that the enemy walks straight to it without brushing solid walls,
// has room on the other side (long openings can end in thin corners), and heads where it goes next.

static int64_t Sv_Cross(vec2_t const o, vec2_t const a, vec2_t const b)
{
    return (int64_t)(a.x - o.x) * (b.y - o.y) - (int64_t)(a.y - o.y) * (b.x - o.x);
}

static int32_t Sv_SegmentsCross(vec2_t const a, vec2_t const b, vec2_t const c, vec2_t const d)
{
    int64_t const d1 = Sv_Cross(c, d, a), d2 = Sv_Cross(c, d, b);
    int64_t const d3 = Sv_Cross(a, b, c), d4 = Sv_Cross(a, b, d);
    return ((d1 > 0 && d2 < 0) || (d1 < 0 && d2 > 0)) && ((d3 > 0 && d4 < 0) || (d3 < 0 && d4 > 0));
}

static int32_t Sv_SegmentDist(vec2_t const a, vec2_t const b, vec2_t const c, vec2_t const d)
{
    if (Sv_SegmentsCross(a, b, c, d))
        return 0;
    int32_t dist = Sv_PointSegmentDist(a.x, a.y, c.x, c.y, d.x, d.y);
    dist = min(dist, Sv_PointSegmentDist(b.x, b.y, c.x, c.y, d.x, d.y));
    dist = min(dist, Sv_PointSegmentDist(c.x, c.y, a.x, a.y, b.x, b.y));
    dist = min(dist, Sv_PointSegmentDist(d.x, d.y, a.x, a.y, b.x, b.y));
    return dist;
}

// A wall this class can't go through.
static int32_t Sv_WallBlocks(int32_t const cls, int32_t const sectNum, int32_t const wallNum)
{
    walltype const *const w = &wall[wallNum];
    if (w->nextsector < 0 || (w->cstat & 1))
        return 1;
    int32_t penalty;
    return !Sv_EdgePassable(cls, sectNum, wallNum, &penalty);
}

// Openings into sectors that are no closer to the player (by the way) than this one count as walls
// for walking straight: cutting through them would only lead back (L-shaped sectors).
static int32_t Sv_WallBlocksWay(int32_t const cls, int32_t const sectNum, int32_t const wallNum, int32_t const playerNum)
{
    if (Sv_WallBlocks(cls, sectNum, wallNum))
        return 1;
    if ((unsigned)playerNum >= SV_MAX_HUMANS)
        return 0;
    int32_t const next = wall[wallNum].nextsector;
    if ((unsigned)next < (unsigned)numsectors && (s_islandOf[next] == sectNum || s_islandOf[sectNum] == next))
        return 0;  // across an island (or out of one): back into the same sector
    return Sv_FlowCost(playerNum, cls, next) >= Sv_FlowCost(playerNum, cls, sectNum);
}

// A walk straight from a (in sectNum) to b runs into a wall this class can't go through: glass or
// a fence the player is seen through, the edge of a floor too high for it, the water's edge. Or
// into a ledge it only gets up where its way leads (Sv_HighLedge: a pig cop stood at the backs of
// the seats in Hollywood's cinema, looking at a player over them). Sector by sector along the line.
static int32_t Sv_HighLedge(int32_t cls, int32_t sectNum, int32_t wallNum, vec2_t const *ends);
static int32_t Sv_StraightBlocked(int32_t const cls, int32_t sectNum, vec2_t const a, vec2_t const b)
{
    double const rx = b.x - a.x, ry = b.y - a.y;
    double done = 0;
    for (int32_t step = 0; step < 32 && (unsigned)sectNum < (unsigned)numsectors; ++step)
    {
        if (inside(b.x, b.y, sectNum) == 1)
            return 0;
        int32_t exitWall = -1;
        double exitT = 2;
        for (int32_t w = sector[sectNum].wallptr, end = w + sector[sectNum].wallnum; w < end; ++w)
        {
            walltype const *const c = &wall[w], *const d = &wall[c->point2];
            double const sx = d->x - c->x, sy = d->y - c->y, den = rx * sy - ry * sx;
            if (den == 0)
                continue;
            double const t = ((c->x - a.x) * sy - (c->y - a.y) * sx) / den, u = ((c->x - a.x) * ry - (c->y - a.y) * rx) / den;
            if (u >= 0 && u <= 1 && t > done && t <= 1 && t < exitT)
                exitT = t, exitWall = w;
        }
        if (exitWall < 0)
            return 0;
        if (Sv_WallBlocks(cls, sectNum, exitWall) || Sv_HighLedge(cls, sectNum, exitWall, nullptr))
            return 1;
        sectNum = wall[exitWall].nextsector;
        done = exitT;
    }
    return 0;
}

// Things that stand in the way inside sectors (crates, statues, the Stadium's props; not
// enemies nor players): boxes the enemies walk round. Looked at again every 10 s.
#define SV_MAX_BLOCKERS 512
struct SvBlocker_t
{
    int32_t x, y, half;  // half: half the box's width (clipdist * 4)
};
static SvBlocker_t s_blocker[SV_MAX_BLOCKERS];
static int16_t s_blockerFirst[MAXSECTORS];
static uint8_t s_blockerCount[MAXSECTORS];
static int32_t s_blockerCountAll;
static int32_t s_blockerTic;

static int32_t Sv_EmperorStands(SvEnemy_t const &e);
static void Sv_RefreshBlockers(int32_t const force)
{
    if (!force && s_tic - s_blockerTic < 10 * SV_TICS)
        return;
    s_blockerTic = s_tic;
    s_blockerCountAll = 0;
    // The lowest middle of a body on foot (A_MoveSprite clips it there, 1024 up and down): a thing
    // whose top stays under that is walked over. Mall's teddy bears are 0.33 m high, and one by shop
    // 92's door had shut the shop to walkers.
    int32_t lowMid = INT32_MAX;
    for (int32_t c = 0; c < SV_CLASSES; ++c)
        if (!s_classInfo[c].fly)
            lowMid = min(lowMid, s_classInfo[c].stepH);
    for (int32_t sect = 0; sect < numsectors; ++sect)
    {
        s_blockerFirst[sect] = (int16_t)s_blockerCountAll;
        s_blockerCount[sect] = 0;
        int32_t const floorZ = sector[sect].floorz;
        for (int32_t SPRITES_OF_SECT(sect, j))
        {
            spritetype const *const spr = &sprite[j];
            if ((spr->cstat & 1) == 0 || (spr->cstat & 48) != 0 || spr->clipdist == 0 || spr->xrepeat == 0 || spr->statnum == MAXSTATUS
                || spr->statnum == STAT_PLAYER || spr->statnum == STAT_PROJECTILE || spr->picnum == APLAYER
                || (A_CheckEnemySprite(spr) && (s_enemySlot[j] < 0 || !Sv_EmperorStands(s_enemy[s_enemySlot[j]]))))
                continue;
            if (spr->z < floorZ - (64 << 8))
                continue;  // hangs high above the floor
            int32_t height;
            if (spr->z + spriteheightofs(j, &height, 1) - height >= floorZ - lowMid + 1024 + 256)
                continue;  // too low to stop a body
            if (s_blockerCountAll >= SV_MAX_BLOCKERS || s_blockerCount[sect] == UINT8_MAX)
                break;
            SvBlocker_t &b = s_blocker[s_blockerCountAll++];
            b.x = spr->x;
            b.y = spr->y;
            b.half = spr->clipdist << 2;
            ++s_blockerCount[sect];
        }
    }
}

// Is this point inside a blocking thing's box (grown by the clearance)?
static int32_t Sv_InBlocker(int32_t const sectNum, vec2_t const p, int32_t const clearance)
{
    for (int32_t k = s_blockerFirst[sectNum], end = k + s_blockerCount[sectNum]; k < end; ++k)
    {
        SvBlocker_t const &b = s_blocker[k];
        if (klabs(p.x - b.x) < b.half + clearance && klabs(p.y - b.y) < b.half + clearance)
            return 1;
    }
    return 0;
}

// A swinging door that stands open in this sector, once all of them have swung open.
static int32_t Sv_InLeaf(int32_t const sectNum, vec2_t const p, int32_t const clearance)
{
    for (int32_t k = 0; k < s_leafCount && s_tic > 3 * SV_TICS; ++k)
        if (s_islandOf[s_leaf[k]] == sectNum)
            for (int32_t w = sector[s_leaf[k]].wallptr, end = w + sector[s_leaf[k]].wallnum; w < end; ++w)
                if (Sv_BoxDist(p.x, p.y, w) < clearance)
                    return 1;
    return 0;
}

static int32_t Sv_HasLeaf(int32_t const sectNum)
{
    for (int32_t k = 0; k < s_leafCount; ++k)
        if (s_islandOf[s_leaf[k]] == sectNum)
            return 1;
    return 0;
}

// Blocking things on either side of an opening that leave no way straight through it, a body
// wide, anywhere along it (the game clips a walker against a thing's box grown by its radius).
// So does a swinging door standing open right along it (Hollywood Holocaust's cinema, 323 to 319).
static int32_t Sv_OpeningBlocked(int32_t const cls, int32_t const fromSect, int32_t const wallNum)
{
    walltype const *const w = &wall[wallNum];
    int32_t const toSect = w->nextsector;
    if ((unsigned)toSect >= (unsigned)numsectors
        || (s_blockerCount[fromSect] == 0 && s_blockerCount[toSect] == 0 && !Sv_HasLeaf(fromSect) && !Sv_HasLeaf(toSect)))
        return 0;

    int32_t const dx = wall[w->point2].x - w->x, dy = wall[w->point2].y - w->y;
    int32_t const len = FindDistance2D(dx, dy);
    if (len <= 0)
        return 0;

    // Which side is the sector behind (as in Sv_PastOpening).
    vec2_t const mid = Sv_WallMid(wallNum);
    int32_t sign = 0;
    for (int32_t side = 0; side < 2 && !sign; ++side)
    {
        int32_t const t = side ? -1 : 1;
        if (inside(mid.x + (int32_t)((int64_t)dy * 16 * t / len), mid.y - (int32_t)((int64_t)dx * 16 * t / len), toSect) == 1)
            sign = t;
    }
    if (!sign)
        return 0;

    int32_t const radius = s_classInfo[cls].radius;
    int32_t const step = max(radius / 2, 32);
    int32_t const first = len > 2 * radius ? radius : len / 2, last = len > 2 * radius ? len - radius : len / 2;
    for (int32_t along = first; along <= last; along += step)
    {
        vec2_t const p = { w->x + (int32_t)((int64_t)dx * along / len), w->y + (int32_t)((int64_t)dy * along / len) };
        int32_t clear = 1;
        for (int32_t depth = -2 * radius; depth <= 2 * radius && clear; depth += step)
        {
            vec2_t const q = { p.x + (int32_t)((int64_t)dy * depth * sign / len), p.y - (int32_t)((int64_t)dx * depth * sign / len) };
            if ((depth <= 0 && (Sv_InBlocker(fromSect, q, radius) || Sv_InLeaf(fromSect, q, radius - 16)))
                || (depth >= 0 && (Sv_InBlocker(toSect, q, radius) || Sv_InLeaf(toSect, q, radius - 16))))
                clear = 0;
        }
        if (clear)
            return 0;
    }
    return 1;
}

// Things stand across every way into this sector (Duke-Burger's cell 69, where a player squeezes in
// past what hangs there).
static int32_t Sv_RoomBlocked(int32_t const cls, int32_t const sectNum)
{
    if (s_blockerCount[sectNum] == 0)
        return 0;
    for (int32_t w = sector[sectNum].wallptr, end = w + sector[sectNum].wallnum; w < end; ++w)
        if (wall[w].nextsector >= 0 && !(wall[w].cstat & 1) && !Sv_OpeningBlocked(cls, wall[w].nextsector, wall[w].nextwall))
            return 0;
    return 1;
}

// Sectors where the middle of a walker, a jumper or a flyer fits nowhere: anywhere in them it would
// be nearer than its radius (its clip distance in A_MoveSprite) to a wall that stops it (a white
// wall, a blocking one: glass, a fence, or a step up too high but for a flyer), of that sector or
// of one next to it. No way goes into them (Sv_EdgePassable) but the one a player is in: the
// Mall's glass shop fronts leave a gap of 380 between their panes (sectors 155, 242 and 257), and
// walkers 384 wide queued at it for good; so did they at the doorway 151, between the stairs and
// a wall. Once a level, with the swinging doors open; doors and whatever else moves its walls,
// and the sectors next to them, are left out.
static void Sv_FindTightSectors(void)
{
    static uint8_t moving[MAXSECTORS];
    Bmemset(s_tight, 0, sizeof(s_tight));
    Bmemset(moving, 0, sizeof(moving));
    auto markMoving = [](int32_t const sect) {
        moving[sect] = 1;
        for (int32_t w = sector[sect].wallptr, end = w + sector[sect].wallnum; w < end; ++w)
            if ((unsigned)wall[w].nextsector < (unsigned)numsectors)
                moving[wall[w].nextsector] = 1;
    };
    for (int32_t i = 0; i < numsectors; ++i)
        if (Sv_IsDoorLotag(sector[i].lotag))
            markMoving(i);
    for (int32_t i = headspritestat[STAT_EFFECTOR]; i >= 0; i = nextspritestat[i])
    {
        int32_t const lotag = sprite[i].lotag;
        if ((unsigned)sprite[i].sectnum < (unsigned)numsectors
            && (lotag == SE_0_ROTATING_SECTOR || lotag == SE_1_PIVOT || lotag == SE_6_SUBWAY || lotag == SE_11_SWINGING_DOOR
                || lotag == SE_14_SUBWAY_CAR || lotag == SE_15_SLIDING_DOOR || lotag == SE_30_TWO_WAY_TRAIN))
            markMoving(sprite[i].sectnum);
    }

    int32_t const radius = s_classInfo[SV_CLASS_WALK].radius;  // (the jumpers' too)
    double const need = radius - 1, almost = radius - 13;
    int32_t tight = 0;
    for (int32_t sect = 0; sect < numsectors; ++sect)
    {
        int32_t const start = sector[sect].wallptr, end = start + sector[sect].wallnum;
        int32_t x0 = INT32_MAX, y0 = INT32_MAX, x1 = INT32_MIN, y1 = INT32_MIN;
        for (int32_t w = start; w < end; ++w)
        {
            x0 = min<int32_t>(x0, wall[w].x), x1 = max<int32_t>(x1, wall[w].x);
            y0 = min<int32_t>(y0, wall[w].y), y1 = max<int32_t>(y1, wall[w].y);
        }
        int32_t const narrow = min(x1 - x0, y1 - y0);
        if (moving[sect] || narrow >= 2 * radius + 64)
            continue;

        // The walls that stop it within its reach, its own and its neighbours'. A step up from a
        // floor level with it that a walker can't walk or hop up stops it as a wall does (Mall's
        // stairs in front of the doorway 151 leave it 128 of its 640).
        // Flyers go over such a step (2: a step).
        auto stops = [&](int32_t const s2, int32_t const w) {
            walltype const *const a = &wall[w];
            if (a->nextsector < 0 || (a->cstat & 1))
                return 1;
            SvClassInfo_t const &ci = s_classInfo[SV_CLASS_WALK];
            if (moving[s2] || moving[a->nextsector] || Sv_ReachIsLift(sector[sect].lotag) || Sv_ReachIsLift(sector[s2].lotag)
                || Sv_ReachIsLift(sector[a->nextsector].lotag) || klabs(sector[s2].floorz - sector[sect].floorz) > ci.stepH)
                return 0;  // (a door swinging open, a lift: not yet where it stays)
            vec2_t const mid = Sv_WallMid(w);  // (too high from this sector's floor too: not a step down to it)
            return getflorzofslope(a->nextsector, mid.x, mid.y) < min(getflorzofslope(s2, mid.x, mid.y), getflorzofslope(sect, mid.x, mid.y)) - ci.stepH + 1024 + 256
                   && !Sv_HopLink(SV_CLASS_WALK, s2, w) && !Sv_JumpLink(SV_CLASS_WALK, s2, w) ? 2 : 0;
        };
        int32_t blocking[128], count = 0, full = 0, steps = 0;
        uint8_t isStep[128];
        int16_t seen[32];
        int32_t seenCount = 0;
        auto addWalls = [&](int32_t const s2) {
            for (int32_t k = 0; k < seenCount; ++k)
                if (seen[k] == s2)
                    return;
            if (seenCount < 32)
                seen[seenCount++] = (int16_t)s2;
            for (int32_t w = sector[s2].wallptr, e2 = w + sector[s2].wallnum; w < e2; ++w)
            {
                walltype const *const a = &wall[w], *const b = &wall[a->point2];
                if (max(a->x, b->x) < x0 - radius || min(a->x, b->x) > x1 + radius || max(a->y, b->y) < y0 - radius
                    || min(a->y, b->y) > y1 + radius)
                    continue;
                int32_t const kind = stops(s2, w);
                if (!kind)
                    continue;
                if (count == ARRAY_SSIZE(blocking))
                    full = 1;
                else
                    isStep[count] = kind == 2, steps += kind == 2, blocking[count++] = w;
            }
        };
        addWalls(sect);
        for (int32_t w = start; w < end; ++w)
            if ((unsigned)wall[w].nextsector < (unsigned)numsectors)
                addWalls(wall[w].nextsector);
        if (count == 0 || full || seenCount == ARRAY_SSIZE(seen))
            continue;

        // How far the nearest of them is, measured as clipmove does (Sv_BoxDist).
        auto clearance = [&](int32_t const px, int32_t const py, int32_t const withSteps) {
            double best = 1e30;
            for (int32_t k = 0; k < count; ++k)
                if (!isStep[k] || withSteps)
                    best = min(best, Sv_BoxDist(px, py, blocking[k]));
            return best;
        };

        // A grid over it, then finer round the points that come close to having room (-1: no
        // point inside it).
        auto hasRoom = [&](int32_t const withSteps) {
            int32_t const step = clamp(narrow / 2, 2, 16);
            int32_t room = 0, inPoints = 0, candCount = 0;
            vec2_t cand[32];
            for (int32_t y = y0 + step / 2; y < y1 && !room; y += step)
                for (int32_t x = x0 + step / 2; x < x1 && !room; x += step)
                {
                    if (inside(x, y, sect) != 1)
                        continue;
                    ++inPoints;
                    double const c = clearance(x, y, withSteps);
                    if (c >= need)
                        room = 1;
                    else if (c >= almost && candCount < ARRAY_SSIZE(cand))
                        cand[candCount++] = { x, y };
                }
            for (int32_t k = 0; k < candCount && !room; ++k)
                for (int32_t dy = -10; dy <= 10 && !room; dy += 2)
                    for (int32_t dx = -10; dx <= 10 && !room; dx += 2)
                        room = inside(cand[k].x + dx, cand[k].y + dy, sect) == 1 && clearance(cand[k].x + dx, cand[k].y + dy, withSteps) >= need;
            return inPoints ? room : -1;
        };
        if (hasRoom(1))
            continue;
        s_tight[sect] = SV_TIGHT_WALK | (steps && hasRoom(0) ? 0 : SV_TIGHT_FLY);
        ++tight;
        SVLOG(3, "sector %d: no room for a walker's middle (%d x %d)%s\n", sect, x1 - x0, y1 - y0, (s_tight[sect] & SV_TIGHT_FLY) ? "" : ", a flyer's goes over the step");
    }
    SVLOG(1, "%d sector(s) with no room for a walker's middle\n", tight);
}

// Walkways of blocking flat sprites high over a sector's floor: Mall's gallery 7.5 m up along the
// shop fronts, over sectors 24 and 26. The way didn't see them: from a shop front up there it
// dropped into the sector and walked on below, while the walker landed on the walkway; up there it
// followed the way below, into the rail. Here: each sector's walkway (the top of its sprites), the
// walkways that join across their sectors (a group), and the openings onto them from a floor level
// with them. Who comes in there lands on the walkway; the way goes along it to the next opening
// (Sv_FlowRelax), and from it to that opening or to the player up on it (Sv_Waypoint).
static void Sv_FindDecks(void)
{
    int32_t const step = s_classInfo[SV_CLASS_WALK].stepH;
    for (int32_t s = 0; s < numsectors; ++s)
        s_deckZ[s] = INT32_MIN, s_deckGroup[s] = -1;
    Bmemset(s_onDeckWall, 0, sizeof(s_onDeckWall));
    s_deckWallCount = 0;

    // Under the middle and the corners of each one (most of the way out).
    for (int32_t i = 0; i < MAXSPRITES; ++i)
    {
        spritetype const *const sp = &sprite[i];
        if (sp->statnum == MAXSTATUS || (sp->cstat & 48) != 32 || !(sp->cstat & 1) || (unsigned)sp->sectnum >= (unsigned)numsectors)
            continue;
        int32_t const hx = tilesiz[sp->picnum].x * sp->xrepeat / 8 * 3 / 4, hy = tilesiz[sp->picnum].y * sp->yrepeat / 8 * 3 / 4;
        int32_t const c = sintable[(sp->ang + 512) & 2047], sn = sintable[sp->ang & 2047];
        for (int32_t k = 0; k < 5; ++k)
        {
            int32_t const ox = k == 0 ? 0 : (k & 1) ? hx : -hx, oy = k == 0 ? 0 : (k & 2) ? hy : -hy;
            int32_t const px = sp->x + mulscale14(ox, c) - mulscale14(oy, sn), py = sp->y + mulscale14(ox, sn) + mulscale14(oy, c);
            int16_t sect = sp->sectnum;
            updatesector(px, py, &sect);
            if (sect < 0 || getflorzofslope(sect, px, py) - sp->z < 2 * step)
                continue;
            if (s_deckZ[sect] == INT32_MIN || sp->z < s_deckZ[sect])
                s_deckZ[sect] = sp->z;
        }
    }

    // Groups: walkways that go on into the next sector (at the same height).
    int32_t groups = 0;
    for (int32_t s = 0; s < numsectors; ++s)
    {
        if (s_deckZ[s] == INT32_MIN || s_deckGroup[s] >= 0)
            continue;
        static int16_t queue[MAXSECTORS];
        int32_t head = 0, tail = 0;
        s_deckGroup[s] = (int16_t)groups;
        queue[tail++] = (int16_t)s;
        while (head < tail)
        {
            int32_t const q = queue[head++];
            for (int32_t w = sector[q].wallptr, end = w + sector[q].wallnum; w < end; ++w)
            {
                int32_t const n = wall[w].nextsector;
                if ((unsigned)n < (unsigned)numsectors && s_deckGroup[n] < 0 && s_deckZ[n] != INT32_MIN && klabs(s_deckZ[n] - s_deckZ[q]) <= 1024)
                    s_deckGroup[n] = (int16_t)groups, queue[tail++] = (int16_t)n;
            }
        }
        ++groups;
    }

    // The openings onto them: a floor beyond level with the walkway, and the walkway right inside.
    for (int32_t s = 0; s < numsectors; ++s)
    {
        if (s_deckZ[s] == INT32_MIN)
            continue;
        for (int32_t w = sector[s].wallptr, end = w + sector[s].wallnum; w < end && s_deckWallCount < SV_MAX_DECK_WALLS; ++w)
        {
            int32_t const n = wall[w].nextsector;
            if ((unsigned)n >= (unsigned)numsectors || s_deckZ[n] != INT32_MIN || (unsigned)wall[w].nextwall >= (unsigned)numwalls
                || (wall[wall[w].nextwall].cstat & 1))  // (a wall that blocks is no way onto it: the shelf in Duke-Burger's cell)
                continue;
            vec2_t const mid = Sv_WallMid(w);
            if (klabs(getflorzofslope(n, mid.x, mid.y) - s_deckZ[s]) > step)
                continue;
            int32_t const dx = wall[wall[w].point2].x - wall[w].x, dy = wall[wall[w].point2].y - wall[w].y;
            int32_t const len = max(1, FindDistance2D(dx, dy));
            for (int32_t side = -1; side <= 1; side += 2)
            {
                vec3_t const pos = { mid.x - (int32_t)((int64_t)dy * 96 * side / len), mid.y + (int32_t)((int64_t)dx * 96 * side / len), s_deckZ[s] - 2048 };
                if (inside(pos.x, pos.y, s) != 1)
                    continue;
                int32_t ceilZ, ceilHit, florZ, florHit;
                getzrange(&pos, s, &ceilZ, &ceilHit, &florZ, &florHit, 64, CLIPMASK0);
                if ((florHit & 49152) == 49152 && klabs(florZ - s_deckZ[s]) <= 1024)
                {
                    s_onDeckWall[w] = 1;
                    s_deckWallSect[s_deckWallCount] = (int16_t)s;
                    s_deckWall[s_deckWallCount++] = (int16_t)w;
                }
                break;
            }
        }
    }

    // One with no way onto it is left alone (a sprite roof, a high shelf).
    static uint8_t used[MAXSECTORS];
    Bmemset(used, 0, sizeof(used));
    for (int32_t k = 0; k < s_deckWallCount; ++k)
        used[s_deckGroup[s_deckWallSect[k]]] = 1;
    int32_t kept = 0;
    for (int32_t g = 0; g < groups; ++g)
        kept += used[g];
    for (int32_t s = 0; s < numsectors; ++s)
    {
        if (s_deckZ[s] == INT32_MIN)
            continue;
        if (!used[s_deckGroup[s]])
            s_deckZ[s] = INT32_MIN, s_deckGroup[s] = -1;
        else
            SVLOG(3, "sector %d: a walkway at %d (floor %d), group %d\n", s, s_deckZ[s], (int32_t)sector[s].floorz, (int32_t)s_deckGroup[s]);
    }
    s_deckSectCount = 0;
    for (int32_t s = 0; s < numsectors; ++s)
    {
        s_deckIndex[s] = -1;
        if (s_deckZ[s] == INT32_MIN)
            continue;
        if (s_deckSectCount == SV_MAX_DECK_SECTS)
            s_deckZ[s] = INT32_MIN, s_deckGroup[s] = -1;  // (more than any map has)
        else
            s_deckIndex[s] = (int16_t)s_deckSectCount, s_deckSect[s_deckSectCount++] = (int16_t)s;
    }
    for (int32_t k = 0; k < s_deckWallCount; ++k)
        Sv_DeckDists(s_deckWallSect[k], Sv_WallMid(s_deckWall[k]), s_deckDist[k]);
    for (int32_t k = 0; k < s_deckWallCount; ++k)
        SVLOG(3, "walkway opening: wall %d of sector %d onto sector %d\n", (int32_t)s_deckWall[k], (int32_t)s_deckWallSect[k], (int32_t)wall[s_deckWall[k]].nextsector);
    SVLOG(1, "%d walkway(s) of flat sprites with a way onto them, %d opening(s) onto them\n", kept, s_deckWallCount);
}

// An edge of this sector too high a step to walk up, one the class hops, jumps or climbs onto
// (Sv_HopLink, Sv_JumpLink, Sv_ClimbLink; a higher one is a wall anyway), or one it walks up onto
// a part of a platform standing in it with a step up inside that it doesn't walk (s_steepPlatform:
// Mall shop 92's display stand, its ramps 0.8 m under its top): a wall to walk round, unless the
// walk starts or ends on it (ends, when given). An enemy hops, jumps or climbs only at the opening
// its way leads through, never on its way inside a sector. Mall's shops: the troopers' way ran
// straight across a 1.1 m dais, into its edge; Duke-Burger's yard 239: across the 2.9 m low wall
// that stands between its two halves. For flyers a ledge over 1.5 m up: over Hollywood's marquee a
// Recon's straight way led into the building behind it.
static int32_t Sv_HighLedge(int32_t const cls, int32_t const sectNum, int32_t const wallNum, vec2_t const *const ends)
{
    int32_t const next = wall[wallNum].nextsector;
    if ((unsigned)next >= (unsigned)numsectors)
        return 0;
    if (cls == SV_CLASS_FLY)
    {
        vec2_t const mid = Sv_WallMid(wallNum);
        if (getflorzofslope(sectNum, mid.x, mid.y) - getflorzofslope(next, mid.x, mid.y) <= (3 * SV_METER / 2) << 4)
            return 0;
    }
    else if (!(s_platformOf[next] == sectNum && (s_steepPlatform[next] >> cls & 1)) && !Sv_HopLink(cls, sectNum, wallNum)
             && !Sv_JumpLink(cls, sectNum, wallNum) && !Sv_ClimbLink(cls, sectNum, wallNum))
        return 0;
    for (int32_t k = 0; ends && k < 2; ++k)
        if (inside(ends[k].x, ends[k].y, next) == 1
            || Sv_PointSegmentDist(ends[k].x, ends[k].y, wall[wallNum].x, wall[wallNum].y, wall[wall[wallNum].point2].x, wall[wall[wallNum].point2].y) <= 16)
            return 0;
    return 1;
}

// Can a body of this class walk straight from a to b inside this sector? Walls it already touches
// only must not get closer (sliding along them is fine). Cutting a corner over the sector beside it
// is fine too, but not through that one's walls: Movie Set's Overlord ran from room 73 straight at
// a door behind the corner of 69, and back, for good.
static int32_t Sv_WalkClear(int32_t const cls, int32_t const sectNum, vec2_t const a, vec2_t const b, int32_t const playerNum)
{
    int32_t const clearance = s_classInfo[cls].radius * 3 / 4;
    int32_t const startWall = sector[sectNum].wallptr;
    int32_t const endWall = startWall + sector[sectNum].wallnum;
    vec2_t const ends[2] = { a, b };
    int32_t const minX = min(a.x, b.x) - 2 * clearance, maxX = max(a.x, b.x) + 2 * clearance;
    int32_t const minY = min(a.y, b.y) - 2 * clearance, maxY = max(a.y, b.y) + 2 * clearance;

    for (int32_t w = startWall; w < endWall; ++w)
    {
        vec2_t const c = { wall[w].x, wall[w].y };
        vec2_t const d = { wall[wall[w].point2].x, wall[wall[w].point2].y };
        if (max(c.x, d.x) < minX || min(c.x, d.x) > maxX || max(c.y, d.y) < minY || min(c.y, d.y) > maxY)
            continue;  // too far off the walk to matter
        if (!Sv_WallBlocksWay(cls, sectNum, w, playerNum) && !Sv_HighLedge(cls, sectNum, w, ends))
        {
            int32_t const next = wall[w].nextsector;
            if ((unsigned)next < (unsigned)numsectors && Sv_SegmentsCross(a, b, c, d))
                for (int32_t v = sector[next].wallptr, endV = v + sector[next].wallnum; v < endV; ++v)
                    if (Sv_SegmentsCross(a, b, { wall[v].x, wall[v].y }, { wall[wall[v].point2].x, wall[wall[v].point2].y })
                        && Sv_WallBlocks(cls, next, v))
                        return 0;
            continue;
        }
        int32_t const already = Sv_PointSegmentDist(a.x, a.y, c.x, c.y, d.x, d.y);
        if (Sv_SegmentDist(a, b, c, d) < min(clearance, already - 16))
            return 0;
    }
    // Pinches between corners (Sv_FindPinches), as walls.
    for (int32_t k = s_pinchFirst[cls][sectNum], end = k + s_pinchCount[cls][sectNum]; k < end; ++k)
    {
        SvPinch_t const &p = s_pinch[k];
        int32_t const already = Sv_PointSegmentDist(a.x, a.y, p.a.x, p.a.y, p.b.x, p.b.y);
        if (Sv_SegmentDist(a, b, p.a, p.b) < min(clearance, already - 16))
            return 0;
    }
    // Blocking things, as round as the box's corners reach.
    for (int32_t k = s_blockerFirst[sectNum], end = k + s_blockerCount[sectNum]; k < end; ++k)
    {
        SvBlocker_t const &bl = s_blocker[k];
        int32_t const reach = bl.half * 3 / 2 + clearance;
        int32_t const already = FindDistance2D(a.x - bl.x, a.y - bl.y);
        if (Sv_PointSegmentDist(bl.x, bl.y, a.x, a.y, b.x, b.y) < min(reach, already - 16))
            return 0;
    }
    return 1;
}

// Room for a body of this class at a point of this sector.
static int32_t Sv_RoomAt(int32_t const cls, int32_t const sectNum, vec2_t const p)
{
    int32_t const clearance = s_classInfo[cls].radius * 3 / 4;
    int32_t const startWall = sector[sectNum].wallptr;
    int32_t const endWall = startWall + sector[sectNum].wallnum;

    for (int32_t w = startWall; w < endWall; ++w)
        if (Sv_PointSegmentDist(p.x, p.y, wall[w].x, wall[w].y, wall[wall[w].point2].x, wall[wall[w].point2].y) < clearance
            && Sv_WallBlocks(cls, sectNum, w))
            return 0;
    return !Sv_InBlocker(sectNum, p, clearance);
}

// Through this red wall of sectNum the whole class walks: no wall for it, and no step it hops,
// jumps or climbs up (Sv_HopLink, Sv_JumpLink, Sv_ClimbLink), which it does only at the opening its
// way leads through, never toward a corner or a step aside.
static int32_t Sv_WalkStep(int32_t const cls, int32_t const sectNum, int32_t const wallNum)
{
    return !Sv_WallBlocks(cls, sectNum, wallNum) && !Sv_HopLink(cls, sectNum, wallNum) && !Sv_JumpLink(cls, sectNum, wallNum)
           && !Sv_ClimbLink(cls, sectNum, wallNum);
}

// A wall of sectNum clipmove stops a body of this class at, on that sector's floor: solid, a step
// up its middle doesn't clear or a gap its middle doesn't fit (cliptestsector), whatever hop, jump
// or climb gets it over.
static int32_t Sv_ClipsBody(int32_t const cls, int32_t const sectNum, int32_t const wallNum)
{
    walltype const *const w = &wall[wallNum];
    int32_t const toSect = w->nextsector;
    if ((unsigned)toSect >= (unsigned)numsectors || (w->cstat & 1))
        return 1;
    SvClassInfo_t const &ci = s_classInfo[cls];
    vec2_t const mid = Sv_WallMid(wallNum);
    return getflorzofslope(toSect, mid.x, mid.y) < Sv_FootFloor(cls, sectNum, wallNum) - ci.stepH + 1024
           || getceilzofslope(toSect, mid.x, mid.y) > getflorzofslope(sectNum, mid.x, mid.y) - ci.halfH - 1024;
}

// The drops into a pocket (s_dropPocket), for the classes that walk at a trooper's width: a red wall
// a body walks off, down a step too high to walk back up, with no room for it (Sv_RoomAt's, from
// the walls that stop it: Sv_ClipsBody) a clip distance past the wall anywhere along it, on the
// floor it lands on. Clipmove stops a body that is down there against the corners at each end of
// the strip, a clip distance off them, for good: no walk, hop or step aside gets it out. Mall's
// 836: a trooper spawned on the block 892 walked its way off the block's west face into the slit 128
// wide between it and the block 886, 1.34 m down, and was held up there for over an hour (338's
// strip 256 wide behind the block 346, 2.15 m under its top, held an Enforcer as long).
static void Sv_FindDropPockets(void)
{
    Bmemset(s_dropPocket, 0, sizeof(s_dropPocket));
    for (int32_t s = 0; s < numsectors; ++s)
        for (int32_t w = sector[s].wallptr, end = w + sector[s].wallnum; w < end; ++w)
        {
            int32_t const toSect = wall[w].nextsector, back = wall[w].nextwall;
            if ((unsigned)toSect >= (unsigned)numsectors || back < 0 || (wall[w].cstat & 1))
                continue;
            vec2_t const a = { wall[w].x, wall[w].y }, mid = Sv_WallMid(w);
            int32_t const dx = wall[wall[w].point2].x - a.x, dy = wall[wall[w].point2].y - a.y;
            int32_t const len = max<int32_t>(1, FindDistance2D(dx, dy));
            int32_t const side = inside(mid.x + (int32_t)((int64_t)dy * 16 / len), mid.y - (int32_t)((int64_t)dx * 16 / len), s) == 1 ? -1 : 1;
            int32_t const samples = max(1, len / 128);
            for (int32_t c = 0; c < SV_CLASSES; ++c)
            {
                SvClassInfo_t const &ci = s_classInfo[c];
                if (ci.fly || c == SV_CLASS_BIG
                    || getflorzofslope(s, mid.x, mid.y) >= Sv_FootFloor(c, toSect, back) - ci.stepH + 1024)
                    continue;  // (no drop, or one it walks back up)
                int32_t const r = ci.radius, clearance = ci.radius * 3 / 4;
                int32_t room = 0;
                for (int32_t i = 0; i < samples && !room; ++i)
                {
                    int32_t const t = (2 * i + 1) * len / (2 * samples);
                    vec2_t const on = { a.x + (int32_t)((int64_t)dx * t / len), a.y + (int32_t)((int64_t)dy * t / len) };
                    vec2_t const p = { on.x + (int32_t)((int64_t)dy * r * side / len), on.y - (int32_t)((int64_t)dx * r * side / len) };
                    int32_t const landZ = getflorzofslope(toSect, on.x, on.y);
                    // (Past the sector it lands in, the one round the middle of a body down there: not
                    // a storey above or below it, as the Mall's 933 over the aisle 247.)
                    int16_t ps = toSect;
                    if (inside(p.x, p.y, toSect) != 1)
                        updatesectorz(p.x, p.y, landZ - ci.halfH, &ps);
                    if (ps < 0 || getflorzofslope(ps, p.x, p.y) < landZ - ci.stepH + 1024)
                        continue;  // (the top of the next block)
                    room = 1;
                    for (int32_t k = sector[ps].wallptr, endK = k + sector[ps].wallnum; k < endK && room; ++k)
                        room = Sv_PointSegmentDist(p.x, p.y, wall[k].x, wall[k].y, wall[wall[k].point2].x, wall[wall[k].point2].y) >= clearance
                               || !Sv_ClipsBody(c, ps, k);
                }
                if (!room)
                    s_dropPocket[w] |= 1 << c;
            }
        }
    int32_t count = 0;
    for (int32_t w = 0; w < numwalls; ++w)
        count += s_dropPocket[w] != 0;
    SVLOG(1, "%d drop(s) into a pocket too narrow for a body\n", count);
}

// The pinches (s_pinch) of every sector, for the classes that walk at a trooper's width. Mall's shop
// 92: the end of the display stand and the window jamb by the door, 352 apart along x and 296
// along y, had a pig cop pressing between them for over an hour, its way out round the stand.
static vec2_t Sv_NearestOnSegment(vec2_t const p, vec2_t const a, vec2_t const b)
{
    int64_t const dx = b.x - a.x, dy = b.y - a.y, len2 = dx * dx + dy * dy;
    int64_t const t = len2 > 0 ? clamp<int64_t>(((p.x - a.x) * dx + (p.y - a.y) * dy) * 1024 / len2, 0, 1024) : 0;
    return { a.x + (int32_t)(dx * t / 1024), a.y + (int32_t)(dy * t / 1024) };
}

static void Sv_FindPinches(void)
{
    int32_t total = 0, full = 0;
    for (int32_t c = 0; c < SV_CLASSES; ++c)
    {
        SvClassInfo_t const &ci = s_classInfo[c];
        int32_t const use = !ci.fly && c != SV_CLASS_BIG;
        int32_t const span = 2 * ci.radius;
        for (int32_t s = 0; s < numsectors; ++s)
        {
            s_pinchFirst[c][s] = total;
            s_pinchCount[c][s] = 0;
            if (!use)
                continue;
            int32_t const start = sector[s].wallptr, end = start + sector[s].wallnum;
            for (int32_t i = start; i < end; ++i)
            {
                if (!Sv_ClipsBody(c, s, i) && !Sv_ClipsBody(c, s, Sv_PrevWall(s, i)))
                    continue;
                // The corner and each wall, at the wall's nearest point (its corner, or along it: an
                // Enforcer stood wedged between a box on Red Light District's roof 186 and the wall
                // beside it, exactly its width apart).
                for (int32_t j = start; j < end; ++j)
                {
                    vec2_t const p = { wall[i].x, wall[i].y };
                    vec2_t const q = Sv_NearestOnSegment(p, { wall[j].x, wall[j].y }, { wall[wall[j].point2].x, wall[wall[j].point2].y });
                    if (klabs(p.x - q.x) > span || klabs(p.y - q.y) > span || (p.x == q.x && p.y == q.y) || !Sv_ClipsBody(c, s, j))
                        continue;
                    int32_t known = 0;
                    for (int32_t k = s_pinchFirst[c][s]; k < total && !known; ++k)
                        known = s_pinch[k].a.x == q.x && s_pinch[k].a.y == q.y && s_pinch[k].b.x == p.x && s_pinch[k].b.y == p.y;
                    if (known)
                        continue;
                    // Floor of the sector between them, not along its edge (a doorway is the
                    // opening's own business: Sv_EdgePassable).
                    vec2_t const m = { (p.x + q.x) >> 1, (p.y + q.y) >> 1 };
                    int32_t open = inside(m.x, m.y, s) == 1;
                    for (int32_t k = start; k < end && open; ++k)
                        open = Sv_PointSegmentDist(m.x, m.y, wall[k].x, wall[k].y, wall[wall[k].point2].x, wall[wall[k].point2].y) > 8;
                    if (!open)
                        continue;
                    if (total == SV_MAX_PINCHES || s_pinchCount[c][s] == UINT8_MAX)
                    {
                        full = 1;
                        continue;
                    }
                    s_pinch[total++] = { p, q };
                    ++s_pinchCount[c][s];
                }
            }
        }
    }
    SVLOG(1, "%d pinch(es) between corners%s\n", total, full ? " (list full)" : "");

    // The parts of a platform with a step up from them to another part the class doesn't walk up
    // (s_steepPlatform: Sv_HighLedge).
    int32_t steep = 0;
    for (int32_t pl = 0; pl < numsectors; ++pl)
    {
        s_steepPlatform[pl] = 0;
        if (s_platformOf[pl] < 0)
            continue;
        for (int32_t w = sector[pl].wallptr, end = w + sector[pl].wallnum; w < end; ++w)
        {
            int32_t const next = wall[w].nextsector;
            if ((unsigned)next >= (unsigned)numsectors || s_platformOf[next] != s_platformOf[pl])
                continue;
            for (int32_t c = 0; c < SV_CLASSES; ++c)
                if (!s_classInfo[c].fly && !Sv_WalkStep(c, pl, w))
                    s_steepPlatform[pl] |= 1 << c;
        }
        steep += s_steepPlatform[pl] != 0;
    }
    SVLOG(1, "%d platform sector(s) with a step up inside the platform\n", steep);
}

// Is otherSect next to this sector, across an edge the whole class walks over both ways (no drop
// it can't climb back, no step it hops, jumps or climbs up: Sv_WalkStep)? oneWay: only into it
// (down a drop it can't climb back too).
static int32_t Sv_OpenNeighbour(int32_t const cls, int32_t const sectNum, int32_t const otherSect, int32_t const oneWay = 0)
{
    for (int32_t w = sector[sectNum].wallptr, end = w + sector[sectNum].wallnum; w < end; ++w)
    {
        int32_t const back = wall[w].nextwall;
        if (wall[w].nextsector == otherSect && back >= 0 && Sv_WalkStep(cls, sectNum, w) && (oneWay || Sv_WalkStep(cls, otherSect, back)))
            return 1;
    }
    return 0;
}

// A point a little way past an opening, inside the sector behind it (-1 sector if there is none).
// Past means away from the wall's own sector: a pad standing inside a room has the room on both
// sides of its edge, and the far side of the pad must not count. Where the full depth does not
// fit in the sector behind, a shorter one does (down to minDepth). overRim: where none does (a rim
// narrower than that), the point at the full depth past it, in the sector there (not its own).
static vec2_t Sv_PastOpening(int32_t const wallNum, vec2_t const p, int32_t const depth, int32_t const minDepth, int32_t *const pSect,
                             int32_t const overRim = 0)
{
    walltype const *const w = &wall[wallNum];
    int32_t const dx = wall[w->point2].x - w->x, dy = wall[w->point2].y - w->y;
    int32_t const len = max<int32_t>(1, FindDistance2D(dx, dy));
    int32_t const nextSect = w->nextsector;

    *pSect = -1;
    if ((unsigned)nextSect >= (unsigned)numsectors)
        return p;

    // Which side is out: a short step off the wall's middle that lands in the sector behind.
    vec2_t const mid = Sv_WallMid(wallNum);
    int32_t sign = 0;
    for (int32_t side = 0; side < 2 && !sign; ++side)
    {
        int32_t const t = side ? -1 : 1;
        if (inside(mid.x + (int32_t)((int64_t)dy * 16 * t / len), mid.y - (int32_t)((int64_t)dx * 16 * t / len), nextSect) == 1)
            sign = t;
    }
    if (!sign)
        return p;

    for (int32_t d = depth;; d = max(d / 2, minDepth))
    {
        vec2_t const q = { p.x + (int32_t)((int64_t)dy * d * sign / len), p.y - (int32_t)((int64_t)dx * d * sign / len) };
        if (inside(q.x, q.y, nextSect) == 1)
        {
            *pSect = nextSect;
            return q;
        }
        if (d <= minDepth)
            break;
    }
    if (overRim)
    {
        vec2_t const q = { p.x + (int32_t)((int64_t)dy * depth * sign / len), p.y - (int32_t)((int64_t)dx * depth * sign / len) };
        int16_t sect = nextSect;
        updatesector(q.x, q.y, &sect);
        if (sect >= 0 && sect != sectorofwall(wallNum))
        {
            *pSect = sect;
            return q;
        }
    }
    return p;
}

// Where the way goes after this sector: the next opening's middle, the transporter, or the player.
static vec2_t Sv_TargetAfter(int32_t const playerNum, int32_t const cls, int32_t const sectNum)
{
    DukePlayer_t const *const ps = g_player[playerNum].ps;
    vec2_t t = { ps->pos.x, ps->pos.y };
    if ((unsigned)sectNum >= (unsigned)numsectors || Sv_FlowCost(playerNum, cls, sectNum) >= SV_UNREACHABLE)
        return t;
    int32_t const next = s_flowNext[playerNum][cls][sectNum];
    if (next >= 0)
        return Sv_WallMid(next);
    if (next <= -2)
    {
        t.x = sprite[-next - 2].x;
        t.y = sprite[-next - 2].y;
    }
    return t;
}

// The same, for a walk inside that sector: in front of the next opening rather than at its
// middle (which can be too near its jambs for a straight walk to count).
static vec2_t Sv_WayOnTarget(int32_t const playerNum, int32_t const cls, int32_t const sectNum)
{
    vec2_t const t = Sv_TargetAfter(playerNum, cls, sectNum);
    if ((unsigned)sectNum >= (unsigned)numsectors || Sv_FlowCost(playerNum, cls, sectNum) >= SV_UNREACHABLE)
        return t;
    int32_t const next = s_flowNext[playerNum][cls][sectNum];
    if (next < 0 || wall[next].nextwall < 0)
        return t;
    int32_t const depth = s_classInfo[cls].radius + 48;
    int32_t frontSect;
    vec2_t const front = Sv_PastOpening(wall[next].nextwall, t, depth, depth / 2, &frontSect);
    return frontSect == sectNum ? front : t;
}

// Around a corner of this sector: a point off a corner of the walls between here and goal, from
// which both are in a straight line. Greedy: when no corner sees both, the corner in sight from
// here that is nearest the goal (corners then chain as the enemy walks). Corners near avoid
// (where this enemy got stuck a moment ago) are left out. 0 if there is none.
static int32_t Sv_CornerPoint(int32_t const cls, int32_t const sectNum, int32_t const playerNum, vec2_t const here, vec2_t const goal, vec2_t *const pOut,
                              int32_t const greedy = 0, vec2_t const *const avoid = nullptr)
{
    int32_t const radius = s_classInfo[cls].radius;
    int32_t const startWall = sector[sectNum].wallptr;
    int32_t const endWall = startWall + sector[sectNum].wallnum;
    int32_t bestScore = INT32_MAX;
    int32_t greedyScore = INT32_MAX;
    vec2_t greedyPoint = here;
    int32_t const hereToGoal = FindDistance2D(goal.x - here.x, goal.y - here.y);

    for (int32_t w = startWall; w < endWall; ++w)
    {
        if (!Sv_WallBlocksWay(cls, sectNum, w, playerNum))
            continue;
        vec2_t const c = { wall[w].x, wall[w].y };
        vec2_t const d = { wall[wall[w].point2].x, wall[wall[w].point2].y };
        if (!greedy && Sv_SegmentDist(here, goal, c, d) >= radius)
            continue;

        for (int32_t end = 0; end < 2; ++end)
        {
            vec2_t const v = end ? d : c;
            for (int32_t k = 0; k < 8; ++k)
            {
                int32_t const ang = k * 256 + 128;
                vec2_t const p = { v.x + mulscale14(radius + 128, sintable[(ang + 512) & 2047]), v.y + mulscale14(radius + 128, sintable[ang & 2047]) };
                int32_t const toGoal = FindDistance2D(goal.x - p.x, goal.y - p.y);
                int32_t const score = FindDistance2D(p.x - here.x, p.y - here.y) + toGoal;
                if ((score >= bestScore && (!greedy || toGoal >= greedyScore)) || inside(p.x, p.y, sectNum) != 1 || !Sv_RoomAt(cls, sectNum, p))
                    continue;
                if (avoid && FindDistance2D(p.x - avoid->x, p.y - avoid->y) < radius + 256)
                    continue;
                if (!Sv_WalkClear(cls, sectNum, here, p, playerNum))
                    continue;
                if (score < bestScore && Sv_WalkClear(cls, sectNum, p, goal, playerNum))
                {
                    bestScore = score;
                    *pOut = p;
                }
                else if (greedy && toGoal < greedyScore && toGoal < hereToGoal - 128 && FindDistance2D(p.x - here.x, p.y - here.y) > radius)
                {
                    greedyScore = toGoal;
                    greedyPoint = p;
                }
            }
        }
    }

    if (bestScore < INT32_MAX)
        return 1;
    if (greedy && greedyScore < INT32_MAX)
    {
        *pOut = greedyPoint;
        return 1;
    }
    return 0;
}

// Ways round what stands inside a sector (outcrops of the outer wall, pillars): points just off
// every corner that sticks out into it, and which of them see each other. Built when first
// needed for a sector and class, again after 10 s (doors open and close). A query joins here and
// the goal to them and takes the shortest way: its first point is where to walk.
#define SV_ROUTE_NODES 48
#define SV_ROUTE_CACHE 24
struct SvRouteCache_t
{
    int16_t sect;
    int8_t cls;
    uint8_t count;
    int32_t builtTic;
    int32_t usedTic;
    vec2_t node[SV_ROUTE_NODES];
    int16_t nodeSect[SV_ROUTE_NODES];  // the sector it lies in (Sv_NodeSector)
    uint64_t sees[SV_ROUTE_NODES];     // bit j: a straight walk to node j
};
static SvRouteCache_t s_routeCache[SV_ROUTE_CACHE];
static int32_t s_routeBuilds;
static int32_t s_routeQueries;
static int32_t s_cornerBudget;  // greedy corner searches left this tic (they are costly)

static void Sv_ResetRoutes(void)
{
    for (int32_t i = 0; i < SV_ROUTE_CACHE; ++i)
        s_routeCache[i].sect = -1;
}

// The sector a route node of this sector lies in, -1 if no body fits there: this sector, or one
// next to it across an edge the class goes over. The way round a corner can run over the floor
// beside the sector: past the end of a door panel at Castle's gate, round the raised box at the
// end of Hollywood's strip by the cinema, where the sector alone leaves too narrow a gap.
static int32_t Sv_NodeSector(int32_t const cls, int32_t const sectNum, vec2_t const n)
{
    if (!Sv_RoomAt(cls, sectNum, n))
        return -1;
    if (inside(n.x, n.y, sectNum) == 1)
        return sectNum;
    int16_t nodeSect = sectNum;
    updatesector(n.x, n.y, &nodeSect);
    if (nodeSect < 0 || nodeSect == sectNum || !Sv_OpenNeighbour(cls, sectNum, nodeSect) || !Sv_RoomAt(cls, nodeSect, n))
        return -1;
    return nodeSect;
}

// A straight walk in this sector between a and b, where either may be route node i or j (-1:
// none) of its cache: for a node in the sector next to it, clear there as well.
static int32_t Sv_RouteWalkClear(int32_t const cls, int32_t const sectNum, SvRouteCache_t const *const rc, int32_t const i, int32_t const j,
                                 vec2_t const a, vec2_t const b)
{
    if (!Sv_WalkClear(cls, sectNum, a, b, -1))
        return 0;
    int32_t const si = i >= 0 ? rc->nodeSect[i] : sectNum, sj = j >= 0 ? rc->nodeSect[j] : sectNum;
    return (si == sectNum || Sv_WalkClear(cls, si, a, b, -1)) && (sj == sectNum || sj == si || Sv_WalkClear(cls, sj, a, b, -1));
}

static SvRouteCache_t const *Sv_SectorRoutes(int32_t const cls, int32_t const sectNum)
{
    int32_t slot = -1, oldest = 0;
    for (int32_t i = 0; i < SV_ROUTE_CACHE; ++i)
    {
        SvRouteCache_t &rc = s_routeCache[i];
        if (rc.sect == sectNum && rc.cls == cls)
        {
            if (s_tic - rc.builtTic < 10 * SV_TICS)
            {
                rc.usedTic = s_tic;
                return &rc;
            }
            slot = i;
            break;
        }
        if (s_routeCache[oldest].sect >= 0 && (rc.sect < 0 || rc.usedTic < s_routeCache[oldest].usedTic))
            oldest = i;
    }
    if (slot < 0)
        slot = oldest;

    SvRouteCache_t &rc = s_routeCache[slot];
    rc.sect = (int16_t)sectNum;
    rc.cls = (int8_t)cls;
    rc.count = 0;
    rc.builtTic = rc.usedTic = s_tic;
    ++s_routeBuilds;

    int32_t const radius = s_classInfo[cls].radius;
    int32_t const startWall = sector[sectNum].wallptr;
    int32_t const endWall = startWall + sector[sectNum].wallnum;
    for (int32_t w = startWall; w < endWall && rc.count < SV_ROUTE_NODES; ++w)
    {
        int32_t const prev = Sv_PrevWall(sectNum, w);
        if (!Sv_WallBlocks(cls, sectNum, w) && !Sv_WallBlocks(cls, sectNum, prev) && !Sv_HighLedge(cls, sectNum, w, nullptr)
            && !Sv_HighLedge(cls, sectNum, prev, nullptr))
            continue;
        vec2_t const v = { wall[w].x, wall[w].y };
        vec2_t const a = { wall[prev].x, wall[prev].y };
        vec2_t const b = { wall[wall[w].point2].x, wall[wall[w].point2].y };
        int32_t const la = max(1, FindDistance2D(a.x - v.x, a.y - v.y)), lb = max(1, FindDistance2D(b.x - v.x, b.y - v.y));
        // The two walls' directions from the corner; their sum points into the narrow side.
        int32_t const bx = (int32_t)((int64_t)(a.x - v.x) * 1024 / la + (int64_t)(b.x - v.x) * 1024 / lb);
        int32_t const by = (int32_t)((int64_t)(a.y - v.y) * 1024 / la + (int64_t)(b.y - v.y) * 1024 / lb);
        int32_t const bl = FindDistance2D(bx, by);
        if (bl < 64)
            continue;  // a straight wall
        vec2_t const probe = { v.x + bx * 32 / bl, v.y + by * 32 / bl };
        if (inside(probe.x, probe.y, sectNum) == 1)
            continue;  // a corner of the room, not one sticking out into it
        // Close to the corner where there is no room farther off (Movie Set's room 73: an Overlord
        // found no way past its corner and went round in circles).
        int32_t nodeSect = -1;
        vec2_t n = v;
        for (int32_t const off : { radius + 128, radius * 3 / 4 + 48 })
        {
            n = { v.x - (int32_t)((int64_t)bx * off / bl), v.y - (int32_t)((int64_t)by * off / bl) };
            nodeSect = Sv_NodeSector(cls, sectNum, n);
            if (nodeSect >= 0)
                break;
        }
        if (nodeSect < 0)
            continue;
        rc.nodeSect[rc.count] = (int16_t)nodeSect;
        rc.node[rc.count++] = n;
    }
    // Round the blocking things: a point off each corner of their boxes.
    for (int32_t k = s_blockerFirst[sectNum], end = k + s_blockerCount[sectNum]; k < end && rc.count < SV_ROUTE_NODES; ++k)
    {
        SvBlocker_t const &bl = s_blocker[k];
        int32_t const off = bl.half + radius + 64;
        for (int32_t corner = 0; corner < 4 && rc.count < SV_ROUTE_NODES; ++corner)
        {
            vec2_t const n = { bl.x + ((corner & 1) ? off : -off), bl.y + ((corner & 2) ? off : -off) };
            int32_t const nodeSect = Sv_NodeSector(cls, sectNum, n);
            if (nodeSect < 0)
                continue;
            rc.nodeSect[rc.count] = (int16_t)nodeSect;
            rc.node[rc.count++] = n;
        }
    }

    for (int32_t i = 0; i < rc.count; ++i)
        rc.sees[i] = 0;
    for (int32_t i = 0; i < rc.count; ++i)
        for (int32_t j = i + 1; j < rc.count; ++j)
            if (Sv_RouteWalkClear(cls, sectNum, &rc, i, j, rc.node[i], rc.node[j]))
            {
                rc.sees[i] |= (uint64_t)1 << j;
                rc.sees[j] |= (uint64_t)1 << i;
            }
    return &rc;
}

// The first point on the shortest way from here to goal inside this sector, round what stands
// in it (*pLength: how long that way is). 0: no way found (or a straight walk does).
static int32_t Sv_RoutePoint(int32_t const cls, int32_t const sectNum, vec2_t const here, vec2_t const goal, vec2_t const *const avoid,
                             vec2_t *const pOut, int32_t *const pLength = nullptr)
{
    ++s_routeQueries;
    SvRouteCache_t const *const rc = Sv_SectorRoutes(cls, sectNum);
    int32_t const n = rc->count;
    if (n == 0)
        return 0;

    int32_t const radius = s_classInfo[cls].radius;
    int32_t dist[SV_ROUTE_NODES], from[SV_ROUTE_NODES];
    uint8_t toGoal[SV_ROUTE_NODES], done[SV_ROUTE_NODES], atNode[SV_ROUTE_NODES];
    for (int32_t i = 0; i < n; ++i)
    {
        done[i] = 0;
        from[i] = -1;
        toGoal[i] = 0;
        dist[i] = INT32_MAX;
        vec2_t const p = rc->node[i];
        int32_t const d = FindDistance2D(p.x - here.x, p.y - here.y);
        if (avoid && FindDistance2D(p.x - avoid->x, p.y - avoid->y) < radius + 256)
        {
            done[i] = 1;
            continue;
        }
        atNode[i] = d <= radius;
        if (Sv_RouteWalkClear(cls, sectNum, rc, i, -1, here, p))
            dist[i] = d;
    }

    int32_t best = INT32_MAX, bestLast = -1;
    for (int32_t iter = 0; iter < n; ++iter)
    {
        int32_t u = -1;
        for (int32_t i = 0; i < n; ++i)
            if (!done[i] && dist[i] < INT32_MAX && (u < 0 || dist[i] < dist[u]))
                u = i;
        if (u < 0 || dist[u] >= best)
            break;
        done[u] = 1;

        vec2_t const pu = rc->node[u];
        if (!toGoal[u] && Sv_RouteWalkClear(cls, sectNum, rc, u, -1, pu, goal))
            toGoal[u] = 1;
        if (toGoal[u])
        {
            int32_t const total = dist[u] + FindDistance2D(goal.x - pu.x, goal.y - pu.y);
            if (total < best)
            {
                best = total;
                bestLast = u;
            }
        }

        uint64_t sees = rc->sees[u];
        for (int32_t v = 0; v < n; ++v)
        {
            if (done[v] || !((sees >> v) & 1))
                continue;
            int32_t const d = dist[u] + FindDistance2D(rc->node[v].x - pu.x, rc->node[v].y - pu.y);
            if (d < dist[v])
            {
                dist[v] = d;
                from[v] = u;
            }
        }
    }

    if (bestLast < 0)
        return 0;
    int32_t first = bestLast, second = -1;
    while (from[first] >= 0)
        second = first, first = from[first];
    // (There already: on to what comes after it. A Pig Cop beside its corner in Red Light District's
    // yard 246 had no straight way on from there, turned back to a farther corner, and so round.)
    *pOut = !atNode[first] ? rc->node[first] : second >= 0 ? rc->node[second] : goal;
    if (pLength)
        *pLength = best;
    return 1;
}

// Where enemies that can't walk straight at a player in their own sector go: places in that
// sector from which the player is in sight. Without them a horde coming for a player in an
// alcove all queued for the one way round its pillar, the ones behind waiting out of sight,
// pressed against it (Stadium's east concourse); now they spread out where they see the
// player, and the game's own AI takes over from there. Sampled round the player once a second,
// per class (their room and ways differ). Each enemy takes the one nearest by the way, 2 m
// farther for each enemy already standing there.
#define SV_SIGHT_POINTS 64
struct SvSightPoints_t
{
    int32_t tic;
    int32_t routeTic;  // the route cache they were joined to (Sv_SectorRoutes)
    int16_t sect;
    uint8_t count;
    vec2_t point[SV_SIGHT_POINTS];
    uint8_t crowd[SV_SIGHT_POINTS];      // enemies standing within 2 m
    uint64_t nodeSees[SV_SIGHT_POINTS];  // bit j: a straight walk from route node j
};
static SvSightPoints_t s_sightPoints[SV_MAX_HUMANS][SV_CLASSES];

static void Sv_ResetSightPoints(void)
{
    for (auto &perPlayer : s_sightPoints)
        for (SvSightPoints_t &sp : perPlayer)
            sp.sect = -1;
}

static SvSightPoints_t const &Sv_SightPoints(int32_t const playerNum, int32_t const cls, SvRouteCache_t const *const rc)
{
    SvSightPoints_t &sp = s_sightPoints[playerNum][cls];
    DukePlayer_t const *const ps = g_player[playerNum].ps;
    int32_t const sect = ps->cursectnum;
    if (sp.sect == sect && sp.sect >= 0 && s_tic - sp.tic < SV_TICS && sp.routeTic == rc->builtTic)
        return sp;

    sp.tic = s_tic;
    sp.routeTic = rc->builtTic;
    sp.sect = (int16_t)sect;
    sp.count = 0;
    if ((unsigned)sect >= (unsigned)numsectors || rc->sect != sect)
        return sp;

    // Rings round the player, 3 to 23 m out, 12 points each (staggered from ring to ring).
    static int32_t const ringMeters[] = { 3, 5, 8, 11, 15, 19, 23 };
    int32_t const halfH = s_classInfo[cls].halfH;
    for (int32_t ring = 0; ring < (int32_t)ARRAY_SIZE(ringMeters) && sp.count < SV_SIGHT_POINTS; ++ring)
    {
        int32_t const d = ringMeters[ring] * SV_METER;
        for (int32_t k = 0; k < 12 && sp.count < SV_SIGHT_POINTS; ++k)
        {
            int32_t const ang = (k * 2048 / 12 + ring * 85) & 2047;
            vec2_t const p = { ps->pos.x + mulscale14(d, sintable[(ang + 512) & 2047]), ps->pos.y + mulscale14(d, sintable[ang]) };
            if (inside(p.x, p.y, sect) != 1 || !Sv_RoomAt(cls, sect, p))
                continue;
            int32_t const eyeZ = getflorzofslope(sect, p.x, p.y) - halfH;
            if (!cansee(p.x, p.y, eyeZ, sect, ps->pos.x, ps->pos.y, ps->pos.z + (8 << 8), ps->cursectnum))
                continue;
            uint64_t sees = 0;
            for (int32_t j = 0; j < rc->count; ++j)
                if (Sv_RouteWalkClear(cls, sect, rc, j, -1, rc->node[j], p))
                    sees |= (uint64_t)1 << j;
            sp.point[sp.count] = p;
            sp.crowd[sp.count] = 0;
            sp.nodeSees[sp.count] = sees;
            ++sp.count;
        }
    }

    for (int32_t i = 0; i < s_enemyCount; ++i)
    {
        SvEnemy_t const &e = s_enemy[i];
        if (!Sv_EnemyAlive(e) || sprite[e.sprite].sectnum != sect)
            continue;
        spritetype const *const s = &sprite[e.sprite];
        for (int32_t k = 0; k < sp.count; ++k)
            if (klabs(s->x - sp.point[k].x) < 2 * SV_METER && klabs(s->y - sp.point[k].y) < 2 * SV_METER && sp.crowd[k] < UINT8_MAX)
                ++sp.crowd[k];
    }
    return sp;
}

// The way to the nearest place in this sector that sees the player (Sv_SightPoints): 1 and the
// place when it is in a straight walk from here, 2 and the first corner on the way to it, 0 when
// there is none.
//
// Places within radius + 128 of it are left out, and Sv_Waypoint looks again once it is within
// radius + 64 of its place: so it never quite gets there, it turns for the next nearest place
// some 0.7 m short, and may come back to the first one once it is farther. It is handed to the
// game's AI as soon as the sight check (every 6 tics) finds it sees the player on the way. Tried
// against that (Stadium 50, seeds 11-13): staying by its place when it sees the player from there,
// walking right onto it when not, and keeping off for 10 s a place it stood on without seeing
// them. Each way left enemies longer in the pocket behind the pilaster (220 trace samples ->
// 302-401) and fewer of them seeing the player; probably they crowd onto the same places instead
// of moving on along the line of sight.
static int32_t Sv_SightWaypoint(SvEnemy_t const &e, int32_t const playerNum, int32_t const sectNum, vec2_t const here, vec2_t const *const avoid,
                                vec2_t *const pOut)
{
    // Not the full size bosses (they keep to their own rules for tight places). One that sees
    // the player already but follows its way goes round to them.
    int32_t const cls = e.cls;
    if (s_noSight || cls == SV_CLASS_BIG || e.direct || g_player[playerNum].ps->cursectnum != sectNum)
        return 0;
    SvRouteCache_t const *const rc = Sv_SectorRoutes(cls, sectNum);
    SvSightPoints_t const &sp = Sv_SightPoints(playerNum, cls, rc);
    if (sp.sect != sectNum || sp.count == 0)
        return 0;

    // The shortest ways from here to the route nodes (as in Sv_RoutePoint, to all of them).
    int32_t const radius = s_classInfo[cls].radius;
    int32_t const n = rc->count;
    int32_t dist[SV_ROUTE_NODES], from[SV_ROUTE_NODES];
    uint8_t done[SV_ROUTE_NODES], atNode[SV_ROUTE_NODES];
    for (int32_t i = 0; i < n; ++i)
    {
        vec2_t const p = rc->node[i];
        int32_t const d = FindDistance2D(p.x - here.x, p.y - here.y);
        from[i] = -1;
        dist[i] = INT32_MAX;
        done[i] = avoid && FindDistance2D(p.x - avoid->x, p.y - avoid->y) < radius + 256;
        atNode[i] = d <= radius;
        if (!done[i] && Sv_RouteWalkClear(cls, sectNum, rc, i, -1, here, p))
            dist[i] = d;
    }
    for (int32_t iter = 0; iter < n; ++iter)
    {
        int32_t u = -1;
        for (int32_t i = 0; i < n; ++i)
            if (!done[i] && dist[i] < INT32_MAX && (u < 0 || dist[i] < dist[u]))
                u = i;
        if (u < 0)
            break;
        done[u] = 1;
        for (int32_t v = 0; v < n; ++v)
        {
            if (done[v] || !((rc->sees[u] >> v) & 1))
                continue;
            int32_t const d = dist[u] + FindDistance2D(rc->node[v].x - rc->node[u].x, rc->node[v].y - rc->node[u].y);
            if (d < dist[v])
            {
                dist[v] = d;
                from[v] = u;
            }
        }
    }

    int32_t best = INT32_MAX, bestPoint = -1, bestVia = -1;
    for (int32_t k = 0; k < sp.count; ++k)
    {
        vec2_t const p = sp.point[k];
        int32_t const straight = FindDistance2D(p.x - here.x, p.y - here.y);
        if (straight < radius + 128)
            continue;  // (about there already: the next one)
        if (avoid && FindDistance2D(p.x - avoid->x, p.y - avoid->y) < radius + 256)
            continue;
        // Others standing there (not counting itself).
        int32_t const crowd = sp.crowd[k] - (klabs(here.x - p.x) < 2 * SV_METER && klabs(here.y - p.y) < 2 * SV_METER);
        int32_t const extra = max(crowd, 0) * 2 * SV_METER;
        if (straight + extra >= best)
            continue;
        int32_t way = INT32_MAX, via = -1;
        if (Sv_WalkClear(cls, sectNum, here, p, -1))
            way = straight;
        else
            for (int32_t u = 0; u < n; ++u)
                if (dist[u] < INT32_MAX && ((sp.nodeSees[k] >> u) & 1))
                {
                    int32_t const w = dist[u] + FindDistance2D(p.x - rc->node[u].x, p.y - rc->node[u].y);
                    if (w < way)
                    {
                        way = w;
                        via = u;
                    }
                }
        if (way == INT32_MAX || way + extra >= best)
            continue;
        best = way + extra;
        bestPoint = k;
        bestVia = via;
    }

    if (bestPoint < 0)
        return 0;
    if (bestVia < 0)
    {
        *pOut = sp.point[bestPoint];
        return 1;
    }
    int32_t first = bestVia, second = -1;
    while (from[first] >= 0)
        second = first, first = from[first];
    *pOut = !atNode[first] ? rc->node[first] : second >= 0 ? rc->node[second] : sp.point[bestPoint];
    return 2;
}

// The greedy corner search, a few per tic.
static int32_t Sv_GreedyCorner(int32_t const cls, int32_t const sectNum, int32_t const playerNum, vec2_t const here, vec2_t const goal,
                               vec2_t *const pOut, vec2_t const *const avoid);

// The point of the opening wallNum to walk to from here (*pCorner: a corner of the sector on the way to it).
static vec2_t Sv_CrossingPoint(int32_t const cls, int32_t const sectNum, int32_t const wallNum, int32_t const playerNum, vec2_t const here,
                               vec2_t const after, int32_t *const pCorner, vec2_t const *const avoid)
{
    *pCorner = 0;

    walltype const *const w = &wall[wallNum];
    vec2_t const a = { w->x, w->y };
    vec2_t const b = { wall[w->point2].x, wall[w->point2].y };
    int32_t const len = FindDistance2D(b.x - a.x, b.y - a.y);
    int32_t const radius = s_classInfo[cls].radius;
    int32_t const margin = radius + 64;

    // Short openings: the middle. Long ones: several points along it, best first, a body's width
    // off its ends; only a little way off an end where the walls on both sides lead on too (there
    // is no jamb there: Castle's gate, where the way past a door panel is at the end of the
    // opening, the rest of it only leads into the pocket behind the panel).
    int32_t const samples = len > 2 * margin + 64 ? clamp<int32_t>(len / 256, 3, 12) : 0;
    int32_t marginA = margin, marginB = margin;
    if (samples > 0 && (unsigned)w->nextsector < (unsigned)numsectors && w->nextwall >= 0)
    {
        if (!Sv_WallBlocks(cls, sectNum, Sv_PrevWall(sectNum, wallNum)) && !Sv_WallBlocks(cls, w->nextsector, wall[w->nextwall].point2))
            marginA = 64;
        if (!Sv_WallBlocks(cls, sectNum, w->point2) && !Sv_WallBlocks(cls, w->nextsector, Sv_PrevWall(w->nextsector, w->nextwall)))
            marginB = 64;
    }
    vec2_t points[13], pasts[13];
    int64_t scores[13];
    int32_t clear[13], pastSects[13];
    int32_t count = 0;

    points[count] = Sv_WallMid(wallNum);
    clear[count] = Sv_WalkClear(cls, sectNum, here, points[count], playerNum);
    scores[count] = samples > 0 ? INT64_MAX : 0;
    pastSects[count] = -1;
    ++count;

    for (int32_t i = 0; i < samples; ++i)
    {
        int32_t const along = marginA + (int32_t)((int64_t)(len - marginA - marginB) * i / (samples - 1));
        vec2_t const p = { a.x + (int32_t)((int64_t)(b.x - a.x) * along / len), a.y + (int32_t)((int64_t)(b.y - a.y) * along / len) };

        int64_t score = FindDistance2D(p.x - here.x, p.y - here.y) + FindDistance2D(after.x - p.x, after.y - p.y);

        int32_t pastSect;
        pasts[count] = Sv_PastOpening(wallNum, p, radius + 48, radius + 32, &pastSect);
        pastSects[count] = pastSect;
        if (pastSect < 0 || !Sv_RoomAt(cls, pastSect, pasts[count]))
            score += 1 << 20;  // no room behind it: only if nothing else works
        else
            // Better one with its full width past it (the room looked for is three quarters of it):
            // with a door just behind the opening they pressed into its jamb.
            for (int32_t k = sector[pastSect].wallptr, endK = k + sector[pastSect].wallnum; k < endK; ++k)
                if (Sv_WallBlocks(cls, pastSect, k)
                    && Sv_SegmentDist(p, pasts[count], { wall[k].x, wall[k].y }, { wall[wall[k].point2].x, wall[wall[k].point2].y }) < radius + 16)
                {
                    score += 1024;
                    break;
                }
        clear[count] = Sv_WalkClear(cls, sectNum, here, p, playerNum);
        if (!clear[count])
            score += 1 << 16;
        points[count] = p;
        scores[count] = score;
        ++count;
    }

    auto bestPoint = [&]() {
        int32_t best = 0;
        for (int32_t i = 1; i < count; ++i)
            if (scores[i] < scores[best])
                best = i;
        return best;
    };
    int32_t best = bestPoint();

    // The way on behind it, inside the next sector, for the best few points: where something
    // stands across it (a door panel at Castle's gate, the raised box in Hollywood's strip by the
    // cinema), the way round counts, and much more where there is none inside that sector.
    if (playerNum >= 0 && count > 1)
    {
        vec2_t const target = Sv_WayOnTarget(playerNum, cls, w->nextsector);
        uint8_t checked[13] = {};
        for (int32_t tries = 0; tries < 4 && !checked[best] && pastSects[best] >= 0 && scores[best] < (1 << 20); ++tries)
        {
            checked[best] = 1;
            vec2_t const past = pasts[best];
            if (Sv_WalkClear(cls, pastSects[best], past, target, -1))
                continue;
            vec2_t first;
            int32_t length;
            if (Sv_RoutePoint(cls, pastSects[best], past, target, nullptr, &first, &length))
                scores[best] += max(0, length - FindDistance2D(target.x - past.x, target.y - past.y));
            else
                scores[best] += 1 << 18;
            best = bestPoint();
        }
    }

    if (clear[best])
        return points[best];

    // Not in a straight line from here: round what stands in this sector. Try the best few points
    // of the opening (a concave sector can hide some of them), then any corner that gets closer
    // to the best one.
    for (int32_t tries = 0; tries < 3; ++tries)
    {
        int32_t pick = -1;
        for (int32_t i = 0; i < count; ++i)
            if (scores[i] != INT64_MIN && (pick < 0 || scores[i] < scores[pick]))
                pick = i;
        if (pick < 0)
            break;
        scores[pick] = INT64_MIN;

        // (The ways round corners take the floor of the sectors beside this one as open, so from
        // the last corner it walks over it too: a Recon circled that corner at Duke-Burger's low
        // wall 296, a trooper at the bend of Red Light District's street 239.)
        if (Sv_WalkClear(cls, sectNum, here, points[pick], -1))
            return points[pick];
        vec2_t cornerPoint;
        if (Sv_RoutePoint(cls, sectNum, here, points[pick], avoid, &cornerPoint))
        {
            *pCorner = cornerPoint != points[pick];
            return cornerPoint;
        }
    }

    vec2_t cornerPoint;
    if (Sv_GreedyCorner(cls, sectNum, playerNum, here, points[best], &cornerPoint, avoid))
    {
        *pCorner = 1;
        return cornerPoint;
    }

    return points[best];
}

#define SV_WP_OWN_SECTOR (-3)  // e.wpWall: walking inside the player's own sector
#define SV_WP_DECK (-4)        // e.wpWall: walking along a walkway (Sv_FindDecks)

// A platform standing across the walk from here to *pPoint in this sector, one its kind hops onto
// (Sv_HopLink; not where a hop fell short lately): the edge it meets first, and where (*pPoint, a
// body's width from the edge's ends). -1: none.
static int32_t Sv_IslandAcross(int32_t const cls, int32_t const sectNum, vec2_t const here, vec2_t *const pPoint)
{
    int32_t best = -1;
    double bestT = 2, bestU = 0;
    double const rx = pPoint->x - here.x, ry = pPoint->y - here.y;
    for (int32_t w = sector[sectNum].wallptr, end = w + sector[sectNum].wallnum; w < end; ++w)
    {
        int32_t const next = wall[w].nextsector;
        if ((unsigned)next >= (unsigned)numsectors || (s_islandOf[next] != sectNum && s_platformOf[next] != sectNum) || !Sv_HopLink(cls, sectNum, w)
            || s_wallPenalty[cls][w] >= 3000)
            continue;
        double const sx = wall[wall[w].point2].x - wall[w].x, sy = wall[wall[w].point2].y - wall[w].y;
        double const den = rx * sy - ry * sx, qx = wall[w].x - here.x, qy = wall[w].y - here.y;
        if (den == 0)
            continue;
        double const t = (qx * sy - qy * sx) / den, u = (qx * ry - qy * rx) / den;
        if (t >= 0 && t < bestT && u >= 0 && u <= 1)
            best = w, bestT = t, bestU = u;
    }
    if (best < 0)
        return -1;
    vec2_t const a = { wall[best].x, wall[best].y }, b = { wall[wall[best].point2].x, wall[wall[best].point2].y };
    int32_t const len = max(1, FindDistance2D(b.x - a.x, b.y - a.y)), radius = s_classInfo[cls].radius;
    int32_t const along = len > 2 * radius ? clamp((int32_t)(bestU * len), radius, len - radius) : len / 2;
    *pPoint = { a.x + (int32_t)((int64_t)(b.x - a.x) * along / len), a.y + (int32_t)((int64_t)(b.y - a.y) * along / len) };
    return best;
}

// Mates heading for the same corner each pass it on their own line, side by side: two of them
// never stand on the very same point, blocking each other.
static vec2_t Sv_OwnLine(SvEnemy_t const &e, int32_t const sectNum, vec2_t const here, vec2_t const corner)
{
    int32_t const lane = (e.sprite % 3) - 1;
    if (lane == 0)
        return corner;
    int32_t const radius = s_classInfo[e.cls].radius;
    int32_t const dx = corner.x - here.x, dy = corner.y - here.y;
    int32_t const len = max<int32_t>(1, FindDistance2D(dx, dy));
    vec2_t const q = { corner.x - (int32_t)((int64_t)dy * radius * lane / len), corner.y + (int32_t)((int64_t)dx * radius * lane / len) };
    if (inside(q.x, q.y, sectNum) == 1 && Sv_RoomAt(e.cls, sectNum, q) && Sv_WalkClear(e.cls, sectNum, here, q, -1))
        return q;
    return corner;
}

static int32_t Sv_Waypoint(SvEnemy_t &e, int32_t const playerNum, vec2_t *const pOut)
{
    spritetype const *const s = &sprite[e.sprite];
    int32_t const cls = e.cls;
    int32_t const sectNum = s->sectnum;
    DukePlayer_t const *const ps = g_player[playerNum].ps;

    vec2_t const here = { s->x, s->y };
    int32_t const radius = s_classInfo[cls].radius;

    vec2_t const *const avoid = s_tic < e.badCornerUntil ? &e.badCorner : nullptr;

    // Up on a walkway (Sv_FindDecks): to the player up on it too, else to the opening off it
    // nearest by the way; round the pillars standing on it (Mall's, sector 26), checked again every
    // few tics.
    if (!s_classInfo[cls].fly && Sv_OnDeck(sectNum, s->z))
    {
        int32_t off;
        if (Sv_DeckPathCost(playerNum, cls, sectNum, here, &off) >= SV_UNREACHABLE)
            return 0;
        e.lastWall = off;
        vec2_t goal = { ps->pos.x, ps->pos.y };
        if (off >= 0)
        {
            goal = Sv_WallMid(off);
            if (FindDistance2D(goal.x - here.x, goal.y - here.y) < radius + 256)
            {
                int32_t pastSect;
                e.wpWall = -1;
                *pOut = Sv_PastOpening(off, goal, radius + 384, radius + 32, &pastSect);
                return 1;
            }
        }
        if (e.wpWall != SV_WP_DECK || e.wpSect != sectNum || s_tic - e.wpTic >= 8)
        {
            e.wpWall = SV_WP_DECK;
            e.wpSect = sectNum;
            e.wpTic = s_tic;
            e.wpCorner = 0;
            // (Only its walls: the way below, the floor's, doesn't count up here.)
            vec2_t cornerPoint;
            if (!Sv_WalkClear(cls, sectNum, here, goal, -1)
                && (Sv_RoutePoint(cls, sectNum, here, goal, avoid, &cornerPoint) || Sv_GreedyCorner(cls, sectNum, -1, here, goal, &cornerPoint, avoid)))
            {
                e.wp = cornerPoint;
                e.wpCorner = 1;
            }
        }
        if (!e.wpCorner)
        {
            *pOut = goal;
            return 1;
        }
        if (FindDistance2D(e.wp.x - here.x, e.wp.y - here.y) < radius + 64)
            e.wpTic = s_tic - 8;  // at the corner: look again from here
        *pOut = e.wp;
        return 1;
    }

    if (Sv_FlowCost(playerNum, cls, sectNum) >= SV_UNREACHABLE)
        return 0;

    int32_t const next = s_flowNext[playerNum][cls][sectNum];

    if (next == -1)
    {
        // In the player's sector: straight at them, or around what stands in the way (a pillar,
        // an inner wall). Checked again every few tics.
        vec2_t const goal = { ps->pos.x, ps->pos.y };
        e.lastWall = -1;

        if (e.wpWall != SV_WP_OWN_SECTOR || e.wpSect != sectNum || s_tic - e.wpTic >= 8)
        {
            e.wpWall = SV_WP_OWN_SECTOR;
            e.wpSect = sectNum;
            e.wpTic = s_tic;
            e.wpCorner = 0;
            vec2_t cornerPoint;
            if (!Sv_WalkClear(cls, sectNum, here, goal, playerNum) && !Sv_WalkClear(cls, sectNum, here, goal, -1))
            {
                // Out of a straight walk: to the nearest place that sees them, else round to them.
                int32_t const sight = Sv_SightWaypoint(e, playerNum, sectNum, here, avoid, &cornerPoint);
                if (sight)
                {
                    ++s_sightUses;
                    e.wp = sight == 2 ? Sv_OwnLine(e, sectNum, here, cornerPoint) : cornerPoint;
                    e.wpCorner = 1;
                }
                else if (Sv_RoutePoint(cls, sectNum, here, goal, avoid, &cornerPoint)
                         || Sv_GreedyCorner(cls, sectNum, playerNum, here, goal, &cornerPoint, avoid))
                {
                    e.wp = Sv_OwnLine(e, sectNum, here, cornerPoint);
                    e.wpCorner = 1;
                }
            }
        }

        if (!e.wpCorner)
        {
            *pOut = goal;
            return 1;
        }
        if (FindDistance2D(e.wp.x - here.x, e.wp.y - here.y) < radius + 64)
            e.wpTic = s_tic - 8;  // at the corner: look again from here
        *pOut = e.wp;
        return 1;
    }

    if (next <= -2)
    {
        spritetype const *const tele = &sprite[-next - 2];
        pOut->x = tele->x;
        pOut->y = tele->y;
        e.lastWall = -1;
        e.wpWall = -1;
        return 1;
    }

    // The crossing point is kept for a few tics (it costs some wall checks).
    if (e.wpWall != next || e.wpSect != sectNum || s_tic - e.wpTic >= 8)
    {
        vec2_t const after = Sv_TargetAfter(playerNum, cls, wall[next].nextsector);
        e.wp = Sv_CrossingPoint(cls, sectNum, next, playerNum, here, after, &e.wpCorner, avoid);
        if (e.wpCorner)
            e.wp = Sv_OwnLine(e, sectNum, here, e.wp);
        // No way round a platform standing across this sector (Mall 674: a stage from wall to wall
        // but 224 and 32): over it, up its edge as up any step its kind hops or jumps.
        e.wpOver = !e.wpCorner && !Sv_WalkClear(cls, sectNum, here, e.wp, playerNum) ? Sv_IslandAcross(cls, sectNum, here, &e.wp) : -1;
        e.wpWall = next;
        e.wpSect = sectNum;
        e.wpTic = s_tic;
    }

    e.lastWall = e.wpOver >= 0 ? e.wpOver : next;
    vec2_t point = e.wp;

    // Close to the opening: aim a little past it so it walks through instead of stopping. Close to
    // a corner: look again from here.
    if (e.wpCorner && FindDistance2D(point.x - here.x, point.y - here.y) < radius + 64)
        e.wpTic = s_tic - 8;
    else if (!e.wpCorner && FindDistance2D(point.x - here.x, point.y - here.y) < radius + 256)
    {
        int32_t pastSect;
        point = Sv_PastOpening(e.lastWall, point, radius + 384, radius + 32, &pastSect);
    }

    *pOut = point;
    return 1;
}

static int32_t Sv_GreedyCorner(int32_t const cls, int32_t const sectNum, int32_t const playerNum, vec2_t const here, vec2_t const goal,
                               vec2_t *const pOut, vec2_t const *const avoid)
{
    if (s_cornerBudget <= 0)
        return 0;
    --s_cornerBudget;
    return Sv_CornerPoint(cls, sectNum, playerNum, here, goal, pOut, 1, avoid);
}

// A short step from here to end that is clear: in this sector, or across an edge the class goes
// over into the next one, with room there. The edge must be one it walks both ways, but for
// dropFor (a player): down an edge it can't walk back up, into a sector with a way to them.
static int32_t Sv_StepClear(int32_t const cls, int32_t const sectNum, vec2_t const here, vec2_t const end, int32_t const dropFor = -1)
{
    int16_t endSect = sectNum;
    updatesector(end.x, end.y, &endSect);
    if (endSect < 0 || !Sv_WalkClear(cls, sectNum, here, end, -1))
        return 0;
    int32_t const across = Sv_OpenNeighbour(cls, sectNum, endSect)
                           || (dropFor >= 0 && Sv_FlowCost(dropFor, cls, endSect) < SV_UNREACHABLE && Sv_OpenNeighbour(cls, sectNum, endSect, 1));
    return endSect == sectNum || (across && Sv_RoomAt(cls, endSect, end) && Sv_WalkClear(cls, endSect, here, end, -1));
}

// Stuck against something: a short walk to the side that is clear and closest to the way on, in
// this sector or across an edge its kind goes over into the next one (out of the pocket between
// a door panel and the edge of its sector at Castle's gate, too narrow for a long step inside
// it). Where a long step finds nothing, a shorter one; where none does, one down an edge it can't
// walk back up, with its way on from down there (Hollywood 238: pressed against a pillar on a
// ledge, between the pillar's corners, the only way out is off the ledge into 233). (Each one
// counts as a try that failed until it gets going again: see Sv_UpdateTrapped.)
static void Sv_StartUnstick(SvEnemy_t &e)
{
    ++e.unstickTries;
    spritetype const *const s = &sprite[e.sprite];
    int32_t const sectNum = s->sectnum;
    if ((unsigned)sectNum >= (unsigned)numsectors)
        return;
    vec2_t const here = { s->x, s->y };
    // (Just through an opening, its point lies behind it: on from this sector. Two enemies in the
    // doorway of a narrow room stepped back into each other for good.)
    vec2_t const goal = e.lastWall < 0 ? here : e.wpSect == sectNum || e.target < 0 ? e.wp : Sv_TargetAfter(e.target, e.cls, sectNum);
    int32_t const startAng = Sv_RandRange(2048);
    int32_t bestScore = INT32_MAX;

    for (int32_t drop = 0; drop <= (e.target >= 0 ? 1 : 0) && bestScore == INT32_MAX; ++drop)
        for (int32_t step = 768; step >= 384 && bestScore == INT32_MAX; step /= 2)
            for (int32_t i = 0; i < 8; ++i)
            {
                int32_t const ang = (startAng + i * 256) & 2047;
                vec2_t const end = { here.x + mulscale14(step, sintable[(ang + 512) & 2047]), here.y + mulscale14(step, sintable[ang]) };
                if (!Sv_StepClear(e.cls, sectNum, here, end, drop ? e.target : -1))
                    continue;
                int32_t const score = FindDistance2D(goal.x - end.x, goal.y - end.y);
                if (score < bestScore)
                {
                    bestScore = score;
                    e.unstickPoint = end;
                }
            }

    if (bestScore < INT32_MAX)
        e.unstickUntil = s_tic + SV_TICS * 3 / 2;
}

// A door an enemy may open itself, as the game's own "operate" does for troopers: not locked,
// not worked by a switch, and closed (swinging and sliding doors: their open bit is clear).
static int32_t Sv_OperateDoorSector(SvEnemy_t const &e, int32_t const doorSect)
{
    if ((unsigned)doorSect >= (unsigned)numsectors || s_tic < s_doorNextTic[doorSect])
        return 0;

    sectortype const *const sec = &sector[doorSect];
    int32_t const lotag = sec->lotag;
    if (!Sv_IsDoorLotag(lotag) || (lotag & (16384 | 32768)))
        return 0;

    int32_t closed = 0;
    switch (lotag & 0xff)
    {
        case ST_23_SWINGING_DOOR:
        case ST_25_SLIDING_DOOR:
            closed = 1;
            break;
        case ST_9_SLIDING_ST_DOOR:
            // Its two halves meet in one point, until it moves.
            for (int32_t a = sec->wallptr, end = a + sec->wallnum; a < end; ++a)
                for (int32_t b = a + 1; b < end; ++b)
                    closed |= wall[a].x == wall[b].x && wall[a].y == wall[b].y;
            break;
        case ST_20_CEILING_DOOR:
        case ST_21_FLOOR_DOOR:
        case ST_22_SPLITTING_DOOR:
            closed = sec->floorz - sec->ceilingz < s_classInfo[e.cls].halfH + 1024
                     && GetAnimationGoal(&sector[doorSect].ceilingz) < 0 && GetAnimationGoal(&sector[doorSect].floorz) < 0;
            break;
        default:
            closed = sec->floorz == sec->ceilingz;
            break;
    }
    if (!closed)
        return 0;

    // Doors worked by a switch or a floor plate (an ACTIVATOR) open for enemies too: only the
    // door itself, not whatever else that switch works. Doors locked by a switch stay shut.
    for (int32_t SPRITES_OF_SECT(doorSect, j))
        if (sprite[j].picnum == LOCKSWITCH1)
            return 0;

    s_doorNextTic[doorSect] = s_tic + 4 * SV_TICS;
    G_OperateSectors(doorSect, e.sprite);
    SVLOG(2, "%s (sprite %d) opens door sector %d\n", s_kinds[e.kind].name, e.sprite, doorSect);
    return 1;
}

// Doors in the way: the door sector of the opening it heads to, or a door right ahead (swinging
// doors stand inside the sectors they join, so the sector graph doesn't show them).
static void Sv_MaybeOpenDoor(SvEnemy_t const &e, int32_t const ang)
{
    spritetype const *const s = &sprite[e.sprite];

    if (e.lastWall >= 0)
    {
        int32_t const doorSect = wall[e.lastWall].nextsector;
        vec2_t const mid = Sv_WallMid(e.lastWall);
        if ((unsigned)doorSect < (unsigned)numsectors && FindDistance2D(mid.x - s->x, mid.y - s->y) <= 1280
            && Sv_OperateDoorSector(e, doorSect))
            return;
    }

    int16_t foundSect = -1, foundWall = -1, foundSprite = -1;
    int32_t foundDist = 0;
    neartag(s->x, s->y, s->z - (32 << 8), s->sectnum, ang, &foundSect, &foundWall, &foundSprite, &foundDist,
            s_classInfo[e.cls].radius + 768, 4 + 1, NULL);
    SVLOG(3, "door check: sprite %d sect %d ang %d -> sect %d wall %d (lotag %d)\n", e.sprite, (int32_t)s->sectnum, ang, foundSect, foundWall,
          foundSect >= 0 ? (int32_t)sector[foundSect].lotag : -1);
    if (foundSect >= 0)
        Sv_OperateDoorSector(e, foundSect);
}

// An up/down door closing on an enemy standing in it (the map's doors close again by
// themselves, Piracy's sector 38): it opens again, as it waits for a player in it, instead of
// crushing the enemy at full health.
static void Sv_ReopenDoorOnEnemy(SvEnemy_t const &e)
{
    int32_t const sectNum = sprite[e.sprite].sectnum;
    if ((unsigned)sectNum >= (unsigned)numsectors)
        return;
    sectortype const *const sec = &sector[sectNum];
    switch (sec->lotag & 0xff)
    {
        case ST_20_CEILING_DOOR:
        case ST_21_FLOOR_DOOR:
        case ST_22_SPLITTING_DOOR:
            break;
        default:
            return;
    }
    if (!Sv_DoorEnemyOpenable(sectNum))
        return;
    int32_t const ceilAnim = GetAnimationGoal(&sector[sectNum].ceilingz), floorAnim = GetAnimationGoal(&sector[sectNum].floorz);
    if (!((ceilAnim >= 0 && g_animateGoal[ceilAnim] > sec->ceilingz) || (floorAnim >= 0 && g_animateGoal[floorAnim] < sec->floorz)))
        return;  // not closing
    G_OperateSectors(sectNum, e.sprite);
    SVLOG(2, "door sector %d closes on %s (sprite %d): it opens again\n", sectNum, s_kinds[e.kind].name, e.sprite);
}

static int32_t Sv_ThinAfter(SvEnemy_t const &e, int32_t const nextSect);

// The map's self-closing doors (SE10) wait while a living enemy stands in them, as they do for
// a player, and while one is about to go through: its way leads into the door through the
// opening ahead of it (or the thin frame in front of the door), 5 m off at most. Mall's 795: the
// door shut again on the troopers who had opened it before they got through the frame.
int32_t Survival_HoldDoor(int32_t const sectNum)
{
    if (!g_survivalMode || (unsigned)sectNum >= (unsigned)numsectors)
        return 0;
    for (int32_t SPRITES_OF_SECT(sectNum, j))
        if (s_enemySlot[j] >= 0 && sprite[j].extra > 0)
            return 1;
    for (int32_t i = 0; i < s_enemyCount; ++i)
    {
        SvEnemy_t const &e = s_enemy[i];
        spritetype const *const s = &sprite[e.sprite];
        if (!Sv_EnemyAlive(e) || e.lastWall < 0 || (unsigned)wall[e.lastWall].nextsector >= (unsigned)numsectors)
            continue;
        vec2_t const mid = Sv_WallMid(e.lastWall);
        if (FindDistance2D(mid.x - s->x, mid.y - s->y) > 5 * SV_METER)
            continue;
        int32_t const next = wall[e.lastWall].nextsector;
        int32_t const after = next == sectNum ? -1 : Sv_ThinAfter(e, next);
        if (next == sectNum || (after >= 0 && wall[after].nextsector == sectNum))
            return 1;
    }
    return 0;
}

// The nearest player by the way; among players about as near (within 3 m or 20% of the way) the
// one fewer enemies chase, so a pack splits up between team mates standing together, and the
// rest by turns (from the sprite number), never always the lowest player number.
static int32_t Sv_ChooseTarget(SvEnemy_t const &e, int32_t const sectNum, vec2_t const here, int32_t *const pCost)
{
    int32_t cost[SV_MAX_HUMANS], best = SV_UNREACHABLE;
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
    {
        cost[p] = Sv_PlayerPathCost(p, e.cls, sectNum, here, sprite[e.sprite].z);
        best = min(best, cost[p]);
    }
    *pCost = best;
    if (best >= SV_UNREACHABLE)
        return -1;

    int32_t const limit = best + max<int32_t>(3 * SV_METER, best / 5);
    int32_t chasers[SV_MAX_HUMANS] = {}, aboutAsNear = 0;
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
        aboutAsNear += cost[p] <= limit;
    if (aboutAsNear > 1)
        for (int32_t i = 0; i < s_enemyCount; ++i)
            if (&s_enemy[i] != &e && (unsigned)s_enemy[i].target < SV_MAX_HUMANS && sprite[s_enemy[i].sprite].extra > 0)
                ++chasers[s_enemy[i].target];

    int32_t target = -1;
    for (int32_t k = 0; k < SV_MAX_HUMANS; ++k)
    {
        int32_t const p = (e.sprite + k) % SV_MAX_HUMANS;
        if (cost[p] <= limit && (target < 0 || chasers[p] < chasers[target]))
            target = p;
    }
    *pCost = cost[target];
    return target;
}

// The player an enemy chases: the nearest one by the way (for its class, see Sv_ChooseTarget),
// decided again every second, or at once when that player is gone. The way's length is kept in
// e.pathCost.
static int32_t Sv_RefreshTarget(SvEnemy_t &e, int32_t const force)
{
    if (!force && e.target >= 0 && Sv_PlayerAlive(e.target) && s_tic - e.targetTic < SV_TICS)
        return e.target;

    spritetype const *const s = &sprite[e.sprite];

    // It sees the player it chases: it keeps fighting them (from where it is, when there is no way
    // to them).
    if (!force && e.direct && e.target >= 0 && Sv_PlayerAlive(e.target))
    {
        e.pathCost = Sv_FlowCost(e.target, e.cls, s->sectnum);
        e.targetTic = s_tic;
        return e.target;
    }

    vec2_t const here = { s->x, s->y };
    int32_t cost;
    int32_t target = Sv_ChooseTarget(e, s->sectnum, here, &cost);
    // Two players about as near: it keeps the one it chases (no switching back and forth), unless
    // the other one is clearly nearer.
    if (!force && target >= 0 && e.target >= 0 && target != e.target)
    {
        int32_t const own = Sv_PlayerPathCost(e.target, e.cls, s->sectnum, here, s->z);
        if (own < SV_UNREACHABLE && cost + max<int32_t>(3 * SV_METER, own / 5) >= own)
        {
            target = e.target;
            cost = own;
        }
    }
    e.pathCost = cost;
    e.targetTic = s_tic;
    if (target != e.target)
    {
        e.target = target;
        e.direct = 0;
        e.wpWall = -1;
    }
    return e.target;
}

// In front of a player who can see it (not merely in a line of sight behind them).
static int32_t Sv_PointInViewCone(int32_t const x, int32_t const y, int32_t const z, int32_t const sectNum)
{
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
    {
        if (!Sv_PlayerAlive(p))
            continue;
        DukePlayer_t const *const ps = g_player[p].ps;
        int32_t const toPoint = getangle(x - ps->pos.x, y - ps->pos.y);
        if (klabs(G_GetAngleDelta(fix16_to_int(ps->q16ang) & 2047, toPoint)) > 384)
            continue;
        if (cansee(ps->pos.x, ps->pos.y, ps->pos.z, ps->cursectnum, x, y, z, sectNum))
            return 1;
    }
    return 0;
}

static int32_t Sv_EnemyInViewCone(spritetype const *const s, int32_t const halfH)
{
    return Sv_PointInViewCone(s->x, s->y, s->z - halfH, s->sectnum);
}

// How close under the ceiling a flyer's feet may get: its body, and the game's own limit for its
// kind (VM_Move holds an Assault Commander 80<<8 under the ceiling, a Sentry Drone 50<<8 and an
// Octabrain 66<<8 while they rise), so a climb is never undone by the game.
static int32_t Sv_FlyerHeadRoom(int32_t const kind)
{
    int32_t const body = s_classInfo[SV_CLASS_FLY].halfH * 2 + 512;
    int32_t const game = kind == SVK_COMMANDER ? (80 << 8) : kind == SVK_DRONE ? (50 << 8) : (66 << 8);
    return max(body, game + 256);
}

// The opening its way takes after the one ahead, when the sector between is too thin for its body
// there (Hollywood Holocaust: the strip in front of the cinema's low corner): its body reaches that
// opening before it is through the one ahead, so it is in both at once. -1 otherwise.
static int32_t Sv_ThinAfter(SvEnemy_t const &e, int32_t const nextSect)
{
    int32_t after = -1;
    if (e.target >= 0)
        after = Sv_FlowCost(e.target, e.cls, nextSect) < SV_UNREACHABLE ? s_flowNext[e.target][e.cls][nextSect] : -1;
    else if (s_waitValid[e.cls])
        after = s_waitNext[e.cls][nextSect];
    if (after < 0 || (unsigned)wall[after].nextsector >= (unsigned)numsectors)
        return -1;
    int32_t const depth = s_classInfo[e.cls].radius + 64;
    int32_t past;
    Sv_PastOpening(e.lastWall, e.wpCorner ? Sv_WallMid(e.lastWall) : e.wp, depth, depth, &past);
    return past < 0 ? after : -1;
}

// Flyers: keep inside the height of the opening ahead (and of the one after it, past a sector too
// thin for them: Sv_ThinAfter), or of this sector, and never down toward water: the game's water
// would carry them under it.
static void Sv_FlyerHeight(SvEnemy_t const &e, spritetype *const s)
{
    if (e.cls != SV_CLASS_FLY || (unsigned)s->sectnum >= (unsigned)numsectors)
        return;

    int32_t const sectNum = s->sectnum;
    int32_t const twoMetres = 2 * SV_METER * 16;
    int32_t const headRoom = Sv_FlyerHeadRoom(e.kind);
    // Sloped floors and ceilings: their height where the flyer is, and along the opening ahead.
    int32_t top = getceilzofslope(sectNum, s->x, s->y) + headRoom;
    int32_t bottom = getflorzofslope(sectNum, s->x, s->y) - (sector[sectNum].lotag == ST_1_ABOVE_WATER ? twoMetres : 1024);

    if (e.lastWall >= 0)
    {
        int32_t const nextSect = wall[e.lastWall].nextsector;
        if ((unsigned)nextSect < (unsigned)numsectors)
        {
            int32_t const walls[2] = { e.lastWall, Sv_ThinAfter(e, nextSect) };
            int32_t highFloor = INT32_MAX, lowCeil = INT32_MIN, water = 0;
            for (int32_t o = 0; o < 2 && walls[o] >= 0; ++o)
            {
                walltype const *const w = &wall[walls[o]];
                int32_t const from = o ? nextSect : sectNum, to = w->nextsector;
                vec2_t const pts[3] = { { w->x, w->y }, { wall[w->point2].x, wall[w->point2].y }, Sv_WallMid(walls[o]) };
                for (int32_t k = 0; k < 3; ++k)
                {
                    highFloor = min(highFloor, min(getflorzofslope(to, pts[k].x, pts[k].y), getflorzofslope(from, pts[k].x, pts[k].y)));
                    lowCeil = max(lowCeil, max(getceilzofslope(to, pts[k].x, pts[k].y), getceilzofslope(from, pts[k].x, pts[k].y)));
                }
                water |= sector[to].lotag == ST_1_ABOVE_WATER;
            }
            top = max(top, lowCeil + headRoom);
            bottom = min(bottom, highFloor - (water ? twoMetres : 1024));
            // Still stuck at the same opening: higher, a little more each time.
            if (e.stuck >= 2)
                bottom = max(top + 256, bottom - 4096 * min<int32_t>(e.stuck / 2, 4));
        }
    }
    else if (e.target >= 0 && !e.direct)
    {
        // In the player's sector: toward their eye height.
        int32_t const eyeZ = g_player[e.target].ps->pos.z;
        if (s->z < eyeZ - 2048)
            s->z += 192;
        else if (s->z > eyeZ + 2048 && s->z - 192 >= top)
            s->z -= 192;
    }

    if (top >= bottom)
        top = bottom;  // (an opening lower than its usual head room: as low as it may go)
    // The script's own vertical speed (the Sentry Drone sinks to just above the floor while it
    // sees nobody) would undo the climb over a ledge: it waits while out of the limits.
    if (s->z < top)
    {
        s->z = min(top, s->z + (top - s->z > 8192 ? 768 : 384));
        s->zvel = max<int32_t>(s->zvel, 0);
    }
    else if (s->z > bottom)
    {
        s->z = max(bottom, s->z - (s->z - bottom > 8192 ? 768 : 384));
        s->zvel = min<int32_t>(s->zvel, 0);
    }
}

// Its script's current move walks forward (0: it stands, to shoot or to look).
static int32_t Sv_ScriptMoves(int32_t const spriteNum)
{
    int32_t const moveId = AC_MOVE_ID(actor[spriteNum].t_data);
    return moveId > 0 && moveId < g_scriptSize - 1 && apScript[moveId] > 0;
}

//////////////////////////////////////////////////////////////////////////////
// Enemy fire rate, by kind of enemy (all of it here: SV_FIRE_HELP 0 puts it back as in 0.12.0.4)
//
// Shots per minute while seeing a player, idle player, the same skill (FIRESTATS test build):
//   Assault Trooper: campaign 59, Survival 0.12.0.4 28. Its script stops to shoot when its walk
//     is blocked. Walls do that all the time in the campaign, Survival's clear paths hardly ever.
//   Pig Cop: campaign 29, Survival 0.12.0.4 8.6. Close to its target it shoots unless its walk is
//     blocked (then it walks on), and in Survival's crowds it nearly always is.
//   Assault Captain 37 (campaign 35), Enforcer 144 (143): as in the campaign, left alone. Assault
//     Commander 5 (14) and the bosses are strong enemies: left alone.
// Each help only gives the script the reading it would get in the campaign; the script still
// decides, still checks its line of fire (another enemy in the way: no shot) and keeps its own
// timing. What is left of the gap is the crowd itself: enemies in each other's line of fire.
//////////////////////////////////////////////////////////////////////////////
#define SV_FIRE_HELP 1

#if SV_FIRE_HELP
static void Sv_HelpFire(SvEnemy_t &e, spritetype const *const s, actor_t *const a)
{
    if (!e.direct || s->extra <= 0 || !Sv_PlayerAlive(e.target))
        return;
    DukePlayer_t const *const tps = g_player[e.target].ps;
    int32_t const dist = FindDistance2D(tps->pos.x - s->x, tps->pos.y - s->y);
    int32_t const sinceShot = s_tic - max<int32_t>(s_shotTic[e.sprite] - 1, e.bumpTic);

    // Assault Trooper within 30 m, no shot for a second, 32 tics or more into what its script is
    // doing (it only acts on a blocked walk then): told its walk is blocked.
    if (e.kind == SVK_TROOPER && sinceShot >= SV_TICS && Sv_ScriptMoves(e.sprite) && a->t_data[0] >= 32 && dist < 30 * SV_METER)
    {
        a->movflag = -32768;  // (bit 32768 of the int16_t: "its walk hit a wall")
        e.bumpTic = s_tic;
    }

    // Pig Cop running at its target, within its shooting range (3084, about 8.6 m), held up by
    // the crowd, no shot for 1.5 s: told its walk is clear, so it crouches to shoot as it does
    // when nothing is in its way.
    int32_t const moveId = AC_MOVE_ID(a->t_data);
    if (e.kind == SVK_PIGCOP && a->movflag && sinceShot >= 3 * SV_TICS / 2 && dist < 3084 && moveId > 0 && moveId < g_scriptSize - 1
        && apScript[moveId] >= 100)
    {
        a->movflag = 0;
        e.bumpTic = s_tic;
    }
}
#else
static void Sv_HelpFire(SvEnemy_t &e, spritetype const *const s, actor_t *const a)
{
    (void)e, (void)s, (void)a;
}
#endif
// (end of the enemy fire rate block)

// Back at the foot of the opening it hopped or jumped at a moment ago (what: "hop", "jump"): that
// one fell short. Each time, the opening costs its class more (as when enemies get stuck at one),
// so after a few misses the way goes round, by the stairs if there are any.
static void Sv_FellShort(SvEnemy_t const &e, int32_t const sectNum, int32_t const wallNum, char const *const what)
{
    int16_t &pen = s_wallPenalty[e.cls][wallNum];
    pen = (int16_t)min<int32_t>(pen + 3000, 30000);
    ++s_penaltyEpoch;
    s_sectPenaltyTic[sectNum] = s_tic;
    SVLOG(2, "%s (sprite %d): its %s from sector %d fell short at %d,%d (opening %d now costs %d more)\n", s_kinds[e.kind].name, e.sprite, what,
          sectNum, sprite[e.sprite].x, sprite[e.sprite].y, wallNum, (int32_t)pen);
}

// Walkers and jumpers at the foot of a step on their way a little too high to walk up (Sv_HopLink:
// up to 1.54 m for a trooper or a pig cop) hop up it, close to the opening and facing it, as a
// jumper before its jump. Survival lifts it in a short arc, no higher than its middle (where
// A_MoveSprite clips it) needs to get over the step, and turns it toward the point past the
// opening while its own move carries it there; then the game's gravity lands it, up there or back
// at the foot. A hop that falls short makes the opening cost more for its class, as a jump.
#define SV_HOP_TICS 8  // the rise
#define SV_HOP_HOLD 8  // at most this much longer at the top, to get over the lip

static void Sv_Hop(SvEnemy_t &e, spritetype *const s, int32_t const moveFlags)
{
    int32_t const wallNum = e.lastWall;
    int32_t const sectNum = s->sectnum;
    SvClassInfo_t const &ci = s_classInfo[e.cls];
    if (ci.hopH <= 0 || e.hopRise > 0 || wallNum < 0 || e.wpCorner || (unsigned)sectNum >= (unsigned)numsectors || !(moveFlags & seekplayer)
        || s_tic - e.hopTic < SV_TICS || s_tic - e.jumpTic < SV_TICS || s->xrepeat < 32 || sector[sectNum].lotag == ST_1_ABOVE_WATER
        || wallNum < sector[sectNum].wallptr || wallNum >= sector[sectNum].wallptr + sector[sectNum].wallnum)
        return;
    int32_t const toSect = wall[wallNum].nextsector;
    if ((unsigned)toSect >= (unsigned)numsectors || !Sv_HopLink(e.cls, sectNum, wallNum))
        return;

    // A step too high for it to walk up (a small boss walks up what a trooper hops up), and it
    // stands on the floor close to the opening, facing it.
    int32_t const h = 2 * tilesiz[s->picnum].y * s->yrepeat;  // its middle (A_MoveSprite)
    int32_t const toFloor = Sv_HopFloor(e.cls, wallNum, e.wp);
    if (toFloor >= s->z - h + 1024 + 256 || getflorzofslope(sectNum, s->x, s->y) - s->z > (8 << 8)
        || FindDistance2D(e.wp.x - s->x, e.wp.y - s->y) > ci.radius + 256
        || klabs(G_GetAngleDelta(s->ang, getangle(e.wp.x - s->x, e.wp.y - s->y))) >= 96)
        return;

    // As high as its middle must get, and its head kept 512 under the ceiling here and at the lip.
    int32_t const ceilZ = max(getceilzofslope(sectNum, s->x, s->y), getceilzofslope(toSect, e.wp.x, e.wp.y));
    int32_t const rise = min(Sv_HopRise(s->z - toFloor, h, ci.hopH), s->z - 2 * h - 512 - ceilZ);
    if (rise < s->z - toFloor - h + 1024)
        return;  // (it wouldn't get over: it stays at the foot, and the opening costs more while it is stuck there)

    if (e.hopTic > 0 && e.hopWall == wallNum && s_tic - e.hopTic < 4 * SV_TICS)
    {
        ++s_svHopMisses;
        Sv_FellShort(e, sectNum, wallNum, "hop");
    }

    int32_t pastSect;
    e.hopAim = Sv_PastOpening(wallNum, e.wp, ci.radius + 384, ci.radius + 32, &pastSect);
    e.hopTic = e.hopLast = s_tic;
    e.hopWall = wallNum;
    e.hopZ = s->z;
    e.hopRise = rise;
}

// A tic of its hop (Survival_SteerActor): up an arc to the top, then held there until it is over
// the step (in the sector it hops into), SV_HOP_HOLD tics at most. Survival holds its feet (zvel 0,
// and the game reads its floor only at the end: cgg, which also keeps A_MoveSprite from turning it
// away from the lip it bumps) and turns it toward the point past the opening. At the end its floor
// is read again and gravity lands it. A move that stops steering it (it stops to fire) ends the
// hop at once; before it left the floor, there was no hop (not counted, and no miss). 1: it is
// hopping.
static int32_t Sv_HopStep(SvEnemy_t &e, spritetype *const s, int32_t const moveFlags)
{
    if (e.hopRise <= 0)
        return 0;
    int32_t const k = s_tic - e.hopTic;
    int32_t const toSect = (unsigned)e.hopWall < (unsigned)numwalls ? wall[e.hopWall].nextsector : -1;
    if (s->extra <= 0 || !(moveFlags & seekplayer) || s_tic - e.hopLast > 1 || s->sectnum == toSect || k > SV_HOP_TICS + SV_HOP_HOLD)
    {
        if (e.hopLast == e.hopTic)
            e.hopWall = -1;
        e.hopRise = 0;
        A_GetZLimits(e.sprite);
        actor[e.sprite].cgg = 6;
        return 0;
    }
    if (e.hopLast == e.hopTic)
    {
        vec2_t const mid = Sv_WallMid(e.hopWall);
        int32_t const fromSect = sectorofwall(e.hopWall);
        ++s_svHops;
        SVLOG(2, "%s (sprite %d) hops up %.1f m from sector %d into sector %d\n", s_kinds[e.kind].name, e.sprite,
              (getflorzofslope(fromSect, mid.x, mid.y) - getflorzofslope(toSect, mid.x, mid.y)) / (16.0 * SV_METER), fromSect, toSect);
    }
    e.hopLast = s_tic;
    s->z = e.hopZ - mulscale14(e.hopRise, sintable[min(k, SV_HOP_TICS) * 512 / SV_HOP_TICS]);
    s->zvel = 0;
    actor[e.sprite].cgg = max<uint8_t>(actor[e.sprite].cgg, 1);
    actor[e.sprite].lastv = e.hopAim;
    int32_t const delta = G_GetAngleDelta(s->ang, getangle(e.hopAim.x - s->x, e.hopAim.y - s->y));
    s->ang = (s->ang + clamp<int32_t>(delta, -128, 128)) & 2047;
    return 1;
}

// Jumpers (Enforcers, Protector Drones) at the foot of a ledge their way leads up jump onto it
// with their own jump: the one their script makes at random or to dodge (Sv_JumpAi), here when
// they are close to the opening and face it, taking off harder (SV_JUMP_TAKEOFF). The game's
// jump, gravity and landing do the rest, and Survival steers them on in the air. A jump that falls
// short is tried again a second later, and the opening costs more for its class each time.
static int32_t s_jumpDist = 320;  // how far from the opening they take off, past their radius (sv_jumpdist, test aid)
static int32_t s_jumpCount;       // jumps made this game (the log)
static int32_t s_jumpMisses;      // jumps that fell short

static void Sv_JumpUpLedge(SvEnemy_t &e, spritetype *const s, int32_t const moveFlags)
{
    int32_t const wallNum = e.lastWall;
    int32_t const sectNum = s->sectnum;
    if (wallNum < 0 || e.wpCorner || (unsigned)sectNum >= (unsigned)numsectors || !(moveFlags & seekplayer) || s_tic - e.jumpTic < SV_TICS
        || wallNum < sector[sectNum].wallptr || wallNum >= sector[sectNum].wallptr + sector[sectNum].wallnum)
        return;
    int32_t const toSect = wall[wallNum].nextsector;
    int32_t const ai = Sv_JumpAi(e.kind);
    actor_t *const a = &actor[e.sprite];
    if ((unsigned)toSect >= (unsigned)numsectors || !ai || AC_AI_ID(a->t_data) == ai || s->xrepeat < 32 || sector[sectNum].lotag == ST_1_ABOVE_WATER)
        return;

    // A ledge too high to walk up, and it stands on the floor close to it, facing it. Only a ledge
    // they can jump onto (Sv_JumpLink): not one with no room to jump under the ceiling (they would
    // hop in place), nor the way into a crawlspace (they wait there).
    SvClassInfo_t const &ci = s_classInfo[e.cls];
    vec2_t const mid = Sv_WallMid(wallNum);
    int32_t const fromFloor = getflorzofslope(sectNum, mid.x, mid.y);
    int32_t const toFloor = getflorzofslope(toSect, mid.x, mid.y);
    if (toFloor >= fromFloor - ci.stepH + 1024 + 256 || getflorzofslope(sectNum, s->x, s->y) - s->z > (8 << 8))
        return;
    if (FindDistance2D(e.wp.x - s->x, e.wp.y - s->y) > ci.radius + s_jumpDist
        || klabs(G_GetAngleDelta(s->ang, getangle(e.wp.x - s->x, e.wp.y - s->y))) >= 96 || !Sv_JumpLink(e.cls, sectNum, wallNum)
        || Sv_HopLink(e.cls, sectNum, wallNum))
        return;  // (where it can hop up, it hops: Sv_Hop)

    if (e.jumpTic > 0 && e.jumpWall == wallNum && s_tic - e.jumpTic < 4 * SV_TICS)
    {
        ++s_jumpMisses;
        Sv_FellShort(e, sectNum, wallNum, "jump");
    }

    // What the script's own "ai" does.
    AC_AI_ID(a->t_data) = ai;
    AC_ACTION_ID(a->t_data) = apScript[ai];
    AC_MOVE_ID(a->t_data) = apScript[ai + 1];
    s->hitag = (int16_t)apScript[ai + 2];
    AC_COUNT(a->t_data) = 0;
    AC_ACTION_COUNT(a->t_data) = 0;
    AC_CURFRAME(a->t_data) = 0;
    // It takes off at once, harder than the game's own jump (SV_JUMP_TAKEOFF) and straight up for
    // its first tics (Survival_EnemySpeed); from there the jump, gravity and the ceiling make the arc.
    s->zvel = -SV_JUMP_TAKEOFF;
    int32_t pastSect;
    e.jumpAim = Sv_PastOpening(wallNum, e.wp, ci.radius + 384, ci.radius + 32, &pastSect);
    e.jumpTic = s_tic;
    e.jumpWall = wallNum;
    ++s_jumpCount;
    SVLOG(2, "%s (sprite %d) jumps up %.1f m from sector %d into sector %d\n", s_kinds[e.kind].name, e.sprite,
          (fromFloor - toFloor) / (16.0 * SV_METER), sectNum, toSect);
}

// In the jump Sv_JumpUpLedge started: the jump's ai still has it, and it is not through the opening yet.
static int32_t Sv_InJump(SvEnemy_t const &e, spritetype const *const s)
{
    return e.jumpTic > 0 && (unsigned)e.jumpWall < (unsigned)numwalls && s_tic - e.jumpTic <= 2 * SV_TICS && s->extra > 0
           && AC_AI_ID(actor[e.sprite].t_data) == Sv_JumpAi(e.kind) && s->sectnum == wall[wall[e.jumpWall].nextwall].nextsector;
}

// A tic of its jump (Survival_SteerActor): Survival turns it toward the point past the opening (the
// jump's move would turn it toward the player it faces), and reads its floor a tic before the game
// would (cgg 0), so that A_MoveSprite doesn't turn it away from the ledge it rises against. 1: it
// is jumping.
static int32_t Sv_JumpStep(SvEnemy_t &e, spritetype *const s)
{
    if (!Sv_InJump(e, s))
        return 0;
    actor_t *const a = &actor[e.sprite];
    if (a->cgg == 0)
    {
        A_GetZLimits(e.sprite);
        a->cgg = 6;
    }
    a->lastv = e.jumpAim;
    int32_t const delta = G_GetAngleDelta(s->ang, getangle(e.jumpAim.x - s->x, e.jumpAim.y - s->y));
    s->ang = (s->ang + clamp<int32_t>(delta, -128, 128)) & 2047;
    return 1;
}

// A_GetZLimits: rising in that jump over another enemy's head, it takes the head as a step, as a
// player does (no slide back off it, the game's rule for one above an enemy): crowded at the foot of
// a ledge, the jumpers rose over each other's heads and were pushed back off them.
int32_t Survival_StepOnHead(int32_t const spriteNum)
{
    if (!g_survivalMode || (unsigned)spriteNum >= MAXSPRITES || s_enemySlot[spriteNum] < 0)
        return 0;
    return Sv_InJump(s_enemy[s_enemySlot[spriteNum]], &sprite[spriteNum]);
}

// Cut off from every player (no way to any of them, Sv_RefreshTarget): it goes through its own part
// of the map to where it gets nearest a player in a straight line (Sv_BuildWaitField: the foot of
// their ledge or crate, the shore) and waits there for as long as it takes. It is never moved nor
// sent round for that, so the wave waits too.
// Once there, or seeing a player, its script has it: it walks at the nearest player as far as it
// gets and fights. The opening it goes for (-1: none).
static int32_t Sv_WaitWall(SvEnemy_t const &e, spritetype const *const s)
{
    if (e.direct || !s_waitValid[e.cls] || (unsigned)s->sectnum >= (unsigned)numsectors)
        return -1;
    return s_waitNext[e.cls][s->sectnum];
}

static int32_t Sv_WaitWaypoint(SvEnemy_t &e, vec2_t *const pOut)
{
    spritetype const *const s = &sprite[e.sprite];
    int32_t const next = Sv_WaitWall(e, s);
    if (next < 0)
    {
        e.lastWall = -1;
        return 0;
    }

    int32_t const cls = e.cls;
    int32_t const sectNum = s->sectnum;
    int32_t const radius = s_classInfo[cls].radius;
    vec2_t const here = { s->x, s->y };
    // (As on the way to a player: the crossing point is kept for a few tics.)
    if (e.wpWall != next || e.wpSect != sectNum || s_tic - e.wpTic >= 8)
    {
        int32_t const toSect = wall[next].nextsector;
        int32_t const after = (unsigned)toSect < (unsigned)numsectors ? s_waitNext[cls][toSect] : -1;
        e.wp = Sv_CrossingPoint(cls, sectNum, next, -1, here, Sv_WallMid(after >= 0 ? after : next), &e.wpCorner, nullptr);
        if (e.wpCorner)
            e.wp = Sv_OwnLine(e, sectNum, here, e.wp);
        e.wpOver = -1;
        e.wpWall = next;
        e.wpSect = sectNum;
        e.wpTic = s_tic;
    }

    e.lastWall = next;
    vec2_t point = e.wp;
    if (e.wpCorner && FindDistance2D(point.x - here.x, point.y - here.y) < radius + 64)
        e.wpTic = s_tic - 8;
    else if (!e.wpCorner && FindDistance2D(point.x - here.x, point.y - here.y) < radius + 256)
    {
        int32_t pastSect;
        point = Sv_PastOpening(next, point, radius + 384, radius + 32, &pastSect);
    }
    *pOut = point;
    return 1;
}

static void Sv_SteerToward(SvEnemy_t &e, spritetype *const s, int32_t const slot, int32_t const moveFlags, vec2_t const point);
static int32_t Sv_Turn(spritetype const *s, int32_t delta);
static int32_t Sv_OnJetpack(SvEnemy_t const &e);
static void Sv_JetpackOff(SvEnemy_t &e);
static int32_t Sv_Fleeing(SvEnemy_t const &e);
static void Sv_SetAi(SvEnemy_t &e, int32_t ai);

// Troopers, captains and pig cops at the foot of a ledge on their way too high to hop up
// (Sv_ClimbLink: up to about 3.1 m) climb up it on an ally's back. Another of them at the foot of
// the same wall, on the same floor, braces: it stands (Survival_EnemySpeed) and fights from there,
// for a second at most. The climber rises straight up beside it, held there by Survival as in a hop
// (zvel 0, cgg), until its middle (where A_MoveSprite clips it) is over the ally's head and the
// lip, then its own move takes it over them to two of its widths past the lip; then its floor is
// read again and the game's gravity lands it, up there, or past a rim narrower than that on the
// floor it drops to (Hollywood's 141, 64 wide round the pit 140: the climb that needed room on the
// rim itself never started there). If the ally leaves or dies before it is over the ledge, or it
// stops to fire, it drops back to the foot: that climb fell short, and the opening costs its class
// more, as a hop. One alone at the foot waits there and fights.
#define SV_CLIMB_RISE 15  // tics to rise beside the ally
#define SV_CLIMB_OVER 15  // at most this much longer up there, to get over the lip

static int32_t Sv_ClimbKind(SvEnemy_t const &e)
{
    return e.cls == SV_CLASS_WALK && !s_kinds[e.kind].boss;
}

static void Sv_Climb(SvEnemy_t &e, spritetype *const s, int32_t const moveFlags)
{
    int32_t const wallNum = e.lastWall;
    int32_t const sectNum = s->sectnum;
    SvClassInfo_t const &ci = s_classInfo[e.cls];
    if (!Sv_ClimbKind(e) || e.hopRise > 0 || e.climbRise > 0 || s_tic < e.braceUntil || wallNum < 0 || e.wpCorner
        || (unsigned)sectNum >= (unsigned)numsectors || !(moveFlags & seekplayer) || s_tic - e.climbTic < SV_TICS
        || s_tic - e.hopTic < SV_TICS || s->xrepeat < 32 || sector[sectNum].lotag == ST_1_ABOVE_WATER
        || wallNum < sector[sectNum].wallptr || wallNum >= sector[sectNum].wallptr + sector[sectNum].wallnum)
        return;
    walltype const *const w = &wall[wallNum];
    int32_t const toSect = w->nextsector;
    auto wallDist = [&](spritetype const *const p) {
        return Sv_PointSegmentDist(p->x, p->y, w->x, w->y, wall[w->point2].x, wall[w->point2].y);
    };
    if ((unsigned)toSect >= (unsigned)numsectors || getflorzofslope(sectNum, s->x, s->y) - s->z > (8 << 8)
        || wallDist(s) > ci.radius + 128 || !Sv_ClimbLink(e.cls, sectNum, wallNum))
        return;  // (up against the wall: it rises straight up, and from there its move is a step or two)

    // An ally beside it at the foot of the same wall, standing on the same floor.
    int32_t ally = -1, best = INT32_MAX;
    for (int32_t i = 0; i < s_enemyCount; ++i)
    {
        SvEnemy_t const &o = s_enemy[i];
        spritetype const *const os = &sprite[o.sprite];
        if (o.sprite == e.sprite || !Sv_ClimbKind(o) || !Sv_EnemyAlive(o) || os->extra <= 0 || o.hopRise > 0 || o.climbRise > 0
            || s_tic < o.braceUntil || os->xrepeat < 32 || Sv_OnJetpack(o) || klabs(os->z - s->z) >= 1024
            || (unsigned)os->sectnum >= (unsigned)numsectors || getflorzofslope(os->sectnum, os->x, os->y) - os->z > (8 << 8))
            continue;
        int32_t const d = FindDistance2D(os->x - s->x, os->y - s->y);
        if (d <= 2 * ci.radius + 128 && d < best && wallDist(os) <= ci.radius + 384)
            ally = i, best = d;
    }
    if (ally < 0)
        return;

    // As high as its middle must get over the ally's head and the lip; its feet no higher than the
    // ally's head (a step up from there), and its head kept 512 under the ceiling here and at the lip.
    spritetype const *const as = &sprite[s_enemy[ally].sprite];
    int32_t const h = 2 * tilesiz[s->picnum].y * s->yrepeat;  // its middle (A_MoveSprite)
    int32_t const allyTop = s->z - (as->z - 4 * tilesiz[as->picnum].y * as->yrepeat);
    int32_t const rise = Sv_ClimbRise(s->z - getflorzofslope(toSect, e.wp.x, e.wp.y), h, allyTop);
    int32_t const ceilZ = max(getceilzofslope(sectNum, s->x, s->y), getceilzofslope(toSect, e.wp.x, e.wp.y));
    int32_t pastSect;
    vec2_t const aim = Sv_PastOpening(wallNum, e.wp, 2 * ci.radius + 256, 2 * ci.radius + 64, &pastSect, 1);
    // (Past a rim: on a floor no higher than its top.)
    int32_t const overRim = pastSect >= 0 && pastSect != toSect && getflorzofslope(pastSect, aim.x, aim.y) >= getflorzofslope(toSect, e.wp.x, e.wp.y);
    if (rise > allyTop + 512 || s->z - rise - 2 * h - 512 < ceilZ || (pastSect != toSect && !overRim))
        return;  // (too high for these two, or no room: it stays at the foot)

    SvEnemy_t &o = s_enemy[ally];
    o.braceFor = e.sprite;
    o.braceUntil = s_tic + SV_TICS;
    e.climbAim = aim;
    e.climbSect = pastSect;
    e.climbTic = e.climbLast = s_tic;
    e.climbWall = wallNum;
    e.climbZ = s->z;
    e.climbRise = rise;
    e.climbAlly = o.sprite;
}

// A tic of its climb (Survival_SteerActor): straight up beside the ally (its speed is 0 then,
// Survival_EnemySpeed), then held up there while its move takes it toward the point past the lip.
// 1: it is climbing.
static int32_t Sv_ClimbStep(SvEnemy_t &e, spritetype *const s, int32_t const moveFlags)
{
    if (e.climbRise <= 0)
        return 0;
    int32_t const k = s_tic - e.climbTic;
    walltype const *const w = &wall[e.climbWall];
    int32_t const radius = s_classInfo[e.cls].radius;
    int32_t const allySlot = (unsigned)e.climbAlly < MAXSPRITES ? s_enemySlot[e.climbAlly] : -1;
    spritetype const *const as = &sprite[e.climbAlly];
    int32_t const over = s->sectnum == w->nextsector || s->sectnum == e.climbSect;
    int32_t const ally = allySlot >= 0 && Sv_EnemyAlive(s_enemy[allySlot]) && as->extra > 0
                         && FindDistance2D(as->x - s->x, as->y - s->y) <= 2 * radius + 256;
    int32_t const past = over && Sv_PointSegmentDist(s->x, s->y, w->x, w->y, wall[w->point2].x, wall[w->point2].y) >= 2 * radius;
    if (s->extra <= 0 || !(moveFlags & seekplayer) || s_tic - e.climbLast > 1 || (!over && !ally) || past
        || k > SV_CLIMB_RISE + SV_CLIMB_OVER)
    {
        // Up from the floor and not over the ledge: it falls back to the foot, straight down
        // (Survival_EnemySpeed). Its move would carry it on over the lip as it falls, with the
        // foot's floor still its own for a few tics, down into the ledge.
        if (e.climbLast != e.climbTic && !over)
        {
            ++s_svClimbMisses;
            Sv_FellShort(e, sectorofwall(e.climbWall), e.climbWall, "climb");
            e.climbDrop = s_tic + SV_TICS;
        }
        if (allySlot >= 0 && s_enemy[allySlot].braceFor == e.sprite)
            s_enemy[allySlot].braceUntil = 0;
        e.climbRise = 0;
        A_GetZLimits(e.sprite);
        actor[e.sprite].cgg = 6;
        return 0;
    }
    if (e.climbLast == e.climbTic)
    {
        ++s_svClimbs;
        SVLOG(2, "%s (sprite %d) climbs up on %s (sprite %d) from sector %d into sector %d\n", s_kinds[e.kind].name, e.sprite,
              allySlot >= 0 ? s_kinds[s_enemy[allySlot].kind].name : "?", e.climbAlly, sectorofwall(e.climbWall), (int32_t)w->nextsector);
    }
    e.climbLast = s_tic;
    s->z = e.climbZ - mulscale14(e.climbRise, sintable[min(k, SV_CLIMB_RISE) * 512 / SV_CLIMB_RISE]);
    s->zvel = 0;
    actor[e.sprite].cgg = max<uint8_t>(actor[e.sprite].cgg, 1);
    actor[e.sprite].lastv = e.climbAim;
    int32_t const delta = G_GetAngleDelta(s->ang, getangle(e.climbAim.x - s->x, e.climbAim.y - s->y));
    s->ang = (s->ang + clamp<int32_t>(delta, -128, 128)) & 2047;
    return 1;
}

// Where the Emperor waits with no way left to a player: at its field's point in this sector, not in
// the openings the others come in by (it walked about in the mouth of Hollywood's alley and held
// six Octabrains back).
static int32_t Sv_EmperorPost(SvEnemy_t const &e, vec2_t *const pOut)
{
    if (e.kind != SVK_EMPEROR)
        return 0;
    for (int32_t i = 0; i < s_fieldPointCount; ++i)
        if (s_fieldPointSect[i] == sprite[e.sprite].sectnum)
        {
            *pOut = s_fieldPoint[i];
            return 1;
        }
    return 0;
}

// The Emperor, seeing nobody, stands where its field ends (off the opening) or at its post: the
// others go round it (Sv_RefreshBlockers).
static int32_t Sv_EmperorStands(SvEnemy_t const &e)
{
    if (e.kind != SVK_EMPEROR || e.direct)
        return 0;
    spritetype const *const s = &sprite[e.sprite];
    if (e.lastWall >= 0)
    {
        walltype const &w = wall[e.lastWall];
        return !Sv_EmperorSector(w.nextsector) && Sv_PointSegmentDist(s->x, s->y, w.x, w.y, wall[w.point2].x, wall[w.point2].y) < 4 * SV_METER;
    }
    vec2_t post;
    return e.target < 0 && Sv_EmperorPost(e, &post) && FindDistance2D(post.x - s->x, post.y - s->y) < SV_METER;
}

void Survival_SteerActor(int32_t const spriteNum, int32_t const playerNum, int32_t moveFlags)
{
    if (!g_survivalMode || (unsigned)spriteNum >= MAXSPRITES)
        return;

    int32_t const slot = s_enemySlot[spriteNum];
    if (slot < 0)
        return;

    SvEnemy_t &e = s_enemy[slot];
    spritetype *const s = &sprite[spriteNum];

    if (Sv_HopStep(e, s, moveFlags) || Sv_ClimbStep(e, s, moveFlags) || Sv_JumpStep(e, s))
        return;
    if (s_tic < e.braceUntil)
        return;  // bracing for a climber (Sv_Climb): it stands, and its script turns it to fire

    // A jumper that got into the sector it jumped at: that jump didn't fall short (Sv_JumpUpLedge),
    // nor a hop (Sv_Hop).
    if (e.jumpTic > 0 && (unsigned)e.jumpWall < (unsigned)numwalls && s->sectnum == wall[e.jumpWall].nextsector)
    {
        SVLOG(3, "%s (sprite %d) got up into sector %d %.1f s after its jump\n", s_kinds[e.kind].name, e.sprite, (int32_t)s->sectnum,
              (s_tic - e.jumpTic) / (double)SV_TICS);
        e.jumpWall = -1;
    }
    if (e.hopTic > 0 && (unsigned)e.hopWall < (unsigned)numwalls && s->sectnum == wall[e.hopWall].nextsector)
    {
        SVLOG(3, "%s (sprite %d) got up into sector %d %.1f s after its hop\n", s_kinds[e.kind].name, e.sprite, (int32_t)s->sectnum,
              (s_tic - e.hopTic) / (double)SV_TICS);
        e.hopWall = -1;
    }

    if (s->extra <= 0 || s_noSteer)
        return;

    // A trooper on its jetpack flies as in the campaign: the walkers' way along the floor is no
    // way for it (and it holds up no opening of theirs). Flying 3 s out of sight of the players
    // (its script's count: it takes off on seeing one above it), it comes down and lands, as its
    // script does flying at a player (iffloordistl 32): up under a high ceiling its script would
    // hover for good (Mall's atrium). Not over water. The floor under it is what it stands on: the
    // game's own (actor floorz), on Mall's gallery the walkway's sprites 7.5 m over the sector's
    // floor (it hovered there for good, pressed onto them).
    if (Sv_OnJetpack(e))
    {
        e.lastWall = -1;
        if (!e.direct && s_tic - e.targetSeenTic >= 3 * SV_TICS && AC_COUNT(actor[spriteNum].t_data) >= 3 * SV_TICS
            && (unsigned)s->sectnum < (unsigned)numsectors
            && sector[s->sectnum].lotag != ST_1_ABOVE_WATER && sector[s->sectnum].lotag != ST_2_UNDERWATER)
        {
            int32_t const floorZ = min(getflorzofslope(s->sectnum, s->x, s->y), actor[spriteNum].floorz);
            if (floorZ - s->z < (32 << 8))
            {
                SVLOG(2, "%s (sprite %d) comes down and lands in sect %d: no player in sight for 3 s\n", s_kinds[e.kind].name, e.sprite,
                      (int32_t)s->sectnum);
                Sv_JetpackOff(e);
            }
            else
            {
                s->z += 384;
                s->zvel = max<int32_t>(s->zvel, 0);
            }
        }
        return;
    }

    // An Enforcer that runs from a player close to it (its script's flight) turns back only on
    // seeing a player again: out of their sight it would run about for good. 3 s out of sight, it
    // walks again (its script's walk), and its way takes it back to them.
    if (Sv_Fleeing(e) && !e.direct && s_tic - e.targetSeenTic >= 3 * SV_TICS && AC_COUNT(actor[spriteNum].t_data) >= 3 * SV_TICS)
    {
        SVLOG(2, "%s (sprite %d) stops running away in sect %d: no player in sight for 3 s\n", s_kinds[e.kind].name, e.sprite,
              (int32_t)s->sectnum);
        Sv_SetAi(e, s_aiEnforcerWalk);
        return;
    }

    // Flyers in a move that only keeps them going (the Sentry Drone's) have no seek or face flag:
    // they are steered too while they don't see their target. So are a trooper and an Enforcer that
    // dodged a shot: their script ends that move only on seeing a player (one walked into a wall of
    // Duke-Burger's street for good).
    int32_t const flyerCruising = e.cls == SV_CLASS_FLY && !e.direct;
    if ((moveFlags & dodgebullet) && !e.direct)
        moveFlags |= seekplayer;
    if (!flyerCruising && (moveFlags & (seekplayer | face_player | face_player_slow | face_player_smart)) == 0)
        return;

    int32_t const target = Sv_RefreshTarget(e, 0);
    vec2_t point;
    if (target < 0)
    {
        if (Sv_WaitWaypoint(e, &point) || Sv_EmperorPost(e, &point))
            Sv_SteerToward(e, s, slot, moveFlags, point);
        return;
    }

    if (s_tic < e.unstickUntil)
    {
        actor[spriteNum].lastv = e.unstickPoint;
        int32_t const delta = G_GetAngleDelta(s->ang, getangle(e.unstickPoint.x - s->x, e.unstickPoint.y - s->y));
        s->ang = (s->ang + Sv_Turn(s, delta)) & 2047;
        if (FindDistance2D(e.unstickPoint.x - s->x, e.unstickPoint.y - s->y) < 256)
            e.unstickUntil = 0;
        Sv_FlyerHeight(e, s);
        return;
    }

    // A flyer that sees its target from far above (an Octabrain hovering over the team) comes
    // down toward their eye height: its script would stay up there. One that sees its target
    // high above it (on a ledge, a rooftop) climbs toward them, as far as the ceiling lets it.
    if (e.cls == SV_CLASS_FLY && e.direct && (unsigned)s->sectnum < (unsigned)numsectors)
    {
        int32_t const eyeZ = g_player[target].ps->pos.z;
        int32_t const bottom = getflorzofslope(s->sectnum, s->x, s->y) - (sector[s->sectnum].lotag == ST_1_ABOVE_WATER ? (2 * SV_METER) << 4 : 1024);
        int32_t const top = getceilzofslope(s->sectnum, s->x, s->y) + Sv_FlyerHeadRoom(e.kind);
        if (s->z < eyeZ - ((3 * SV_METER) << 4) && s->z < bottom)
        {
            s->z = min(bottom, s->z + (s->z < eyeZ - ((6 * SV_METER) << 4) ? 384 : 192));
            s->zvel = max<int32_t>(s->zvel, 0);
        }
        else if (s->z > eyeZ + ((2 * SV_METER) << 4) && s->z > top)
        {
            s->z = max(top, s->z - (s->z > eyeZ + ((6 * SV_METER) << 4) ? 384 : 192));
            s->zvel = min<int32_t>(s->zvel, 0);
        }
    }

    // Seeing the player its script goes for: the game's own AI steers (also while it stands to
    // shoot, flyers aside).
    if (e.direct && target == playerNum && (s_tic >= e.pathUntil || (e.cls != SV_CLASS_FLY && !Sv_ScriptMoves(spriteNum))))
        return;

    if (!Sv_Waypoint(e, target, &point))
        return;
    Sv_SteerToward(e, s, slot, moveFlags, point);
}

// How far it turns this tic, of the turn delta it has to make. A fast one (a Protector Drone that
// charges, 256 a tic) turns sharper: it went round and round the doorway of a room on Duke-Burger,
// its circle as wide as the room.
static int32_t Sv_Turn(spritetype const *const s, int32_t const delta)
{
    int32_t const most = max<int32_t>(128, s->xvel);
    return clamp<int32_t>(delta, -most, most);
}

// Turns an enemy toward the next point of its way (Survival_SteerActor).
static void Sv_SteerToward(SvEnemy_t &e, spritetype *const s, int32_t const slot, int32_t const moveFlags, vec2_t const point)
{
    actor[e.sprite].lastv = point;

    int32_t const goalAng = getangle(point.x - s->x, point.y - s->y);
    int32_t const delta = G_GetAngleDelta(s->ang, goalAng);
    s->ang = (s->ang + Sv_Turn(s, delta)) & 2047;

    // Flyers whose script only flies forward once they see a player (the Sentry Drone hovers or
    // backs off otherwise): on the way there they cruise, slower when they have to turn.
    if (e.cls == SV_CLASS_FLY && (!e.direct || s_tic < e.pathUntil) && (e.kind == SVK_DRONE || !(moveFlags & seekplayer)))
        s->xvel = max<int32_t>(s->xvel, klabs(delta) > 256 ? 64 : 160);

    // (Their speed: Survival_EnemySpeed.)

    Sv_Hop(e, s, moveFlags);
    Sv_Climb(e, s, moveFlags);
    if (e.cls == SV_CLASS_JUMP)
        Sv_JumpUpLedge(e, s, moveFlags);

    if (((s_tic + slot) & 7) == 0)
        Sv_MaybeOpenDoor(e, goalAng);

    Sv_FlyerHeight(e, s);
}

// The height it flies at: the eyes of the player it chases (else halfway), within what its code
// keeps (32 << 8 under the ceiling, 16 << 8 over the floor in Survival), here, in the next metres
// toward the point it flies to (a ledge) and through the opening ahead, with room for the 1024 its
// code goes up and down each tic around the locator.
static int32_t Sv_ReconHeight(SvEnemy_t const &e, spritetype const *const s, vec2_t const point, int32_t const target)
{
    int32_t const sectNum = s->sectnum;
    int32_t top = getceilzofslope(sectNum, s->x, s->y) + ZOFFSET5 + 1024;
    int32_t bottom = getflorzofslope(sectNum, s->x, s->y) - (16 << 8) - 1024;
    int32_t const d = FindDistance2D(point.x - s->x, point.y - s->y);
    int16_t sect = sectNum;
    for (int32_t k = SV_METER / 2; k <= min(d, 4 * SV_METER); k += SV_METER / 2)
    {
        vec2_t const p = { s->x + (point.x - s->x) * k / d, s->y + (point.y - s->y) * k / d };
        updatesector(p.x, p.y, &sect);
        if (sect < 0)
            break;
        bottom = min(bottom, getflorzofslope(sect, p.x, p.y) - (16 << 8) - 1024);
    }
    int32_t from = sectNum, w = e.lastWall;
    for (int32_t o = 0; o < 2 && w >= 0 && (unsigned)wall[w].nextsector < (unsigned)numsectors; ++o)
    {
        int32_t const to = wall[w].nextsector;
        vec2_t const mid = Sv_WallMid(w);
        top = max(top, max(getceilzofslope(to, mid.x, mid.y), getceilzofslope(from, mid.x, mid.y)) + ZOFFSET5 + 1024);
        bottom = min(bottom, min(getflorzofslope(to, mid.x, mid.y), getflorzofslope(from, mid.x, mid.y)) - (16 << 8) - 1024);
        from = to;
        w = Sv_ThinAfter(e, to);  // (the lower opening right behind it: Hollywood's cinema doors)
    }
    if (top >= bottom)
        return (top + bottom) / 2;
    int32_t const want = target >= 0 ? g_player[target].ps->pos.z : (top + bottom) / 2;
    return clamp(want, top, bottom);
}

static void Sv_SteerRecon(SvEnemy_t &e)
{
    spritetype *const s = &sprite[e.sprite];
    int32_t const l = e.locator;
    if (l < 0 || sprite[l].statnum != STAT_LOCATOR || sprite[l].lotag != SV_RECON_TAG + e.sprite)
        return;
    s->hitag = sprite[l].lotag;  // (its code counts the tag up at each locator it reaches)

    int32_t const target = Sv_RefreshTarget(e, 0);
    vec2_t point = { s->x, s->y };
    if (s_tic < e.unstickUntil)
    {
        point = e.unstickPoint;
        if (FindDistance2D(point.x - s->x, point.y - s->y) < 256)
            e.unstickUntil = 0;
    }
    else if (target >= 0 && (e.direct || !Sv_Waypoint(e, target, &point)))
        point = { g_player[target].ps->pos.x, g_player[target].ps->pos.y };
    else if (target < 0)
        Sv_WaitWaypoint(e, &point);

    // Its code turns it an eighth of the way each tic at full speed: too wide for a corner or a
    // door, and it would circle a point it can't turn onto. The sharper the turn ahead, the slower
    // it flies (at a campaign locator it all but stops, then turns). (Not while it stops to fire.)
    int32_t const turn = klabs(G_GetAngleDelta(s->ang, getangle(point.x - s->x, point.y - s->y)));
    int32_t const mode = actor[e.sprite].t_data[0];
    if (turn > 128 && mode != 2 && mode != 3)
        s->xvel = min<int32_t>(s->xvel, max<int32_t>(0, 256 - turn / 2));

    int32_t const d = FindDistance2D(point.x - s->x, point.y - s->y);
    if (d < SV_RECON_AHEAD)
    {
        if (d > 0)
            point = { s->x + (point.x - s->x) * SV_RECON_AHEAD / d, s->y + (point.y - s->y) * SV_RECON_AHEAD / d };
        else
            point = { s->x + mulscale14(SV_RECON_AHEAD, sintable[(s->ang + 512) & 2047]), s->y + mulscale14(SV_RECON_AHEAD, sintable[s->ang & 2047]) };
    }
    sprite[l].x = point.x;
    sprite[l].y = point.y;
    sprite[l].z = Sv_ReconHeight(e, s, point, target);
}

// While Survival steers an enemy along its way, the script's own turns toward the player
// (face_player and the like) would pull it off; VM_Move skips them then.
int32_t Survival_SteeringOwnsAngle(int32_t const spriteNum)
{
    if (!g_survivalMode || (unsigned)spriteNum >= MAXSPRITES)
        return 0;
    int32_t const slot = s_enemySlot[spriteNum];
    if (slot < 0)
        return 0;
    SvEnemy_t const &e = s_enemy[slot];
    if (sprite[spriteNum].extra <= 0 || s_noSteer || Sv_OnJetpack(e))
        return 0;
    if (s_tic < e.braceUntil)
        return 0;  // bracing for a climber: it faces the player to fire (Sv_Climb)
    if ((e.hopRise > 0 && s_tic - e.hopLast <= 1) || (e.climbRise > 0 && s_tic - e.climbLast <= 1) || Sv_InJump(e, &sprite[spriteNum]))
        return 1;  // hopping, climbing or jumping (Sv_HopStep, Sv_ClimbStep, Sv_JumpStep)
    if (e.target < 0)
        return Sv_WaitWall(e, &sprite[spriteNum]) >= 0;  // on its way to where it waits
    if (e.cls != SV_CLASS_FLY && e.direct && s_tic >= e.unstickUntil && !Sv_ScriptMoves(spriteNum))
        return 0;  // standing (to shoot) in sight of its target: it faces them
    // (No way to its target: no way to steer it along either, the script turns it.)
    return s_tic < e.unstickUntil || (e.pathCost < SV_UNREACHABLE && (!e.direct || s_tic < e.pathUntil));
}

// The script goes for the nearest player in a straight line. When that one can't be reached
// (across a gap, or not in the game), it goes for the one its way leads to instead.
void Survival_RetargetPlayer(int32_t const spriteNum, int32_t *const pPlayerNum, int32_t *const pPlayerDist)
{
    if (!g_survivalMode || (unsigned)spriteNum >= MAXSPRITES)
        return;
    int32_t const slot = s_enemySlot[spriteNum];
    if (slot < 0)
        return;

    // A shrunk enemy (under 24, the size the game takes for shrunk) keeps the nearest player, as
    // in single player and co-op: its script stomps it under the player it measures to
    // (ifpdistl 1024, then pstomp), so that has to be whoever walks over it. Measured to the
    // player it chased, nobody else could stomp it.
    if (sprite[spriteNum].xrepeat < 24)
        return;

    // The script chases the player the way leads to (a reachable player in sight already is
    // that player, see Sv_UpdateEnemies).
    SvEnemy_t const &e = s_enemy[slot];
    int32_t const p = *pPlayerNum;
    if (e.target < 0 || e.target == p || !Sv_PlayerAlive(e.target))
        return;

    spritetype const *const s = &sprite[spriteNum];
    *pPlayerNum = e.target;
    if (pPlayerDist)
    {
        DukePlayer_t const *const ps = g_player[e.target].ps;
        *pPlayerDist = klabs(ps->opos.x - s->x) + klabs(ps->opos.y - s->y) + ((klabs(ps->opos.z - s->z + (28 << 8))) >> 4);
    }
}

// Walkers stay out of water (A_MoveSprite): the game only keeps some kinds out.
int32_t Survival_KeepOutOfWater(int32_t const spriteNum)
{
    if (!g_survivalMode || (unsigned)spriteNum >= MAXSPRITES)
        return 0;
    int32_t const slot = s_enemySlot[spriteNum];
    return slot >= 0 && s_enemy[slot].cls != SV_CLASS_FLY;
}

// The engine's move can land an enemy on another storey that overlaps its own on the map, where
// no wall leads, and the game then sets it on that floor: across a sector too thin for one step
// (Mall: the ring round the floor marking in the shops' hall), the engine's search for the sector
// it is in finds the roof over the atrium, 13 m up, before the one on its own floor. The sector
// of its own storey there instead (the one holding it at its height); none: its move stops, as at
// a wall (-1). (A_MoveSprite; midZ: the height its move was clipped at.) The engine lets a body
// into a sector only with its middle between that sector's floor and ceiling, so the sector found
// counts when its middle is there (a metre more for slopes). Its feet are no measure: a walker on
// Mall's 9.3 m floor has them less than 4 m under the roof's 13.2 m floor. A sky stops nothing
// (as in the engine's move): a flyer may be higher than the sky of the sector it flies into.
int32_t Survival_OwnStorey(int32_t const spriteNum, int32_t const sectNum, int32_t const midZ)
{
    if (!g_survivalMode || (unsigned)spriteNum >= MAXSPRITES || (unsigned)sectNum >= (unsigned)numsectors || s_enemySlot[spriteNum] < 0)
        return sectNum;
    spritetype const *const s = &sprite[spriteNum];
    sectortype const *const sec = &sector[sectNum];
    int32_t const slack = SV_METER * 16;
    if (((sec->floorstat & 1) || midZ <= getflorzofslope(sectNum, s->x, s->y) + slack)
        && ((sec->ceilingstat & 1) || midZ >= getceilzofslope(sectNum, s->x, s->y) - slack))
        return sectNum;
    int16_t own = s->sectnum;
    updatesectorz(s->x, s->y, midZ, &own);
    // (One pressed against such a spot tries it every tic: at svlog 2 one line in 30 s.)
    SvEnemy_t &e = s_enemy[s_enemySlot[spriteNum]];
    if (g_survivalLog >= 3 || !e.storeyLogTic || s_tic - e.storeyLogTic >= 30 * SV_TICS)
    {
        e.storeyLogTic = s_tic;
        SVLOG(2, "%s (sprite %d): the engine's move from sect %d found sect %d of another storey: sect %d\n", s_kinds[e.kind].name,
              spriteNum, (int32_t)s->sectnum, sectNum, (int32_t)own);
    }
    return own;
}

// Nor does one slip under a ledge (A_MoveSprite). Build lets a body that already stands within its
// clip distance of a wall (one that came down from its jetpack beside a ledge, or that the others
// pressed there) walk on through it, under the floor beyond, and the game then lifts it on top of
// the ledge in one go. The wall's own rule holds there too: a floor higher than a curb must be 1024
// under its middle (where A_MoveSprite clips it). Nor through a red wall that blocks (an Octabrain
// went through the grating into Hotel Hell's vent 307, too narrow for it, for good).
int32_t Survival_KeepOutOfWall(int32_t const spriteNum, int32_t const newSect)
{
    if (!g_survivalMode || (unsigned)spriteNum >= MAXSPRITES || s_enemySlot[spriteNum] < 0 || (unsigned)newSect >= (unsigned)numsectors)
        return 0;
    spritetype const *const s = &sprite[spriteNum];
    if ((unsigned)s->sectnum >= (unsigned)numsectors)
        return 0;
    int32_t shut = 0;
    for (int32_t w = sector[s->sectnum].wallptr, end = w + sector[s->sectnum].wallnum; w < end; ++w)
        if (wall[w].nextsector == newSect)
        {
            shut = wall[w].cstat & 1;
            if (!shut)
                break;
        }
    if (shut)
        return 1;
    if (sector[newSect].floorstat & 1)
        return 0;  // (a parallaxed floor doesn't clip)
    int32_t const floorZ = getflorzofslope(newSect, s->x, s->y);
    int32_t const midZ = s->z - 2 * tilesiz[s->picnum].y * s->yrepeat;
    if (floorZ < getflorzofslope(s->sectnum, s->x, s->y) - 256 && floorZ <= midZ + 1023)
        return 1;
    // Nor under a ceiling its middle doesn't fit below, by the same rule (Red Light District's 113
    // held a small Overlord for ten minutes).
    if (sector[newSect].ceilingstat & 1)
        return 0;
    int32_t const ceilZ = getceilzofslope(newSect, s->x, s->y);
    return ceilZ > getceilzofslope(s->sectnum, s->x, s->y) + 256 && ceilZ >= midZ - 1023;
}

// Nor does one step off an edge into a pocket (A_MoveSprite): its way never leads there
// (Sv_FindDropPockets), but a step aside or the others' pushing took it there all the same (Mall: a
// captain off the table 327 into the strip 224 wide west of it, held there for good). The wall it
// crossed: the nearest one into that sector. Only for one on its sector's floor, where the pockets
// are found: not one up on a walkway or a crate over it, nor one in a jump.
int32_t Survival_KeepOutOfPocket(int32_t const spriteNum, int32_t const newSect)
{
    if (!g_survivalMode || (unsigned)spriteNum >= MAXSPRITES || s_enemySlot[spriteNum] < 0)
        return 0;
    spritetype const *const s = &sprite[spriteNum];
    if ((unsigned)s->sectnum >= (unsigned)numsectors || s->z < getflorzofslope(s->sectnum, s->x, s->y) - (8 << 8))
        return 0;
    int32_t best = -1, bestDist = INT32_MAX;
    for (int32_t w = sector[s->sectnum].wallptr, end = w + sector[s->sectnum].wallnum; w < end; ++w)
    {
        if (wall[w].nextsector != newSect)
            continue;
        int32_t const d = Sv_PointSegmentDist(s->x, s->y, wall[w].x, wall[w].y, wall[wall[w].point2].x, wall[wall[w].point2].y);
        if (d < bestDist)
            bestDist = d, best = w;
    }
    return best >= 0 && (s_dropPocket[best] >> s_enemy[s_enemySlot[spriteNum]].cls & 1);
}

int32_t Survival_EnemyClipDist(int32_t const spriteNum, int32_t const clipDist)
{
    UNREFERENCED_CONST_PARAMETER(spriteNum);
    // Full size bosses (1024) hardly fit anywhere on these maps.
    return (g_survivalMode && clipDist > 512) ? 512 : clipDist;
}

// Survival's enemies move a quarter faster than in the campaign, every kind (the bosses too),
// the same everywhere, seen or not. Only forward speed (VM_Move: the step it takes this tic, so
// nothing adds up from tic to tic); backing away from a player close by stays as it is.
#define SV_SPEED_PERCENT 125

int32_t Survival_EnemySpeed(int32_t const spriteNum, int32_t const xvel)
{
    if (!g_survivalMode || xvel <= 0 || (unsigned)spriteNum >= MAXSPRITES)
        return xvel;
    int32_t const slot = s_enemySlot[spriteNum];
    if (slot < 0 || sprite[spriteNum].extra <= 0)
        return xvel;
    SvEnemy_t const &e = s_enemy[slot];
    if (s_tic < e.braceUntil || (e.climbRise > 0 && s_tic - e.climbTic < SV_CLIMB_RISE))
        return 0;  // bracing for a climber, or rising beside its ally (Sv_Climb)
    spritetype const *const s = &sprite[spriteNum];
    if (s_tic < e.climbDrop && (unsigned)s->sectnum < (unsigned)numsectors && getflorzofslope(s->sectnum, s->x, s->y) - s->z > (8 << 8))
        return 0;  // a climb that fell short: it drops straight back to the foot (Sv_ClimbStep)
    if (s_tic - e.jumpTic < 4 && Sv_InJump(e, &sprite[spriteNum]))
        return 0;  // taking off up a ledge: straight up first (up a ramp, a step forward would put it back on the floor)
    if (Sv_EmperorStands(e))
        return 0;
    return xvel * SV_SPEED_PERCENT / 100;
}

// The flyers' (Octabrains, Sentry Drones, Assault Commanders) up and down flight, a quarter
// faster too (VM_Move). Not falls, nor the jumpers' jumps: only the flyers have no gravity.
int32_t Survival_EnemyFlySpeed(int32_t const spriteNum, int32_t const zvel)
{
    if (!g_survivalMode || zvel == 0 || (unsigned)spriteNum >= MAXSPRITES)
        return zvel;
    int32_t const slot = s_enemySlot[spriteNum];
    if (slot < 0 || sprite[spriteNum].extra <= 0 || s_enemy[slot].cls != SV_CLASS_FLY)
        return zvel;
    return zvel * SV_SPEED_PERCENT / 100;
}

// Where it stands, players can't get to and back from, and it can't get out of (s_canLeave): the
// map has a fault there (the log only). Not the Emperor or a Recon, nor a trooper on its jetpack.
static int32_t Sv_CantLeave(SvEnemy_t const &e, spritetype const *const s)
{
    return (unsigned)s->sectnum < (unsigned)numsectors && e.kind != SVK_EMPEROR && e.kind != SVK_RECON && !s_canLeave[e.cls][s->sectnum]
           && !Sv_OnJetpack(e);
}

// Trapped within 25 s of coming in, still where it came in: the spot is a trap (a transporter
// closet whose exit pad holds the walkers, a corner it can't walk out of). Twice, and it is not
// used again.
static void Sv_BlameSpot(SvEnemy_t const &e, char const *const reason)
{
    if (s_tic - e.placeTic >= 25 * SV_TICS || (unsigned)e.lastCand >= (unsigned)s_candCount)
        return;
    spritetype const *const s = &sprite[e.sprite];
    SvCandidate_t &c = s_cand[e.lastCand];
    // Only an enemy stuck still where it came in (the spot's own sector, or within 3 m of it)
    // says the spot is a trap (one stuck a few steps on, say on a balcony next door, or past a
    // transporter, says nothing about the spot), and never more than a third of the spots its
    // kind can use. (A full size boss stuck there only says the spot is too small for it: see
    // bigBarred.)
    int32_t const nearSpot = e.cls != SV_CLASS_BIG && (s->sectnum == c.sect || FindDistance2D(s->x - c.x, s->y - c.y) < 3 * SV_METER);
    int32_t fits = 0, retired = 0;
    for (int32_t k = 0; k < s_candCount && nearSpot; ++k)
        if (Sv_CandidateFits(s_cand[k], e.cls))
            ++fits, retired += s_cand[k].stucky;
    if (nearSpot && ++c.stuckSoon >= 2 && !c.stucky && (retired + 1) * 3 <= fits)
    {
        c.stucky = 1;
        s_spotMemory[e.lastCand] |= SV_SPOT_STUCKY;
        SVLOG(1, "spawn point at sect %d is retired: enemies that came in there got stuck at once (last: %s, %d m from it in sect %d, %s)\n",
              (int32_t)c.sect, s_kinds[e.kind].name, FindDistance2D(s->x - c.x, s->y - c.y) / SV_METER, (int32_t)s->sectnum, reason);
    }
}

// An Assault Trooper's (and Captain's) jetpack: its ai (it flies up until the ceiling stops it).
static int32_t Sv_OnJetpack(SvEnemy_t const &e)
{
    return (e.kind == SVK_TROOPER || e.kind == SVK_CAPTAIN) && s_aiTrooperJetpack && s_aiTrooperWalk
           && AC_AI_ID(actor[e.sprite].t_data) == s_aiTrooperJetpack;
}

// It goes into that ai of its script, as the script's own "ai" does.
static void Sv_SetAi(SvEnemy_t &e, int32_t const ai)
{
    actor_t *const a = &actor[e.sprite];
    AC_AI_ID(a->t_data) = ai;
    AC_ACTION_ID(a->t_data) = apScript[ai];
    AC_MOVE_ID(a->t_data) = apScript[ai + 1];
    sprite[e.sprite].hitag = (int16_t)apScript[ai + 2];
    AC_COUNT(a->t_data) = 0;
    AC_ACTION_COUNT(a->t_data) = 0;
    AC_CURFRAME(a->t_data) = 0;
}

// It turns its jetpack off, as Troopers do on their own, drops to the ground and walks.
// Survival_SteerActor logs its landing.
static void Sv_JetpackOff(SvEnemy_t &e)
{
    Sv_SetAi(e, s_aiTrooperWalk);
    sprite[e.sprite].zvel = 0;
}

// An Enforcer's flight: the ai that runs from a player close by, with the walk's action and move.
static int32_t Sv_Fleeing(SvEnemy_t const &e)
{
    return e.kind == SVK_ENFORCER && s_aiEnforcerFlee && s_aiEnforcerWalk && AC_AI_ID(actor[e.sprite].t_data) == s_aiEnforcerFlee;
}

// Every death no player caused, at log level 1: what did it, where, and whether anybody could
// have seen it (a death nobody sees is a bug to find).
static void Sv_ReportOtherDeath(SvEnemy_t const &e, int32_t const owner)
{
    spritetype const *const ds = &sprite[e.sprite];
    char cause[80];
    if (e.squishTic > 0 && s_tic - e.squishTic <= 2 && (unsigned)e.squishSect < (unsigned)numsectors)
        Bsnprintf(cause, sizeof(cause), "crushed by sector %d (lotag %d)", e.squishSect, (int32_t)sector[e.squishSect].lotag);
    else if (ds->statnum == MAXSTATUS && ds->extra > 0)
        Bsnprintf(cause, sizeof(cause), "removed by the game with %d health", (int32_t)ds->extra);
    else if ((unsigned)owner >= MAXSPRITES || owner == e.sprite)
        Bsnprintf(cause, sizeof(cause), "its own doing or the map's (hit type %d)", (int32_t)actor[e.sprite].htpicnum);
    else if (s_enemySlot[owner] >= 0)
        Bsnprintf(cause, sizeof(cause), "hit by a %s (sprite %d, hit type %d)", s_kinds[s_enemy[s_enemySlot[owner]].kind].name, owner,
                  (int32_t)actor[e.sprite].htpicnum);
    else
        Bsnprintf(cause, sizeof(cause), "hit by tile %d (sprite %d, hit type %d)", (int32_t)sprite[owner].picnum, owner,
                  (int32_t)actor[e.sprite].htpicnum);

    int32_t way = SV_UNREACHABLE, seen = 0;
    if ((unsigned)e.lastSect < (unsigned)numsectors)
    {
        vec2_t const p2 = { e.lastPos.x, e.lastPos.y };
        way = Sv_NearestPathCost(e.cls, e.lastSect, p2, nullptr);
        seen = Sv_PointSeenByPlayers(e.lastPos.x, e.lastPos.y, e.lastPos.z - s_classInfo[e.cls].halfH, e.lastSect);
    }
    int32_t const dist = Sv_NearestPlayerDist(e.lastPos.x, e.lastPos.y, e.lastPos.z);
    char wayText[16];
    if (way < SV_UNREACHABLE)
        Bsnprintf(wayText, sizeof(wayText), "%d m", way / SV_METER);
    else
        Bstrncpyz(wayText, "no way", sizeof(wayText));
    SVLOG(1, "%s (sprite %d) died, no player's kill: %s; sect %d, %d m from the nearest player (%s by the way), %s, unseen %d s, "
             "came in %d s ago, %d left\n",
          s_kinds[e.kind].name, e.sprite, cause, e.lastSect, dist < INT32_MAX ? dist / SV_METER : -1, wayText, seen ? "in sight" : "out of sight",
          e.unseen, (s_tic - e.placeTic) / SV_TICS, Sv_EnemiesLeft() - 1);
}

// VM_CheckSquished: a closing sector (a door, a lift) caught a Survival enemy. The game crushes it
// as usual; this only notes which sector did, for the report of its death (Sv_ReportOtherDeath).
void Survival_EnemySquished(int32_t const spriteNum)
{
    if (!g_survivalMode || (unsigned)spriteNum >= MAXSPRITES || s_enemySlot[spriteNum] < 0)
        return;
    SvEnemy_t &e = s_enemy[s_enemySlot[spriteNum]];
    e.squishTic = s_tic;
    e.squishSect = sprite[spriteNum].sectnum;
}

// Trapped enemies, for the log and the spawn points' record (Sv_BlameSpot): nobody is moved for
// it. Trapped:
// D cut off: no way to any player for 10 checks, while some spawn point of its class has one (it was
//   left behind: it fell into a pit, or the player it chased left by a way it can't take; the
//   players are not simply out of its kind's reach, up on a ledge);
// B too big to get through: a full size boss with no way to any player for 10 checks, while its
//   small self would have one from where it stands;
// E can't move: stuck for 10 checks (under half a metre a second while it wants to walk to the
//   player it chases), 3 steps aside tried, no enemy right in front of it (a queue), no fight (it
//   sees its target within 8 m);
// F going round in circles: in 30 s it got no farther than 4 m from where it was and entered 2
//   sectors at most, with a player to go to it did not see; or no closer by the way for 30 checks
//   while the player it chases kept within 8 m of one place for 15 s. Never in a queue.
// Never trapped: far away, out of sight for long, the players running away, waiting at the water's
// edge or at a crawlspace for a player it can't follow, one of the last few, out of reach of every
// player because they all are out of its kind's reach (it waits as near them as it gets,
// Sv_WaitWaypoint).

static vec2_t  s_stillPos[SV_MAX_HUMANS];  // where each player has kept within 8 m of since s_stillTic
static int32_t s_stillTic[SV_MAX_HUMANS];
static int32_t s_stillStamp = -1;

static void Sv_UpdateStillPlayers(void)
{
    if (s_stillStamp == s_tic)
        return;
    int32_t const restart = s_stillStamp < 0 || s_tic < s_stillStamp;  // (a new game)
    s_stillStamp = s_tic;
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
    {
        vec2_t const pos = { Sv_PlayerValid(p) ? g_player[p].ps->pos.x : 0, Sv_PlayerValid(p) ? g_player[p].ps->pos.y : 0 };
        if (restart || !Sv_PlayerAlive(p) || FindDistance2D(pos.x - s_stillPos[p].x, pos.y - s_stillPos[p].y) > 8 * SV_METER)
        {
            s_stillPos[p] = pos;
            s_stillTic[p] = s_tic;
        }
    }
}

// Some spawn point of this class has a way to a living player (once a second).
static int32_t Sv_ClassReachable(int32_t const cls)
{
    static int32_t stamp[SV_CLASSES];
    static uint8_t reachable[SV_CLASSES];
    if (stamp[cls] != 0 && (uint32_t)(s_tic - stamp[cls]) < (uint32_t)SV_TICS)
        return reachable[cls];
    stamp[cls] = s_tic;
    reachable[cls] = 0;
    for (int32_t i = 0; i < s_candCount && !reachable[cls]; ++i)
    {
        SvCandidate_t const &c = s_cand[i];
        vec2_t const pos = { c.x, c.y };
        reachable[cls] = Sv_CandidateFits(c, cls) && Sv_NearestPathCost(cls, c.sect, pos, nullptr) < SV_UNREACHABLE;
    }
    return reachable[cls];
}

// A queue or a crowd, not a trap: another enemy within a metre of it, ahead of it (in front of it,
// the way it walks, or nearer by the way to the player they both chase), that gets on: it walks,
// it fights (sees its target) or it waits in the queue itself. A group held up where none of them
// gets on (none sees its target, all stuck): trapped, from the front. One waiting in the queue
// counts only if it is nearer by the way (or as near, with a lower sprite number), so two jammed
// face to face, or side by side in a doorway, can't keep each other queued. *pNear: the enemies
// within a metre of it.
static int32_t Sv_Queued(SvEnemy_t const &e, spritetype const *const s, int32_t *const pNear)
{
    vec2_t dir = { sintable[(s->ang + 512) & 2047], sintable[s->ang & 2047] };
    if (e.lastWall >= 0 && FindDistance2D(e.wp.x - s->x, e.wp.y - s->y) >= 64)
        dir = { e.wp.x - s->x, e.wp.y - s->y };
    else if (e.target >= 0 && Sv_PlayerAlive(e.target))
    {
        DukePlayer_t const *const ps = g_player[e.target].ps;
        if (FindDistance2D(ps->pos.x - s->x, ps->pos.y - s->y) >= 64)
            dir = { ps->pos.x - s->x, ps->pos.y - s->y };
    }
    int32_t const len = FindDistance2D(dir.x, dir.y);
    int32_t queued = 0, nearCount = 0;
    for (int32_t k = 0; k < s_enemyCount; ++k)
    {
        SvEnemy_t const &o = s_enemy[k];
        spritetype const *const os = &sprite[o.sprite];
        if (o.sprite == e.sprite || os->extra <= 0 || klabs(os->z - s->z) > (64 << 8))
            continue;
        int32_t const dx = os->x - s->x, dy = os->y - s->y;
        int32_t const d = FindDistance2D(dx, dy);
        if (d >= s_classInfo[e.cls].radius + s_classInfo[o.cls].radius + SV_METER)
            continue;
        ++nearCount;
        int32_t const ahead = ((int64_t)dx * dir.x + (int64_t)dy * dir.y) * 2 > (int64_t)d * len  // (within 60 degrees of the way it goes)
                              || (o.target == e.target && o.pathCost + 64 < e.pathCost);
        int32_t const before = o.pathCost < e.pathCost || (o.pathCost == e.pathCost && o.sprite < e.sprite);
        queued |= ahead && (o.direct || o.stuck < 3 || (o.queued && before));
    }
    *pNear = nearCount;
    return queued;
}

// No other enemy's body stops a step from here to end.
static int32_t Sv_NoBodyAhead(SvEnemy_t const &e, vec2_t const here, vec2_t const end)
{
    for (int32_t k = 0; k < s_enemyCount; ++k)
    {
        spritetype const *const os = &sprite[s_enemy[k].sprite];
        if (s_enemy[k].sprite == e.sprite || os->extra <= 0 || klabs(os->z - sprite[e.sprite].z) > (64 << 8))
            continue;
        int32_t const d = max(klabs(os->x - end.x), klabs(os->y - end.y));  // (bodies clip as boxes)
        if (d < s_classInfo[e.cls].radius + (os->clipdist << 2) && d < max(klabs(os->x - here.x), klabs(os->y - here.y)))
            return 0;
    }
    return 1;
}

// Two enemies jammed against each other (face to face in a doorway, or wedged side by side), both
// held up: the one farther along its way backs off 1.5 m for 1.5 s, so the other gets through
// (and neither keeps the other queued for good, see Sv_Queued). A jam that backing off doesn't
// clear (nobody gets any closer: Mall 552, Shaft 41) would have it back off and come back every
// 2 s for good: after 10 s without getting closer it does so in 4 s of every 10 only, all of them
// in the same ones, so that the ones at the back make room for the ones at the front (Hotel Hell's
// door 186: two side by side before it, held there by the crowd behind them), every other time the
// one nearer the door instead (the other one had no room to). It waits its turn the rest of the
// time. 1: it backs off or waits.
static int32_t Sv_BackOff(SvEnemy_t &e, spritetype const *const s)
{
    if ((unsigned)s->sectnum >= (unsigned)numsectors)
        return 0;
    vec2_t dir = { sintable[(s->ang + 512) & 2047], sintable[s->ang & 2047] };
    if (e.lastWall >= 0 && FindDistance2D(e.wp.x - s->x, e.wp.y - s->y) >= 64)
        dir = { e.wp.x - s->x, e.wp.y - s->y };
    else if (e.target >= 0 && Sv_PlayerAlive(e.target) && FindDistance2D(g_player[e.target].ps->pos.x - s->x, g_player[e.target].ps->pos.y - s->y) >= 64)
        dir = { g_player[e.target].ps->pos.x - s->x, g_player[e.target].ps->pos.y - s->y };

    int32_t const second = s_tic / SV_TICS, longJam = e.noProgress >= 10;
    int32_t const nearer = longJam && (second / 10 & 1);
    int32_t jammed = 0;
    for (int32_t k = 0; k < s_enemyCount && !jammed; ++k)
    {
        SvEnemy_t const &o = s_enemy[k];
        spritetype const *const os = &sprite[o.sprite];
        if (o.sprite == e.sprite || os->extra <= 0 || o.direct || o.stuck < 2 || klabs(os->z - s->z) > (64 << 8))
            continue;
        int32_t const dx = os->x - s->x, dy = os->y - s->y;
        if (FindDistance2D(dx, dy) >= s_classInfo[e.cls].radius + s_classInfo[o.cls].radius + 256)
            continue;
        jammed = (int64_t)dx * dir.x + (int64_t)dy * dir.y > 0  // (in front of it)
                 && nearer != (o.pathCost < e.pathCost || (o.pathCost == e.pathCost && o.sprite < e.sprite));
    }
    if (!jammed)
        return 0;
    if (longJam && second % 10 >= 4)
        return 1;

    // Back, or to a side: where it gets farthest, at least 0.4 m (a little to the side can be all
    // it takes to let the other one through a door). Straight along the axes too: bodies are boxes,
    // and only so does one slide along another.
    vec2_t const here = { s->x, s->y };
    int32_t const back = getangle(-dir.x, -dir.y);
    int32_t const angles[] = { back, back + 256, back - 256, back + 512, back - 512, 0, 512, 1024, 1536 };
    int32_t best = 0, bestAng = 0;
    for (int32_t const a : angles)
    {
        int32_t const ang = a & 2047;
        if (klabs(G_GetAngleDelta(back, ang)) > 640)
            continue;
        for (int32_t part = 4; part > best; --part)
        {
            int32_t const len = 3 * SV_METER / 2 * part / 4;
            vec2_t const end = { here.x + mulscale14(len, sintable[(ang + 512) & 2047]), here.y + mulscale14(len, sintable[ang]) };
            if (!Sv_StepClear(e.cls, s->sectnum, here, end) || !Sv_NoBodyAhead(e, here, end))
                continue;
            best = part;
            bestAng = ang;
        }
    }
    if (!best)
        return 0;
    ++e.unstickTries;  // (as a step aside)
    e.unstickPoint = { here.x + mulscale14(3 * SV_METER / 2, sintable[(bestAng + 512) & 2047]), here.y + mulscale14(3 * SV_METER / 2, sintable[bestAng]) };
    e.unstickUntil = s_tic + SV_TICS * 3 / 2;
    // (In a jam nobody clears it backs off every few seconds: at svlog 2 one line in 30 s.)
    if (g_survivalLog >= 3 || !e.backOffLogTic || s_tic - e.backOffLogTic >= 30 * SV_TICS)
    {
        e.backOffLogTic = s_tic;
        SVLOG(2, "%s (sprite %d) backs off from another one jammed against it in sect %d\n", s_kinds[e.kind].name, e.sprite,
              (int32_t)s->sectnum);
    }
    return 1;
}

// Waiting where the player it chases can't be followed (as in Sv_UpdateEnemies): at the water's
// edge for a swimmer or a diver, at the way into a crawlspace. However long it has waited: once
// that player has stayed a minute while a team mate is out, the walkers have no way to them any
// more (s_outOfReach), so they stop waiting and go for the others.
static int32_t Sv_WaitingAtEdge(SvEnemy_t const &e, spritetype const *const s)
{
    if (e.target < 0 || (unsigned)s->sectnum >= (unsigned)numsectors)
        return 0;
    int32_t const inWater = sector[s->sectnum].lotag == ST_1_ABOVE_WATER;
    if (Sv_PlayerInWater(e.target) && (!inWater || e.cls == SV_CLASS_FLY))
    {
        int32_t const nx = s_flowNext[e.target][e.cls][s->sectnum];
        return e.pathCost < 6 * SV_METER || inWater
               || (nx >= 0 && (unsigned)wall[nx].nextsector < (unsigned)numsectors && sector[wall[nx].nextsector].lotag == ST_1_ABOVE_WATER);
    }
    if (s_flowLowRoot[e.target][e.cls] && s_flowValid[e.target][e.cls])
    {
        int32_t const nx = s_flowNext[e.target][e.cls][s->sectnum];
        int32_t const root = s_flowRoot[e.target][e.cls];
        return s->sectnum == root || (nx >= 0 && wall[nx].nextsector == root);
    }
    return 0;
}

static char const *Sv_TrappedName(int32_t const trapped)
{
    return trapped == 'D' ? "cut off" : trapped == 'B' ? "too big to get through" : trapped == 'E' ? "can't move" : trapped == 'F' ? "going round in circles" : "not trapped";
}

// Once a second, after the counters: is it hidden well, is it trapped (e.hiddenRun, e.trapped)?
static void Sv_UpdateTrapped(SvEnemy_t &e, spritetype const *const s, int32_t const seen, int32_t const fightDist)
{
    e.hiddenRun = !seen && Sv_PointHiddenWell(s->x, s->y, s->z, s->sectnum, e.cls, 0) ? e.hiddenRun + 1 : 0;
    if (e.stuck == 0)
        e.unstickTries = 0;  // (it got going again: only then does stuck go back to 0)
    Sv_UpdateStillPlayers();
    int32_t nearCount = 0;
    e.queued = Sv_Queued(e, s, &nearCount);

    // Going round in circles: its last 30 s.
    vec2_t const here = { s->x, s->y };
    if (e.loopTic != 0)
    {
        e.loopFar = max(e.loopFar, FindDistance2D(here.x - e.loopAnchor.x, here.y - e.loopAnchor.y));
        if (s->sectnum != e.loopSect)
        {
            ++e.loopSects;
            e.loopSect = s->sectnum;
        }
    }
    if (e.target < 0 || e.direct)
        e.loopVoid = 1;
    if (e.loopTic == 0 || s_tic - e.loopTic >= 30 * SV_TICS)
    {
        e.looping = e.loopTic != 0 && !e.loopVoid && e.loopFar < 4 * SV_METER && e.loopSects <= 2;
        e.loopAnchor = here;
        e.loopTic = max(1, s_tic);
        e.loopFar = 0;
        e.loopSects = 0;
        e.loopSect = s->sectnum;
        e.loopVoid = e.target < 0 || e.direct;
    }
    else if (e.looping && e.loopFar >= 4 * SV_METER)
        e.looping = 0;  // it got out of there

    int32_t trapped = 0;
    if (e.unreachable >= 10 && Sv_ClassReachable(e.cls))
        trapped = 'D';
    else if (e.unreachable >= 10 && e.cls == SV_CLASS_BIG && Sv_NearestPathCost(SV_CLASS_WALK, s->sectnum, here, nullptr) < SV_UNREACHABLE)
        trapped = 'B';
    else if (e.target >= 0 && !(e.direct && fightDist < 8 * SV_METER) && !Sv_WaitingAtEdge(e, s))
    {
        int32_t const targetStill = Sv_PlayerAlive(e.target) && s_tic - s_stillTic[e.target] >= 15 * SV_TICS;
        if (e.stuck >= 10 && e.unstickTries >= 3)
            trapped = 'E';
        else if (!e.direct && (e.looping || (e.noProgress >= 30 && targetStill)))
            trapped = 'F';
        if (trapped && e.queued && e.noProgress < 60)
            trapped = 0;  // (a queue that hasn't moved on for a minute is a jam)
    }
    if ((trapped == 'E' || trapped == 'F') && trapped != e.trapped)
        Sv_BlameSpot(e, trapped == 'E' ? "stuck" : "going round in circles");
    if (trapped && trapped != e.trapped)
        SVLOG(1, "%s (sprite %d) is trapped (%s) in sect %d at %d,%d: stuck %d, no progress %d, no way %d, %d steps aside, %d others within a metre, "
                 "%s\n",
              s_kinds[e.kind].name, e.sprite, Sv_TrappedName(trapped), (int32_t)s->sectnum, s->x, s->y, e.stuck, e.noProgress, e.unreachable,
              e.unstickTries, nearCount, e.hiddenRun > 0 ? "out of sight" : "in sight");
    e.trapped = trapped;
}

// An enemy held up at the opening it goes for: that opening costs its kind more (halved every
// 10 s). Only an opening of the sector it is in: being held up on the way to it, by posts or
// crates in front of it, counts too. Held up elsewhere says nothing.
static void Sv_HeldAtOpening(SvEnemy_t const &e, spritetype const *const s)
{
    if (e.lastWall < sector[s->sectnum].wallptr || e.lastWall >= sector[s->sectnum].wallptr + sector[s->sectnum].wallnum)
        return;
    int16_t &pen = s_wallPenalty[e.cls][e.lastWall];
    pen = (int16_t)min<int32_t>(pen + 6000, 30000);
    ++s_penaltyEpoch;
    s_sectPenaltyTic[s->sectnum] = s_tic;
}

// Fighting the player it chases in the open: it sees them within 25 m and its way is no detour
// (Sv_UpdateEnemies doesn't count that as making no progress either). The log only.
static int32_t Sv_FightsInOpen(SvEnemy_t const &e, spritetype const *const s)
{
    if (!e.direct || e.detour || !Sv_PlayerAlive(e.target))
        return 0;
    DukePlayer_t const *const ps = g_player[e.target].ps;
    return FindDistance2D(ps->pos.x - s->x, ps->pos.y - s->y) <= 25 * SV_METER;
}

// Held up, for the log and the stall report only (nothing in the game acts on it). It may be when it
// has a way to the living player it chases, doesn't wait where that player can't be followed (the
// water's edge, a crawlspace: Sv_WaitingAtEdge) and isn't fighting them in the open.
static int32_t Sv_MayBeHeldUp(SvEnemy_t const &e, spritetype const *const s)
{
    return Sv_PlayerAlive(e.target) && e.pathCost < SV_UNREACHABLE && !Sv_WaitingAtEdge(e, s) && !Sv_FightsInOpen(e, s);
}

// ... and it is when, for 60 checks while it may be, it kept within 4 m of one spot (e.heldSince;
// its steps aside, the players moving about and the targets it switches between start the game's
// own counts again, not this), got no closer by the way (e.noProgress) or didn't move while it
// wanted to walk on (e.stuck). With no way to any player it is not held up: it waits for players
// out of its reach.
static int32_t Sv_HeldUp(SvEnemy_t const &e, spritetype const *const s)
{
    return Sv_MayBeHeldUp(e, s) && ((e.heldSince != 0 && s_tic - e.heldSince >= 60 * SV_TICS) || e.noProgress >= 60 || e.stuck >= 60);
}

// Once a second (svlog 2, the log only): "held up" at most once a minute while it is, and a line
// when its position has not been inside its own sector for 30 s (something went badly wrong).
static void Sv_LogHeldUp(SvEnemy_t &e, spritetype const *const s)
{
    if (g_survivalLog < 2)
        return;
    vec2_t const here = { s->x, s->y };
    if (e.heldSince == 0 || !Sv_MayBeHeldUp(e, s) || FindDistance2D(here.x - e.heldPos.x, here.y - e.heldPos.y) > 4 * SV_METER)
    {
        e.heldPos = here;
        e.heldSince = s_tic;
    }
    e.outsideRun = inside(s->x, s->y, s->sectnum) == 1 ? 0 : e.outsideRun + 1;
    if (e.outsideRun == 30)
        SVLOG(2, "%s (sprite %d) has not been inside its sector %d for 30 s (at %d,%d,%d)\n", s_kinds[e.kind].name, e.sprite,
              (int32_t)s->sectnum, s->x, s->y, s->z);
    if (!Sv_HeldUp(e, s) || (e.heldLogTic != 0 && s_tic - e.heldLogTic < 60 * SV_TICS))
        return;
    e.heldLogTic = s_tic;
    vec3_t const spot = Sv_PlayerSpot(e.target);
    int32_t const way = Sv_PlayerPathCost(e.target, e.cls, s->sectnum, here, s->z);
    int32_t const straight = FindDistance3D(spot.x - s->x, spot.y - s->y, spot.z - s->z);  // (it scales the height itself)
    char what[64];
    Bsnprintf(what, sizeof(what), "player %d, %s, %s%s", e.target + 1, s_tic - e.heldSince >= 60 * SV_TICS ? "keeps within 4 m" : "no closer",
              e.direct ? "sees them" : "doesn't see them", e.queued ? ", in a queue" : "");
    SVLOG(2, "%s (sprite %d) held up 60 s in sect %d (way %d m, %d m straight, %s)\n", s_kinds[e.kind].name, e.sprite, (int32_t)s->sectnum,
          way < SV_UNREACHABLE ? way / SV_METER : -1, straight / SV_METER, what);
}

// Once per tic for every tracked enemy: stay awake, scale health, sight checks, progress checks.
static void Sv_UpdateEnemies(void)
{
    Sv_RefreshBlockers(0);
    for (int32_t c = 0; c < SV_CLASSES; ++c)
        s_classUsed[c] = s_waitUsed[c] = 0;
    for (int32_t b = 0; b < s_battalionCount; ++b)
        for (int32_t i = 0; i < s_battalion[b].count; ++i)
            s_classUsed[Sv_KindClass(s_battalion[b].kinds[i])] = 1;
    for (int32_t r = 0; r < s_reserveCount; ++r)
        s_classUsed[Sv_KindClass(s_reserve[r])] = 1;
    // The walkers' ways stay up to date while there are any enemies, whatever their kinds: the
    // markers measure how far enemies are as a player walks (Sv_MarkDist), bots go that way to the
    // nearest enemy (Survival_BotTarget), the crawlspace hint and the minute's wait for a player in
    // one read it, and a full size boss's trap test (B) reads it. Also the way to the extra
    // life. (Left alone, a wave of Enforcers and flyers kept the field of the sector a player took
    // the last life in.)
    if (s_enemyCount > 0 || s_battalionCount > 0 || s_reserveCount > 0 || Sv_ExtraLifePresent())
        s_classUsed[SV_CLASS_WALK] = 1;

    for (int32_t i = 0; i < s_enemyCount; ++i)
    {
        SvEnemy_t &e = s_enemy[i];

        if (!Sv_EnemyAlive(e))
        {
            spritetype const *const ds = &sprite[e.sprite];
            if (e.noKill)
                SVLOG(1, "%s (sprite %d) died again: counted once\n", s_kinds[e.kind].name, e.sprite);
            else
            {
                ++s_kills;
                s_lastKillTic = s_tic;
                s_countedPic[e.sprite] = e.picnum;
                // The player whose hit took its last health gets the kill; else the last player who
                // hurt it, if that was in the last 5 seconds (another enemy's blast finished it).
                // (Its hit's owner only while the sprite is still the enemy: once it is gone, a new
                // sprite, a player's shot, may have its place and its own owner.)
                int32_t const owner = actor[e.sprite].htowner;
                int32_t killer = -1;
                if (ds->statnum != MAXSTATUS && ds->picnum == e.picnum && (unsigned)owner < MAXSPRITES && sprite[owner].picnum == APLAYER
                    && (unsigned)P_Get(owner) < MAXPLAYERS)
                    killer = P_Get(owner);
                else if (s_hitBy[e.sprite] >= 0 && s_tic - s_hitTic[e.sprite] <= 5 * SV_TICS)
                    killer = s_hitBy[e.sprite];
                if (s_killAllUntil)
                    killer = -1;  // sv_killall (tests): nobody's kill
                if ((unsigned)killer < MAXPLAYERS)
                {
                    ++s_playerKills[killer];
                    if (s_tic - s_streakTic[killer] > SV_STREAK_SECONDS * SV_TICS)
                    {
                        // The last streak is over: a new one.
                        s_streakKills[killer] = s_streakShown[killer] = 0;
                    }
                    ++s_streakKills[killer];
                    s_streakTic[killer] = s_tic;
                    s_playerBestStreak[killer] = max(s_playerBestStreak[killer], s_streakKills[killer]);
                }
                else if (!s_killAllUntil)
                    Sv_ReportOtherDeath(e, owner);
            }
            SVLOG(2, "%s (sprite %d) died after %.1f s (tile %d, stat %d, health %d, pal %d)\n", s_kinds[e.kind].name, e.sprite,
                  (s_tic - e.spawnTic) / (double)SV_TICS, (int32_t)ds->picnum, (int32_t)ds->statnum, (int32_t)ds->extra, (int32_t)ds->pal);
            Sv_RemoveEnemy(i--);
            continue;
        }

        spritetype *const s = &sprite[e.sprite];
        actor_t *const a = &actor[e.sprite];
        s_classUsed[e.cls] = 1;
        if (e.target < 0 && s->extra > 0)
            s_waitUsed[e.cls] = 1;
        e.lastPos = s->xyz;
        e.lastSect = s->sectnum;
        if (e.direct && s->extra > 0)
            ++s_sightTics[e.kind];

        Sv_HelpFire(e, s, a);  // the enemy fire rate block

        // Never asleep.
        a->timetosleep = 0;
        if (s->statnum == STAT_ZOMBIEACTOR)
            changespritestat(e.sprite, STAT_ACTOR);

        // Health: once the script has set its own starting health (first tic).
        if (!e.healthScaled && (AC_AI_ID(a->t_data) != 0 || s_tic - e.spawnTic >= 3) && s->extra > 0)
        {
            int32_t const base = e.healthBase > 0 ? e.healthBase : s->extra;
            s->extra = (int16_t)clamp<int32_t>(base * Sv_HealthPercent(s_kinds[e.kind].boss) / 100, 1, 32000);
            e.healthScaled = 1;
            if (!e.fullHealth)
                e.fullHealth = s->extra;
        }

        if (s->extra <= 0)
            continue;

        if (e.kind == SVK_RECON)
            Sv_SteerRecon(e);  // (it flies by its own code, to the locator moved here)

        Sv_ReopenDoorOnEnemy(e);

        int32_t const phase = (s_tic + i) % SV_TICS;
        int32_t const halfH = s_classInfo[e.cls].halfH;

        // Does it see the player it chases (anybody, when it chases nobody)?
        if ((phase % 6) == 0)
        {
            auto seesPlayer = [&](int32_t const p) {
                DukePlayer_t const *const ps = g_player[p].ps;
                return cansee(s->x, s->y, s->z - halfH, s->sectnum, ps->pos.x, ps->pos.y, ps->pos.z + (8 << 8), ps->cursectnum);
            };
            int32_t sees = e.target >= 0 && Sv_PlayerAlive(e.target) && seesPlayer(e.target);
            if (sees)
                e.targetSeenTic = s_tic;
            // Another player in sight: it goes for that one (the script and the way agree on who
            // it chases), even up where walkers can't get, the nearest one by the way when it sees
            // several. Not while it lost sight of the one it chases only a moment ago (two players
            // moving about would make it flip back and forth).
            int32_t const keep = e.target >= 0 && Sv_PlayerAlive(e.target) && s_tic - e.targetSeenTic < SV_TICS * 3 / 2;
            int32_t seen = -1, seenCost = INT32_MAX;
            vec2_t const here = { s->x, s->y };
            for (int32_t p = 0; p < SV_MAX_HUMANS && !sees && !keep; ++p)
            {
                if (!Sv_PlayerAlive(p) || p == e.target)
                    continue;
                int32_t const cost = Sv_PlayerPathCost(p, e.cls, s->sectnum, here, s->z);
                if (cost >= seenCost || !seesPlayer(p))
                    continue;
                seen = p;
                seenCost = cost;
            }
            if (seen >= 0)
            {
                sees = 1;
                if (e.target >= 0)
                    SVLOG(2, "%s (sprite %d) sees player %d: chases them instead of player %d\n", s_kinds[e.kind].name, e.sprite, seen + 1,
                          e.target + 1);
                // (One that waits, with no way to any player, fights the one it sees as well.)
                e.target = seen;
                e.targetTic = s_tic;
                e.targetSeenTic = s_tic;
                e.pathCost = Sv_FlowCost(seen, e.cls, s->sectnum);
                e.wpWall = -1;
            }
            e.direct = sees;
        }

        if (phase != 0)
            continue;

        // Once a second: the target, progress, reachability, visibility.
        Sv_RefreshTarget(e, 0);
        int32_t const moved = FindDistance2D(s->x - e.checkPos.x, s->y - e.checkPos.y);
        int32_t const moveId = AC_MOVE_ID(a->t_data);
        int32_t const wantsToMove = e.kind == SVK_RECON ? a->t_data[0] != 2 && a->t_data[0] != 3  // (not stopped to fire)
                                                        : moveId > 0 && moveId < g_scriptSize - 1 && apScript[moveId] > 0;
        e.checkPos.x = s->x;
        e.checkPos.y = s->y;
        // How far it is from the player it chases, for the close fight rules: the way's cost is
        // that of its sector, 0 anywhere in the player's own sector however far (a column jammed
        // 60 m away across Noctis' canyon floor): there, how far it really is. Seeing them, the
        // way's length when that is less (its cost counts hops, jumps and doors as farther).
        int32_t fightDist = e.pathCost;
        if (e.target >= 0 && Sv_PlayerAlive(e.target))
        {
            if (s->sectnum == s_flowRoot[e.target][e.cls])
                fightDist = FindDistance3D(g_player[e.target].ps->pos.x - s->x, g_player[e.target].ps->pos.y - s->y,
                                           g_player[e.target].ps->pos.z - (s->z - halfH));  // (it scales the height itself)
            else if (e.direct)
                fightDist = min(fightDist, Sv_WalkLength(e.target, e.cls, s->sectnum, { s->x, s->y }));
        }

        SVLOG(3, "trace %d: sect %d pos %d,%d ang %d lastv %d,%d wp %d,%d wall %d target %d direct %d stuck %d noprog %d unstick %d moved %d flags %d move %d xvel %d z %d zvel %d\n",
              e.sprite, (int32_t)s->sectnum, (int32_t)s->x, (int32_t)s->y, (int32_t)s->ang, a->lastv.x, a->lastv.y, e.wp.x, e.wp.y, e.lastWall,
              e.target, e.direct, e.stuck, e.noProgress, max<int32_t>(0, e.unstickUntil - s_tic), moved, (int32_t)s->hitag, moveId, (int32_t)s->xvel,
              (int32_t)s->z, (int32_t)s->zvel);

        // (Fighting right next to the player it sees is not being stuck, nor fighting one it has
        // no way to.)
        int32_t const closeFight = e.direct && fightDist < 5 * SV_METER;
        if (wantsToMove && moved < 192 && e.target >= 0 && !closeFight && e.pathCost < SV_UNREACHABLE)
        {
            ++e.stuck;
            if ((e.stuck % 2) == 0)
            {
                // Every 2 seconds stuck: a step aside, the door ahead, and (every 4) the opening
                // it can't get through costs more for its kind.
                ++s_stuckEvents;
                if (e.direct && e.pathCost >= 6 * SV_METER)
                    e.pathUntil = s_tic + 4 * SV_TICS;  // sees the player but can't walk there
                if ((e.stuck % 4) == 0)
                    Sv_HeldAtOpening(e, s);
                if (e.wpCorner)
                {
                    e.badCorner = e.wp;
                    e.badCornerUntil = s_tic + 10 * SV_TICS;
                    e.wpTic = s_tic - 8;
                }
                Sv_MaybeOpenDoor(e, e.lastWall >= 0 ? getangle(e.wp.x - s->x, e.wp.y - s->y) : s->ang);
                // (One that sees its target is left to fight it, unless it still can't move after
                // two more seconds: a pig cop pressed at a corner of the cinema's seats for good.)
                if ((!e.direct || e.stuck >= 4) && !Sv_BackOff(e, s))
                    Sv_StartUnstick(e);
            }
        }
        else if (moved > 512)
            e.stuck = 0;

        if (e.target < 0 && Sv_AlivePlayers() > 0)
            ++e.unreachable;
        else
            e.unreachable = 0;
        if (e.unreachable == 10 && !Sv_ClassReachable(e.cls))
        {
            int32_t const d = Sv_NearestPlayerDist(s->x, s->y, s->z);
            SVLOG(1, "%s (sprite %d) has no way to any player (all out of its kind's reach) in sect %d, %d m from the nearest one: it waits as near as it gets\n",
                  s_kinds[e.kind].name, e.sprite, (int32_t)s->sectnum, d < INT32_MAX ? d / SV_METER : -1);
        }
        if (e.spawnCost == 0 && e.pathCost < SV_UNREACHABLE)
            e.spawnCost = max<int32_t>(1, e.pathCost);

        // Getting closer along its way? (Walking back and forth doesn't count as moving.) Measured
        // on the same paths only: when they change (the player went to another sector) the measure
        // starts again from here. (Not when an opening somewhere got a penalty or one wore off:
        // with many enemies held up that happens every second, and the last ones never counted
        // as making no progress.)
        int32_t const stamp = e.target >= 0 ? (s_flowRoot[e.target][e.cls] | (e.target << 13)) : -1;
        int32_t const targetDist = e.target >= 0 ? FindDistance2D(g_player[e.target].ps->pos.x - s->x, g_player[e.target].ps->pos.y - s->y)
                                                 : 0;

        // Its way to its target much longer than the straight line (up the stands, round to the
        // stairs of a balcony), or a wall it can't get through between them (glass, the edge of a
        // floor too high): it follows the way even while it sees them, instead of walking
        // straight to the foot of the wall below them. It stops only after two checks in a row
        // without the detour (under a ledge's lip it loses and finds sight of them every few tics).
        if (e.target >= 0 && Sv_PlayerAlive(e.target))
        {
            vec2_t const pos = { s->x, s->y };
            int32_t const sameFloor = s->sectnum == s_flowRoot[e.target][e.cls]
                                      && (!s_classInfo[e.cls].fly && Sv_OnDeck(s->sectnum, s->z)) == (!s_classInfo[e.cls].fly && Sv_PlayerOnDeck(e.target));
            int32_t const way = sameFloor ? 0 : Sv_PlayerPathCost(e.target, e.cls, s->sectnum, pos, s->z);
            int32_t const walled = way < SV_UNREACHABLE && e.direct
                                   && Sv_StraightBlocked(e.cls, s->sectnum, pos, { g_player[e.target].ps->pos.x, g_player[e.target].ps->pos.y });
            if (way < SV_UNREACHABLE && (way > targetDist * 4 / 3 + 3 * SV_METER || walled))
            {
                if (!e.detour)
                    SVLOG(2, "%s (sprite %d): way to player %d %.1f m, straight %.1f m%s: follows the way\n", s_kinds[e.kind].name, e.sprite,
                          e.target + 1, way / (double)SV_METER, targetDist / (double)SV_METER, walled ? " (a wall in between)" : "");
                e.detour = 1;
                e.detourOff = 0;
            }
            else if (e.detour && ++e.detourOff >= 2)
                e.detour = 0;
            // (Seeing its target, its way was measured from its sector only: from where it is, so
            // walking across a big sector toward the stairs counts as progress.)
            if (e.detour && way < SV_UNREACHABLE)
                e.pathCost = way;
        }
        else
            e.detour = 0;
        if (e.detour)
            e.pathUntil = max<int32_t>(e.pathUntil, s_tic + 2 * SV_TICS);

        // A walker or a jumper close below a target on a ledge it can't walk up (a stage, a car roof,
        // a stand): Survival leads it to the foot of the ledge and its hop or jump (Sv_Hop,
        // Sv_JumpUpLedge). Seeing them, the game's AI would walk it into the wall below them.
        if ((s_classInfo[e.cls].hopH > 0 || s_classInfo[e.cls].jumpH > 0) && e.target >= 0 && Sv_PlayerAlive(e.target)
            && e.pathCost < SV_UNREACHABLE && s->sectnum != s_flowRoot[e.target][e.cls] && targetDist < 12 * SV_METER)
        {
            DukePlayer_t const *const ps = g_player[e.target].ps;
            if ((unsigned)ps->cursectnum < (unsigned)numsectors && (unsigned)s->sectnum < (unsigned)numsectors
                && getflorzofslope(ps->cursectnum, ps->pos.x, ps->pos.y)
                   < getflorzofslope(s->sectnum, s->x, s->y) - (s_classInfo[e.cls].stepH - 1024))
                e.pathUntil = max<int32_t>(e.pathUntil, s_tic + 2 * SV_TICS);
        }

        if (e.direct && !e.detour && e.pathCost < SV_UNREACHABLE && targetDist > 25 * SV_METER)
        {
            // Seeing its target far away (across a fence, from the other side of a pit) but
            // not getting any closer: it follows the way for a while, and counts as making no
            // progress.
            e.bestCost = e.pathCost;
            e.flowStamp = stamp;
            if (targetDist < e.directBest - SV_METER)
            {
                e.directBest = targetDist;
                e.noProgress = 0;
            }
            else if ((++e.noProgress % 5) == 0)
                e.pathUntil = s_tic + 5 * SV_TICS;
        }
        else if ((e.direct && !e.detour) || e.pathCost >= SV_UNREACHABLE)
        {
            // (On a detour it counts progress along its way, as when it doesn't see them.)
            e.bestCost = e.pathCost;
            e.flowStamp = stamp;
            e.noProgress = 0;
            e.directBest = INT32_MAX;
        }
        else if (stamp != e.flowStamp)
        {
            e.bestCost = e.pathCost;
            e.flowStamp = stamp;
        }
        else if (e.pathCost < e.bestCost - 1024)
        {
            e.bestCost = e.pathCost;
            e.noProgress = 0;
        }
        else
        {
            ++e.noProgress;
            // Held up where an opening just got a penalty (a doorway jam): its way may be longer
            // now. Measured from here.
            if (e.pathCost > e.bestCost && (uint32_t)(s_tic - s_sectPenaltyTic[s->sectnum]) <= 2 * SV_TICS)
                e.bestCost = e.pathCost;
        }

        // At the edge of the water its target is in, it waits there (the trapped rules leave it
        // alone: Sv_WaitingAtEdge). Its stuck and no-progress counts stay at 0, so it doesn't step
        // aside, for half a minute while it sees a swimmer, a minute for a diver (nobody sees them;
        // scuba gear lasts long).
        int32_t const inWater = sector[s->sectnum].lotag == ST_1_ABOVE_WATER;
        if (e.target >= 0 && Sv_PlayerInWater(e.target) && (!inWater || e.cls == SV_CLASS_FLY))
        {
            int32_t const nx = s_flowNext[e.target][e.cls][s->sectnum];
            int32_t const atEdge = e.pathCost < 6 * SV_METER || inWater
                                   || (nx >= 0 && (unsigned)wall[nx].nextsector < (unsigned)numsectors
                                       && sector[wall[nx].nextsector].lotag == ST_1_ABOVE_WATER);
            int32_t const diving = sector[sprite[g_player[e.target].ps->i].sectnum].lotag == ST_2_UNDERWATER;
            if (atEdge && ((diving && e.waterWait < 60) || (e.direct && e.waterWait < 30)))
            {
                e.stuck = e.noProgress = 0;
                ++e.waterWait;
            }
        }
        else if (e.target >= 0 && s_flowLowRoot[e.target][e.cls] && s_flowValid[e.target][e.cls])
        {
            // The player crawls where it can't follow: it waits at the way in (its counts stay at
            // 0 for a minute).
            int32_t const nx = s_flowNext[e.target][e.cls][s->sectnum];
            int32_t const root = s_flowRoot[e.target][e.cls];
            int32_t const atEdge = s->sectnum == root || (nx >= 0 && wall[nx].nextsector == root);
            if (atEdge && e.waterWait < 60)
            {
                e.stuck = e.noProgress = 0;
                ++e.waterWait;
            }
        }
        else if (e.target >= 0 && !Sv_PlayerInWater(e.target))
            e.waterWait = 0;

        int32_t const seen = Sv_EnemyVisibleToPlayers(s, halfH);
        e.unseen = seen ? 0 : e.unseen + 1;
        Sv_UpdateTrapped(e, s, seen, fightDist);
        Sv_LogHeldUp(e, s);

        if (e.kind == SVK_EMPEROR)
            continue;

        // Seen at its very first look after coming in, still within a metre of where it came in:
        // that spot shows (over a low wall, through a gap), so it is no second-rate choice any
        // more on this map. (Seen after walking out of a doorway says nothing about the spot.)
        if (seen && s_tic - e.spawnTic <= SV_TICS && moved < SV_METER && e.placeTic == e.spawnTic && (unsigned)e.lastCand < (unsigned)s_candCount
            && !s_cand[e.lastCand].leaky)
        {
            s_cand[e.lastCand].leaky = 1;
            s_spotMemory[e.lastCand] |= SV_SPOT_LEAKY;
            SVLOG(1, "spawn point at sect %d shows: %s (sprite %d) was seen as it came in\n", (int32_t)s_cand[e.lastCand].sect,
                  s_kinds[e.kind].name, e.sprite);
        }

        // A full size boss stuck right after coming in, or before getting much closer than where
        // it came in: that spot is no good for its size, nor is any spot whose way leads through
        // where it got stuck.
        if (e.cls == SV_CLASS_BIG && e.stuck >= 6
            && (s_tic - e.placeTic < 12 * SV_TICS || (e.spawnCost > 0 && e.pathCost > e.spawnCost * 4 / 5)))
        {
            if ((unsigned)e.lastCand < (unsigned)s_candCount && !s_cand[e.lastCand].bigBarred)
            {
                s_cand[e.lastCand].bigBarred = 1;
                s_spotMemory[e.lastCand] |= SV_SPOT_BIGBARRED;
                SVLOG(1, "spawn point at sect %d is no good for a full size boss\n", (int32_t)s_cand[e.lastCand].sect);
            }
            Sv_AddBigStuckSect(s->sectnum);
        }

        // For the log: 30 checks in a row no way to any living player from where it can't get out of
        // (s_canLeave). It stays: Survival never moves nor removes an enemy. A walker in there with a
        // way to a player where players can get has it only up a ledge on an ally's back (s_canLeave
        // counts none): one alone can't take it, so it counts as none.
        int32_t const sealedIn = (unsigned)s->sectnum < (unsigned)numsectors && !s_canLeave[e.cls][s->sectnum];
        int32_t const root = e.target >= 0 ? s_flowRoot[e.target][e.cls] : -1;
        int32_t const legUpOnly = e.cls == SV_CLASS_WALK && (unsigned)root < (unsigned)numsectors && s_playable[root];
        e.lostRun = (e.target < 0 || legUpOnly) && Sv_AlivePlayers() > 0 && sealedIn ? e.lostRun + 1 : 0;
        if (e.lostRun == 30 && Sv_CantLeave(e, s))
        {
            SVLOG(1, "%s (sprite %d) is sealed in sect %d at %d,%d: players can't get there and it can't get out\n", s_kinds[e.kind].name,
                  e.sprite, (int32_t)s->sectnum, s->x, s->y);
            ++s_svLost;
        }
    }

    // Openings that blocked enemies a while ago may be fine now.
    if ((s_tic % (10 * SV_TICS)) == 0)
    {
        for (int32_t c = 0; c < SV_CLASSES; ++c)
            for (int32_t w = 0; w < numwalls; ++w)
                s_wallPenalty[c][w] >>= 1;
        ++s_penaltyEpoch;
    }
}

//////////////////////////////////////////////////////////////////////////////
// Waves
//////////////////////////////////////////////////////////////////////////////

static void Sv_FreezeItemRespawns(int32_t const release)
{
    // Picked up items wait (hidden, move RESPAWN_ACTOR_FLAG) until their count reaches
    // RESPAWNITEMTIME (768: 29.5 s); during a wave the count is held back, and when the wave ends all
    // of them come back at once.
    if (!s_moveItemTaken)
        return;
    int32_t const label = hash_find(&h_labels, "RESPAWNITEMTIME");
    int32_t const respawnTime = label >= 0 ? labelcode[label] : 768;
    for (int32_t i = headspritestat[STAT_ACTOR]; i >= 0; i = nextspritestat[i])
    {
        actor_t *const a = &actor[i];
        if ((sprite[i].cstat & 32768) == 0 || AC_MOVE_ID(a->t_data) != s_moveItemTaken || A_CheckEnemySprite(&sprite[i]))
            continue;
        if (release)
            AC_COUNT(a->t_data) = max<int32_t>(AC_COUNT(a->t_data), respawnTime);
        else
            AC_COUNT(a->t_data) = min<int32_t>(AC_COUNT(a->t_data), respawnTime / 2);
    }
}

// The extra life's symbol (not an Atomic Health: that looked like an ordinary pickup). Its whole
// look is in these defines and the Sv_*LifeSymbol helpers below, so it can be swapped for another
// tile (one made from a real Duke sprite, say): change SV_LIFE_TILE and its size and lift, and set
// SV_LIFE_LABEL to 0 to drop the "+1".
// Now: the lifebuoy (1073, a wall decoration in the campaign maps, never an item) with a "+1" over
// it, both floating and bobbing over the floor, the lifebuoy pulsing (the user's choice, "L2").
// It is no item: Sv_UpdateExtraLife gives it to the first player who walks over it.
#define SV_LIFE_TILE     1073  // lifebuoy (48 x 56, its own transparent colour)
#define SV_LIFE_REPEAT   18    // about 216 units wide (no smaller than 16: too small from afar)
#define SV_LIFE_LIFT     42    // floats this far up (yoffset: x SV_LIFE_REPEAT x 4 z units: bottom 3024 z, top 7056 z;
                               // halfway down from 85, which looked too high)
#define SV_LIFE_LABEL    1     // a "+1" over it
#define SV_LABEL_PLUS    2832  // "+" of the small font (STARTALPHANUM + '+' - '!', 7 x 7)
#define SV_LABEL_ONE     2838  // "1" (6 x 7)
#define SV_LABEL_REPEAT  64
#define SV_LABEL_LIFT    30    // over the lifebuoy (x SV_LABEL_REPEAT x 4 z units: from 8192 z)
#define SV_LABEL_SPREAD  60    // world units from the middle to each character, across the view

// Half the height an enemy is drawn (tile, repeat and offset): where
// the marks go over it. The tallest frame of the action it is in (seen from the front, as
// G_DoSpriteAnimations picks them): an Enforcer spitting stands lower than one walking, a trooper
// ducking lower than one standing. Its own tile without an action. (A class's half height is its
// tallest member's.)
static int32_t Sv_DrawnHalfHeight(int32_t const spriteNum)
{
    spritetype const *const s = &sprite[spriteNum];
    int32_t tallest = tilesiz[s->picnum].y + picanm[s->picnum].yofs;
    int32_t const action = AC_ACTION_ID(actor[spriteNum].t_data);
    if (G_TileHasActor(s->picnum) && action > 0 && action + ACTION_PARAM_COUNT <= g_scriptSize)
    {
        int32_t const views = klabs(apScript[action + ACTION_VIEWTYPE]);
        int32_t const frames = clamp<int32_t>(apScript[action + ACTION_NUMFRAMES], 1, 16);
        int32_t const first = s->picnum + apScript[action + ACTION_STARTFRAME];
        int32_t found = 0;
        for (int32_t k = 0; k < frames; ++k)
        {
            int32_t const tile = first + views * k;
            if ((unsigned)tile < MAXTILES && tilesiz[tile].x > 0 && tilesiz[tile].y > 0)
                found = max<int32_t>(found, tilesiz[tile].y + picanm[tile].yofs);
        }
        if (found > 0)
            tallest = found;
    }
    int32_t const height = (tallest + s->yoffset) * s->yrepeat * 4;
    return max<int32_t>(height, 8 << 8) / 2;
}

static int32_t Sv_ExtraLifePresent(void)
{
    int32_t const i = s_extraLifeSprite;
    return (unsigned)i < MAXSPRITES && sprite[i].statnum != MAXSTATUS && sprite[i].picnum == SV_LIFE_TILE;
}

static int32_t Sv_LifeLabelPresent(int32_t const k)
{
    int32_t const i = s_lifeLabel[k];
    return (unsigned)i < MAXSPRITES && sprite[i].statnum != MAXSTATUS && sprite[i].picnum == (k ? SV_LABEL_ONE : SV_LABEL_PLUS);
}

static int32_t Sv_LifeSymbolPiece(int32_t const sect, vec3_t const pos, int32_t const tile, int32_t const repeat)
{
    int32_t const spriteNum = A_InsertSprite(sect, pos.x, pos.y, pos.z, tile, -4, repeat, repeat, 0, 0, 0, -1, STAT_DEFAULT);
    if ((unsigned)spriteNum >= MAXSPRITES)
        return -1;
    sprite[spriteNum].cstat = CSTAT_SPRITE_NOSHADE;  // its own brightness, not the sector's
    actor[spriteNum].htpicnum = APLAYER;  // "not spawned by the map": never comes back on its own
    actor[spriteNum].bpos = pos;
    return spriteNum;
}

// Puts the symbol on the floor at pos; returns the sprite that counts (the main tile), or -1.
static int32_t Sv_SpawnLifeSymbol(int32_t const sect, vec3_t const pos)
{
    int32_t const spriteNum = Sv_LifeSymbolPiece(sect, pos, SV_LIFE_TILE, SV_LIFE_REPEAT);
    s_lifeLabel[0] = s_lifeLabel[1] = -1;
    if (spriteNum >= 0 && SV_LIFE_LABEL)
    {
        s_lifeLabel[0] = Sv_LifeSymbolPiece(sect, pos, SV_LABEL_PLUS, SV_LABEL_REPEAT);
        s_lifeLabel[1] = Sv_LifeSymbolPiece(sect, pos, SV_LABEL_ONE, SV_LABEL_REPEAT);
    }
    return spriteNum;
}

static void Sv_RemoveLifeLabels(void)
{
    for (int32_t k = 0; k < 2; ++k)
    {
        if (Sv_LifeLabelPresent(k))
            A_DeleteSprite(s_lifeLabel[k]);
        s_lifeLabel[k] = -1;
    }
}

// Every tic: it floats over the floor, bobbing, and the symbol's brightness pulses (z stays on the
// floor, for the pickup test and the arrow). Each piece's yoffset counts in its own repeat, so the
// bob is scaled by it: +-1280 z (5 pixels) for every piece, whatever the tile and size.
static void Sv_AnimateLifeSymbol(void)
{
    int32_t const bob = sintable[(s_tic << 5) & 2047];  // one bob every 2 seconds
    spritetype *const life = &sprite[s_extraLifeSprite];
    life->yoffset = (int8_t)(SV_LIFE_LIFT + (bob * 5) / (SV_LIFE_REPEAT << 8));
    life->shade = (int8_t)(4 + (sintable[(s_tic << 6) & 2047] >> 11));  // full to about 60% brightness
    for (int32_t k = 0; k < 2; ++k)
        if (Sv_LifeLabelPresent(k))
            sprite[s_lifeLabel[k]].yoffset = (int8_t)(SV_LABEL_LIFT + (bob * 5) / (SV_LABEL_REPEAT << 8));
}

// sv_extralife here: the whole symbol moves.
static void Sv_MoveLifeSymbol(vec3_t const pos)
{
    int32_t const pieces[3] = { s_extraLifeSprite, Sv_LifeLabelPresent(0) ? s_lifeLabel[0] : -1, Sv_LifeLabelPresent(1) ? s_lifeLabel[1] : -1 };
    for (int32_t i : pieces)
    {
        if (i < 0)
            continue;
        setsprite(i, &pos);
        actor[i].bpos = pos;  // drawn here at once (no sliding over from where it was)
    }
}

// G_DoSpriteAnimations: the symbol always shows (a respawn marker tile would hide with markers off), and each view
// moves the "+" left and the "1" right of the middle, so the label reads "+1" from every side.
int32_t Survival_LifeSymbolTSprite(tspritetype *const t, int32_t const spriteNum, int32_t const viewAng)
{
    if (!g_survivalMode || spriteNum < 0)
        return 0;
    if (spriteNum == s_extraLifeSprite && Sv_ExtraLifePresent())
        return 1;
    int32_t const k = spriteNum == s_lifeLabel[0] ? 0 : spriteNum == s_lifeLabel[1] ? 1 : -1;
    if (k < 0 || !Sv_LifeLabelPresent(k))
        return 0;
    int32_t const side = k ? SV_LABEL_SPREAD : -SV_LABEL_SPREAD;  // the view's right is its angle + 512
    t->x += mulscale14(sintable[(viewAng + 1024) & 2047], side);
    t->y += mulscale14(sintable[(viewAng + 512) & 2047], side);
    return 1;
}

static void Sv_PlaceExtraLife(void)
{
    s_extraLifePending = 0;

    if (Sv_ExtraLifePresent() || s_lives >= SV_MAX_LIVES)
    {
        SVLOG(1, "no extra life placed (%s)\n", s_lives >= SV_MAX_LIVES ? "lives full" : "one is still on the map");
        return;
    }

    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
        if (Sv_PlayerAlive(p))
            Sv_BuildFlowField(p, SV_CLASS_WALK);

    // A spot players can walk to, about 25 m away (15-40 m when the map allows), not much closer
    // in a straight line than by the way (a transporter, a ledge) so its mark's metres tell the truth.
    int32_t best = -1, bestScore = INT32_MAX;
    for (int32_t i = 0; i < s_candCount; ++i)
    {
        SvCandidate_t const &c = s_cand[i];
        if (c.curated || s_hazard[c.sect] || c.clearance < 256 || c.flyOnly || sector[c.sect].lotag == ST_1_ABOVE_WATER
            || sector[c.sect].lotag == ST_2_UNDERWATER)
            continue;
        // Not on a start: a player coming back there would take it at once.
        int32_t onStart = 0;
        for (int32_t k = 0; k < g_playerSpawnCnt && !onStart; ++k)
            onStart = FindDistance2D(g_playerSpawnPoints[k].xyz.x - c.x, g_playerSpawnPoints[k].xyz.y - c.y) < 4 * SV_METER
                      && klabs(g_playerSpawnPoints[k].xyz.z - c.z) < ((4 * SV_METER) << 4);
        if (onStart)
            continue;
        vec2_t const pos = { c.x, c.y };
        int32_t const cost = Sv_NearestPathCost(SV_CLASS_WALK, c.sect, pos, nullptr);
        if (cost >= SV_UNREACHABLE)
            continue;
        int32_t const straight = Sv_NearestPlayerDist(c.x, c.y, c.z - (24 << 8));
        int32_t score = klabs(cost - 25 * SV_METER) + Sv_RandRange(6 * SV_METER);
        if (cost < 15 * SV_METER || cost > 40 * SV_METER)
            score += 100 * SV_METER;
        if (straight < INT32_MAX && (straight * 2 > cost * 3 || cost * 2 > straight * 5))
            score += 50 * SV_METER;
        if (score < bestScore)
        {
            bestScore = score;
            best = i;
        }
    }

    if (best < 0)
    {
        SVLOG(1, "no spot for the extra life\n");
        return;
    }

    SvCandidate_t const &c = s_cand[best];
    vec3_t const pos = { c.x, c.y, getflorzofslope(c.sect, c.x, c.y) };
    int32_t const spriteNum = Sv_SpawnLifeSymbol(c.sect, pos);
    if (spriteNum < 0)
        return;
    s_extraLifeSprite = spriteNum;
    S_PlaySound(s_soundSpawn);  // heard everywhere, no hint where: it is marked only once in sight
    SVLOG(1, "extra life placed in sector %d (%d %d), %d m from the nearest player\n", (int32_t)c.sect, c.x, c.y,
          Sv_NearestPathCost(SV_CLASS_WALK, c.sect, { c.x, c.y }, nullptr) / SV_METER);
}

static void Sv_ExtraLifeTaken(int32_t const playerNum)
{
    s_extraLifeSprite = -1;
    Sv_RemoveLifeLabels();
    s_lives = min<int32_t>(s_lives + 1, SV_MAX_LIVES);
    ++s_extraLivesTaken;
    if ((unsigned)playerNum < MAXPLAYERS)
        ++s_playerLivesFound[playerNum];
    char line1[40], line2[40];
    if (Sv_HumanCount() > 1 && (unsigned)playerNum < SV_MAX_HUMANS)
        Bsnprintf(line1, sizeof(line1), "PLAYER %d FOUND AN EXTRA LIFE", playerNum + 1);
    else
        Bstrncpyz(line1, "EXTRA LIFE", sizeof(line1));
    Bsnprintf(line2, sizeof(line2), "LIVES %d", s_lives);
    // At once, unless the banner up now ("WAVE 3 CLEARED") has only just come: after it.
    Sv_Banner(line1, line2, 3, s_tic >= s_bannerUntil || s_tic - s_bannerStart >= 2 * SV_TICS);
    OSD_Printf("SV: extra life taken by player %d, %d lives\n", playerNum + 1, s_lives);
}

static void Sv_UpdateExtraLife(void)
{
    if (s_extraLifePending && Sv_AlivePlayers() > 0 && s_stateTics >= 2 * SV_TICS)
        Sv_PlaceExtraLife();

    if (s_extraLifeSprite < 0)
        return;

    if (!Sv_ExtraLifePresent())
    {
        // Taken the item's own way: the nearest player had it.
        int32_t taker = -1, bestDist = INT32_MAX;
        spritetype const *const life = &sprite[s_extraLifeSprite];
        for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
        {
            if (!Sv_PlayerAlive(p))
                continue;
            int32_t const d = FindDistance2D(g_player[p].ps->pos.x - life->x, g_player[p].ps->pos.y - life->y);
            if (d < bestDist)
                bestDist = d, taker = p;
        }
        Sv_ExtraLifeTaken(taker);
        return;
    }

    Sv_AnimateLifeSymbol();
    spritetype *const life = &sprite[s_extraLifeSprite];

    // Walking over it is enough.
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
    {
        if (!Sv_PlayerAlive(p))
            continue;
        DukePlayer_t *const ps = g_player[p].ps;
        if (FindDistance2D(ps->pos.x - life->x, ps->pos.y - life->y) >= 844 || klabs(ps->pos.z - life->z) >= (48 << 8))
            continue;

        spritetype *const body = &sprite[ps->i];
        if (body->extra < 200)
            body->extra = min<int32_t>(body->extra + 50, 200);
        ps->last_extra = body->extra;
        A_PlaySound(s_soundSpawn, ps->i);
        A_DeleteSprite(s_extraLifeSprite);
        Sv_ExtraLifeTaken(p);
        return;
    }
}

// Twice a second, for each player: is an enemy close by the way (8 m), or in front of them and
// in sight? Each enemy keeps the players it is "near" to (no arrow to it then).
// Remaining-enemy markers, by player: the enemies marked, kept while they stay valid so a mark does
// not hop from one enemy to another, refreshed twice a second (Sv_UpdateEnemyNear).
#define SV_MAX_MARKS 3
struct SvMark_t
{
    int32_t sprite;    // -1: none
    int32_t spawnTic;  // the enemy's (a sprite number gets reused)
    int32_t dist;      // the way there (build units)
    int32_t height;    // 1 well above, -1 well below
};
static SvMark_t s_marks[SV_MAX_HUMANS][SV_MAX_MARKS];
static uint8_t  s_marksOn[SV_MAX_HUMANS];
static int32_t  s_contactSince[SV_MAX_HUMANS];  // an enemy near or in front without a break since (-1: none now)

static void Sv_ClearMarks(int32_t const playerNum)
{
    for (SvMark_t &m : s_marks[playerNum])
        m.sprite = -1;
    s_marksOn[playerNum] = 0;
}

static void Sv_ClearAllMarks(void)
{
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
    {
        Sv_ClearMarks(p);
        s_contactSince[p] = -1;
    }
}

// In plain view of that player: within 40 m, on their screen (roughly) and nothing in between.
static int32_t Sv_InPlainView(DukePlayer_t const *const ps, spritetype const *const s, int32_t const halfH)
{
    int32_t const dx = s->x - ps->pos.x, dy = s->y - ps->pos.y;
    int32_t const dist = FindDistance2D(dx, dy);
    if (dist >= 40 * SV_METER)
        return 0;
    int32_t const midZ = s->z - halfH;
    if (dist > 2 * SV_METER)
    {
        if (klabs(G_GetAngleDelta(fix16_to_int(ps->q16ang) & 2047, getangle(dx, dy))) > 300)
            return 0;
        // Up or down: not too far from where the player looks.
        float const look = (100.f - fix16_to_float(ps->q16horiz + ps->q16horizoff)) * (1.f / 128.f);
        float const up = (float)(ps->pos.z - midZ) * (1.f / 16.f) / (float)dist;
        if (fabsf(up - look) > 0.6f)
            return 0;
    }
    return cansee(ps->pos.x, ps->pos.y, ps->pos.z, ps->cursectnum, s->x, s->y, midZ, s->sectnum);
}

// The way from that player to an enemy, as the player walks it (a straight line when there is none).
static int32_t Sv_MarkDist(int32_t const playerNum, SvEnemy_t const &e)
{
    spritetype const *const s = &sprite[e.sprite];
    vec3_t const spot = Sv_PlayerSpot(playerNum);  // (a diver: from the surface above them)
    int32_t const straight = FindDistance2D(s->x - spot.x, s->y - spot.y);
    int32_t way = Sv_WalkLength(playerNum, SV_CLASS_WALK, s->sectnum, { s->x, s->y });
    if (way >= SV_UNREACHABLE)
        way = Sv_WalkLength(playerNum, e.cls, s->sectnum, { s->x, s->y });
    return way < SV_UNREACHABLE ? max(way, straight) : straight;
}

// Which enemies each player gets a marker on. With the last few left (none still to come): every
// one not in plain view. Otherwise, once no enemy has been near or in front for 8 s, the nearest
// (by the way) not in plain view, until a fight lasts a second. A mark goes once its enemy has
// been in plain view at two checks in a row; an enemy gets one after 1.5 s out of plain view.
static void Sv_UpdateMarks(void)
{
    int32_t const lastFew = Sv_PendingEnemies() == 0 && s_enemyCount <= SV_MAX_MARKS;

    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
    {
        if (!Sv_PlayerAlive(p) || s_state != SV_STATE_WAVE)
        {
            Sv_ClearMarks(p);
            s_contactSince[p] = -1;
            continue;
        }

        if (s_enemyNearTic[p] >= s_tic)
        {
            if (s_contactSince[p] < 0)
                s_contactSince[p] = s_tic;
        }
        else
            s_contactSince[p] = -1;

        int32_t on;
        if (lastFew)
            on = 1;
        else if (!s_marksOn[p])
            on = s_tic - s_enemyNearTic[p] >= 8 * SV_TICS;
        else
            on = !(s_contactSince[p] >= 0 && s_tic - s_contactSince[p] >= SV_TICS);
        if (!on)
        {
            Sv_ClearMarks(p);
            continue;
        }
        s_marksOn[p] = 1;

        SvMark_t *const marks = s_marks[p];
        for (int32_t k = 0; k < SV_MAX_MARKS; ++k)
        {
            SvMark_t &m = marks[k];
            if (m.sprite < 0)
                continue;
            int32_t const slot = s_enemySlot[m.sprite];
            if (slot < 0 || s_enemy[slot].spawnTic != m.spawnTic || !Sv_Stands(&sprite[m.sprite]) || s_enemy[slot].plainRun[p] >= 2)
                m.sprite = -1;
        }

        // The candidates, nearest first.
        static int32_t candIndex[SV_MAX_ENEMIES], candDist[SV_MAX_ENEMIES];
        int32_t candCount = 0;
        for (int32_t i = 0; i < s_enemyCount; ++i)
        {
            SvEnemy_t const &e = s_enemy[i];
            if (!Sv_Stands(&sprite[e.sprite]) || e.plainRun[p] > 0 || (e.plainTic[p] > 0 && s_tic - e.plainTic[p] < 3 * SV_TICS / 2))
                continue;
            int32_t marked = 0;
            for (int32_t k = 0; k < SV_MAX_MARKS && !marked; ++k)
                marked = marks[k].sprite == e.sprite;
            if (marked)
                continue;
            int32_t const dist = Sv_MarkDist(p, e);
            int32_t j = candCount++;
            for (; j > 0 && candDist[j - 1] > dist; --j)
            {
                candIndex[j] = candIndex[j - 1];
                candDist[j] = candDist[j - 1];
            }
            candIndex[j] = i;
            candDist[j] = dist;
        }

        int32_t replaced = 0;
        for (int32_t c = 0; c < candCount; ++c)
        {
            SvEnemy_t const &e = s_enemy[candIndex[c]];
            spritetype const *const s = &sprite[e.sprite];
            // One mark for a bunch (unless they are the last few).
            int32_t bunched = 0;
            for (int32_t k = 0; k < SV_MAX_MARKS && !bunched && !lastFew; ++k)
            {
                if (marks[k].sprite < 0)
                    continue;
                spritetype const *const o = &sprite[marks[k].sprite];
                bunched = FindDistance2D(o->x - s->x, o->y - s->y) < 6 * SV_METER && klabs(o->z - s->z) < (3 * SV_METER) << 4;
            }
            if (bunched)
                continue;

            int32_t slot = -1, farthest = -1;
            for (int32_t k = 0; k < SV_MAX_MARKS; ++k)
            {
                if (marks[k].sprite < 0)
                {
                    if (slot < 0)
                        slot = k;
                }
                else if (farthest < 0 || marks[k].dist > marks[farthest].dist)
                    farthest = k;
            }
            // All taken: a much nearer one takes the farthest one's place (one a check).
            if (slot < 0 && !replaced && farthest >= 0 && candDist[c] * 2 < marks[farthest].dist
                && marks[farthest].dist - candDist[c] > 15 * SV_METER)
            {
                slot = farthest;
                replaced = 1;
            }
            if (slot < 0)
                continue;
            marks[slot].sprite = e.sprite;
            marks[slot].spawnTic = e.spawnTic;
            marks[slot].dist = candDist[c];
            marks[slot].height = 0;
            SVLOG(2, "player %d marks %s (sprite %d, sect %d): %d m by the way, %d m straight%s\n", p + 1, s_kinds[e.kind].name, e.sprite,
                  (int32_t)s->sectnum, candDist[c] / SV_METER,
                  FindDistance2D(s->x - g_player[p].ps->pos.x, s->y - g_player[p].ps->pos.y) / SV_METER, lastFew ? " (one of the last few)" : "");
        }

        // The way there and up or down (with some give, so neither flickers).
        int32_t const feetZ = sprite[g_player[p].ps->i].z;
        for (int32_t k = 0; k < SV_MAX_MARKS; ++k)
        {
            SvMark_t &m = marks[k];
            if (m.sprite < 0)
                continue;
            m.dist = Sv_MarkDist(p, s_enemy[s_enemySlot[m.sprite]]);
            int32_t const dz = sprite[m.sprite].z + Sv_DiverShift(p, sprite[m.sprite].sectnum).z - feetZ;
            if (dz < -((7 * SV_METER) << 4) / 2)
                m.height = 1;
            else if (dz > ((7 * SV_METER) << 4) / 2)
                m.height = -1;
            else if (klabs(dz) < ((5 * SV_METER) << 4) / 2)
                m.height = 0;
        }
    }
}

static void Sv_UpdateEnemyNear(void)
{
    if (s_tic % (SV_TICS / 2))
        return;

    for (int32_t i = 0; i < s_enemyCount; ++i)
        s_enemy[i].nearMask = 0;

    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
    {
        if (!Sv_PlayerAlive(p) || s_state != SV_STATE_WAVE)
        {
            s_enemyNearTic[p] = max(s_enemyNearTic[p], s_tic);
            for (int32_t i = 0; i < s_enemyCount; ++i)
                s_enemy[i].plainRun[p] = 0;
            continue;
        }

        DukePlayer_t const *const ps = g_player[p].ps;
        int32_t const viewAng = fix16_to_int(ps->q16ang) & 2047;
        for (int32_t i = 0; i < s_enemyCount; ++i)
        {
            SvEnemy_t &e = s_enemy[i];
            spritetype const *const s = &sprite[e.sprite];
            if (!Sv_Stands(s))
                continue;

            if (Sv_InPlainView(ps, s, s_classInfo[e.cls].halfH))
            {
                e.plainTic[p] = s_tic;
                if (e.plainRun[p] < 255)
                    ++e.plainRun[p];
            }
            else
                e.plainRun[p] = 0;

            int32_t nearBy = 0;
            int32_t const cost = Sv_FlowCost(p, e.cls, s->sectnum);
            if (cost < 8 * SV_METER && e.unseen < 10)  // (hidden for 10 s right next to them: it gets its mark)
            {
                nearBy = cost + FindDistance2D(s->x - ps->pos.x, s->y - ps->pos.y) / 2 < 8 * SV_METER;
                // (Waiting on a shore far above a swimmer: not near unless the player can see it.)
                if (nearBy && klabs(s->z - ps->pos.z) >= (4 * SV_METER) << 4
                    && !cansee(ps->pos.x, ps->pos.y, ps->pos.z, ps->cursectnum, s->x, s->y, s->z - (24 << 8), s->sectnum))
                    nearBy = 0;
            }

            int32_t const dist = FindDistance2D(s->x - ps->pos.x, s->y - ps->pos.y);
            if (!nearBy && dist < 60 * SV_METER && klabs(G_GetAngleDelta(viewAng, getangle(s->x - ps->pos.x, s->y - ps->pos.y))) <= 384
                && cansee(ps->pos.x, ps->pos.y, ps->pos.z, ps->cursectnum, s->x, s->y, s->z - (24 << 8), s->sectnum))
            {
                nearBy = 1;
                s_lastSeenTic = s_tic;
            }

            if (nearBy)
            {
                e.nearMask |= 1 << p;
                s_enemyNearTic[p] = max(s_enemyNearTic[p], s_tic);
            }
        }
    }

    Sv_UpdateMarks();
}

// This map's own waves (none: Stadium's, s_waves and s_easyWaves).
static SvMapWaves_t const *Sv_MapWaves(void)
{
    for (SvMapWaves_t const &map : s_mapWaves)
        if (map.level == s_level)
            return &map;
    return nullptr;
}

// A wave's definition on this map and difficulty.
static SvWaveDef_t const &Sv_WaveDef(int32_t const wave)
{
    if (SvMapWaves_t const *const map = Sv_MapWaves())
        return map->waves[wave - 1];
    return (s_difficulty == 0 ? s_easyWaves : s_waves)[wave - 1];
}

// The bosses of a wave, in the order they are announced.
static int32_t Sv_WaveBosses(int32_t const wave, uint8_t *const bosses, int32_t const maxBosses)
{
    int32_t n = 0;
    int32_t const humans = Sv_ActiveHumanCount();
    SvWaveDef_t const &def = Sv_WaveDef(wave);

    for (SvWaveEntry_t const &entry : def.entries)
        if (entry.count > 0 && s_kinds[entry.kind].boss && (entry.kind != SVK_EMPEROR || Sv_HasEmperorField()))
            for (int32_t i = 0; i < entry.count && n < maxBosses; ++i)
                bosses[n++] = entry.kind;

    if (s_difficulty >= 3)
        for (SvHardBoss_t const &hard : s_hardBosses)
        {
            if (hard.wave != wave)
                continue;
            int32_t i = 0;
            while (i < n && bosses[i] != hard.replaces)
                ++i;
            if (i < n)
                bosses[i] = hard.kind;
            else if (n < maxBosses)
                bosses[n++] = hard.kind;
        }

    // The final wave: the Cycloid Emperor on a map with a field for it, more small bosses with
    // more players (and on a map with no field, one for a team of one or two, so it clearly
    // outclasses wave 9).
    if (wave == SURVIVAL_WAVES)
    {
        int32_t const emperor = Sv_HasEmperorField();
        if (emperor && n < maxBosses)
            bosses[n++] = SVK_EMPEROR;
        for (int32_t i = 2; i < humans && n < maxBosses; ++i)
            bosses[n++] = SVK_MINILORD;
        if (humans <= 2 && !emperor && n < maxBosses)
            bosses[n++] = SVK_MINIOVERLORD;
    }

    // Nuclear Winter's scripts have none of these bosses: one would only stand there, with no health.
    int32_t there = 0;
    for (int32_t i = 0; i < n; ++i)
        if (G_TileHasActor(Sv_KindTile(bosses[i])))
            bosses[there++] = bosses[i];
    return there;
}

// "AN OVERLORD APPROACHES", "BATTLELORD AND OVERLORD APPROACH" / "WITH A MINI OVERLORD",
// "THE CYCLOID EMPEROR AWAKENS". 0 when the wave has no boss.
static char s_bossMore1[40], s_bossMore2[40];  // the Emperor's company when line 2 only counts it

static int32_t Sv_BossLines(uint8_t const *const bosses, int32_t const count, char *const line1, char *const line2, int32_t const size)
{
    line1[0] = line2[0] = '\0';
    s_bossMore1[0] = s_bossMore2[0] = '\0';
    if (count <= 0)
        return 0;

    static char const *const names[SVK_COUNT] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                                  "MINI BATTLELORD", "BATTLELORD", "MINI OVERLORD", "OVERLORD", "CYCLOID EMPEROR" };
    int32_t perKind[SVK_COUNT] = {};
    for (int32_t i = 0; i < count; ++i)
        ++perKind[bosses[i]];

    if (count == 1)
    {
        char const *const name = names[bosses[0]];
        Bsnprintf(line1, size, "A%s %s APPROACHES", name[0] == 'O' ? "N" : "", name);
        return 1;
    }

    // "BATTLELORD", "2 MINI OVERLORDS", "A MINI OVERLORD" (with an article after WITH).
    auto part = [&](int32_t const kind, int32_t const article, char *const out, int32_t const outSize) {
        if (perKind[kind] == 1)
            Bsnprintf(out, outSize, "%s%s", article ? (names[kind][0] == 'O' ? "AN " : "A ") : "", names[kind]);
        else
            Bsnprintf(out, outSize, "%d %sS", perKind[kind], names[kind]);
    };
    auto join = [&](uint8_t const *const kinds, int32_t const kindCount, int32_t const article, char *const out, int32_t const outSize) {
        out[0] = '\0';
        int32_t parts = 0;
        for (int32_t i = 0; i < kindCount; ++i)
        {
            if (!perKind[kinds[i]])
                continue;
            char one[32];
            part(kinds[i], article, one, sizeof(one));
            if (parts++ > 0)
                Bstrncat(out, " AND ", outSize - Bstrlen(out) - 1);
            Bstrncat(out, one, outSize - Bstrlen(out) - 1);
        }
        return parts;
    };

    static uint8_t const big[] = { SVK_BATTLELORD, SVK_OVERLORD };
    static uint8_t const smallKinds[] = { SVK_MINILORD, SVK_MINIOVERLORD };
    int32_t const bigCount = perKind[SVK_BATTLELORD] + perKind[SVK_OVERLORD];
    int32_t const smallCount = perKind[SVK_MINILORD] + perKind[SVK_MINIOVERLORD];
    char text[96];
    int32_t const limit = min<int32_t>(size - 1, 36);

    // The Emperor's wave: the others by name when they fit, else how many, and a banner right
    // after that names them.
    if (perKind[SVK_EMPEROR])
    {
        Bstrncpyz(line1, "THE CYCLOID EMPEROR AWAKENS", size);
        if (count == 1)
        {
            Bstrncpyz(line2, "FINAL WAVE", size);
            return 1;
        }
        static uint8_t const others[] = { SVK_BATTLELORD, SVK_OVERLORD, SVK_MINILORD, SVK_MINIOVERLORD };
        char list[96];
        join(others, 4, 1, list, sizeof(list));
        Bsnprintf(text, sizeof(text), "WITH %s", list);
        if ((int32_t)Bstrlen(text) <= limit)
            Bstrncpyz(line2, text, size);
        else
        {
            Bsnprintf(line2, size, "WITH %d MORE BOSSES", count - 1);
            join(big, 2, 1, s_bossMore1, sizeof(s_bossMore1));
            join(smallKinds, 2, 1, text, sizeof(text));
            if (s_bossMore1[0] && text[0])
                Bsnprintf(s_bossMore2, sizeof(s_bossMore2), "AND %s", text);
            else if (text[0])
                Bstrncpyz(s_bossMore1, text, sizeof(s_bossMore1));
        }
        return 1;
    }

    if (bigCount > 0)
    {
        join(big, 2, bigCount == 1 && smallCount > 0, text, sizeof(text));
        Bstrncat(text, bigCount == 1 ? " APPROACHES" : " APPROACH", sizeof(text) - Bstrlen(text) - 1);
        if ((int32_t)Bstrlen(text) <= limit)
            Bstrncpyz(line1, text, size);
        else
            Bsnprintf(line1, size, "%d BOSSES APPROACH", count);
        if (smallCount > 0)
        {
            char list[80];
            join(smallKinds, 2, 1, list, sizeof(list));
            Bsnprintf(text, sizeof(text), "WITH %s", list);
            if ((int32_t)Bstrlen(text) <= limit)
                Bstrncpyz(line2, text, size);
            else
                Bsnprintf(line2, size, "WITH %d SMALL BOSSES", smallCount);
        }
        else if (line1[0] >= '0' && line1[0] <= '9')
        {
            join(big, 2, 0, text, sizeof(text));
            Bstrncpyz(line2, text, size);
        }
        return 1;
    }

    Bsnprintf(line1, size, "%d BOSSES APPROACH", count);
    join(smallKinds, 2, 0, text, sizeof(text));
    if ((int32_t)Bstrlen(text) <= limit)
        Bstrncpyz(line2, text, size);
    else
    {
        // "4 SMALL BOSSES APPROACH" / "2 BATTLELORDS AND 2 OVERLORDS"
        int32_t const lords = perKind[SVK_MINILORD], overlords = perKind[SVK_MINIOVERLORD];
        Bsnprintf(line1, size, "%d SMALL BOSSES APPROACH", count);
        Bsnprintf(line2, size, "%d BATTLELORD%s AND %d OVERLORD%s", lords, lords == 1 ? "" : "S", overlords, overlords == 1 ? "" : "S");
    }
    return 1;
}

// The bosses as they will really come: as listed, each as it comes on this map (Sv_BossKindHere).
// The Cycloid Emperor always comes as itself.
static int32_t Sv_RealBosses(uint8_t const *const planned, int32_t const count, uint8_t *const out)
{
    int32_t n = 0;
    uint8_t used[SV_MAX_BATTALIONS] = {};
    for (int32_t i = 0; i < count; ++i)
    {
        int32_t kind = planned[i];
        for (int32_t b = 0; b < s_battalionCount; ++b)
        {
            SvBattalion_t const &bat = s_battalion[b];
            if (used[b] || bat.count != 1 || bat.spawned != 0 || !s_kinds[bat.kinds[0]].boss)
                continue;
            if (bat.kinds[0] != planned[i])
                continue;
            used[b] = 1;
            kind = bat.kinds[0];
            break;
        }
        out[n++] = (uint8_t)Sv_BossKindHere(kind);
    }
    // The big ones first: the roar and line 1 are theirs.
    for (int32_t i = 1; i < n; ++i)
        for (int32_t j = i; j > 0 && s_kinds[out[j]].big && !s_kinds[out[j - 1]].big; --j)
        {
            uint8_t const t = out[j];
            out[j] = out[j - 1];
            out[j - 1] = t;
        }
    return n;
}

static int32_t Sv_CountPercent(int32_t const wave)
{
    int32_t const humans = Sv_ActiveHumanCount();
    int32_t players = s_playersCountPercent[humans - 1];
    // Piece Of Cake's breather wave grows by a quarter per extra player instead.
    if (s_difficulty == 0 && wave == SV_BREATHER_WAVE)
        players = s_playersCountPercent[0] * (100 + 25 * (humans - 1)) / 100;
    int32_t const percent = s_countPercent[s_difficulty] * players / 100;
    if (s_difficulty == 0 && Sv_MapWaves())
        return percent * s_easyMapPercent[wave - 1] / 100;
    return percent;
}

static void Sv_StartWave(int32_t const wave)
{
    s_wave = clamp<int32_t>(wave, 1, SURVIVAL_WAVES);
    s_state = SV_STATE_WAVE;
    s_stateTics = 0;
    s_announcedLastEnemies = 0;
    s_noneAliveTics = 0;
    s_spawnFailures = 0;
    s_reserveNotBefore = 0;
    Bmemset(s_noSpotSince, 0, sizeof(s_noSpotSince));
    Bmemset(s_noneInSince, 0, sizeof(s_noneInSince));
    Bmemset(s_lastWaitTic, 0, sizeof(s_lastWaitTic));
    s_lastKillTic = s_tic;
    s_lastSeenTic = s_tic;
    if (!s_firstWaveTic)
        s_firstWaveTic = s_tic;

    // No arrows in the first seconds: the enemies are on their way.
    for (int32_t p = 0; p < MAXPLAYERS; ++p)
        s_enemyNearTic[p] = s_tic + 12 * SV_TICS;

    SvWaveDef_t const &def = Sv_WaveDef(s_wave);
    int32_t const humans = Sv_ActiveHumanCount();
    int32_t const countScale = Sv_CountPercent(s_wave);

    uint8_t kinds[SV_MAX_QUEUE];

    // Bosses first (not multiplied by the player count), each in a battalion of its own.
    int32_t const bossCount = Sv_WaveBosses(s_wave, kinds, 16);
    int32_t count = bossCount;

    for (SvWaveEntry_t const &entry : def.entries)
    {
        if (entry.count == 0 || s_kinds[entry.kind].boss)
            continue;
        // Protector Drones came with the Plutonium Pak, the Caribbean scripts have none: two Enforcers for each.
        int32_t const noProtector = entry.kind == SVK_PROTECTOR && !G_TileHasActor(NEWBEAST);
        int32_t const n = max<int32_t>(1, (entry.count * (1 + noProtector) * countScale + 50) / 100);
        for (int32_t i = 0; i < n && count < SV_MAX_QUEUE; ++i)
            kinds[count++] = noProtector ? (uint8_t)SVK_ENFORCER : entry.kind;
    }

    // From Let's Rock up, a wave with bosses brings a few more of its other enemies, picked at
    // random from its own mix, with about 35% of the health the bosses lost (Sv_HealthPercent):
    // one that would go well past that is passed over for a smaller one.
    if (s_difficulty >= 1 && bossCount > 0 && count > bossCount)
    {
        int32_t bossHealth = 0;
        for (int32_t i = 0; i < bossCount; ++i)
            bossHealth += s_kinds[kinds[i]].health;
        int32_t const extraHealth = bossHealth * 25 / 100 * 35 / 100;
        int32_t const ordinary = count - bossCount;
        int32_t added = 0;
        for (int32_t passed = 0; passed < 8 && count < SV_MAX_QUEUE;)
        {
            uint8_t const kind = kinds[bossCount + Sv_RandRange(ordinary)];
            if (added + s_kinds[kind].health / 2 > extraHealth)
            {
                ++passed;
                continue;
            }
            kinds[count++] = kind;
            added += s_kinds[kind].health;
        }
        SVLOG(1, "%d more enemies (%d health before scaling, for %d) for the bosses' lost health\n", count - bossCount - ordinary, added,
              extraHealth);
    }

    // Shuffle the rest so every battalion mixes kinds.
    for (int32_t i = count - 1; i > bossCount; --i)
    {
        int32_t const j = bossCount + Sv_RandRange(i - bossCount + 1);
        uint8_t const t = kinds[i];
        kinds[i] = kinds[j];
        kinds[j] = t;
    }

    // Piece Of Cake with three or four players: a very big wave brings SV_EASY_CAP_34 ordinary
    // enemies; the rest becomes health. From Let's Rock up a wave is never cut down.
    s_waveHealthBonus = 100;
    if (s_difficulty == 0 && humans >= 3 && count - bossCount > SV_EASY_CAP_34)
    {
        s_waveHealthBonus = 100 * (count - bossCount) / SV_EASY_CAP_34;
        count = bossCount + SV_EASY_CAP_34;
    }

    s_reserveCount = 0;
    s_battalionCount = 0;

    // Paths for every kind of enemy in this wave, before choosing where they come in. The walkers'
    // always (Sv_UpdateEnemies).
    for (int32_t c = 0; c < SV_CLASSES; ++c)
        s_classUsed[c] = 0;
    for (int32_t k = 0; k < count; ++k)
        s_classUsed[Sv_KindClass(kinds[k])] = 1;
    s_classUsed[SV_CLASS_WALK] = 1;
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
        for (int32_t c = 0; c < SV_CLASSES; ++c)
            if (s_classUsed[c] && Sv_PlayerAlive(p))
                Sv_BuildFlowField(p, c);

    // The bosses a second after the wave starts (a full size one alone), the others at once.
    if (bossCount > 0)
        Sv_PlanBattalions(kinds, bossCount, SV_TICS);
    Sv_PlanBattalions(kinds + bossCount, count - bossCount, 0);

    char line1[40], line2[40];
    Bsnprintf(line1, sizeof(line1), "WAVE %d", s_wave);
    Sv_Banner(line1, def.name, 4, 1);
    S_PlaySound(s_soundWaveStart);

    // The bosses as they really come, with the roar of the first one, once the wave's name has
    // been up a moment.
    uint8_t realBosses[16];
    int32_t const realCount = Sv_RealBosses(kinds, bossCount, realBosses);
    if (Sv_BossLines(realBosses, realCount, line1, line2, (int32_t)sizeof(line1)))
    {
        Sv_Banner(line1, line2, 4, 0, Sv_BossRoar(realBosses[0]));
        if (s_bossMore1[0])
            Sv_Banner(s_bossMore1, s_bossMore2, 3);
    }

    OSD_Printf("SV: wave %d (%s): %d enemies (%d bosses) for %d player(s), difficulty %d%s\n", s_wave, def.name, count, bossCount, humans,
               s_difficulty, s_waveHealthBonus > 100 ? ", tougher" : "");
    for (int32_t k = 0; k < SVK_COUNT; ++k)
        s_shotVolleys[k] = s_sightTics[k] = 0;
    if (s_waveHealthBonus > 100)
        SVLOG(1, "wave health %d%% (a smaller wave of tougher enemies)\n", s_waveHealthBonus);
}

// How often each kind of enemy shot while it saw a player, this wave (log level 1).
static void Sv_LogShotRates(void)
{
    char text[512];
    int32_t len = 0;
    text[0] = '\0';
    for (int32_t k = 0; k < SVK_COUNT && len < (int32_t)sizeof(text) - 80; ++k)
        if (s_sightTics[k] >= SV_TICS)
            len += Bsnprintf(text + len, sizeof(text) - len, "%s%s %d in %d s (%.1f/min)", len ? ", " : "", s_kinds[k].name, s_shotVolleys[k],
                             s_sightTics[k] / SV_TICS, s_shotVolleys[k] * 60.0 * SV_TICS / s_sightTics[k]);
    if (len)
        SVLOG(1, "shots while seeing a player: %s\n", text);
    for (int32_t k = 0; k < SVK_COUNT; ++k)
        s_shotVolleys[k] = s_sightTics[k] = 0;
}

// A_Shoot: an enemy shoots.
void Survival_OnEnemyShot(int32_t const spriteNum)
{
    if (!g_survivalMode || (unsigned)spriteNum >= MAXSPRITES || s_enemySlot[spriteNum] < 0 || s_shotTic[spriteNum] == s_tic + 1)
        return;
    s_shotTic[spriteNum] = s_tic + 1;
    SvEnemy_t const &e = s_enemy[s_enemySlot[spriteNum]];
    ++s_shotVolleys[e.kind];

    spritetype *const s = &sprite[spriteNum];
    // It fires the way it faces. While Survival turns it along its way (Survival_SteerActor), or
    // just after (still turning back to its target), that may be away from everybody: it turns to
    // the player it chases first, as the campaign's enemies face the player they fire at, even with
    // a wall in between (the script's ifcansee also passes for a point on the way to the player).
    if (Sv_PlayerAlive(e.target))
    {
        DukePlayer_t const *const tps = g_player[e.target].ps;
        int32_t const goal = getangle(tps->pos.x - s->x, tps->pos.y - s->y);
        if (Survival_SteeringOwnsAngle(spriteNum) || klabs(G_GetAngleDelta(s->ang, goal)) > 128)
            s->ang = goal;
    }
}

static void Sv_WaveCleared(void)
{
    ++s_wavesCleared;
    OSD_Printf("SV: wave %d cleared at %d s (kills %d, stuck events %d) (hops %d, hop misses %d, climbs %d, "
               "climb misses %d, jumps %d, jump misses %d, lost %d)\n", s_wave, s_tic / SV_TICS, s_kills, s_stuckEvents,
               s_svHops, s_svHopMisses, s_svClimbs, s_svClimbMisses, s_jumpCount, s_jumpMisses, s_svLost);
    Sv_LogShotRates();
    SVLOG(1, "damage the players took from enemies in wave %d: %d (before the difficulty's share)\n", s_wave, s_waveDamage);
    s_waveDamage = 0;

    // Players who went down in this wave come back for free (not those waiting to join), and
    // the picked up items return.
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
        if (Sv_PlayerValid(p) && !Sv_PlayerAlive(p) && !s_parked[p])
            s_freeRespawn[p] = 1;
    Sv_FreezeItemRespawns(1);

    if (s_wave >= SURVIVAL_WAVES)
    {
        s_state = SV_STATE_VICTORY;
        s_stateTics = 0;
        s_victory = 1;
        s_endTic = s_tic;
        Sv_Banner("YOU SURVIVED", "ALL 10 WAVES", SV_END_SECONDS, 1);
        s_announcedLastEnemies = 0;
        S_PlaySound(s_soundVictory);
        OSD_Printf("SV: victory after %d s\n", s_tic / SV_TICS);
        return;
    }

    S_PlaySound(s_soundTaunts[Sv_RandRange(ARRAY_SIZE(s_soundTaunts))]);
    s_state = SV_STATE_REST;
    s_stateTics = 0;

    // An extra life after waves 3, 6 and 9: unless the last one is still lying there, or lives are full.
    char const *lifeLine = nullptr;
    s_extraLifePending = 0;
    if (Sv_WaveDef(s_wave).extraLife)
    {
        if (Sv_ExtraLifePresent())
            lifeLine = "THE EXTRA LIFE IS STILL WAITING";
        else if (s_lives >= SV_MAX_LIVES)
            lifeLine = "LIVES FULL - NO EXTRA LIFE";
        else
        {
            s_extraLifePending = 1;
            lifeLine = "AN EXTRA LIFE IS ON THE MAP";
        }
    }

    char line1[40];
    Bsnprintf(line1, sizeof(line1), "WAVE %d CLEARED", s_wave);
    Sv_Banner(line1, lifeLine ? lifeLine : "ITEMS ARE BACK", 4, s_announcedLastEnemies);
}

static void Sv_GameOver(void)
{
    s_state = SV_STATE_GAMEOVER;
    s_stateTics = 0;
    s_endTic = s_tic;
    char line2[40];
    Bsnprintf(line2, sizeof(line2), "YOU REACHED WAVE %d", s_wave);
    Sv_Banner("GAME OVER", line2, SV_END_SECONDS, 1);
    S_PlaySound(s_soundGameOver);
    OSD_Printf("SV: game over at wave %d after %d s\n", s_wave, s_tic / SV_TICS);
}

// Everybody down in a wave: the player who comes back by itself (the one who has waited
// longest of those who went down, else the one who has waited longest to join). -1: nobody.
static int32_t Sv_AutoRespawnPlayer(void)
{
    for (int32_t pass = 0; pass < 2; ++pass)
    {
        int32_t best = -1;
        for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
            if (Sv_PlayerValid(p) && !Sv_PlayerAlive(p) && (pass == 1 ? s_parked[p] : !s_parked[p])
                && (best < 0 || s_deathTic[p] < s_deathTic[best]))
                best = p;
        if (best >= 0)
            return best;
    }
    return -1;
}

// The living team mate after 'cur' (-1: after the player himself) a dead player watches next, or -1.
static int32_t Sv_NextWatched(int32_t const p, int32_t const cur)
{
    for (int32_t k = 1; k <= SV_MAX_HUMANS; ++k)
    {
        int32_t const q = ((cur < 0 ? p : cur) + k) % SV_MAX_HUMANS;
        if (q != p && Sv_PlayerAlive(q))
            return q;
    }
    return -1;
}

static void Sv_UpdatePlayers(void)
{
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
    {
        int32_t const alive = Sv_PlayerAlive(p);
        if (s_wasAlive[p] && !alive)
        {
            s_deathTic[p] = s_tic;
            ++s_playerDeaths[p];
            s_damageRemainder[p] = 0;
            if (s_protectUntil[p])
                SVLOG(1, "player %d protection ends (died)\n", p + 1);
            s_protectUntil[p] = 0;
            s_deathPos[p] = g_player[p].ps->pos;
            // Dying between waves (or after the last one) costs nothing.
            if (s_state == SV_STATE_REST || s_state == SV_STATE_PREGAME || s_state == SV_STATE_VICTORY)
                s_freeRespawn[p] = 1;
        }
        s_wasAlive[p] = alive;

        // Down in a game of 2 or more: after the death moment, a living team mate's view (fire:
        // the next one).
        if (alive || s_parked[p] || Sv_HumanCount() < 2 || s_tic - s_deathTic[p] < 2 * SV_TICS)
            s_watching[p] = -1;
        else
        {
            int32_t const fire = (g_player[p].input.bits & BIT(SK_FIRE)) != 0;
            int32_t const cur = s_watching[p];
            if (cur < 0 || cur == p || !Sv_PlayerAlive(cur) || (fire && !s_watchFireDown[p]))
                s_watching[p] = (int8_t)Sv_NextWatched(p, cur);
            s_watchFireDown[p] = fire;
        }

        // Down: LB / RB (Previous / Next Weapon) change the camera.
        int32_t camKey = 0;
        if (!alive && Sv_PlayerValid(p) && !s_parked[p])
        {
            int32_t const weapon = (int32_t)((g_player[p].input.bits >> SK_WEAPON_BITS) & 15);
            camKey = s_testCam[p] ? s_testCam[p] : weapon == 11 ? -1 : weapon == 12 ? 1 : 0;
            if (camKey && camKey != s_downCamKey[p])
            {
                s_downCam[p] = (int8_t)((s_downCam[p] + camKey + SV_CAMS) % SV_CAMS);
                s_camNameTic[p] = s_tic;
                static char const *const names[SV_CAMS] = { "behind", "cinematic", "first person" };
                SVLOG(1, "player %d camera: %s\n", p + 1, names[s_downCam[p]]);
            }
        }
        s_downCamKey[p] = (int8_t)camKey;
        s_testCam[p] = 0;

        // Down, the camera behind: the right stick (the mouse) turns it.
        int32_t const camTarget = !alive && Sv_PlayerValid(p) && !s_parked[p] ? Survival_WatchedPlayer(p) : -2;
        if (camTarget != s_camTarget[p])
        {
            s_camTarget[p] = (int8_t)camTarget;
            s_camYaw[p][0] = 0;
            s_camTilt[p][0] = SV_CAMTILT_START << 16;
        }
        s_camYaw[p][1] = s_camYaw[p][0];
        s_camTilt[p][1] = s_camTilt[p][0];
        if (camTarget != -2 && s_downCam[p] == 0)
        {
            input_t const *const in = &g_player[p].input;
            s_camYaw[p][0] += in->q16avel;
            s_camTilt[p][0] = clamp(s_camTilt[p][0] - in->q16horz, SV_CAMTILT_MIN << 16, SV_CAMTILT_MAX << 16);
            int32_t const turn = s_camYaw[p][0] > (2048 << 16) ? -(2048 << 16) : s_camYaw[p][0] < -(2048 << 16) ? 2048 << 16 : 0;
            s_camYaw[p][0] += turn;
            s_camYaw[p][1] += turn;

            // At a low frame rate the next tic gets this input again: it turns only once.
            inputfifo[0][p].q16avel = inputfifo[0][p].q16horz = 0;
        }

        // A moment of protection after coming back in a wave, until the player fires or kicks (a
        // new press: a button held since the respawn, like Fire to switch the watched view, does
        // not count; neither does the pistol's own reload).
        if (s_protectUntil[p])
        {
            int32_t const held = alive ? (int32_t)(g_player[p].input.bits & (BIT(SK_FIRE) | BIT(SK_QUICK_KICK))) : 0;
            char const *const why = !alive ? "died" : s_tic >= s_protectUntil[p] ? "time" : (held & ~s_protectHeld[p]) ? "fired" : nullptr;
            s_protectHeld[p] = held;
            if (why)
            {
                s_protectUntil[p] = 0;
                SVLOG(1, "player %d protection ends (%s)\n", p + 1, why);
            }
        }
    }

    // Everybody down in a wave, with lives left: nobody would ever end the wave, so after a
    // while the first one comes back by itself, for a life.
    if (s_state == SV_STATE_WAVE && Sv_AlivePlayers() == 0 && s_lives > 0)
    {
        if (!s_allDownTic)
            s_allDownTic = s_tic;
        if (s_tic - s_allDownTic >= SV_ALL_DOWN_SECONDS * SV_TICS)
        {
            int32_t const p = Sv_AutoRespawnPlayer();
            if (p >= 0)
                s_autoRespawn[p] = 1;
        }
    }
    else
    {
        s_allDownTic = 0;
        for (int32_t p = 0; p < MAXPLAYERS; ++p)
            s_autoRespawn[p] = 0;  // somebody is up (or no life is left): nobody comes back by themselves
    }

    // Nobody left standing and no lives to bring anyone back.
    if (s_state == SV_STATE_WAVE && Sv_AlivePlayers() == 0 && s_lives <= 0)
    {
        int32_t waiting = 0;
        for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
            waiting |= s_freeRespawn[p] && !s_parked[p];
        if (!waiting)
            Sv_GameOver();
    }
}

//////////////////////////////////////////////////////////////////////////////
// Status log
//////////////////////////////////////////////////////////////////////////////

// What Survival's own work takes in a game tic (average and worst since the last status line).
static uint64_t s_ticTimeSum, s_ticTimeMax;
static int32_t  s_ticTimeCount;

static void Sv_LogStatus(void)
{
    int32_t direct = 0, stuck = 0, nearCount = 0, cutOff = 0;
    int64_t distSum = 0;
    int32_t distCount = 0;

    for (int32_t i = 0; i < s_enemyCount; ++i)
    {
        SvEnemy_t const &e = s_enemy[i];
        spritetype const *const s = &sprite[e.sprite];
        direct += e.direct;
        stuck += e.stuck >= 2;
        cutOff += e.target < 0 && s->extra > 0;
        int32_t const d = Sv_NearestPlayerDist(s->x, s->y, s->z);
        if (d < INT32_MAX)
        {
            distSum += d;
            ++distCount;
            nearCount += d < 10 * SV_METER;
        }
    }

    double const freq = (double)timerGetPerformanceFrequency();
    OSD_Printf("SV: status t=%ds fps=%.0f tic=%.2f/%.2fms state=%d wave=%d alive=%d pending=%d lives=%d kills=%d sprites=%d "
               "seeing=%d stuck=%d near10m=%d avgdist=%dm searches=%d routes=%d/%d cutoff=%d unreachable=%d "
               "hops=%d hopmiss=%d climbs=%d climbmiss=%d jumps=%d jumpmiss=%d lost=%d\n",
               s_tic / SV_TICS, (double)g_frameRate, s_ticTimeCount ? 1000.0 * (double)s_ticTimeSum / s_ticTimeCount / freq : 0.0,
               1000.0 * (double)s_ticTimeMax / freq, s_state, s_wave, s_enemyCount, Sv_PendingEnemies(), s_lives, s_kills, Numsprites,
               direct, stuck, nearCount, distCount ? (int32_t)(distSum / distCount / SV_METER) : -1, s_flowSearches,
               s_routeBuilds, s_routeQueries,
               cutOff, !Sv_ClassReachable(SV_CLASS_WALK),  // cutoff: alive, no way to any player; unreachable: no walker spot has one
               s_svHops, s_svHopMisses, s_svClimbs, s_svClimbMisses, s_jumpCount, s_jumpMisses, s_svLost);
    s_flowSearches = 0;
    s_routeBuilds = 0;
    s_routeQueries = 0;
    s_ticTimeSum = s_ticTimeMax = 0;
    s_ticTimeCount = 0;

    // The last few of a wave: what and where they are (a wave that drags on).
    if (s_state == SV_STATE_WAVE && s_enemyCount > 0 && s_enemyCount <= 3 && Sv_PendingEnemies() == 0)
        for (int32_t i = 0; i < s_enemyCount; ++i)
        {
            SvEnemy_t const &e = s_enemy[i];
            spritetype const *const s = &sprite[e.sprite];
            int32_t const d = Sv_NearestPlayerDist(s->x, s->y, s->z);
            vec2_t const pos = { s->x, s->y };
            int32_t const cost = Sv_NearestPathCost(e.cls, s->sectnum, pos, nullptr, s->z);
            OSD_Printf("SV:   last: %s (sprite %d) sect %d, %dm away (%dm by the way), %s, stuck %d, no progress %d, unseen %d\n",
                       s_kinds[e.kind].name, e.sprite, (int32_t)s->sectnum, d < INT32_MAX ? d / SV_METER : -1,
                       cost < SV_UNREACHABLE ? cost / SV_METER : -1, e.direct ? "in sight" : "out of sight", e.stuck, e.noProgress, e.unseen);
        }

    if (g_survivalLog >= 2)
    {
        for (int32_t i = 0; i < s_enemyCount; ++i)
        {
            SvEnemy_t const &e = s_enemy[i];
            spritetype const *const s = &sprite[e.sprite];
            int32_t const d = Sv_NearestPlayerDist(s->x, s->y, s->z);
            char dist[16];
            if (d < INT32_MAX)
                Bsnprintf(dist, sizeof(dist), "%dm", d / SV_METER);
            else
                Bstrncpyz(dist, "-", sizeof(dist));  // nobody up
            OSD_Printf("SV:   %-18s spr=%4d sect=%4d hp=%5d direct=%d stuck=%d unseen=%d unreach=%d wall=%d dist=%s at %d,%d to %d,%d%s\n",
                       s_kinds[e.kind].name, e.sprite, (int32_t)s->sectnum, (int32_t)s->extra, e.direct, e.stuck, e.unseen, e.unreachable, e.lastWall,
                       dist, s->x, s->y, e.wp.x, e.wp.y, e.wpCorner ? " (corner)" : "");
        }
    }
}

// Lost: no way to any player, and it can't get out of where it is.
static int32_t Sv_StallLost(SvEnemy_t const &e, spritetype const *const s)
{
    return Sv_CantLeave(e, s);
}

// A stalled wave, the log only (svlog 2): no kill for 120 s with enemies alive, then every 60 s,
// where everybody is. Each enemy is WAIT (no way to any living player, or waiting where the player
// it chases can't be followed: the players are out of its reach), LOST-pending (no way, and it
// can't get out: Sv_StallLost), SNAG (it has a way but is held up: Sv_HeldUp), FIGHT (it fights the
// player it chases in the open: Sv_FightsInOpen) or COMING (on its way).
static void Sv_LogStall(void)
{
    int32_t const since = s_tic - s_lastKillTic;
    if (g_survivalLog < 2 || s_state != SV_STATE_WAVE || s_enemyCount == 0 || since < 120 * SV_TICS || since % (60 * SV_TICS) != 0)
        return;
    OSD_Printf("SV: stall: no kill for %d s in wave %d, %d enemies alive, %d to come\n", since / SV_TICS, s_wave, s_enemyCount,
               Sv_PendingEnemies());
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
    {
        if (!Sv_PlayerValid(p))
            continue;
        DukePlayer_t const *const ps = g_player[p].ps;
        OSD_Printf("SV:   player %d %s: sect %d at %d,%d,%d\n", p + 1, s_parked[p] ? "parked" : Sv_PlayerAlive(p) ? "alive" : "dead",
                   (int32_t)ps->cursectnum, ps->pos.x, ps->pos.y, ps->pos.z);
    }
    for (int32_t i = 0; i < s_enemyCount; ++i)
    {
        SvEnemy_t const &e = s_enemy[i];
        spritetype const *const s = &sprite[e.sprite];
        vec2_t const pos = { s->x, s->y };
        int32_t nearest;
        int32_t const way = Sv_NearestPathCost(e.cls, s->sectnum, pos, &nearest, s->z);
        int32_t const straight = Sv_NearestPlayerDist(s->x, s->y, s->z);
        char const *const what = way >= SV_UNREACHABLE ? (Sv_StallLost(e, s) ? "LOST-pending" : "WAIT")
                                 : Sv_WaitingAtEdge(e, s) ? "WAIT" : Sv_HeldUp(e, s) ? "SNAG" : Sv_FightsInOpen(e, s) ? "FIGHT" : "COMING";
        char wayText[32];
        if (way < SV_UNREACHABLE)
            Bsnprintf(wayText, sizeof(wayText), "way %d m (player %d)", way / SV_METER, nearest + 1);
        else
            Bstrncpyz(wayText, "no way", sizeof(wayText));
        OSD_Printf("SV:   %s %s (sprite %d) sect %d at %d,%d,%d: %s, %d m straight, %s, stuck %d, no progress %d, no way %d%s\n", what,
                   s_kinds[e.kind].name, e.sprite, (int32_t)s->sectnum, s->x, s->y, s->z, wayText, straight < INT32_MAX ? straight / SV_METER : -1,
                   e.direct ? "sees its target" : "doesn't see its target", e.stuck, e.noProgress, e.unreachable,
                   e.outsideRun >= 30 ? ", not inside its sector" : "");
    }
}

//////////////////////////////////////////////////////////////////////////////
// Starting, ticking, ending
//////////////////////////////////////////////////////////////////////////////

static int32_t s_starting;
static int32_t s_spawnAng[MAXPLAYERS];  // the way a respawning player faces (-1: the start's own)

// A map of this game: episode 4 is the Plutonium Pak's, and an add-on can have its own in a map's place.
static int32_t Sv_LevelThere(int32_t const level)
{
    map_t const &m = g_mapInfo[level];
    if (m.name == nullptr || m.filename == nullptr)
        return 0;
    buildvfs_kfd const file = kopen4loadfrommod(m.filename, 0);
    if (file == buildvfs_kfd_invalid)
        return 0;
    kclose(file);
    return g_addonNum == ADDON_NONE || Arena_OriginalBoard(level);
}

// The maps a menu can offer, one after the other (-1: no more).
int32_t Survival_Level(int32_t index)
{
    for (int32_t const level : s_survivalLevels)
        if (Sv_LevelThere(level) && index-- == 0)
            return level;
    return -1;
}

static int32_t Sv_ValidLevel(int32_t const levelNum)
{
    for (int32_t const level : s_survivalLevels)
        if (level == levelNum && Sv_LevelThere(level))
            return levelNum;
    return SV_LEVEL(1, 1);
}

static void Sv_ClearPlayerSlot(int32_t playerNum);

// The skip button between waves (Sv_CheckRestSkip): held now, pressed since the last tic, and the
// break already cut short (its s_tic - s_stateTics: not offered again).
static uint8_t s_skipHeld[MAXPLAYERS], s_skipPressed[MAXPLAYERS];
static int32_t s_skippedRest = INT32_MIN;

static void Sv_ResetState(void)
{
    s_state = SV_STATE_OFF;
    s_stateTics = 0;
    s_tic = 0;
    s_skippedRest = INT32_MIN;  // (s_tic starts again: a break of this game on the same tic is skippable)
    Bmemset(s_skipPressed, 0, sizeof(s_skipPressed));
    s_wave = 0;
    s_kills = 0;
    s_departedKills = 0;
    for (int32_t k = 0; k < SV_RECENT_SPOTS; ++k)
        s_recentSpot[k].tic = INT32_MIN / 2;
    for (int32_t i = 0; i < MAXSPRITES; ++i)
    {
        s_hitBy[i] = -1;
        s_countedPic[i] = -1;
        s_zeroPic[i] = -1;
        s_shotTic[i] = 0;  // (s_tic starts again)
    }
    s_stuckEvents = 0;
    s_svHops = s_svHopMisses = s_svClimbs = s_svClimbMisses = s_svLost = 0;
    s_jumpCount = s_jumpMisses = 0;
    s_wavesCleared = 0;
    s_lastStatusSecond = 0;
    s_endRequested = 0;
    s_announcedLastEnemies = 0;
    s_enemyCount = 0;
    s_battalionCount = 0;
    s_reserveCount = 0;
    s_bannerUntil = 0;
    s_bannerStart = 0;
    s_bannerQueued = 0;
    s_banner1[0] = s_banner2[0] = '\0';
    s_bannerLivesLine = 0;
    s_bannerLifeMask = 0;
    s_lives = SV_START_LIVES;
    s_victory = 0;
    s_firstWaveTic = 0;
    s_endTic = 0;
    s_noneAliveTics = 0;
    s_allDownTic = 0;
    s_lastKillTic = 0;
    s_lastSeenTic = 0;
    s_waveHealthBonus = 100;
    s_spawnFailures = 0;
    s_reserveNotBefore = 0;
    Bmemset(s_noSpotSince, 0, sizeof(s_noSpotSince));
    Bmemset(s_noneInSince, 0, sizeof(s_noneInSince));
    Bmemset(s_lastWaitTic, 0, sizeof(s_lastWaitTic));
    s_openGroundSquads = 0;
    s_escalatedSquads = 0;
    s_killAllUntil = 0;
    Sv_ClearAllMarks();
    s_killAllSpareCount = 0;
    s_bigStuckCount = 0;
    Sv_ResetRoutes();
    Sv_ResetSightPoints();
    s_sightUses = 0;
    for (int32_t i = 0; i < MAXSPRITES; ++i)
        s_enemySlot[i] = -1;
    // Every slot, the first one included: nothing (protection, god block, watched view) carries
    // over into the next game.
    for (int32_t p = 0; p < MAXPLAYERS; ++p)
        Sv_ClearPlayerSlot(p);
    s_extraLifeSprite = -1;
    s_lifeLabel[0] = s_lifeLabel[1] = -1;
    Bmemset(s_lifeSightUntil, 0, sizeof(s_lifeSightUntil));  // (s_tic starts again)
    s_extraLifePending = 0;
    s_extraLivesTaken = 0;
    for (int32_t i = 0; i < SV_MAX_DROPPED; ++i)
        s_dropped[i] = -1;
    s_droppedNext = 0;
}

// The settings of the game that runs come from the menus' ones (ud.m_*) when the level is entered:
// Survival changes those only for that moment, so nothing of it is left for a later campaign.
struct SvSavedSettings_t
{
    int32_t volume, level, skill, coop, marker, noexits, monsters, monstersOff, items, inventory, ffire, sharing;
};

static SvSavedSettings_t Sv_MenuSettings(void)
{
    return { ud.m_volume_number, ud.m_level_number, ud.m_player_skill, ud.m_coop, ud.m_marker, ud.m_noexits, ud.m_respawn_monsters,
             ud.m_monsters_off, ud.m_respawn_items, ud.m_respawn_inventory, ud.m_ffire, ud.m_weaponsharing };
}

static void Sv_SetMenuSettings(SvSavedSettings_t const &c)
{
    ud.m_volume_number     = c.volume;
    ud.m_level_number      = c.level;
    ud.m_player_skill      = c.skill;
    ud.m_coop              = c.coop;
    ud.m_marker            = c.marker;
    ud.m_noexits           = c.noexits;
    ud.m_respawn_monsters  = c.monsters;
    ud.m_monsters_off      = c.monstersOff;
    ud.m_respawn_items     = c.items;
    ud.m_respawn_inventory = c.inventory;
    ud.m_ffire             = c.ffire;
    ud.m_weaponsharing     = c.sharing;
}

// Survival is over: the settings of the game are the menus' again.
static void Sv_LeaveMode(void)
{
    g_survivalMode = 0;
    ud.player_skill      = ud.m_player_skill;
    ud.coop              = ud.m_coop;
    ud.marker            = ud.m_marker;
    ud.noexits           = ud.m_noexits;
    ud.respawn_monsters  = ud.m_respawn_monsters;
    ud.monsters_off      = ud.m_monsters_off;
    ud.respawn_items     = ud.m_respawn_items;
    ud.respawn_inventory = ud.m_respawn_inventory;
    ud.ffire             = ud.m_ffire;
    ud.weaponsharing     = ud.m_weaponsharing;
    Sv_ResetState();
    Arena_Reset();
}

// Starts a game with g_survivalOptions. samePlayers: with the players who are in the game now.
void Survival_StartGame(int32_t const samePlayers)
{
    SurvivalOptions_t const &o = g_survivalOptions;
    int32_t const humans = samePlayers ? Sv_HumanCount() : clamp<int32_t>(o.players, 1, SV_MAX_HUMANS);

    DukeMatch_EndForMenu("a Survival game");
    if (g_survivalMode)
        Sv_LeaveMode();
    Sv_ResetState();
    s_level = Sv_ValidLevel(o.level);
    s_difficulty = clamp<int32_t>(o.difficulty, 0, 3);
    s_startWave = clamp<int32_t>(o.startWave, 1, SURVIVAL_WAVES);
    s_seed = s_fixedSeed ? s_fixedSeed : s_seed ^ ((uint32_t)timerGetTicks() * 2654435761u);
    if (s_seed == 0)
        s_seed = 0x6C8E9CF5u;

    SvSavedSettings_t const menuSettings = Sv_MenuSettings();
    // Skill 2 only decides which items the map places: fixed. The map's own enemies stay out;
    // Survival spawns its own. The exits stay open for the game itself: Survival keeps them shut
    // (with "no exits" the nuke button kills its presser). The pickups are shared.
    Sv_SetMenuSettings({ s_level / MAXLEVELS, s_level % MAXLEVELS, 2, 1, 0, 0, 0, 1, 1, 1, o.friendlyFire != 0, 0 });
    boardfilename[0] = 0;
    currentboardfilename[0] = 0;
    // The cheats of a campaign don't come along (as in a Duke Match): nobody could die, and with the
    // monsters off a wave for one player would never end.
    ud.god = ud.noclip = ud.cashman = g_noEnemies = 0;

    if (!samePlayers)
    {
        if (humans > 1)
            G_SetConfiguredSplitScreenPlayerCount(humans);
        G_SetActiveSplitScreenPlayerCount(humans);
    }

    OSD_Printf("SV: starting Survival: %d player(s), E%dL%d, difficulty %d (%s), first wave %d\n", humans, s_level / MAXLEVELS + 1,
               s_level % MAXLEVELS + 1, s_difficulty, s_difficultyNames[s_difficulty], s_startWave);

    ud.skill_voice = -1;
    s_starting = 1;
    g_survivalMode = 1;
    G_NewGame_EnterLevel();
    s_starting = 0;
    Sv_SetMenuSettings(menuSettings);
}

void Survival_OnNewGame(void)
{
    if (!s_starting && g_survivalMode)
    {
        OSD_Printf("SV: a new game ends Survival\n");
        Sv_LeaveMode();
    }
}

void Survival_EndForLoad(void)
{
    if (!g_survivalMode)
        return;
    Sv_LeaveMode();
    OSD_Printf("SV: loading a saved game ends Survival\n");
}

void Survival_EndForMenu(char const *const why)
{
    if (!g_survivalMode)
        return;
    Sv_LeaveMode();
    OSD_Printf("SV: %s ends Survival\n", why);
}

// With one or two humans the map keeps only its single player or co-op starts (on some maps a
// ledge enemies can't reach). Respawns use the DukeMatch starts too: spread over the whole map.
static void Sv_AddDukeMatchSpawns(void)
{
    int32_t const before = g_playerSpawnCnt;

    for (int32_t i = 0; i < MAXSPRITES && g_playerSpawnCnt < MAXPLAYERS; ++i)
    {
        spritetype const *const s = &sprite[i];
        if (s->statnum != STAT_MISC || s->picnum != APLAYER || s->lotag != 0 || (unsigned)s->sectnum >= (unsigned)numsectors
            || !Arena_SectorAllowed(s->sectnum))  // (in a part Survival closed: Castle's green-brick wing)
            continue;

        int32_t duplicate = 0;
        for (int32_t k = 0; k < g_playerSpawnCnt; ++k)
            duplicate |= FindDistance2D(g_playerSpawnPoints[k].xyz.x - s->x, g_playerSpawnPoints[k].xyz.y - s->y) < 512;
        if (duplicate)
            continue;

        playerspawn_t &spawn = g_playerSpawnPoints[g_playerSpawnCnt++];
        spawn.xyz.x = s->x;
        spawn.xyz.y = s->y;
        spawn.xyz.z = s->z;
        spawn.ang = s->ang;
        spawn.sect = s->sectnum;
    }

    if (g_playerSpawnCnt != before)
        SVLOG(1, "added %d DukeMatch starts for respawning\n", g_playerSpawnCnt - before);
}

// Some starts are on ledges enemies can't walk to (Noctis Labyrinthus), or in a part of the map
// the others can't walk to (Piracy): rate each one by how many enemy spawn points can walk there,
// and keep players off the poor ones and in the same part of the map as the best one.
static int32_t s_regionCost[MAXSECTORS];  // the way from each sector to the best start (walking)

// A good player start within 8 m (about the same floor): no enemy is sent there.
static int32_t Sv_NearGoodStart(int32_t const x, int32_t const y, int32_t const z)
{
    for (int32_t i = 0; i < g_playerSpawnCnt && i < MAXPLAYERS; ++i)
    {
        playerspawn_t const &sp = g_playerSpawnPoints[i];
        if (!s_spawnPoor[i] && FindDistance2D(sp.xyz.x - x, sp.xyz.y - y) < 8 * SV_METER && klabs(sp.xyz.z - z) < (4 * SV_METER) << 4)
            return 1;
    }
    return 0;
}

static uint32_t s_sectStarts[MAXSECTORS];  // bit i: walking from this sector leads to start i
static int32_t s_spawnReachOf[MAXPLAYERS];  // spawn points that can walk to each start
static int32_t s_bestSpawnReach;
static int32_t s_bestFlyReach;
static int32_t s_bestSpawnSect = -1;

static int32_t Sv_SpawnReach(int32_t const sectNum, int32_t const x, int32_t const y, int32_t const cls = SV_CLASS_WALK)
{
    vec2_t const pos = { x, y };
    if (!Sv_FlowSearch(sectNum, pos, cls, s_scratchCost, s_scratchNext))
        return 0;

    int32_t reach = 0;
    for (int32_t i = 0; i < s_candCount; ++i)
        reach += !s_cand[i].curated && s_scratchCost[s_cand[i].sect] < SV_UNREACHABLE;
    return reach;
}

// After Sv_SpawnReach from a point: can it walk to the best start, and the best start to it?
static int32_t Sv_InMainRegion(int32_t const sectNum)
{
    if (s_bestSpawnSect < 0 || (unsigned)sectNum >= (unsigned)numsectors)
        return 1;
    return s_regionCost[sectNum] < SV_UNREACHABLE && s_scratchCost[s_bestSpawnSect] < SV_UNREACHABLE;
}

// Few: fewer than 8 for more than a third of the good starts (Duke-Burger has 18, Movie Set 31).
static void Sv_RateBossRoom(void)
{
    int32_t good = 0, few = 0;
    for (int32_t i = 0, count = min<int32_t>(g_playerSpawnCnt, MAXPLAYERS); i < count; ++i)
    {
        playerspawn_t const &spawn = g_playerSpawnPoints[i];
        vec2_t const pos = { spawn.xyz.x, spawn.xyz.y };
        if (s_spawnPoor[i])
            continue;
        int32_t places = 0;
        if (Sv_FlowSearch(spawn.sect, pos, SV_CLASS_BIG, s_scratchCost, s_scratchNext))
            for (int32_t c = 0; c < s_candCount; ++c)
                places += Sv_CandidateFits(s_cand[c], SV_CLASS_BIG) && s_scratchCost[s_cand[c].sect] < SV_UNREACHABLE;
        ++good;
        few += places < 8;
    }
    s_smallBosses = s_level == 0 || s_level == 1 || few * 3 > good;
    SVLOG(1, "big bosses come %s here (few places for them near %d of %d good starts)\n", s_smallBosses ? "as their small selves" : "full size", few, good);
}

static void Sv_RateSpawns(void)
{
    int32_t const count = min<int32_t>(g_playerSpawnCnt, MAXPLAYERS);
    int32_t reach[MAXPLAYERS], flyReach[MAXPLAYERS];
    uint32_t reachedFrom[MAXPLAYERS];  // bit j: start j can walk to start i
    Bmemset(s_sectStarts, 0, sizeof(s_sectStarts));
    for (int32_t i = 0; i < count; ++i)
    {
        playerspawn_t const &spawn = g_playerSpawnPoints[i];
        int32_t const inWater = (unsigned)spawn.sect < (unsigned)numsectors
                                && (sector[spawn.sect].lotag == ST_1_ABOVE_WATER || sector[spawn.sect].lotag == ST_2_UNDERWATER);
        reach[i] = inWater ? 0 : Sv_SpawnReach(spawn.sect, spawn.xyz.x, spawn.xyz.y);
        reachedFrom[i] = 0;
        if (reach[i] > 0)
        {
            for (int32_t j = 0; j < count; ++j)
                if ((unsigned)g_playerSpawnPoints[j].sect < (unsigned)numsectors
                    && s_scratchCost[g_playerSpawnPoints[j].sect] < SV_UNREACHABLE)
                    reachedFrom[i] |= 1u << j;
            for (int32_t sect = 0; sect < numsectors; ++sect)
                if (s_scratchCost[sect] < SV_UNREACHABLE)
                    s_sectStarts[sect] |= 1u << i;
        }
        // Flyers don't take transporters: a room only a transporter leads to is out of their reach.
        flyReach[i] = Sv_SpawnReach(spawn.sect, spawn.xyz.x, spawn.xyz.y, SV_CLASS_FLY);
    }

    // A good start: enough spawn points lead there, walking and flying (flyers don't take
    // transporters: a room only a transporter leads to is out of their reach).
    int32_t bestReach = 0, bestFly = 0;
    for (int32_t i = 0; i < count; ++i)
    {
        bestReach = max(bestReach, reach[i]);
        bestFly = max(bestFly, flyReach[i]);
    }
    uint8_t good[MAXPLAYERS];
    for (int32_t i = 0; i < count; ++i)
    {
        good[i] = reach[i] > 0 && reach[i] * 2 >= bestReach && flyReach[i] * 4 >= bestFly;
        s_spawnReachOf[i] = reach[i];
    }

    // Starts that can walk to each other make one part of the map (water or a drop can split it).
    // Co-op players keep to the part with the most good starts (then the most spawn points
    // reaching it), when it has one for each of them; else (Piracy's water splits it into
    // small parts) any good start will do: enemies go after whoever they can reach.
    int32_t region[MAXPLAYERS];
    for (int32_t i = 0; i < count; ++i)
        region[i] = -1;
    int32_t bestRegion = -1, bestGood = 0, bestTotal = 0, best = -1;
    for (int32_t i = 0; i < count; ++i)
    {
        if (region[i] >= 0 || reach[i] <= 0)
            continue;
        int32_t goodStarts = 0, total = 0, top = -1;
        for (int32_t j = i; j < count; ++j)
        {
            if (region[j] >= 0 || reach[j] <= 0)
                continue;
            if (j != i && !((reachedFrom[i] >> j) & 1 && (reachedFrom[j] >> i) & 1))
                continue;
            region[j] = i;
            total += reach[j];
            if (good[j])
            {
                ++goodStarts;
                if (top < 0 || reach[j] > reach[top])
                    top = j;
            }
        }
        if (top >= 0 && (goodStarts > bestGood || (goodStarts == bestGood && total > bestTotal)))
        {
            bestRegion = i;
            bestGood = goodStarts;
            bestTotal = total;
            best = top;
        }
    }

    int32_t const keepTogether = bestRegion >= 0 && bestGood >= max<int32_t>(2, Sv_HumanCount());
    s_bestSpawnReach = bestReach;
    s_bestFlyReach = bestFly;
    s_bestSpawnSect = -1;
    if (keepTogether)
    {
        playerspawn_t const &b = g_playerSpawnPoints[best];
        vec2_t const pos = { b.xyz.x, b.xyz.y };
        if (Sv_FlowSearch(b.sect, pos, SV_CLASS_WALK, s_regionCost, s_scratchNext))
            s_bestSpawnSect = b.sect;
    }

    int32_t poor = 0;
    for (int32_t i = 0; i < count; ++i)
    {
        playerspawn_t const &spawn = g_playerSpawnPoints[i];
        int32_t const apart = keepTogether && region[i] != bestRegion;
        s_spawnPoor[i] = !good[i] || apart;
        poor += s_spawnPoor[i];
        if (s_spawnPoor[i])
            SVLOG(1, "player start %d (sect %d) is %s: %d of %d spawn points reach it (%d for flyers)\n", i, (int32_t)spawn.sect,
                  reach[i] * 2 < bestReach ? "hard to reach" : flyReach[i] * 4 < bestFly ? "out of flyers' reach" : "cut off from the main part of the map",
                  reach[i], s_candCount, flyReach[i]);
    }
    SVLOG(1, "%d of %d player starts are good (%s)\n", count - poor, count,
          keepTogether ? "all in one part of the map" : "spread over the map");
    int32_t nearStarts = 0;
    for (int32_t i = 0; i < s_candCount; ++i)
        nearStarts += Sv_NearGoodStart(s_cand[i].x, s_cand[i].y, s_cand[i].z);
    SVLOG(2, "%d of %d spawn points lie within 8 m of a good start (not used while a player is down)\n", nearStarts, s_candCount);
    Sv_RateBossRoom();
}

// The way with the most room in front, of 8: a player who comes back does not face a wall.
// keepRoom: the default way stays when it has that much room (team mates face the same way).
// Players don't count as walls.
static int32_t Sv_OpenAngle(vec3_t const &pos, int32_t const sectNum, int32_t const defaultAng, int32_t const keepRoom = 0)
{
    if ((unsigned)sectNum >= (unsigned)numsectors)
        return defaultAng;

    vec3_t const eye = { pos.x, pos.y, max<int32_t>(pos.z - (32 << 8), sector[sectNum].ceilingz + (4 << 8)) };
    int32_t bestAng = defaultAng, bestDist = -1;
    int32_t playerCstat[MAXPLAYERS];
    for (int32_t p = 0; p < MAXPLAYERS; ++p)
    {
        int32_t const i = g_player[p].ps ? g_player[p].ps->i : -1;
        playerCstat[p] = (unsigned)i < MAXSPRITES && sprite[i].statnum == STAT_PLAYER ? sprite[i].cstat : -1;
        if (playerCstat[p] >= 0)
            sprite[i].cstat &= ~256;
    }
    for (int32_t k = 0; k < 8; ++k)
    {
        int32_t const ang = (defaultAng + k * 256) & 2047;
        // Room straight ahead and 30 degrees to each side: the shortest of the three counts (a
        // narrow gap in a wall is not open space).
        int32_t room = INT32_MAX;
        for (int32_t side = -1; side <= 1; ++side)
        {
            int32_t const rayAng = (ang + side * 170) & 2047;
            hitdata_t hit;
            hitscan(&eye, sectNum, sintable[(rayAng + 512) & 2047], sintable[rayAng], 0, &hit, CLIPMASK1);
            room = min(room, FindDistance2D(hit.x - eye.x, hit.y - eye.y));
        }
        if (k == 0 && keepRoom > 0 && room >= keepRoom)
            break;
        // The start's own way wins ties (a little room is plenty).
        int32_t const dist = min(room, 16 * SV_METER) + (k == 0 ? 2 * SV_METER : 0);
        if (dist > bestDist)
        {
            bestDist = dist;
            bestAng = ang;
        }
    }
    for (int32_t p = 0; p < MAXPLAYERS; ++p)
    {
        if (playerCstat[p] >= 0)
            sprite[g_player[p].ps->i].cstat |= playerCstat[p] & 256;
    }
    return bestAng;
}

static void Sv_MovePlayerTo(int32_t const playerNum, vec3_t const &where, int32_t const sectNum, int32_t const ang)
{
    DukePlayer_t *const ps = g_player[playerNum].ps;

    ps->pos = where;
    ps->opos = ps->pos;
    ps->bobpos = *(vec2_t const *)&ps->pos;
    ps->q16ang = fix16_from_int(ang);
    ps->oq16ang = ps->q16ang;
    ps->cursectnum = sectNum;
    actor[ps->i].bpos = ps->pos;

    // As P_ResetPlayer does: the sprite at the start's own height, the view settles next tic.
    vec3_t const pos = ps->pos;
    setsprite(ps->i, &pos);
    sprite[ps->i].ang = ang;
    actor[ps->i].bpos = pos;
}

static void Sv_MovePlayerToSpawn(int32_t const playerNum, int32_t const spawnNum)
{
    playerspawn_t const &spawn = g_playerSpawnPoints[spawnNum];
    Sv_MovePlayerTo(playerNum, spawn.xyz, spawn.sect, s_spawnAng[playerNum] >= 0 ? s_spawnAng[playerNum] : spawn.ang);
}

// No placed team mate within 1.5 m.
static int32_t Sv_ClearOfTeam(vec2_t const p, uint32_t const placed, int32_t const self, int32_t const minDist = 3 * SV_METER / 2)
{
    for (int32_t q = 0; q < SV_MAX_HUMANS; ++q)
        if (q != self && ((placed >> q) & 1) && FindDistance2D(g_player[q].ps->pos.x - p.x, g_player[q].ps->pos.y - p.y) < minDist)
            return 0;
    return 1;
}

// A spot 1.5-2.5 m beside a point (a start, a team mate): the same floor, room around, nothing
// in between. base.z: where a player's z would be there (as a start's).
// tight: a small ledge with no room for that: 1-1.25 m from the point and from team mates.
static int32_t Sv_BesidePoint(vec3_t const base, int32_t const baseSect, int32_t const baseAng, uint32_t const placed, int32_t const self,
                              vec3_t *const pPos, int16_t *const pSect, int32_t *const pAng, int32_t const tight = 0)
{
    if ((unsigned)baseSect >= (unsigned)numsectors)
        return 0;
    int32_t const baseFloor = getflorzofslope(baseSect, base.x, base.y);
    int32_t const openAng = Sv_OpenAngle(base, baseSect, baseAng, 4 * SV_METER);
    int32_t why[6] = {};  // (log: what ruled the points out)

    static int32_t const radii[3] = { 2 * SV_METER, 5 * SV_METER / 2, 3 * SV_METER / 2 };
    static int32_t const tightRadii[3] = { 5 * SV_METER / 4, SV_METER, 5 * SV_METER / 4 };
    for (int32_t const r : tight ? tightRadii : radii)
    {
        for (int32_t k = 0; k < 8; ++k)
        {
            int32_t const ang = (openAng + 512 + k * 256) & 2047;  // to the side first: not in front
            vec2_t const p = { base.x + mulscale14(r, sintable[(ang + 512) & 2047]), base.y + mulscale14(r, sintable[ang & 2047]) };
            int16_t sect = baseSect;
            updatesector(p.x, p.y, &sect);
            if (sect < 0 || sector[sect].lotag == ST_1_ABOVE_WATER || sector[sect].lotag == ST_2_UNDERWATER || s_hazard[sect]
                || !Arena_SectorAllowed(sect))
            {
                ++why[0];
                continue;
            }
            int32_t const floorZ = getflorzofslope(sect, p.x, p.y);
            if (klabs(floorZ - baseFloor) > (8 << 8) || getceilzofslope(sect, p.x, p.y) > floorZ - (48 << 8))
            {
                ++why[1];
                continue;
            }
            if (!Sv_RoomAt(SV_CLASS_WALK, sect, p) || !Sv_SpotFree(sect, p, 256))
            {
                ++why[2];
                continue;
            }
            if (!Sv_ClearOfTeam(p, placed, self, tight ? SV_METER : 3 * SV_METER / 2))
            {
                ++why[3];
                continue;
            }
            if (!cansee(base.x, base.y, baseFloor - (24 << 8), baseSect, p.x, p.y, floorZ - (24 << 8), sect))
            {
                ++why[4];
                continue;
            }
            int32_t blocked = 0;
            for (int32_t SPRITES_OF_SECT(sect, j))
                if ((sprite[j].cstat & 1) && sprite[j].statnum != STAT_PLAYER && FindDistance2D(sprite[j].x - p.x, sprite[j].y - p.y) < 384)
                    blocked = 1;
            if (blocked)
            {
                ++why[5];
                continue;
            }

            *pPos = { p.x, p.y, base.z + floorZ - baseFloor };
            *pSect = sect;
            *pAng = Sv_OpenAngle(*pPos, sect, baseAng, 4 * SV_METER);
            return 1;
        }
    }
    SVLOG(3, "no spot beside sect %d: %d water or hazard, %d another floor or low ceiling, %d no room, %d a team mate, %d out of sight, %d a sprite\n",
          baseSect, why[0], why[1], why[2], why[3], why[4], why[5]);
    return 0;
}

static int32_t Sv_BesideStart(int32_t const spawnNum, uint32_t const placed, int32_t const self, vec3_t *const pPos, int16_t *const pSect,
                              int32_t *const pAng)
{
    playerspawn_t const &sp = g_playerSpawnPoints[spawnNum];
    return Sv_BesidePoint(sp.xyz, sp.sect, sp.ang, placed, self, pPos, pSect, pAng);
}

static uint8_t s_respawnFree[MAXPLAYERS];  // this respawn is a free one (a wave ended, or a death between waves)

// Between waves a player who comes back for free comes back beside a living team mate, not at a
// start somewhere else on the map.
int32_t Survival_RespawnBesideTeam(int32_t const playerNum, vec3_t *const pPos, int16_t *const pSect, int32_t *const pAng)
{
    if (!g_survivalMode || (unsigned)playerNum >= SV_MAX_HUMANS || !s_respawnFree[playerNum])
        return 0;
    s_respawnFree[playerNum] = 0;
    if (s_state != SV_STATE_REST && s_state != SV_STATE_PREGAME)
        return 0;

    uint32_t placed = 0;
    for (int32_t q = 0; q < SV_MAX_HUMANS; ++q)
        if (q != playerNum && Sv_PlayerAlive(q))
            placed |= 1u << q;
    // A start's z above its floor: where a player's z goes at a spot beside a team mate.
    playerspawn_t const &first = g_playerSpawnPoints[0];
    int32_t const startHeight = g_playerSpawnCnt > 0 && (unsigned)first.sect < (unsigned)numsectors
                                ? first.xyz.z - getflorzofslope(first.sect, first.xyz.x, first.xyz.y) : 0;
    for (int32_t q = 0; q < SV_MAX_HUMANS; ++q)
    {
        if (!((placed >> q) & 1))
            continue;
        DukePlayer_t const *const ps = g_player[q].ps;
        int32_t const sect = sprite[ps->i].sectnum;
        if ((unsigned)sect >= (unsigned)numsectors || sector[sect].lotag == ST_2_UNDERWATER || sector[sect].lotag == ST_1_ABOVE_WATER)
            continue;
        vec3_t const base = { ps->pos.x, ps->pos.y, getflorzofslope(sect, ps->pos.x, ps->pos.y) + startHeight };
        if (Sv_BesidePoint(base, sect, fix16_to_int(ps->q16ang) & 2047, placed, playerNum, pPos, pSect, pAng))
        {
            SVLOG(1, "player %d comes back beside player %d (between waves)\n", playerNum + 1, q + 1);
            return 1;
        }
    }
    int32_t alive = 0;
    for (int32_t q = 0; q < SV_MAX_HUMANS; ++q)
        alive += (placed >> q) & 1;
    SVLOG(1, "player %d: no room beside a team mate (%d alive), comes back at a start\n", playerNum + 1, alive);
    return 0;
}

static void Sv_MovePlayersOffPoorStarts(void);

// Co-op players start together: on the good start with the most good starts within 30 m of
// way, and the good starts nearest it; with none free, beside one of them. joining: only this
// player is placed (-1: all of them).
static void Sv_PlaceTeam(int32_t const joining)
{
    int32_t const count = min<int32_t>(g_playerSpawnCnt, MAXPLAYERS);
    if (count <= 0)
        return;

    static int32_t way[MAXPLAYERS][MAXPLAYERS];  // from start a to start b, walking
    int32_t anchor = -1, anchorNear = -1;
    for (int32_t a = 0; a < count; ++a)
    {
        for (int32_t b = 0; b < count; ++b)
            way[a][b] = SV_UNREACHABLE;
        playerspawn_t const &sa = g_playerSpawnPoints[a];
        vec2_t const pos = { sa.xyz.x, sa.xyz.y };
        if (s_spawnPoor[a] || (unsigned)sa.sect >= (unsigned)numsectors || !Sv_FlowSearch(sa.sect, pos, SV_CLASS_WALK, s_scratchCost, s_scratchNext))
            continue;
        int32_t nearStarts = 0;
        for (int32_t b = 0; b < count; ++b)
        {
            playerspawn_t const &sb = g_playerSpawnPoints[b];
            if ((unsigned)sb.sect >= (unsigned)numsectors || s_scratchCost[sb.sect] >= SV_UNREACHABLE)
                continue;
            way[a][b] = max<int32_t>(s_scratchCost[sb.sect], FindDistance2D(sb.xyz.x - sa.xyz.x, sb.xyz.y - sa.xyz.y));
            nearStarts += !s_spawnPoor[b] && way[a][b] <= 30 * SV_METER;
        }
        if (nearStarts > anchorNear || (nearStarts == anchorNear && s_spawnReachOf[a] > s_spawnReachOf[anchor]))
        {
            anchor = a;
            anchorNear = nearStarts;
        }
    }
    if (anchor < 0)
    {
        Sv_MovePlayersOffPoorStarts();
        return;
    }

    // A player joining a team: around the good start nearest to it.
    for (int32_t q = 0; q < SV_MAX_HUMANS && joining >= 0; ++q)
    {
        if (q == joining || !Sv_PlayerAlive(q))
            continue;
        DukePlayer_t const *const qs = g_player[q].ps;
        int32_t bestDist = INT32_MAX;
        for (int32_t a = 0; a < count; ++a)
        {
            if (s_spawnPoor[a] || way[a][a] >= SV_UNREACHABLE)
                continue;
            int32_t const d = FindDistance2D(g_playerSpawnPoints[a].xyz.x - qs->pos.x, g_playerSpawnPoints[a].xyz.y - qs->pos.y);
            if (d < bestDist)
            {
                bestDist = d;
                anchor = a;
            }
        }
        break;
    }

    // The good starts near the anchor, nearest first; the close ones (8 m of way, at about the
    // same height) first of all.
    int32_t order[MAXPLAYERS], orderCount = 0, closeCount = 0;
    int32_t const anchorZ = g_playerSpawnPoints[anchor].xyz.z;
    for (int32_t b = 0; b < count; ++b)
    {
        if (s_spawnPoor[b] || way[anchor][b] > 30 * SV_METER)
            continue;
        int32_t k = orderCount++;
        for (; k > 0 && way[anchor][order[k - 1]] > way[anchor][b]; --k)
            order[k] = order[k - 1];
        order[k] = b;
    }
    for (int32_t k = 0; k < orderCount; ++k)
        if (way[anchor][order[k]] <= 8 * SV_METER && klabs(g_playerSpawnPoints[order[k]].xyz.z - anchorZ) <= (4 * SV_METER) << 4)
        {
            int32_t const b = order[k];
            for (int32_t j = k; j > closeCount; --j)
                order[j] = order[j - 1];
            order[closeCount++] = b;
        }

    uint32_t placed = 0;
    for (int32_t q = 0; q < SV_MAX_HUMANS && joining >= 0; ++q)
        if (q != joining && Sv_PlayerAlive(q))
            placed |= 1u << q;

    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
    {
        if (!Sv_PlayerAlive(p) || (joining >= 0 && p != joining))
            continue;
        // A free close start, else beside a close one, else a free start farther away (30 m),
        // else beside one of those.
        int32_t done = 0;
        for (int32_t pass = 0; pass < 2 && !done; ++pass)
        {
            int32_t const from = pass ? closeCount : 0, to = pass ? orderCount : closeCount;
            for (int32_t k = from; k < to && !done; ++k)
            {
                playerspawn_t const &sp = g_playerSpawnPoints[order[k]];
                vec2_t const pos = { sp.xyz.x, sp.xyz.y };
                if (!Sv_ClearOfTeam(pos, placed, p))
                    continue;
                // The start's own way, unless a wall is right in front.
                s_spawnAng[p] = Sv_OpenAngle(sp.xyz, sp.sect, sp.ang, 4 * SV_METER);
                Sv_MovePlayerToSpawn(p, order[k]);
                s_spawnAng[p] = -1;
                SVLOG(1, "player %d starts at start %d (sect %d)\n", p + 1, order[k], (int32_t)sp.sect);
                done = 1;
            }
            for (int32_t k = from; k < to && !done; ++k)
            {
                vec3_t pos;
                int16_t sect;
                int32_t ang;
                if (!Sv_BesideStart(order[k], placed, p, &pos, &sect, &ang))
                    continue;
                Sv_MovePlayerTo(p, pos, sect, ang);
                SVLOG(1, "player %d starts beside start %d (sect %d): no free start close to the team\n", p + 1, order[k], (int32_t)sect);
                done = 1;
            }
            // Else beside a team mate already placed (on the same floor), closer together on a
            // small ledge, before a start farther away (another floor of a tall map).
            for (int32_t t = 0; t < 2 * SV_MAX_HUMANS && pass == 0 && !done; ++t)
            {
                int32_t const q = t % SV_MAX_HUMANS, tight = t >= SV_MAX_HUMANS;
                if (!((placed >> q) & 1) || q == p)
                    continue;
                DukePlayer_t const *const qs = g_player[q].ps;
                int32_t const qSect = sprite[qs->i].sectnum;
                if ((unsigned)qSect >= (unsigned)numsectors || sector[qSect].lotag == ST_2_UNDERWATER || sector[qSect].lotag == ST_1_ABOVE_WATER)
                    continue;
                playerspawn_t const &first = g_playerSpawnPoints[anchor];
                int32_t const startHeight = first.xyz.z - getflorzofslope(first.sect, first.xyz.x, first.xyz.y);
                vec3_t const base = { qs->pos.x, qs->pos.y, getflorzofslope(qSect, qs->pos.x, qs->pos.y) + startHeight };
                vec3_t pos;
                int16_t sect;
                int32_t ang;
                if (!Sv_BesidePoint(base, qSect, fix16_to_int(qs->q16ang) & 2047, placed, p, &pos, &sect, &ang, tight))
                    continue;
                Sv_MovePlayerTo(p, pos, sect, ang);
                SVLOG(1, "player %d starts beside player %d (sect %d): no free start close to the team\n", p + 1, q + 1, (int32_t)sect);
                done = 1;
            }
        }
        if (!done)
            SVLOG(1, "player %d: no room near the team, stays where they are\n", p + 1);
        placed |= 1u << p;
    }

    int32_t lo = INT32_MAX, hi = 0;
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
        for (int32_t q = p + 1; q < SV_MAX_HUMANS; ++q)
            if (Sv_PlayerAlive(p) && Sv_PlayerAlive(q))
            {
                // (Feet to feet: a player who did not move has a view height above their feet that
                // the ones just placed don't have yet. FindDistance3D brings the height to xy units.)
                spritetype const *const ps1 = &sprite[g_player[p].ps->i], *const ps2 = &sprite[g_player[q].ps->i];
                int32_t const d = FindDistance3D(ps1->x - ps2->x, ps1->y - ps2->y, ps1->z - ps2->z);
                lo = min(lo, d);
                hi = max(hi, d);
            }
    if (hi > 0)
        SVLOG(1, "players start %.1f-%.1f m apart (around start %d)\n", lo / (double)SV_METER, hi / (double)SV_METER, anchor);
}

// At the start: a player on a start enemies can't reach, cut off from the others, or on top of
// a team mate (the map has one co-op start), moves to a good start near the others.
static void Sv_MovePlayersOffPoorStarts(void)
{
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
    {
        if (!Sv_PlayerAlive(p))
            continue;

        DukePlayer_t const *const ps = g_player[p].ps;
        int32_t const sectNum = sprite[ps->i].sectnum;
        int32_t const reach = Sv_SpawnReach(sectNum, ps->pos.x, ps->pos.y);
        int32_t const apart = !Sv_InMainRegion(sectNum);
        int32_t const noFlyers = Sv_SpawnReach(sectNum, ps->pos.x, ps->pos.y, SV_CLASS_FLY) * 4 < s_bestFlyReach;
        int32_t overlap = 0;
        for (int32_t q = 0; q < p; ++q)
            overlap |= Sv_PlayerAlive(q)
                       && FindDistance2D(g_player[q].ps->pos.x - ps->pos.x, g_player[q].ps->pos.y - ps->pos.y) < 3 * SV_METER;
        if (reach * 2 >= s_bestSpawnReach && !apart && !noFlyers && !overlap)
            continue;

        int32_t const spawnNum = Survival_PickPlayerSpawn(p);
        if (spawnNum < 0 || s_spawnPoor[spawnNum])
            continue;

        SVLOG(1, "player %d starts %s: moved to start %d\n", p + 1,
              overlap ? "on a team mate" : apart ? (Sv_HumanCount() > 1 ? "cut off from the others" : "cut off from most of the map")
              : noFlyers ? "where flyers can't reach" : "where enemies can't reach",
              spawnNum);
        Sv_MovePlayerToSpawn(p, spawnNum);
    }
}

// Swinging doors stand open the whole game: a crowd pushing on a closed one keeps it shut.
static int32_t s_doorsHeldOpen;

static void Sv_OpenSwingingDoors(void)
{
    s_doorsHeldOpen = 0;
    int32_t const spriteNum = g_player[0].ps ? g_player[0].ps->i : -1;
    for (int32_t i = 0; i < numsectors; ++i)
        if (sector[i].lotag == ST_23_SWINGING_DOOR)  // closed, not locked
            G_OperateSectors(i, spriteNum);
    // (One door can turn several sectors: count them afterwards.)
    int32_t opened = 0;
    for (int32_t i = 0; i < numsectors; ++i)
        opened += (sector[i].lotag & 0x7fff) == ST_23_SWINGING_DOOR && (sector[i].lotag & 0x8000);
    s_doorsHeldOpen = 1;
    if (opened)
        SVLOG(1, "%d swinging door sector(s) open for the whole game\n", opened);
}

// Pickups Survival adds, so every map has every weapon and every ammo type. Survival keeps the
// map's own pickups (those for multiplayer only with two or more players) and brings back every one
// taken when a wave ends; these are more of the same. Each one is put on the floor at (x, y) in its
// sector before the level spawns anything (premap.cpp, after the arena patch), so the game treats it
// as one of the map's own. A board that does not match its sector and wall counts gets none.
struct SvMapItemBoard_t
{
    int16_t level, numSectors, numWalls;
};

static SvMapItemBoard_t const s_mapItemBoards[] = {
    { 0, 325, 1975 }, { 1, 278, 1759 }, { 132, 209, 1399 }, { 135, 359, 2454 }, { 193, 385, 2468 },
};

struct SvMapItem_t
{
    int16_t level, tile, sect;
    int32_t x, y;
};

static SvMapItem_t const s_mapItems[] = {
    // Hollywood Holocaust: only the pistol, the shotgun and pipebombs lie where players get.
    { 0, 22, 205, 7680, 49318 },  // chaingun
    { 0, 23, 255, 10636, 45996 },  // missile launcher
    { 0, 24, 133, 21785, 43520 },  // freezethrower
    { 0, 25, 128, 27033, 46748 },  // shrinker
    { 0, 27, 300, 24256, 43072 },  // laser tripbomb
    { 0, 29, 179, 1696, 45363 },  // devastator
    { 0, 41, 310, 29388, 41280 },  // chaingun ammo
    { 0, 37, 72, 22016, 46105 },  // freezer ammo
    { 0, 42, 207, 9216, 50560 },  // devastator ammo
    { 0, 46, 151, 17107, 60236 },  // shrinker ammo
    { 0, 44, 305, 7539, 41312 },  // missiles
    { 0, 45, 302, 20768, 56448 },  // expander ammo
    { 0, 41, 52, 25376, 48911 },  // chaingun ammo
    { 0, 47, 260, 16518, 46140 },  // pipebombs
    { 0, 44, 73, 26112, 43008 },  // missiles
    // Red Light District: a pistol, a shotgun and a missile launcher are all players get to.
    { 1, 22, 77, -10752, 33280 },  // chaingun
    { 1, 44, 39, -3072, 8192 },  // missiles
    { 1, 24, 174, 2304, 20160 },  // freezethrower
    { 1, 25, 239, 7577, 31488 },  // shrinker
    { 1, 29, 205, -11827, 7616 },  // devastator
    { 1, 27, 179, -7251, 34675 },  // laser tripbomb
    { 1, 53, 139, -10406, 29235 },  // medkit
    { 1, 37, 155, -17472, 31129 },  // freezer ammo
    { 1, 42, 121, 537, 31232 },  // devastator ammo
    { 1, 46, 106, -10982, 35328 },  // shrinker ammo
    { 1, 45, 244, -4630, 4864 },  // expander ammo
    { 1, 47, 19, -5376, 2073 },  // pipebombs
    // Movie Set.
    { 132, 23, 160, 42547, 6912 },  // missile launcher
    { 132, 24, 207, 37120, 9241 },  // freezethrower
    { 132, 25, 172, 34406, 14796 },  // shrinker
    { 132, 27, 155, 25315, 8320 },  // laser tripbomb
    { 132, 54, 75, 31347, 435 },  // armor
    { 132, 37, 153, 24195, 14848 },  // freezer ammo
    { 132, 45, 171, 32678, 10124 },  // expander ammo
    { 132, 49, 206, 40448, 16902 },  // shotgun shells
    // Hotel Hell.
    { 135, 24, 170, 39308, -37504 },  // freezethrower
    { 135, 25, 123, 48243, -36608 },  // shrinker
    { 135, 45, 167, 51520, -50432 },  // expander ammo
    { 135, 40, 161, 41952, -58720 },  // pistol ammo
    // Duke-Burger.
    { 193, 23, 330, 35737, 45056 },  // missile launcher
    { 193, 29, 286, 41830, 36544 },  // devastator
    { 193, 25, 121, 40704, 14950 },  // shrinker
    { 193, 21, 292, 26355, 32224 },  // pistol
    { 193, 53, 223, 34176, 37299 },  // medkit
    { 193, 41, 287, 30694, 33254 },  // chaingun ammo
    { 193, 44, 128, 34304, 9932 },  // missiles
    { 193, 41, 67, 40908, 10675 },  // chaingun ammo
};

void Survival_AddMapItems(void)
{
    if (!g_survivalMode)
        return;

    int32_t const level = SV_LEVEL_ID;
    int32_t boardOk = 0, added = 0, skipped = 0;
    for (SvMapItemBoard_t const &b : s_mapItemBoards)
        boardOk |= b.level == level && b.numSectors == numsectors && b.numWalls == numwalls;

    for (SvMapItem_t const &e : s_mapItems)
    {
        if (e.level != level)
            continue;
        int32_t const i = boardOk && (unsigned)e.sect < (unsigned)numsectors && inside(e.x, e.y, e.sect) == 1 ? insertsprite(e.sect, 0) : -1;
        if (i < 0)
        {
            ++skipped;
            continue;
        }
        spritetype *const s = &sprite[i];
        int16_t const sect = s->sectnum, stat = s->statnum;
        Bmemset(s, 0, sizeof(spritetype));
        s->sectnum = sect;
        s->statnum = stat;
        s->picnum = e.tile;
        s->x = e.x;
        s->y = e.y;
        s->z = getflorzofslope(e.sect, e.x, e.y);
        s->owner = -1;
        s->xrepeat = s->yrepeat = 32;
        ++added;
    }
    if (added || skipped)
        OSD_Printf("SV: level %d: %d pickups added, %d skipped%s\n", level, added, skipped, boardOk ? "" : " (the board is not the one the list is for)");
}

int32_t Survival_KeepDoorOpen(int32_t const sectNum)
{
    return g_survivalMode && s_doorsHeldOpen && (unsigned)sectNum < (unsigned)numsectors
           && (sector[sectNum].lotag & 0x3fff) == ST_23_SWINGING_DOOR && (sector[sectNum].lotag & 0x8000);
}

// The map's ways to end the level, all of them dead in Survival (log only): nuke buttons (palette:
// a secret exit; P_CheckSectors), exit sectors (lotag 65535 now, 65534 after a few seconds;
// P_CheckSectors) and end-level switches (lotag 65535; P_ActivateSwitch). A boss's death (endofgame)
// does not end it either (gameexec.cpp).
static void Sv_LogLevelExits(void)
{
    char line[512];
    int32_t len = 0, found = 0;
    auto add = [&](char const *const what, int32_t const sectNum, int32_t const pal) {
        if (len < (int32_t)sizeof(line) - 80)
            len += Bsnprintf(line + len, sizeof(line) - len, "%s%s in sect %d%s%s", found ? ", " : "", what, sectNum,
                             pal ? " (secret)" : "", Arena_SectorAllowed(sectNum) ? "" : " (outside the arena)");
        ++found;
    };
    line[0] = '\0';
    for (int32_t i = 0; i < MAXSPRITES; ++i)
    {
        spritetype const &s = sprite[i];
        if (s.statnum == MAXSTATUS)
            continue;
        if (s.picnum >= NUKEBUTTON && s.picnum <= NUKEBUTTON + 3)
            add("nuke button", s.sectnum, s.pal);
        else if ((uint16_t)s.lotag == UINT16_MAX && s.picnum != SECTOREFFECTOR)
            add("end-level switch", s.sectnum, 0);
    }
    for (int32_t i = 0; i < numwalls; ++i)
        if ((uint16_t)wall[i].lotag == UINT16_MAX)
            add("end-level switch", sectorofwall(i), 0);
    for (int32_t i = 0; i < numsectors; ++i)
        if ((uint16_t)sector[i].lotag == UINT16_MAX || (uint16_t)sector[i].lotag == UINT16_MAX - 1)
            add("exit sector", i, 0);
    SVLOG(1, "level exits (they do nothing in Survival): %s\n", found ? line : "none");
}

void Survival_OnLevelEntered(void)
{
    if (!g_survivalMode)
        return;

    Sv_ResetState();
    s_level = SV_LEVEL_ID;
    s_state = SV_STATE_PREGAME;
    s_wave = s_startWave - 1;
    for (auto const &bad : s_bigBossBadSect)
        if (bad.level == s_level)
            Sv_AddBigStuckSect(bad.sect);
    Sv_LoadEmperorField();
    Sv_FindScriptParts();

    Sv_AddDukeMatchSpawns();
    Sv_BuildNavData();
    Sv_RefreshBlockers(1);
    Sv_OpenSwingingDoors();
    Sv_FindDropPockets();
    Sv_FindTightSectors();
    Sv_FindDecks();
    Sv_FindPinches();  // (Sv_WalkStep: after the tight sectors and the blockers)
    Bmemset(s_walkOut, 1, sizeof(s_walkOut));  // (until Sv_BuildPlayable)
    Sv_BuildCandidates();
    Sv_RateSpawns();
    Sv_CheckCuratedSpots();
    Sv_BuildPlayable();
    int32_t pits = 0;
    for (int32_t i = 0; i < s_candCount; ++i)
        if (!s_walkOut[s_cand[i].sect])
        {
            ++pits;
            SVLOG(2, "spawn point %d (sect %d%s): no way out for a walker alone\n", i, (int32_t)s_cand[i].sect, s_cand[i].curated ? ", the map's own" : "");
        }
    SVLOG(1, "%d of %d spawn points are not for walkers: no way out of there for one alone\n", pits, s_candCount);
    for (int32_t p = 0; p < MAXPLAYERS; ++p)
        s_spawnAng[p] = -1;
    if (Sv_HumanCount() >= 2)
        Sv_PlaceTeam(-1);
    else
        Sv_MovePlayersOffPoorStarts();
    for (int32_t p = 0; p < MAXPLAYERS; ++p)
        s_spawnAng[p] = -1;

    char line2[40];
    Bsnprintf(line2, sizeof(line2), "%s - GET READY", s_difficultyHud[s_difficulty]);
    Sv_Banner("SURVIVAL", line2, 3);
    char rules[40];
    Bsnprintf(rules, sizeof(rules), "%d SHARED LIVES", s_lives);
    Sv_Banner(rules, "EXTRA LIFE EVERY 3 WAVES", 3);
    // Friendly fire: Survival's own setting (off unless turned on), not the co-op one.
    if (ud.ffire && Sv_HumanCount() > 1)
        Sv_Banner("FRIENDLY FIRE ON", "TEAMMATES CAN HURT EACH OTHER", 3);
    SVLOG(1, "friendly fire %s\n", ud.ffire ? "on" : "off");
    OSD_Printf("SV: level %d entered: %d sectors, %d walls, %d spawn candidates, %d player spawns\n", s_level, numsectors, numwalls,
               s_candCount, g_playerSpawnCnt);
    Sv_LogLevelExits();
}

// sv_killall: every enemy is hit every tic for a second; whatever still stands then (a drone that
// ignores the hit) is taken off and counted as killed.
static void Sv_UpdateKillAll(void)
{
    if (!s_killAllUntil)
        return;

    for (int32_t i = 0; i < s_enemyCount; ++i)
    {
        int32_t const spriteNum = s_enemy[i].sprite;
        int32_t spare = 0;
        for (int32_t k = 0; k < s_killAllSpareCount; ++k)
            spare |= s_killAllSpare[k] == spriteNum;
        if (spare)
            continue;
        if (s_tic < s_killAllUntil)
        {
            if (sprite[spriteNum].extra > 0 && actor[spriteNum].htextra <= 0)
            {
                // Its own hit: no player's kill (they count under OTHER).
                actor[spriteNum].htpicnum = SHOTSPARK1;
                actor[spriteNum].htextra = 32000;
                actor[spriteNum].htowner = spriteNum;
                actor[spriteNum].htang = sprite[spriteNum].ang;
            }
        }
        else
        {
            SVLOG(1, "sv_killall: %s (sprite %d) taken off\n", s_kinds[s_enemy[i].kind].name, spriteNum);
            A_DeleteSprite(spriteNum);
        }
    }

    if (s_tic >= s_killAllUntil)
        s_killAllUntil = 0;
}

// Any player in the game can cut the break between waves short (R3 on a controller, Enter on the
// keyboard: net.cpp), from a second after "WAVE n CLEARED" until the last seconds: what is on the
// screen goes, and the wave starts 5 seconds later, with the usual countdown ("WAVE 4 IN 5" with its
// boss or name; with 2 or more players "PLAYER 2 SKIPS THE WAIT" takes its first 2 seconds).
// Presses are counted as they come (a quick tap between two tics counts too).
void Survival_SkipRestButton(int32_t const playerNum, int32_t const held)
{
    if ((unsigned)playerNum >= MAXPLAYERS)
        return;
    if (held && !s_skipHeld[playerNum] && g_survivalMode && !ud.pause_on)
        s_skipPressed[playerNum] = 1;
    s_skipHeld[playerNum] = held != 0;
}

static int32_t Sv_RestSkippable(void)
{
    // From the tic after the first look-ahead for the next big boss's spot (Survival_Tick).
    return s_state == SV_STATE_REST && s_stateTics > SV_SKIP_FROM_SECONDS * SV_TICS
           && SV_REST_SECONDS * SV_TICS - s_stateTics > (SV_SKIP_COUNTDOWN + 1) * SV_TICS && s_tic - s_stateTics != s_skippedRest;
}

static void Sv_CheckRestSkip(void)
{
    int32_t who = -1;
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
        if (s_skipPressed[p] && who < 0 && Sv_PlayerValid(p) && !s_parked[p])
            who = p;
    Bmemset(s_skipPressed, 0, sizeof(s_skipPressed));
    if (who < 0 || !Sv_RestSkippable())
        return;

    // What is still on screen ("WAVE 3 CLEARED", or anything waiting after it) goes: the countdown
    // is the same however soon the wait is skipped.
    s_bannerUntil = min<int32_t>(s_bannerUntil, s_tic);
    s_bannerQueued = 0;

    if (Sv_HumanCount() > 1)
    {
        char line1[40];
        Bsnprintf(line1, sizeof(line1), "PLAYER %d SKIPS THE WAIT", who + 1);
        Sv_Banner(line1, nullptr, 2);
    }
    int32_t const left = min<int32_t>(SV_REST_SECONDS * SV_TICS - s_stateTics, SV_SKIP_COUNTDOWN * SV_TICS);
    s_stateTics = SV_REST_SECONDS * SV_TICS - left;
    s_skippedRest = s_tic - s_stateTics;
    OSD_Printf("SV: player %d skips the wait: wave %d in %d s\n", who + 1, s_wave + 1, (left + SV_TICS - 1) / SV_TICS);
}

// The kill streaks (after this tic's kills): the number on screen counts up a step a tic, bigger
// steps when far behind (eight kills at once: a quarter second), and goes SV_STREAK_SECONDS +
// SV_STREAK_LINGER_SECONDS after the last kill.
static void Sv_UpdateStreaks(void)
{
    for (int32_t p = 0; p < MAXPLAYERS; ++p)
    {
        if (s_tic - s_streakTic[p] > (SV_STREAK_SECONDS + SV_STREAK_LINGER_SECONDS) * SV_TICS)
            s_streakKills[p] = s_streakShown[p] = 0;
        else if (s_streakShown[p] < s_streakKills[p])
        {
            s_streakShown[p] += 1 + (s_streakKills[p] - s_streakShown[p]) / 8;
            s_streakStepTic[p] = s_tic;
        }
    }
}

static void Sv_Tick(void)
{
    ++s_tic;
    ++s_stateTics;
    s_cornerBudget = 6;

    if (s_tic % SV_TICS == 0)
        Sv_AdoptStrays();
    Sv_UpdatePlayers();
    Sv_UpdateFlowFields();
    Sv_UpdateWaitFields();
    Sv_UpdateKillAll();
    Sv_UpdateEnemies();
    Sv_UpdateStreaks();
    Sv_UpdateExtraLife();
    Sv_UpdateEnemyNear();
    Sv_UpdateBanner();
    Sv_UpdateSpotSight();
    Sv_CheckRestSkip();

    switch (s_state)
    {
        case SV_STATE_PREGAME:
        case SV_STATE_REST:
        {
            int32_t const length = (s_state == SV_STATE_PREGAME ? SV_PREGAME_SECONDS : SV_REST_SECONDS) * SV_TICS;
            int32_t const left = length - s_stateTics;
            // A tick for each of the last 3 seconds.
            if (left > 0 && left <= 3 * SV_TICS && left % SV_TICS == 0)
                S_PlaySound(s_soundTick);
            if (left <= 0)
                Sv_StartWave(s_wave + 1);
            break;
        }

        case SV_STATE_WAVE:
        {
            Sv_FreezeItemRespawns(0);
            Sv_UpdateBattalions();

            // Enemies still to come but none on the map for a while: their plan got stuck.
            if (s_enemyCount == 0 && Sv_PendingEnemies() > 0)
            {
                if (++s_noneAliveTics >= 10 * SV_TICS)
                {
                    s_noneAliveTics = 0;
                    Sv_Replan("nothing alive for 10 s");
                }
            }
            else
                s_noneAliveTics = 0;

            if (Sv_EnemiesLeft() == 0)
                Sv_AdoptStrays();  // nothing left that Survival knows of: nothing else either
            int32_t const left = Sv_EnemiesLeft();
            if (!s_announcedLastEnemies && s_stateTics > 10 * SV_TICS && left > 0 && left <= 3)
            {
                s_announcedLastEnemies = 1;
                Sv_Banner("LAST ENEMIES", nullptr, 3);  // the HUD keeps the exact count
            }
            if (left == 0 && s_stateTics > SV_TICS)
                Sv_WaveCleared();
            break;
        }

        case SV_STATE_VICTORY:
        case SV_STATE_GAMEOVER:
            if (s_stateTics >= SV_END_SECONDS * SV_TICS && !s_endRequested)
            {
                s_endRequested = 1;
                s_state = SV_STATE_ENDED;
                g_player[myconnectindex].ps->gm |= MODE_EOL;
            }
            break;
    }

    if (g_survivalLog && s_tic / SV_TICS >= s_lastStatusSecond + 10)
    {
        s_lastStatusSecond = s_tic / SV_TICS;
        Sv_LogStatus();
    }
    Sv_LogStall();
}

void Survival_Tick(void)
{
    if (!g_survivalMode || ud.pause_on || s_state == SV_STATE_OFF)
        return;

    uint64_t const start = timerGetPerformanceCounter();
    Sv_Tick();
    uint64_t const counts = timerGetPerformanceCounter() - start;
    s_ticTimeSum += counts;
    s_ticTimeMax = max(s_ticTimeMax, counts);
    ++s_ticTimeCount;
}

static int32_t s_playAgain;  // PLAY AGAIN was chosen on the results screen

int32_t Survival_LevelEnded(void)
{
    if (!g_survivalMode)
        return 0;

    int32_t const again = s_playAgain;
    s_playAgain = 0;
    OSD_Printf(again ? "SV: play again\n" : "SV: back to the menu\n");
    Sv_LeaveMode();
    return again ? 1 : 2;
}

//////////////////////////////////////////////////////////////////////////////
// Damage, respawning
//////////////////////////////////////////////////////////////////////////////

int32_t Survival_EnemyAimSpread(int32_t const angRange)
{
    return g_survivalMode ? angRange * s_aimPercent[s_difficulty] / 100 : angRange;
}

static int32_t Sv_PlayerOf(int32_t const spriteNum)
{
    if ((unsigned)spriteNum >= MAXSPRITES || sprite[spriteNum].picnum != APLAYER)
        return -1;
    int32_t const playerNum = P_Get(spriteNum);
    return (unsigned)playerNum < MAXPLAYERS ? playerNum : -1;
}

int32_t Survival_ScalePlayerDamage(int32_t const playerNum, int32_t const attackerSprite, int32_t const damage, int32_t const hitPicnum)
{
    if (!g_survivalMode || damage <= 0 || (unsigned)playerNum >= MAXPLAYERS || (unsigned)attackerSprite >= MAXSPRITES)
        return damage;

    // Damage from enemies, and from team mates (a stray rocket), at the difficulty's share; one or
    // two players take a little less than a bigger team. Your own blasts (a rocket, a pipe bomb, a
    // trip bomb, an explosive shell: the hits A_RadiusDamage gives) at that share too, but never
    // less than half: they did full damage while the enemies' were cut, and often killed outright.
    // Falls, lava, crushers and anything else of your own stay as they are.
    int32_t const attacker = Sv_PlayerOf(attackerSprite);
    int32_t const fromEnemy = A_CheckEnemySprite(&sprite[attackerSprite]);
    int32_t const ownBlast = !fromEnemy && attacker == playerNum && (hitPicnum == RPG || hitPicnum == RADIUSEXPLOSION);
    if (!fromEnemy && !ownBlast && (attacker < 0 || attacker == playerNum))
        return damage;

    if (!ownBlast && s_protectUntil[playerNum] && s_tic < s_protectUntil[playerNum])
        return 0;

    if (fromEnemy)
        s_waveDamage += damage;

    int32_t percent = s_damagePercent[s_difficulty];
    if (Sv_ActiveHumanCount() <= 2)
        percent = percent * s_smallTeamDamage / 100;
    if (ownBlast)
        percent = max<int32_t>(percent, 50);

    int32_t const total = damage * percent + s_damageRemainder[playerNum];
    s_damageRemainder[playerNum] = total % 100;
    return total / 100;
}

// A_IncurDamage: a player just back in a wave, whom enemies and team mates can't hurt yet. Their
// hits are dropped whole: no red flash, blood, pain sound or shove that would look like damage.
int32_t Survival_PlayerProtected(int32_t const playerNum, int32_t const attackerSprite)
{
    if (!g_survivalMode || (unsigned)playerNum >= MAXPLAYERS || (unsigned)attackerSprite >= MAXSPRITES)
        return 0;
    if (!s_protectUntil[playerNum] || s_tic >= s_protectUntil[playerNum])
        return 0;
    int32_t const attacker = Sv_PlayerOf(attackerSprite);
    return A_CheckEnemySprite(&sprite[attackerSprite]) || (attacker >= 0 && attacker != playerNum);
}

// An enemy's shot or blast hitting another of the wave's enemies (a boss's rockets in its own
// escort): a quarter of the damage.
// A_IncurDamage, a hit on a Survival enemy. Its own blast never hurts it (an Overlord firing at a
// player right next to it blew itself up). Another enemy's hit does a quarter of its damage, and
// none where no player can see it (no enemy dies of its team's crossfire out of everyone's sight).
int32_t Survival_ScaleEnemyDamage(int32_t const targetSprite, int32_t const attackerSprite, int32_t const damage)
{
    if (!g_survivalMode || damage <= 0 || (unsigned)targetSprite >= MAXSPRITES || (unsigned)attackerSprite >= MAXSPRITES
        || s_enemySlot[targetSprite] < 0)
        return damage;
    if (attackerSprite == targetSprite)
        return actor[targetSprite].htpicnum == SHOTSPARK1 ? damage : 0;  // (a fall or a crush keeps its damage)
    if (!A_CheckEnemySprite(&sprite[attackerSprite]))
        return damage;
    SvEnemy_t const &e = s_enemy[s_enemySlot[targetSprite]];
    if (!Sv_EnemyVisibleToPlayers(&sprite[targetSprite], s_classInfo[e.cls].halfH))
        return 0;
    return max<int32_t>(1, damage / 4);
}

// Survival's game tic (it counts in tests at any -svspeed).
int32_t Survival_GameTic(void)
{
    return s_tic;
}

// A player killed a team mate (friendly fire turned on): everybody sees it; no frag in Survival.
void Survival_TeamKill(int32_t const killer, int32_t const victim)
{
    if (!g_survivalMode)
        return;
    char line1[40];
    Bsnprintf(line1, sizeof(line1), "P%d KILLED TEAMMATE P%d", killer + 1, victim + 1);
    Sv_Banner(line1, "FRIENDLY FIRE", 2);
    OSD_Printf("SV: player %d killed team mate player %d (friendly fire)\n", killer + 1, victim + 1);
}

// Survival, after an enemy took a hit: remember the player who did it (kill credit), and never
// leave a tracked enemy at exactly 0 health (the script's "dead" wants less than 0, so it would
// keep fighting while Survival counts it dead).
void Survival_AfterEnemyDamage(int32_t const spriteNum, int32_t const attackerSprite, int32_t const damage)
{
    if (!g_survivalMode || (unsigned)spriteNum >= MAXSPRITES || damage <= 0)
        return;
    if ((unsigned)attackerSprite < MAXSPRITES && sprite[attackerSprite].picnum == APLAYER && (unsigned)P_Get(attackerSprite) < MAXPLAYERS)
    {
        s_hitBy[spriteNum] = (int8_t)P_Get(attackerSprite);
        s_hitTic[spriteNum] = s_tic;
    }
    if (s_enemySlot[spriteNum] >= 0 && sprite[spriteNum].extra == 0)
        sprite[spriteNum].extra = -1;
}

// The shrinker against the bigger or higher-ranking enemies: shrinker hits needed to shrink one
// (A_IncurDamage drops the hits before the last; the script shrinks it at the last, as always).
// One hit per 40 of the health the campaign gives it (rounded, halves up), and at least 2; the
// same on every difficulty and for any number of players. Assault Troopers and Pig Cops shrink at
// the first hit, as in the campaign. 0: as before, whatever the script does with the hit (the
// drones and the bosses do not shrink at all).
static uint8_t const s_shrinkHitsNeeded[SVK_COUNT] = {
    1,  // Assault Trooper (30 health)
    2,  // Assault Captain (60)
    1,  // Pig Cop (100)
    3,  // Enforcer (100)
    4,  // Octabrain (175)
    0,  // Sentry Drone (150, does not shrink)
    0,  // Protector Drone (300, does not shrink)
    9,  // Assault Commander (350)
    0, 0, 0, 0, 0,  // Mini Battlelord, Battlelord, Mini Overlord, Overlord, Cycloid Emperor
    0,  // Recon Patrol Vehicle (130, its own code: the shrinker does nothing to it)
};

// The sound the enemy's own script plays when it is hit (its pain cry, before the blood): a hit
// that only adds up plays it, so the player hears the hit land. 0: none.
static int16_t const s_shrinkHitSound[SVK_COUNT] = {
    0,
    113,  // Assault Captain (PRED_PAIN, the Assault Trooper's)
    0,
    118,  // Enforcer (CAPT_PAIN)
    143,  // Octabrain (OCTA_PAIN)
    0, 0,
    138,  // Assault Commander (COMM_PAIN)
    0, 0, 0, 0, 0,
};

// A shrinker hit on an enemy (A_IncurDamage). 1: it counts as usual (the script shrinks it);
// 0: one more toward the hits needed. Those hits leave its size and health alone; it only cries
// out, as when hit by anything else.
int32_t Survival_ShrinkHit(int32_t const spriteNum)
{
    if (!g_survivalMode || (unsigned)spriteNum >= MAXSPRITES || s_enemySlot[spriteNum] < 0)
        return 1;
    SvEnemy_t &e = s_enemy[s_enemySlot[spriteNum]];
    int32_t const need = s_shrinkHitsNeeded[e.kind];
    if (need <= 1)
    {
        SVLOG(1, "%s (sprite %d) shrinker hit: as in the campaign\n", s_kinds[e.kind].name, spriteNum);
        return 1;
    }
    if (++e.shrinkHits >= need)
    {
        e.shrinkHits = 0;
        SVLOG(1, "%s (sprite %d) shrunk after %d shrinker hits\n", s_kinds[e.kind].name, spriteNum, need);
        return 1;
    }
    int32_t const sound = s_shrinkHitSound[e.kind];
    if (sound > 0 && !A_CheckSoundPlaying(spriteNum, sound))
        A_PlaySound(sound, spriteNum);
    SVLOG(1, "%s (sprite %d) shrinker hit %d of %d\n", s_kinds[e.kind].name, spriteNum, e.shrinkHits, need);
    return 0;
}

// A player stomped a shrunk enemy (P_ProcessInput deletes it with no hit): their kill.
void Survival_EnemyStomped(int32_t const spriteNum, int32_t const playerNum)
{
    if (!g_survivalMode || (unsigned)spriteNum >= MAXSPRITES || (unsigned)playerNum >= MAXPLAYERS)
        return;
    s_hitBy[spriteNum] = (int8_t)playerNum;
    s_hitTic[spriteNum] = s_tic;
}

// Survival takes care of team mates: no stomping a shrunk one.
static int32_t Sv_CheckRespawn(int32_t playerNum, int32_t pressed);

// The Assault Captain never cloaks (out of sight, and back behind a player's back). A Battlelord
// fires only at players it sees: its script stops it to fire at any within 7 m, behind a wall too,
// and it stood there.
int32_t Survival_RefuseAi(int32_t const spriteNum, int32_t const ai)
{
    if (s_aiBattlelordShoot > 0 && ai == s_aiBattlelordShoot && s_enemySlot[spriteNum] >= 0)
    {
        SvEnemy_t const &e = s_enemy[s_enemySlot[spriteNum]];
        int32_t const now = AC_AI_ID(actor[spriteNum].t_data);
        return !e.direct && s_tic - e.targetSeenTic >= SV_TICS && now > 0 && (now == s_aiBattlelordWalk || now == s_aiBattlelordRun);
    }
    return s_aiTrooperHide > 0 && ai == s_aiTrooperHide && sprite[spriteNum].picnum == LIZTROOP;
}

// A lying Pig Cop that sees nobody gets up. Its script keeps it down for good under something low
// ("ifgapzl 32"), a table for example.
int32_t Survival_LyingPigGetsUp(int32_t const spriteNum)
{
    auto const pSprite = &sprite[spriteNum];
    if (pSprite->picnum != s_pigCopTile || s_actionPigLying <= 0 || AC_ACTION_ID(actor[spriteNum].t_data) != s_actionPigLying)
        return 0;
    auto const pPlayer = g_player[A_FindPlayer(pSprite, nullptr)].ps;
    return !cansee(pSprite->x, pSprite->y, pSprite->z - (24 << 8), pSprite->sectnum, pPlayer->pos.x, pPlayer->pos.y, pPlayer->pos.z, pPlayer->cursectnum);
}

// A dead full size boss becomes a corpse as its small self does ("ifspritepal 0" doesn't match):
// an explosion can blow it apart.
int32_t Survival_BigBossCorpse(int32_t const spriteNum)
{
    if (sprite[spriteNum].extra > 0)
        return 0;
    int32_t const picnum = sprite[spriteNum].picnum;
    int32_t const boss = picnum == BOSS1 ? 0 : picnum == BOSS2 ? 1 : picnum == BOSS3 ? 2 : -1;
    return boss >= 0 && s_actionBossDead[boss] > 0 && AC_ACTION_ID(actor[spriteNum].t_data) == s_actionBossDead[boss];
}

int32_t Survival_GodBlocked(int32_t const playerNum)
{
    return g_survivalMode && (unsigned)playerNum < MAXPLAYERS && s_noGod[playerNum];
}

int32_t Survival_CheckRespawn(int32_t const playerNum, int32_t const pressed)
{
    int32_t const allowed = Sv_CheckRespawn(playerNum, pressed);
    if (allowed && g_survivalMode && (unsigned)playerNum < MAXPLAYERS)
        s_noGod[playerNum] = 0;
    return allowed;
}

static int32_t Sv_CheckRespawn(int32_t const playerNum, int32_t const pressed)
{
    if (!g_survivalMode)
        return pressed;

    if ((unsigned)playerNum >= MAXPLAYERS || s_state == SV_STATE_GAMEOVER || s_state == SV_STATE_ENDED || s_state == SV_STATE_VICTORY)
        return 0;

    int32_t const openPressed = pressed || s_testOpen[playerNum];
    s_testOpen[playerNum] = 0;
    int32_t const parked = s_parked[playerNum];

    // Free: the wave ended (or the player died between waves), after a moment.
    if (s_freeRespawn[playerNum])
    {
        if (s_tic - s_deathTic[playerNum] < 2 * SV_TICS)
            return 0;
        s_freeRespawn[playerNum] = 0;
        s_autoRespawn[playerNum] = 0;
        s_respawnFree[playerNum] = 1;
        SVLOG(1, "player %d %s for free\n", playerNum + 1, parked ? "enters" : "respawns");
        s_parked[playerNum] = 0;
        return 1;
    }

    // Open, or everybody is down and this player's turn came: one life.
    int32_t const automatic = s_autoRespawn[playerNum];
    if ((openPressed || automatic) && s_lives > 0)
    {
        --s_lives;
        s_autoRespawn[playerNum] = 0;
        s_allDownTic = 0;
        if (s_state == SV_STATE_WAVE)
        {
            s_protectUntil[playerNum] = s_tic + 2 * SV_TICS;
            s_protectHeld[playerNum] = (int32_t)(g_player[playerNum].input.bits & (BIT(SK_FIRE) | BIT(SK_QUICK_KICK)));
            SVLOG(1, "player %d is protected for 2 s (or until they fire)\n", playerNum + 1);
        }
        OSD_Printf("SV: player %d %s%s, %d lives left\n", playerNum + 1, parked ? "enters" : "respawns",
                   automatic && !openPressed ? " by itself (everybody was down)" : "", s_lives);
        // (Line 2 shows the lives as they are when it shows: two lives used at once never show
        // a count that is already out of date.)
        char line1[40];
        if (Sv_HumanCount() > 1 && !parked)
            Sv_LifeUsedBanner(playerNum);
        else
        {
            if (Sv_HumanCount() > 1)
                Bsnprintf(line1, sizeof(line1), "PLAYER %d ENTERS", playerNum + 1);
            else
                Bstrncpyz(line1, "USED A LIFE", sizeof(line1));
            Sv_Banner(line1, "", 2, 0, 0, 1);
        }
        s_parked[playerNum] = 0;
        return 1;
    }

    return 0;
}

int32_t Survival_PickPlayerSpawn(int32_t const playerNum)
{
    if (!g_survivalMode || g_playerSpawnCnt <= 0)
        return -1;

    // The walkers of the wave: how many can walk to each start. Where the map falls apart in
    // parts (Shaft's two halves), a player comes back where most of them are, if that is safe,
    // rather than leaving them all without a way.
    int32_t walkersTo[MAXPLAYERS] = {}, mostWalkers = 0;
    for (int32_t k = 0; k < s_enemyCount; ++k)
    {
        spritetype const *const s = &sprite[s_enemy[k].sprite];
        if (s_enemy[k].cls == SV_CLASS_FLY || (unsigned)s->sectnum >= (unsigned)numsectors || s->statnum == MAXSTATUS)
            continue;
        for (int32_t i = 0; i < g_playerSpawnCnt && i < MAXPLAYERS; ++i)
            walkersTo[i] += (s_sectStarts[s->sectnum] >> i) & 1;
    }
    for (int32_t i = 0; i < g_playerSpawnCnt && i < MAXPLAYERS; ++i)
        mostWalkers = max(mostWalkers, walkersTo[i]);

    // The spot farthest from enemies, a little toward living team mates; not where this player
    // just died nor on weapons lying around (their own arsenal would come straight back). A boss
    // counts from 80 m away (it sees far and hits hard).
    int32_t bossAlive = 0;
    for (int32_t k = 0; k < s_enemyCount; ++k)
        bossAlive |= s_kinds[s_enemy[k].kind].boss && sprite[s_enemy[k].sprite].extra > 0;
    int32_t best = -1, bestScore = INT32_MIN, bestBossSees = 0, bossSeenStarts = 0;
    for (int32_t i = 0; i < g_playerSpawnCnt; ++i)
    {
        playerspawn_t const &spawn = g_playerSpawnPoints[i];
        int32_t nearestEnemy = bossAlive ? 80 * SV_METER : 40 * SV_METER;
        int32_t crowd = 0;  // every enemy close by counts, more if it can see the spot, a boss most
        int32_t seenBy = 0, bossSees = 0;
        int32_t const spawnFloor = (unsigned)spawn.sect < (unsigned)numsectors ? getflorzofslope(spawn.sect, spawn.xyz.x, spawn.xyz.y) : spawn.xyz.z;
        for (int32_t k = 0; k < s_enemyCount; ++k)
        {
            spritetype const *const s = &sprite[s_enemy[k].sprite];
            if ((unsigned)s->sectnum >= (unsigned)numsectors || s->statnum == MAXSTATUS)
                continue;
            // (In 3D: an enemy on another floor of Shaft is not next to the spot.)
            int32_t const d = FindDistance3D(s->x - spawn.xyz.x, s->y - spawn.xyz.y, s->z - spawnFloor);
            nearestEnemy = min(nearestEnemy, d);
            int32_t const boss = s_kinds[s_enemy[k].kind].boss;
            // (A boss's reach in true 3D: one up on a ledge 40 m off sees the spot too.)
            if (d >= (boss ? 80 : 15) * SV_METER)
                continue;
            int32_t const sees = (unsigned)spawn.sect < (unsigned)numsectors
                                 && cansee(s->x, s->y, s->z - (24 << 8), s->sectnum, spawn.xyz.x, spawn.xyz.y, spawnFloor - (32 << 8), spawn.sect);
            if (d < 15 * SV_METER)
                crowd += (sees ? 18 : 12) * SV_METER;
            if (boss && sees)
                crowd += 80 * SV_METER, bossSees = 1;
            seenBy += sees;
        }

        int32_t nearestFriend = 0;
        for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
        {
            if (p == playerNum || !Sv_PlayerAlive(p))
                continue;
            int32_t const d = FindDistance2D(g_player[p].ps->pos.x - spawn.xyz.x, g_player[p].ps->pos.y - spawn.xyz.y) + 1;
            nearestFriend = nearestFriend == 0 ? d : min(nearestFriend, d);
        }

        // Not on top of a team mate, nor on a ledge enemies can't reach or cut off from the others.
        // Right on top of one is worse than a poor start; close by is better (the nearer, the worse).
        int32_t score = nearestEnemy - crowd - nearestFriend / 4 + Sv_RandRange(SV_METER);
        if (nearestFriend > 0 && nearestFriend < SV_METER)
            score -= 250 * SV_METER;
        else if (nearestFriend > 0 && nearestFriend < 3 * SV_METER)
            score -= 100 * SV_METER + (3 * SV_METER - nearestFriend) * 8;
        if (s_spawnPoor[i])
            score -= 200 * SV_METER;
        if (mostWalkers > 0 && i < MAXPLAYERS && walkersTo[i] == mostWalkers && nearestEnemy >= 10 * SV_METER && !seenBy)
            score += 30 * SV_METER;

        if ((unsigned)playerNum < MAXPLAYERS && s_deathTic[playerNum] > 0
            && FindDistance2D(s_deathPos[playerNum].x - spawn.xyz.x, s_deathPos[playerNum].y - spawn.xyz.y) < 5 * SV_METER)
            score -= 50 * SV_METER;
        for (int32_t k = 0; k < SV_MAX_DROPPED; ++k)
        {
            int16_t const d = s_dropped[k];
            if ((unsigned)d < MAXSPRITES && sprite[d].statnum != MAXSTATUS && sprite[d].picnum == s_droppedTile[k]
                && FindDistance2D(sprite[d].x - spawn.xyz.x, sprite[d].y - spawn.xyz.y) < 5 * SV_METER)
            {
                score -= 30 * SV_METER;
                break;
            }
        }

        bossSeenStarts += bossSees;
        if (score > bestScore)
        {
            bestScore = score;
            best = i;
            bestBossSees = bossSees;
        }
    }

    if (best >= 0 && (unsigned)playerNum < MAXPLAYERS)
    {
        playerspawn_t const &spawn = g_playerSpawnPoints[best];
        s_spawnAng[playerNum] = Sv_OpenAngle(spawn.xyz, spawn.sect, spawn.ang);
        s_lastRespawnTic = s_tic;
        int32_t nearest = INT32_MAX, close = 0;
        int32_t const spawnFloor = (unsigned)spawn.sect < (unsigned)numsectors ? getflorzofslope(spawn.sect, spawn.xyz.x, spawn.xyz.y) : spawn.xyz.z;
        for (int32_t k = 0; k < s_enemyCount; ++k)
        {
            spritetype const *const s = &sprite[s_enemy[k].sprite];
            int32_t const d = FindDistance3D(s->x - spawn.xyz.x, s->y - spawn.xyz.y, s->z - spawnFloor);
            nearest = min(nearest, d);
            close += d < 15 * SV_METER;
        }
        SVLOG(1, "player %d comes back at start %d (sect %d%s)%s: nearest enemy %d m, %d within 15 m%s\n", playerNum + 1, best,
              (int32_t)spawn.sect, s_spawnPoor[best] ? ", a poor start" : "", s_state == SV_STATE_WAVE ? "" : " between waves",
              nearest == INT32_MAX ? -1 : nearest / SV_METER, close, bestBossSees ? ", a boss sees it" : "");
        if (bossSeenStarts)
            SVLOG(2, "  (a boss sees %d of %d starts)\n", bossSeenStarts, g_playerSpawnCnt);

        if (s_state == SV_STATE_WAVE)
        {
            // A crowd close by: a little more protection (nobody is moved away from the start).
            if (close >= 3 && s_protectUntil[playerNum])
            {
                s_protectUntil[playerNum] = max(s_protectUntil[playerNum], s_tic + 3 * SV_TICS);
                SVLOG(1, "player %d is protected for 3 s (%d enemies close by)\n", playerNum + 1, close);
            }
        }
    }

    return best;
}

int32_t Survival_PlayerSpawnAngle(int32_t const playerNum, int32_t const ang)
{
    if (!g_survivalMode || (unsigned)playerNum >= MAXPLAYERS || s_spawnAng[playerNum] < 0)
        return ang;
    int32_t const open = s_spawnAng[playerNum];
    s_spawnAng[playerNum] = -1;
    return open;
}

//////////////////////////////////////////////////////////////////////////////
// Joining, leaving, dropping weapons
//////////////////////////////////////////////////////////////////////////////

// Once the first wave has started, a player who joins (or comes back) waits with a black view:
// Open enters for one life. Their body is hidden and does not count as a player.
static void Sv_ParkPlayer(int32_t const playerNum)
{
    if (!Sv_PlayerValid(playerNum))
        return;

    DukePlayer_t *const ps = g_player[playerNum].ps;
    spritetype *const   s  = &sprite[ps->i];

    s_parked[playerNum] = 1;
    s_wasAlive[playerNum] = 0;
    s_freeRespawn[playerNum] = 0;
    s_autoRespawn[playerNum] = 0;
    s_deathTic[playerNum] = s_tic;
    s_damageRemainder[playerNum] = 0;

    ps->dead_flag = 1;  // P_Dead: no death to play, just the choice to enter
    s->extra = 0;
    s->cstat = 32768;
    s->xrepeat = s->yrepeat = 0;
    s->xvel = s->zvel = 0;

    OSD_Printf("SV: player %d joins %s wave %d and waits to enter (1 life, %d left)\n", playerNum + 1,
               s_state == SV_STATE_WAVE ? "during" : "after", s_wave, s_lives);
}

static void Sv_ClearPlayerSlot(int32_t const playerNum)
{
    s_deathTic[playerNum] = 0;
    s_wasAlive[playerNum] = 0;
    s_freeRespawn[playerNum] = 0;
    s_damageRemainder[playerNum] = 0;
    s_protectUntil[playerNum] = 0;
    s_protectHeld[playerNum] = 0;
    s_noGod[playerNum] = 0;
    s_watching[playerNum] = -1;
    s_watchFireDown[playerNum] = 0;
    s_downCam[playerNum] = s_downCamKey[playerNum] = s_testCam[playerNum] = s_testShot[playerNum] = 0;
    s_camTarget[playerNum] = -3;  // (the turn starts again)
    s_camNameTic[playerNum] = 0;
    s_parked[playerNum] = 0;
    s_testOpen[playerNum] = 0;
    s_autoRespawn[playerNum] = 0;
    s_deathPos[playerNum] = { 0, 0, 0 };
    s_playerKills[playerNum] = 0;
    s_streakKills[playerNum] = s_streakTic[playerNum] = s_streakShown[playerNum] = s_streakStepTic[playerNum] = 0;
    s_playerDeaths[playerNum] = 0;
    s_playerLivesFound[playerNum] = 0;
    s_playerBestStreak[playerNum] = 0;
    s_spawnAng[playerNum] = -1;
    s_enemyNearTic[playerNum] = s_tic;
    if (playerNum < SV_MAX_HUMANS)
        for (int32_t c = 0; c < SV_CLASSES; ++c)
            s_flowValid[playerNum][c] = 0;
}

// A player joined during the game (the pad's Start, the pause menu's Join): free before the first
// wave, one life after it started.
void Survival_PlayerJoined(int32_t const playerNum)
{
    if (!g_survivalMode || (unsigned)playerNum >= SV_MAX_HUMANS || s_state == SV_STATE_OFF)
        return;

    Sv_ClearPlayerSlot(playerNum);
    if (s_firstWaveTic > 0 && s_state != SV_STATE_PREGAME)
    {
        Sv_ParkPlayer(playerNum);
        return;
    }

    OSD_Printf("SV: player %d joins\n", playerNum + 1);
    // Before the first wave: the starts are rated for the bigger team, the new player joins it.
    if (s_state == SV_STATE_PREGAME)
    {
        Sv_RateSpawns();
        Sv_PlaceTeam(playerNum);
        for (int32_t p = 0; p < MAXPLAYERS; ++p)
            s_spawnAng[p] = -1;
    }
}

// A player leaves (the others keep their slots).
void Survival_PlayerLeaves(int32_t const playerNum)
{
    if (!g_survivalMode || (unsigned)playerNum >= MAXPLAYERS)
        return;

    OSD_Printf("SV: player %d leaves%s (%d kills)\n", playerNum + 1, s_parked[playerNum] ? " (was waiting to enter)" : "", s_playerKills[playerNum]);

    // Their kills stay in the total, not in a column.
    s_departedKills += s_playerKills[playerNum];
    for (int8_t &hitBy : s_hitBy)
        if (hitBy == playerNum)
            hitBy = -1;

    // Enemies chasing them look again.
    for (int32_t i = 0; i < s_enemyCount; ++i)
    {
        SvEnemy_t &e = s_enemy[i];
        if (e.target == playerNum)
            e.target = -1;
        e.targetTic = INT32_MIN / 2;
        e.nearMask = 0;
    }

    Sv_ClearPlayerSlot(playerNum);
    Sv_ClearAllMarks();
}

int32_t Survival_PlayerParked(int32_t const playerNum)
{
    return g_survivalMode && (unsigned)playerNum < MAXPLAYERS && s_parked[playerNum];
}

// No crosshair over a dead or waiting player's view.
int32_t Survival_HideCrosshair(int32_t const playerNum)
{
    return g_survivalMode && (unsigned)playerNum < MAXPLAYERS && (s_parked[playerNum] || (Sv_PlayerValid(playerNum) && !Sv_PlayerAlive(playerNum)));
}

// A dead player leaves every weapon they carried (the pistol and the boot stay with them),
// spread around the body. Replaces P_DropWeapon's single weapon or explosion.
int32_t Survival_DropArsenal(int32_t const playerNum)
{
    if (!g_survivalMode)
        return 0;

    if (!Sv_PlayerValid(playerNum) || s_parked[playerNum])
        return 1;

    DukePlayer_t const *const ps = g_player[playerNum].ps;
    int32_t const bodySprite = ps->i;
    spritetype const *const body = &sprite[bodySprite];

    int16_t tiles[MAX_WEAPONS * 3];
    int32_t count = 0;

    for (int32_t w = 0; w < MAX_WEAPONS; ++w)
    {
        if (w == KNEE_WEAPON || w == PISTOL_WEAPON || w == HANDREMOTE_WEAPON || !(ps->gotweapon & (1u << w)))
            continue;
        if ((w == HANDBOMB_WEAPON || w == TRIPBOMB_WEAPON) && ps->ammo_amount[w] <= 0)
            continue;

        // The pipe bomb pickup is the box (HEAVYHBOMB from a player is a live bomb).
        int32_t tile = w == HANDBOMB_WEAPON ? HBOMBAMMO : WeaponPickupSprites[w];
        if (tile == GROWSPRITEICON)
            tile = SHRINKERSPRITE;
        if (tile <= 0 || tile == FIRSTGUNSPRITE || tile == BOOTS || tile == KNEE)
            continue;

        int32_t seen = 0;
        for (int32_t k = 0; k < count; ++k)
            seen |= tiles[k] == tile;
        if (!seen)
            tiles[count++] = tile;
    }

    int32_t const weapons = count;
    for (int32_t w = 0; w < MAX_WEAPONS; ++w)
    {
        if (w == KNEE_WEAPON || w == HANDREMOTE_WEAPON || w == HANDBOMB_WEAPON || w == TRIPBOMB_WEAPON || !(ps->gotweapon & (1u << w)))
            continue;
        int32_t const ammoTile = w == PISTOL_WEAPON       ? AMMO
                                 : w == SHOTGUN_WEAPON    ? SHOTGUNAMMO
                                 : w == CHAINGUN_WEAPON   ? BATTERYAMMO
                                 : w == RPG_WEAPON        ? RPGAMMO
                                 : w == SHRINKER_WEAPON   ? CRYSTALAMMO
                                 : w == GROW_WEAPON       ? GROWAMMO
                                 : w == DEVISTATOR_WEAPON ? DEVISTATORAMMO
                                 : w == FREEZE_WEAPON     ? FREEZEAMMO
                                                          : -1;
        int32_t const full = ps->max_ammo_amount[w];
        if (ammoTile <= 0 || full <= 0)
            continue;
        int32_t const boxes = min<int32_t>(2, ps->ammo_amount[w] * 4 / full);
        for (int32_t b = 0; b < boxes && count < (int32_t)ARRAY_SIZE(tiles); ++b)
            tiles[count++] = (int16_t)ammoTile;
    }

    for (int32_t k = 0; k < count; ++k)
    {
        int32_t const newSprite = A_Spawn(bodySprite, tiles[k]);
        if ((unsigned)newSprite >= MAXSPRITES)
            continue;

        // Around the body, where it can be seen from it.
        if (count > 1)
        {
            int32_t const ang = (body->ang + k * 2048 / min<int32_t>(count, 8) + (k / 8) * 128) & 2047;
            int32_t const dist = 256 + (k / 8) * 160;  // a second ring past 8 items
            vec3_t pos = { body->x + mulscale14(dist, sintable[(ang + 512) & 2047]), body->y + mulscale14(dist, sintable[ang]), body->z };
            int16_t sect = body->sectnum;
            updatesector(pos.x, pos.y, &sect);
            if (sect >= 0 && Arena_SectorAllowed(sect)
                && cansee(body->x, body->y, body->z - (16 << 8), body->sectnum, pos.x, pos.y, body->z - (16 << 8), sect))
            {
                pos.z = min<int32_t>(body->z, getflorzofslope(sect, pos.x, pos.y));
                setsprite(newSprite, &pos);
            }
        }

        // Keep only the newest drops.
        int16_t const old = s_dropped[s_droppedNext];
        if ((unsigned)old < MAXSPRITES && sprite[old].statnum != MAXSTATUS && sprite[old].picnum == s_droppedTile[s_droppedNext]
            && actor[old].htpicnum == APLAYER)
            A_DeleteSprite(old);
        s_dropped[s_droppedNext] = newSprite;
        s_droppedTile[s_droppedNext] = sprite[newSprite].picnum;
        s_droppedNext = (s_droppedNext + 1) % SV_MAX_DROPPED;
    }

    SVLOG(1, "player %d drops %d weapon(s) and %d ammo box(es)\n", playerNum + 1, weapons, count - weapons);
    return 1;
}

//////////////////////////////////////////////////////////////////////////////
// HUD
//////////////////////////////////////////////////////////////////////////////

// The extra life's mark shows only while the player sees it: its lifebuoy or its "+1" (where
// Sv_AnimateLifeSymbol floats them) in sight of their eye, through the openings their view shows.
// It stays 3 tics (0.1 s) longer, so it does not blink where the sight line just grazes a corner.
#define SV_LIFE_SIGHT_GRACE (SV_TICS / 10)

static int32_t Sv_LifeInSight(int32_t const playerNum)
{
    DukePlayer_t const *const ps = g_player[playerNum].ps;
    spritetype const *const s = &sprite[s_extraLifeSprite];
    if ((unsigned)ps->cursectnum >= (unsigned)numsectors || (unsigned)s->sectnum >= (unsigned)numsectors)
        return 0;
    int32_t x = s->x, y = s->y;
    Sv_OffSectorLine(x, y, s->sectnum);
    int32_t const ceilZ = getceilzofslope(s->sectnum, x, y) + 512;
    int32_t const heights[2] = { s->z - (SV_LIFE_LIFT + 28) * SV_LIFE_REPEAT * 4,
                                 SV_LIFE_LABEL ? s->z - (SV_LABEL_LIFT + 5) * SV_LABEL_REPEAT * 4 : s->z - (SV_LIFE_LIFT + 50) * SV_LIFE_REPEAT * 4 };
    for (int32_t const z : heights)
        if (cansee(ps->pos.x, ps->pos.y, ps->pos.z, ps->cursectnum, x, y, max(z, ceilZ), s->sectnum))
            return 1;
    return 0;
}

// Markers: a mark on the extra life while this player sees it (never a way to it through walls); a
// mark on each enemy Sv_UpdateMarks picked for this player.
int32_t Survival_HudMarkers(int32_t const playerNum, SurvivalMarker_t *const markers, int32_t const maxMarkers)
{
    if (!g_survivalMode || maxMarkers <= 0 || !Sv_PlayerAlive(playerNum)
        || (s_state != SV_STATE_PREGAME && s_state != SV_STATE_WAVE && s_state != SV_STATE_REST))
        return 0;

    DukePlayer_t const *const ps = g_player[playerNum].ps;
    int32_t const feetZ = sprite[ps->i].z;
    int32_t n = 0;

    int32_t lifeSeen = 0;
    if (Sv_ExtraLifePresent() && (unsigned)playerNum < SV_MAX_HUMANS)
    {
        if (Sv_LifeInSight(playerNum))
            s_lifeSightUntil[playerNum] = s_tic + SV_LIFE_SIGHT_GRACE;
        lifeSeen = s_tic < s_lifeSightUntil[playerNum];
    }
    if (lifeSeen)
    {
        spritetype const *const s = &sprite[s_extraLifeSprite];
        SurvivalMarker_t &m = markers[n++];
        m.x = s->x;
        m.y = s->y;
        m.z = s->z;
        m.kind = SURVIVAL_MARKER_LIFE;
        // The way there (a transporter, stairs), not a straight line through walls.
        vec3_t const spot = Sv_PlayerSpot(playerNum);
        vec3_t const shift = Sv_DiverShift(playerNum, s->sectnum);
        m.shiftX = shift.x, m.shiftY = shift.y, m.shiftZ = shift.z;
        int32_t const straight = FindDistance2D(s->x - spot.x, s->y - spot.y);
        int32_t const way = Sv_WalkLength(playerNum, SV_CLASS_WALK, s->sectnum, { s->x, s->y });
        m.dist = (way < SV_UNREACHABLE ? max(way, straight) : straight) / SV_METER;
        int32_t const dz = s->z + shift.z - feetZ;
        m.height = dz < -3 * SV_METER * 16 ? 1 : dz > 3 * SV_METER * 16 ? -1 : 0;
        m.here = straight < 3 * SV_METER && m.height == 0;
        m.sprite = s_extraLifeSprite;
        // Up to the top of the "+1" over it (the lifebuoy without one).
        m.halfH = (SV_LIFE_LABEL ? (SV_LABEL_LIFT + 2 + 7) * SV_LABEL_REPEAT * 4 : (SV_LIFE_LIFT + 56) * SV_LIFE_REPEAT * 4) / 2;
        m.gapZ = 1024;
    }

    if (s_state != SV_STATE_WAVE || n >= maxMarkers || (unsigned)playerNum >= SV_MAX_HUMANS || !s_marksOn[playerNum])
        return n;

    for (int32_t k = 0; k < SV_MAX_MARKS; ++k)
    {
        SvMark_t const &mark = s_marks[playerNum][k];
        if (n >= maxMarkers || mark.sprite < 0 || s_enemySlot[mark.sprite] < 0 || !Sv_Stands(&sprite[mark.sprite]))
            continue;
        spritetype const *const s = &sprite[mark.sprite];
        SurvivalMarker_t &m = markers[n++];
        m.x = s->x;
        m.y = s->y;
        m.z = s->z;
        m.kind = SURVIVAL_MARKER_ENEMY;
        m.dist = mark.dist / SV_METER;
        m.height = mark.height;
        m.here = 0;
        m.sprite = mark.sprite;
        // Its own height (a trooper is shorter than the tallest of its class; a shrunk one, smaller).
        // The pointer used to go 3200 over the tallest of its class: now half as far over its own
        // top, no more than about a third of its height (a shrunk one) or 4300.
        // Eased: when it changes action (stops to spit, ducks) the pointer glides down, never jumps.
        int32_t const target = Sv_DrawnHalfHeight(mark.sprite);
        int32_t &shown = s_markHalfH[mark.sprite];
        if (shown <= 0 || klabs(target - shown) < 64)
            shown = target;
        else
            shown += (target - shown) / 8;
        m.halfH = shown;
        int32_t const ownH = 2 * m.halfH, classH = 2 * s_classInfo[s_enemy[s_enemySlot[mark.sprite]].cls].halfH;
        m.gapZ = min(min((max(classH - ownH, 0) + 3200) / 2, ownH * 35 / 100), 4300);
        vec3_t const shift = Sv_DiverShift(playerNum, s->sectnum);
        m.shiftX = shift.x, m.shiftY = shift.y, m.shiftZ = shift.z;
    }

    return n;
}

// A team mate's mark in this player's view (game.cpp draws it, when they are out of plain view):
// while both are in the game and alive, from the countdown before the first wave to the last one's
// end. *shift: add it to where they are. A diver counts at the water's surface over them (as the
// enemy marks have it); seen by a diver, a team mate above the water moves with the under water copy.
int32_t Survival_AllyMarkSpot(int32_t const viewer, int32_t const ally, vec3_t *const shift)
{
    *shift = { 0, 0, 0 };
    if (!g_survivalMode || viewer == ally || (unsigned)viewer >= SV_MAX_HUMANS || (unsigned)ally >= SV_MAX_HUMANS
        || !Sv_PlayerAlive(viewer) || !Sv_PlayerAlive(ally) || s_parked[viewer] || s_parked[ally]
        || (s_state != SV_STATE_PREGAME && s_state != SV_STATE_WAVE && s_state != SV_STATE_REST))
        return 0;

    DukePlayer_t const *const aps = g_player[ally].ps;
    int32_t const allySect = sprite[aps->i].sectnum, viewerSect = sprite[g_player[viewer].ps->i].sectnum;
    int32_t const allyUnder = (unsigned)allySect < (unsigned)numsectors && s_waterSurface[allySect] >= 0;
    int32_t const viewerUnder = (unsigned)viewerSect < (unsigned)numsectors && s_waterSurface[viewerSect] >= 0;
    if (allyUnder && !viewerUnder)
    {
        vec3_t const spot = Sv_PlayerSpot(ally);
        *shift = { spot.x - aps->pos.x, spot.y - aps->pos.y, spot.z - aps->pos.z };
    }
    else if (viewerUnder && !allyUnder)
        *shift = Sv_DiverShift(viewer, allySect);
    return 1;
}

// The team mate whose view a dead player watches (dimmed, under the prompt), or -1: black.
int32_t Survival_WatchedPlayer(int32_t const playerNum)
{
    if (!g_survivalMode || (unsigned)playerNum >= SV_MAX_HUMANS || s_state == SV_STATE_OFF || s_parked[playerNum])
        return -1;
    int32_t const w = s_watching[playerNum];
    if (w < 0 || w == playerNum || Sv_PlayerAlive(playerNum))
        return -1;
    // (One who died since this tic began: already the next one, as the next tic will have it, not the
    // viewer's own body for a moment.)
    return Sv_PlayerAlive(w) ? w : Sv_NextWatched(playerNum, w);
}

// A down player's camera on the Duke they watch (a team mate, or their own body): 1 behind him,
// 2 slowly round him, 0 first person (the game's own view). G_DrawRooms.
int32_t Survival_DownCamera(int32_t const playerNum)
{
    if (!g_survivalMode || (unsigned)playerNum >= SV_MAX_HUMANS || s_state == SV_STATE_OFF || s_parked[playerNum]
        || !Sv_PlayerValid(playerNum) || Sv_PlayerAlive(playerNum))
        return 0;
    return s_downCam[playerNum] == 2 ? 0 : s_downCam[playerNum] + 1;
}

// The camera behind (Survival_DownCamera 1), as the right stick turned it: the angle added to the
// Duke's (q16) and 128 times the tangent of its height over his eyes (q16), between the last tic and
// this one by smoothRatio.
void Survival_DownCameraTurn(int32_t const playerNum, int32_t const smoothRatio, int32_t *const yaw, int32_t *const tilt)
{
    // (Not turned: no player; a Duke the turn was not for, as one died since this tic began.)
    if ((unsigned)playerNum >= MAXPLAYERS || Survival_WatchedPlayer(playerNum) != s_camTarget[playerNum])
    {
        *yaw = 0, *tilt = SV_CAMTILT_START << 16;
        return;
    }
    *yaw = s_camYaw[playerNum][1] + mulscale16(s_camYaw[playerNum][0] - s_camYaw[playerNum][1], smoothRatio);
    *tilt = s_camTilt[playerNum][1] + mulscale16(s_camTilt[playerNum][0] - s_camTilt[playerNum][1], smoothRatio);
}

// The cinematic camera's only kind of shot (sv_camshot, tests): 0 any.
int32_t Survival_DownCameraTestShot(int32_t const playerNum)
{
    return (unsigned)playerNum < MAXPLAYERS ? s_testShot[playerNum] : 0;
}

// The next wave's bosses as they will come (Sv_BossKindHere).
static int32_t Sv_NextWaveBosses(int32_t const wave, uint8_t *const bosses)
{
    int32_t const count = Sv_WaveBosses(wave, bosses, 16);
    for (int32_t i = 0; i < count; ++i)
        bosses[i] = (uint8_t)Sv_BossKindHere(bosses[i]);
    return count;
}

// "NEXT: OVERLORD", "NEXT: 3 BOSSES", "NEXT: AIR RAID" for the corner between waves.
static void Sv_NextShortLine(char *const out, int32_t const size)
{
    int32_t const wave = min<int32_t>(s_wave + 1, SURVIVAL_WAVES);
    uint8_t bosses[16];
    int32_t const count = Sv_NextWaveBosses(wave, bosses);
    int32_t emperor = 0;
    for (int32_t i = 0; i < count; ++i)
        emperor |= bosses[i] == SVK_EMPEROR;
    char name[32];
    if (emperor && count > 1)
        Bsnprintf(out, size, "NEXT: EMPEROR AND %d BOSS%s", count - 1, count > 2 ? "ES" : "");
    else if (count == 1 || emperor)
    {
        Bstrncpyz(name, s_kinds[emperor ? SVK_EMPEROR : bosses[0]].name, sizeof(name));
        Bstrupr(name);
        Bsnprintf(out, size, "NEXT: %s", name);
    }
    else if (count > 1)
        Bsnprintf(out, size, "NEXT: %d BOSSES", count);
    else
        Bsnprintf(out, size, "NEXT: %s", Sv_WaveDef(wave).name);
}

// "OVERLORD ON ITS WAY" for the corner while a boss of this wave waits for a spot (the enemy
// count includes it, with nothing on the map).
static void Sv_WaitingBossLine(char *const out, int32_t const size)
{
    int32_t count = 0, kind = -1;
    for (int32_t r = 0; r < s_reserveCount; ++r)
        if (s_kinds[s_reserve[r]].boss)
            ++count, kind = s_reserve[r];
    if (count == 1)
    {
        char name[32];
        Bstrncpyz(name, s_kinds[Sv_BossKindHere(kind)].name, sizeof(name));
        Bstrupr(name);
        Bsnprintf(out, size, "%s ON ITS WAY", name);
    }
    else if (count > 1)
        Bsnprintf(out, size, "%d BOSSES ON THEIR WAY", count);
    else if (s_squadWaiting && s_reserveCount > 0 && s_battalionCount == 0)
        Bsnprintf(out, size, "ENEMIES ON THEIR WAY");
}

int32_t Survival_HudLines(int32_t const playerNum, char lines[][32], int32_t const maxLines)
{
    if (!g_survivalMode || maxLines < 3 || s_state == SV_STATE_OFF)
        return 0;

    // Always: the wave, what is left of it (or when it starts) and the lives. Room permitting:
    // what comes next (between waves); for a player who is down, whose view they watch and how to
    // switch it.
    char extra[32] = "";
    int32_t n = 0;

    switch (s_state)
    {
        case SV_STATE_PREGAME:
        case SV_STATE_REST:
        {
            int32_t const length = s_state == SV_STATE_PREGAME ? SV_PREGAME_SECONDS : SV_REST_SECONDS;
            Bsnprintf(lines[n++], 32, "WAVE %d OF %d", s_wave + 1, SURVIVAL_WAVES);
            Bsnprintf(lines[n++], 32, "STARTS IN %d", max<int32_t>(1, length - s_stateTics / SV_TICS));
            Sv_NextShortLine(extra, sizeof(extra));
            break;
        }
        case SV_STATE_WAVE:
            Bsnprintf(lines[n++], 32, "WAVE %d OF %d", s_wave, SURVIVAL_WAVES);
            Bsnprintf(lines[n++], 32, "ENEMIES %d", Sv_EnemiesLeft());
            Sv_WaitingBossLine(extra, sizeof(extra));
            break;
        default:
            Bsnprintf(lines[n++], 32, "WAVE %d OF %d", s_wave, SURVIVAL_WAVES);
            break;
    }

    int32_t const watched = Survival_WatchedPlayer(playerNum);
    int32_t others = 0;
    for (int32_t q = 0; q < SV_MAX_HUMANS; ++q)
        others += q != playerNum && Sv_PlayerAlive(q);
    int32_t const switchHint = watched >= 0 && others >= 2;
    // Between waves: the button that cuts the wait short (Sv_CheckRestSkip): R3 on a controller.
    int32_t const skipHint = Sv_RestSkippable() && Sv_PlayerAlive(playerNum) && !s_parked[playerNum];
    // Down, once the prompt is up: the buttons that change the camera (Sv_UpdatePlayers).
    int32_t const camHint = Sv_PlayerValid(playerNum) && !Sv_PlayerAlive(playerNum) && !s_parked[playerNum]
                            && s_tic - s_deathTic[playerNum] >= 2 * SV_TICS;
    int32_t const pad = !G_PlayerHasKeyboard(playerNum);
    char nextButton[24] = "FIRE", camButtons[48] = "WHEEL";
    if (pad)
    {
        char button1[24], button2[24];
        G_GetPlayerButtonName(playerNum, gamefunc_Fire, nextButton, sizeof(nextButton));
        G_GetPlayerButtonName(playerNum, gamefunc_Previous_Weapon, button1, sizeof(button1));
        G_GetPlayerButtonName(playerNum, gamefunc_Next_Weapon, button2, sizeof(button2));
        Bsnprintf(camButtons, sizeof(camButtons), "%s/%s", button1, button2);
    }
    if (extra[0] && n + 2 + (watched >= 0) + switchHint + skipHint <= maxLines)  // (before the camera line: a boss on its way)
        Bstrncpyz(lines[n++], extra, 32);
    Bsnprintf(lines[n++], 32, "LIVES %d", s_lives);
    if (skipHint && n < maxLines)
        Bsnprintf(lines[n++], 32, "%s: SKIP THE WAIT", pad ? "R3" : "ENTER");
    if (watched >= 0 && n < maxLines)
        Bsnprintf(lines[n++], 32, "WATCHING P%d", watched + 1);
    // (On one line when there is no room for two.) The camera's name for 3 seconds once the hint comes
    // up and after each change of camera.
    if (camHint && s_tic - max(s_camNameTic[playerNum], s_deathTic[playerNum] + 2 * SV_TICS) < 3 * SV_TICS && n < maxLines)
    {
        if (switchHint && n + 1 < maxLines)
            Bsnprintf(lines[n++], 32, "%s: NEXT", nextButton);
        if (s_downCam[playerNum] == 0)
            Bsnprintf(lines[n++], 32, "THIRD PERSON: %s TURNS", pad ? "R STICK" : "MOUSE");
        else
            Bstrncpyz(lines[n++], s_downCam[playerNum] == 1 ? "CINEMATIC CAMERA" : "FIRST PERSON", 32);
    }
    else if (switchHint && camHint && n + 1 == maxLines)
        Bsnprintf(lines[n++], 32, "%s: NEXT  %s: CAMERA", nextButton, camButtons);
    else
    {
        if (switchHint && n < maxLines)
            Bsnprintf(lines[n++], 32, "%s: NEXT", nextButton);
        if (camHint && n < maxLines)
            Bsnprintf(lines[n++], 32, "%s: CAMERA", camButtons);
    }
    return n;
}

// The next wave's boss, or its name, for the countdown before it ("2 BOSSES APPROACH" when one
// line can't say them all).
static void Sv_NextWaveLine(char *const line, int32_t const size)
{
    int32_t const wave = min<int32_t>(s_wave + 1, SURVIVAL_WAVES);
    uint8_t bosses[16];
    char line1[40], line2[40];
    int32_t const count = Sv_NextWaveBosses(wave, bosses);
    if (Sv_BossLines(bosses, count, line1, line2, (int32_t)sizeof(line1)))
    {
        int32_t emperor = 0;
        for (int32_t i = 0; i < count; ++i)
            emperor |= bosses[i] == SVK_EMPEROR;
        if (line2[0] && !emperor)
            Bsnprintf(line, size, "%d BOSSES APPROACH", count);
        else
            Bstrncpyz(line, line1, size);
    }
    else
        Bstrncpyz(line, Sv_WaveDef(wave).name, size);
}


// When the next extra life comes, for a player with no life to enter on.
static void Sv_NextLifeLine(char *const out, int32_t const size)
{
    if (Sv_ExtraLifePresent())
    {
        Bstrncpyz(out, "AN EXTRA LIFE IS ON THE MAP", size);
        return;
    }
    for (int32_t w = max<int32_t>(s_wave, 1); w < SURVIVAL_WAVES; ++w)
        if (Sv_WaveDef(w).extraLife && (w > s_wave || s_state == SV_STATE_WAVE || s_state == SV_STATE_PREGAME))
        {
            Bsnprintf(out, size, "EXTRA LIFE AFTER WAVE %d", w);
            return;
        }
    Bstrncpyz(out, "NO MORE EXTRA LIVES", size);
}

// "2 LIVES LEFT", "1 LIFE LEFT", "NO LIVES LEFT".
static void Sv_LivesLeftText(char *const out, int32_t const size)
{
    if (s_lives == 1)
        Bstrncpyz(out, "1 LIFE LEFT", size);
    else if (s_lives <= 0)
        Bstrncpyz(out, "NO LIVES LEFT", size);
    else
        Bsnprintf(out, size, "%d LIVES LEFT", s_lives);
}

int32_t Survival_HudBanner(int32_t const playerNum, char *const line1, char *const line2, int32_t const size)
{
    if (!g_survivalMode || s_state == SV_STATE_OFF)
        return 0;

    line1[0] = line2[0] = '\0';

    int32_t const ending = s_state == SV_STATE_VICTORY || s_state == SV_STATE_GAMEOVER || s_state == SV_STATE_ENDED;
    int32_t const valid = Sv_PlayerValid(playerNum);
    int32_t const allDown = s_state == SV_STATE_WAVE && Sv_AlivePlayers() == 0 && s_lives > 0;
    int32_t const downLeft = max<int32_t>(1, SV_ALL_DOWN_SECONDS - (s_allDownTic ? (s_tic - s_allDownTic) / SV_TICS : 0));

    if (!ending && valid
        && (s_parked[playerNum]
            || (!Sv_PlayerAlive(playerNum) && (s_freeRespawn[playerNum] || s_tic - s_deathTic[playerNum] >= 2 * SV_TICS))))
    {
        int32_t const parked = s_parked[playerNum];
        char button[24];
        G_GetPlayerButtonName(playerNum, gamefunc_Open, button, sizeof(button));
        if (s_freeRespawn[playerNum])
        {
            Bstrncpyz(line1, "FREE RESPAWN", size);
            Bstrncpyz(line2, "GET READY", size);
        }
        else if (s_lives <= 0)
        {
            Bstrncpyz(line1, "NO LIVES LEFT", size);
            if (parked)
                Sv_NextLifeLine(line2, size);
            else
                Bstrncpyz(line2, "WAIT FOR THE WAVE TO END", size);
        }
        else if (allDown && Sv_AutoRespawnPlayer() == playerNum)
        {
            // Everybody down: this player comes back by itself in a moment.
            Bsnprintf(line1, size, "%s IN %d FOR 1 LIFE", parked ? "ENTER" : "RESPAWN", downLeft);
            Bsnprintf(line2, size, "%s: %s NOW", button, parked ? "ENTER" : "RESPAWN");
        }
        else if (allDown)
        {
            Bstrncpyz(line1, "ALL PLAYERS DOWN", size);
            Bsnprintf(line2, size, "%s: %s FOR 1 LIFE", button, parked ? "ENTER" : "RESPAWN");
        }
        else if (parked)
        {
            Bsnprintf(line1, size, "%s: ENTER FOR 1 LIFE", button);
            Bsnprintf(line2, size, "TEAM LIVES %d", s_lives);
        }
        else if (s_state == SV_STATE_WAVE)
        {
            Bsnprintf(line1, size, "%s: RESPAWN FOR 1 LIFE", button);
            Bstrncpyz(line2, "OR WAIT FOR THE WAVE TO END", size);
        }
        else
            Bstrncpyz(line1, "GET READY", size);
        return 1;
    }

    // What just happened first; then the countdown to the next wave, with its boss or its name.
    if (s_tic < s_bannerUntil || ending)
    {
        Bstrncpyz(line1, s_banner1, size);
        Bstrncpyz(line2, s_banner2, size);
        if (s_bannerLivesLine)
            Sv_LivesLeftText(line2, size);
        if (line1[0] != '\0')
            return 1;
    }

    if ((s_state == SV_STATE_REST && s_stateTics >= (SV_REST_SECONDS - 5) * SV_TICS)
        || (s_state == SV_STATE_PREGAME && s_stateTics >= (SV_PREGAME_SECONDS - 5) * SV_TICS))
    {
        int32_t const length = s_state == SV_STATE_REST ? SV_REST_SECONDS : SV_PREGAME_SECONDS;
        Bsnprintf(line1, size, "WAVE %d IN %d", s_wave + 1, max<int32_t>(1, length - s_stateTics / SV_TICS));
        Sv_NextWaveLine(line2, size);
        return 1;
    }

    return 0;
}

//////////////////////////////////////////////////////////////////////////////
// Results screen
//////////////////////////////////////////////////////////////////////////////

char const *Survival_ResultTitle(void)
{
    return s_victory ? "YOU SURVIVED" : "GAME OVER";
}

// The results screen's two buttons, named for player 1's controller (or keyboard).
void Survival_ResultPrompts(char *const again, char *const menu, int32_t const size)
{
    int32_t const pad = !G_PlayerHasKeyboard(myconnectindex);
    Bsnprintf(again, size, "%s: PLAY AGAIN", pad ? "A" : "ENTER");
    Bsnprintf(menu, size, "%s: MENU", pad ? "B" : "ESC");
}

// The results screen's loop: 1 = A or Enter, PLAY AGAIN (the same game from wave 1); 2 = B, Start or
// Escape, back to Survival Options; 0 = nothing pressed yet.
int32_t Survival_ResultChoice(void)
{
    // Enter or A only: I_AdvanceTrigger() takes Space too, which is Jump in a game.
    int32_t const choice = I_TextSubmit() ? 1 : (I_ReturnTrigger() || I_EscapeTrigger()) ? 2 : 0;
    s_playAgain = choice == 1;
    return choice;
}

int32_t Survival_ResultVictory(void) { return s_victory; }
int32_t Survival_ResultWaves(void) { return s_wavesCleared; }
int32_t Survival_ResultKills(void) { return s_kills; }
int32_t Survival_ResultLives(void) { return s_lives; }
int32_t Survival_ResultExtraLives(void) { return s_extraLivesTaken; }
char const *Survival_ResultDifficulty(void) { return s_difficultyHud[s_difficulty]; }

int32_t Survival_ResultSeconds(void)
{
    int32_t const end = s_endTic ? s_endTic : s_tic;
    return s_firstWaveTic ? max<int32_t>(0, (end - s_firstWaveTic) / SV_TICS) : 0;
}

// BY ENEMIES: the kills no player made (those of players who left were theirs).
int32_t Survival_ResultOtherKills(void)
{
    int32_t credited = s_departedKills;
    for (int32_t p = 0; p < MAXPLAYERS; ++p)
        credited += s_playerKills[p];
    return max<int32_t>(0, s_kills - credited);
}

// The kill streak at the top left of a player's view: the number (0: none to show), how opaque it
// is (0-255) and the tics since it last went up (-1 while it is still counting up: its pop).
int32_t Survival_HudStreak(int32_t const playerNum, int32_t *const alpha, int32_t *const popTics)
{
    if (!g_survivalMode || (unsigned)playerNum >= MAXPLAYERS || !Sv_StreakOnScreen(playerNum))
        return 0;
    int32_t const left = (SV_STREAK_SECONDS + SV_STREAK_LINGER_SECONDS) * SV_TICS - (s_tic - s_streakTic[playerNum]);  // tics before it goes
    *alpha = clamp(scale(left, 255, SV_STREAK_FADE_TICS), 0, 255);
    *popTics = s_streakShown[playerNum] < s_streakKills[playerNum] ? -1 : s_tic - s_streakStepTic[playerNum];
    return s_streakShown[playerNum];
}

int32_t Survival_ResultPlayerKills(int32_t const playerNum)
{
    return (unsigned)playerNum < MAXPLAYERS ? s_playerKills[playerNum] : 0;
}

int32_t Survival_ResultPlayerDeaths(int32_t const playerNum)
{
    return (unsigned)playerNum < MAXPLAYERS ? s_playerDeaths[playerNum] : 0;
}

int32_t Survival_ResultPlayerLivesFound(int32_t const playerNum)
{
    return (unsigned)playerNum < MAXPLAYERS ? s_playerLivesFound[playerNum] : 0;
}

// MAX COMBO: the highest number the player's kill streak reached (1: kills, but never two in a row).
int32_t Survival_ResultPlayerBestStreak(int32_t const playerNum)
{
    return (unsigned)playerNum < MAXPLAYERS ? s_playerBestStreak[playerNum] : 0;
}

//////////////////////////////////////////////////////////////////////////////
// Command line, console, test harness
//////////////////////////////////////////////////////////////////////////////

static int32_t s_cmdStartPending;
static int32_t s_testKillDist;  // sv_testkill: enemies this close to a player die (soak tests)
static int32_t s_testKillSight; // ... and those in sight this close (0: 20 m)
int32_t        g_survivalSpeed = 1;  // -svspeed, sv_speed: game tics per frame (tests run the game faster)

static void Sv_SetOption(int32_t const index, char const *const text)
{
    switch (index)
    {
        case 0: g_survivalOptions.players    = Batol(text); break;
        case 1: g_survivalOptions.level      = DukeMatch_ParseLevel(text); break;
        case 2: g_survivalOptions.difficulty = Batol(text); break;
        case 3: g_survivalOptions.startWave  = Batol(text); break;
    }
}

// "2,E4L2,1,1": players, map (or its number), difficulty, first wave. What is left out stays as it is.
static void Sv_ReadOptions(char const *p)
{
    for (int32_t i = 0; i < 4; ++i)
    {
        if (!*p)
            break;
        if (*p != ',')
            Sv_SetOption(i, p);
        while (*p && *p != ',')
            ++p;
        if (*p == ',')
            ++p;
    }
}

// -survival [players,map,difficulty[,wave]]  start a Survival game (1-4; E4L2 or episode * 64 + level from 0; 0-3; 1-10)
// -svlog [level]                             wave events and status every 10 s (2: every enemy)
// -svseed n                                  the same spawns every run (tests)
// -svspeed n                                 n game tics per frame: a faster game for soak tests
int32_t Survival_ParseCommandLineArg(char const *const arg, int32_t const argc, char const *const *const argv, int32_t *const index)
{
    char const *const value = *index + 1 < argc && argv[*index + 1][0] != '-' ? argv[*index + 1] : nullptr;
    if (!Bstrcasecmp(arg, "survival"))
    {
        s_cmdStartPending = 1;
        g_noLogo = 1;
        if (value)
            Sv_ReadOptions(value);
    }
    else if (!Bstrcasecmp(arg, "svlog"))
        g_survivalLog = value ? max<int32_t>(1, Batol(value)) : 1;
    else if (!Bstrcasecmp(arg, "svseed"))
        s_fixedSeed = value ? (uint32_t)Batol(value) : 1;
    else if (!Bstrcasecmp(arg, "svspeed"))
        g_survivalSpeed = value ? clamp<int32_t>(Batol(value), 1, 16) : 2;
    else
        return 0;
    *index += value ? 2 : 1;
    return 1;
}

int32_t Survival_ConsumeCommandLineStart(void)
{
    if (!s_cmdStartPending)
        return 0;
    s_cmdStartPending = 0;
    Survival_StartGame();
    return 1;
}

// An enemy that gets this close to a player, or within 8 m and in sight of one (where shooters
// stop to fire), is hit as if the player had shot it.
static void Sv_TestKill(void)
{
    if (s_testKillDist <= 0)
        return;

    static int32_t turn;
    for (int32_t i = 0; i < s_enemyCount; ++i)
    {
        SvEnemy_t &e = s_enemy[i];
        spritetype const *const s = &sprite[e.sprite];
        if (s->extra <= 0 || s->statnum == MAXSTATUS)
            continue;
        if (e.testKilled)
        {
            // Still standing a second after the hit (pending damage): taken off and counted.
            if (s_tic - e.testKillTic >= SV_TICS)
            {
                SVLOG(1, "test kill: %s (sprite %d) ignored the hit: taken off\n", s_kinds[e.kind].name, e.sprite);
                A_DeleteSprite(e.sprite);
            }
            continue;
        }
        // Every living player in range, then one of them in turn: the kills go round the team.
        int32_t inRange[SV_MAX_HUMANS], inRangeCount = 0;
        for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
        {
            if (!Sv_PlayerAlive(p))
                continue;
            DukePlayer_t const *const ps = g_player[p].ps;
            int32_t const dist = FindDistance2D(ps->pos.x - s->x, ps->pos.y - s->y);
            // Bosses fire from far away: in sight within 40 m counts for them (the Cycloid Emperor
            // never leaves Stadium's field: anywhere in sight).
            // An enemy standing in sight for 30 s without getting closer (a column jammed far
            // off): at any range.
            int32_t const standing = e.unseen == 0 && (e.noProgress >= 30 || e.stuck >= 30);
            int32_t const sightDist = e.kind == SVK_EMPEROR || standing ? 200 * SV_METER
                                    : s_kinds[e.kind].boss ? max(s_testKillSight, 40 * SV_METER)
                                                           : max(s_testKillDist, s_testKillSight > 0 ? s_testKillSight : 20 * SV_METER);
            if (dist < s_testKillDist
                || (dist < sightDist
                    && cansee(ps->pos.x, ps->pos.y, ps->pos.z, ps->cursectnum, s->x, s->y, s->z - (24 << 8), s->sectnum)))
                inRange[inRangeCount++] = p;
        }
        if (inRangeCount > 0)
        {
            int32_t const p = inRange[turn++ % inRangeCount];
            DukePlayer_t const *const ps = g_player[p].ps;
            int32_t const dist = FindDistance2D(ps->pos.x - s->x, ps->pos.y - s->y);
            {
                // A hit as if the player had shot it: the enemy dies its normal death (a hit
                // already on its way is replaced).
                actor[e.sprite].htpicnum = SHOTSPARK1;
                actor[e.sprite].htextra = 32000;
                actor[e.sprite].htowner = ps->i;
                actor[e.sprite].htang = s->ang;
                SVLOG(1, "test kill: %s reached player %d after %.1f s (%d m)\n", s_kinds[e.kind].name, p + 1, (s_tic - e.spawnTic) / (double)SV_TICS,
                      dist / SV_METER);
                e.testKilled = 1;
                e.testKillTic = s_tic;
            }
        }
    }
}

void Survival_MainLoopUpdate(void)
{
    if (g_survivalMode)
        Sv_TestKill();
}

static int osdcmd_sv_status(osdcmdptr_t UNUSED(parm))
{
    UNREFERENCED_CONST_PARAMETER(parm);
    if (!g_survivalMode)
    {
        OSD_Printf("Not in a Survival game.\n");
        return OSDCMD_OK;
    }
    int32_t const savedLog = g_survivalLog;
    g_survivalLog = max<int32_t>(g_survivalLog, 2);
    Sv_LogStatus();
    g_survivalLog = savedLog;
    return OSDCMD_OK;
}

static int osdcmd_sv_start(osdcmdptr_t parm)
{
    for (int32_t i = 0; i < parm->numparms; ++i)
        Sv_SetOption(i, parm->parms[i]);
    Survival_StartGame();
    return OSDCMD_OK;
}

static int osdcmd_sv_speed(osdcmdptr_t parm)
{
    if (parm->numparms == 1)
        g_survivalSpeed = clamp<int32_t>(Batol(parm->parms[0]), 1, 16);
    OSD_Printf("sv_speed %d\n", g_survivalSpeed);
    return OSDCMD_OK;
}

static int osdcmd_sv_killall(osdcmdptr_t parm)
{
    if (!g_survivalMode)
        return OSDCMD_OK;

    s_reserveCount = 0;
    s_battalionCount = 0;
    s_killAllUntil = s_tic + SV_TICS;

    // sv_killall <n>: the n enemies farthest from the players by the way (no way: farthest) stay.
    s_killAllSpareCount = 0;
    int32_t const leave = parm->numparms >= 1 ? clamp<int32_t>(Batol(parm->parms[0]), 0, (int32_t)ARRAY_SIZE(s_killAllSpare)) : 0;
    for (int32_t n = 0; n < leave; ++n)
    {
        int32_t best = -1, bestCost = -1;
        for (int32_t i = 0; i < s_enemyCount; ++i)
        {
            SvEnemy_t const &e = s_enemy[i];
            int32_t taken = 0;
            for (int32_t k = 0; k < s_killAllSpareCount; ++k)
                taken |= s_killAllSpare[k] == e.sprite;
            if (taken || !Sv_EnemyAlive(e))
                continue;
            spritetype const *const es = &sprite[e.sprite];
            vec2_t const pos = { es->x, es->y };
            int32_t const cost = Sv_NearestPathCost(e.cls, es->sectnum, pos, nullptr);
            if (cost > bestCost)
                best = i, bestCost = cost;
        }
        if (best < 0)
            break;
        s_killAllSpare[s_killAllSpareCount++] = s_enemy[best].sprite;
        OSD_Printf("SV: sv_killall leaves %s (sprite %d) in sect %d, %d m by the way\n", s_kinds[s_enemy[best].kind].name,
                   s_enemy[best].sprite, (int32_t)sprite[s_enemy[best].sprite].sectnum, bestCost >= SV_UNREACHABLE ? -1 : bestCost / SV_METER);
    }
    OSD_Printf("SV: killing %d enemies\n", s_enemyCount - s_killAllSpareCount);
    return OSDCMD_OK;
}

static int osdcmd_sv_nosteer(osdcmdptr_t parm)
{
    s_noSteer = parm->numparms >= 1 ? Batol(parm->parms[0]) != 0 : !s_noSteer;
    OSD_Printf("SV: enemy steering %s\n", s_noSteer ? "off (the game's own only)" : "on");
    return OSDCMD_OK;
}

static int osdcmd_sv_nosight(osdcmdptr_t parm)
{
    s_noSight = parm->numparms >= 1 ? Batol(parm->parms[0]) != 0 : !s_noSight;
    OSD_Printf("SV: places in sight of the player %s\n", s_noSight ? "off (round to the player only)" : "on");
    return OSDCMD_OK;
}

// sv_trapinfo: every player and every tracked enemy, with what the trapped rules see (test aid).
static int osdcmd_sv_trapinfo(osdcmdptr_t UNUSED(parm))
{
    UNREFERENCED_CONST_PARAMETER(parm);
    if (!g_survivalMode)
        return OSDCMD_OK;
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
    {
        if (!Sv_PlayerValid(p))
            continue;
        DukePlayer_t const *const ps = g_player[p].ps;
        int32_t const sect = sprite[ps->i].sectnum;
        OSD_Printf("SV: trapinfo t=%ds: player %d %s at %d,%d,%d sect %d lotag %d, still %ds, in there %ds%s\n", s_tic / SV_TICS, p + 1,
                   Sv_PlayerAlive(p) ? (Sv_PlayerInWater(p) ? "alive, in the water" : s_flowLowRoot[p][SV_CLASS_WALK] ? "alive, crawling" : "alive") : "down",
                   ps->pos.x, ps->pos.y, ps->pos.z, sect, (unsigned)sect < (unsigned)numsectors ? (int32_t)sector[sect].lotag : -1,
                   (s_tic - s_stillTic[p]) / SV_TICS, (s_tic - s_dryTic[p]) / SV_TICS, s_outOfReach[p] ? ", out of the walkers' reach" : "");
    }
    for (int32_t i = 0; i < s_enemyCount; ++i)
    {
        SvEnemy_t const &e = s_enemy[i];
        spritetype const *const s = &sprite[e.sprite];
        actor_t const *const a = &actor[e.sprite];
        int32_t const moveId = AC_MOVE_ID(a->t_data);
        int32_t const wantsToMove = moveId > 0 && moveId < g_scriptSize - 1 && apScript[moveId] > 0;
        vec2_t const here = { s->x, s->y };
        int32_t const way = Sv_NearestPathCost(e.cls, s->sectnum, here, nullptr);
        int32_t const straight = Sv_NearestPlayerDist(s->x, s->y, s->z);
        int32_t nearCount = 0;
        int32_t const queued = Sv_Queued(e, s, &nearCount);
        OSD_Printf("SV: trapinfo %s spr=%d sect=%d lotag=%d at %d,%d,%d hp=%d stat=%d target=%d way=%dm straight=%dm pathCost=%dm direct=%d seen=%d "
                   "hidden=%d stuck=%d tries=%d noprog=%d unreach=%d trapped=%c queued=%d/%d edge=%d looping=%d loopFar=%dm loopSects=%d void=%d "
                   "classReach=%d wantsMove=%d move=%d ai=%d act=%d xvel=%d pathUntil=%d unstickUntil=%d lastWall=%d wp=%d,%d\n",
                   s_kinds[e.kind].name, e.sprite, (int32_t)s->sectnum, (unsigned)s->sectnum < (unsigned)numsectors ? (int32_t)sector[s->sectnum].lotag : -1,
                   s->x, s->y, s->z, (int32_t)s->extra, (int32_t)s->statnum, e.target, way < SV_UNREACHABLE ? way / SV_METER : -1,
                   straight < INT32_MAX ? straight / SV_METER : -1, e.pathCost < SV_UNREACHABLE ? e.pathCost / SV_METER : -1, e.direct,
                   Sv_EnemyVisibleToPlayers(s, s_classInfo[e.cls].halfH), e.hiddenRun, e.stuck, e.unstickTries, e.noProgress, e.unreachable,
                   e.trapped ? e.trapped : '-', queued, nearCount, Sv_WaitingAtEdge(e, s), e.looping, e.loopFar / SV_METER,
                   e.loopSects, e.loopVoid, Sv_ClassReachable(e.cls), wantsToMove, moveId, (int32_t)AC_AI_ID(a->t_data), (int32_t)AC_ACTION_ID(a->t_data),
                   (int32_t)s->xvel, max<int32_t>(0, e.pathUntil - s_tic), max<int32_t>(0, e.unstickUntil - s_tic), e.lastWall, e.wp.x, e.wp.y);
    }
    return OSDCMD_OK;
}

static int osdcmd_sv_wave(osdcmdptr_t parm)
{
    if (!g_survivalMode || parm->numparms != 1)
        return OSDCMD_SHOWHELP;

    osdcmd_sv_killall(parm);
    s_wave = clamp<int32_t>(Batol(parm->parms[0]), 1, SURVIVAL_WAVES) - 1;
    s_state = SV_STATE_REST;
    s_stateTics = SV_REST_SECONDS * SV_TICS - SV_TICS;
    return OSDCMD_OK;
}

// Test aids for joining and dying: sv_killplayer <1-4>, sv_open <1-4>.
static int osdcmd_sv_killplayer(osdcmdptr_t parm)
{
    if (!g_survivalMode || parm->numparms != 1)
        return OSDCMD_SHOWHELP;
    int32_t const playerNum = Batol(parm->parms[0]) - 1;
    if (Sv_PlayerAlive(playerNum))
    {
        s_noGod[playerNum] = 1;
        sprite[g_player[playerNum].ps->i].extra = 0;
    }
    return OSDCMD_OK;
}

static int osdcmd_sv_warp(osdcmdptr_t parm)
{
    if (!g_survivalMode || parm->numparms < 4)
        return OSDCMD_SHOWHELP;
    int32_t const playerNum = Batol(parm->parms[0]) - 1, x = Batol(parm->parms[1]), y = Batol(parm->parms[2]);
    int32_t const sectNum = Batol(parm->parms[3]);
    if (!Sv_PlayerAlive(playerNum) || (unsigned)sectNum >= (unsigned)numsectors)
        return OSDCMD_OK;
    DukePlayer_t &ps = *g_player[playerNum].ps;
    ps.pos = ps.opos = { x, y, getflorzofslope(sectNum, x, y) - PHEIGHT };
    if (parm->numparms > 4)
        ps.q16ang = ps.oq16ang = fix16_from_int(Batol(parm->parms[4]) & 2047);
    ps.cursectnum = sectNum;
    changespritesect(ps.i, sectNum);
    setsprite(ps.i, &ps.pos);
    return OSDCMD_OK;
}

static int osdcmd_sv_open(osdcmdptr_t parm)
{
    if (!g_survivalMode || parm->numparms != 1)
        return OSDCMD_SHOWHELP;
    int32_t const playerNum = Batol(parm->parms[0]) - 1;
    if ((unsigned)playerNum < MAXPLAYERS)
        s_testOpen[playerNum] = 1;
    return OSDCMD_OK;
}

// sv_camera <1-4> <prev | next>: as if that player pressed LB / RB (a down player's camera).
static int osdcmd_sv_camera(osdcmdptr_t parm)
{
    if (!g_survivalMode || parm->numparms != 2)
        return OSDCMD_SHOWHELP;
    int32_t const playerNum = Batol(parm->parms[0]) - 1;
    if ((unsigned)playerNum < MAXPLAYERS)
        s_testCam[playerNum] = Bstrcasecmp(parm->parms[1], "prev") ? 1 : -1;
    return OSDCMD_OK;
}

// sv_camshot <1-4> <0-5>: the cinematic camera of that player shows only shots of this kind (0: any;
// 1 low by an enemy, 2 low behind, 3 low in front, 4 high, 5 still and turning) (test aid).
static int osdcmd_sv_camshot(osdcmdptr_t parm)
{
    if (!g_survivalMode || parm->numparms != 2)
        return OSDCMD_SHOWHELP;
    int32_t const playerNum = Batol(parm->parms[0]) - 1;
    if ((unsigned)playerNum < MAXPLAYERS)
        s_testShot[playerNum] = (int8_t)clamp(Batol(parm->parms[1]), 0, 5);
    return OSDCMD_OK;
}

// sv_camturn <1-4> <degrees> [degrees up 3-56]: as if that player turned the camera behind with the
// right stick, round the Duke (and up or down) (test aid).
static int osdcmd_sv_camturn(osdcmdptr_t parm)
{
    if (!g_survivalMode || parm->numparms < 2 || parm->numparms > 3)
        return OSDCMD_SHOWHELP;
    int32_t const playerNum = Batol(parm->parms[0]) - 1;
    if ((unsigned)playerNum >= MAXPLAYERS)
        return OSDCMD_SHOWHELP;
    int32_t const turn = scale(Batol(parm->parms[1]) % 360, 2048, 360) << 16;
    int32_t const yaw = s_camYaw[playerNum][0] + turn;
    int32_t const wrap = yaw > (2048 << 16) ? -(2048 << 16) : yaw < -(2048 << 16) ? 2048 << 16 : 0;
    s_camYaw[playerNum][0] += turn + wrap;
    s_camYaw[playerNum][1] += turn + wrap;
    if (parm->numparms == 3)
    {
        int32_t const up = clamp(Batol(parm->parms[2]), 3, 56);
        s_camTilt[playerNum][0] = s_camTilt[playerNum][1] =
            clamp((int32_t)(tanf(up * (fPI / 180.f)) * 128.f * 65536.f), SV_CAMTILT_MIN << 16, SV_CAMTILT_MAX << 16);
    }
    return OSDCMD_OK;
}

// sv_leave <player>: that player leaves, as with Disconnect Player in the pause menu (test aid).
static int osdcmd_sv_leave(osdcmdptr_t parm)
{
    if (!g_survivalMode || parm->numparms != 1)
        return OSDCMD_SHOWHELP;
    int32_t const playerNum = Batol(parm->parms[0]) - 1;
    if (Sv_PlayerValid(playerNum) && playerNum != myconnectindex)
        G_DisconnectSplitScreenPlayer(playerNum);
    return OSDCMD_OK;
}

// sv_extralife [here]: places the extra life now (here: on player 1, to test taking it).
static int osdcmd_sv_extralife(osdcmdptr_t parm)
{
    if (!g_survivalMode)
        return OSDCMD_SHOWHELP;
    Sv_PlaceExtraLife();
    if (parm->numparms == 1 && Sv_ExtraLifePresent() && Sv_PlayerAlive(0))
    {
        DukePlayer_t const *const ps = g_player[0].ps;
        vec3_t const pos = { ps->pos.x, ps->pos.y, sprite[ps->i].z };
        Sv_MoveLifeSymbol(pos);
    }
    return OSDCMD_OK;
}

// sv_giveall: every player gets every weapon with full ammo ("give" reaches player 1 only).
static int osdcmd_sv_giveall(osdcmdptr_t parm)
{
    UNREFERENCED_CONST_PARAMETER(parm);
    if (!g_survivalMode)
        return OSDCMD_OK;
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
    {
        if (!Sv_PlayerValid(p))
            continue;
        DukePlayer_t *const ps = g_player[p].ps;
        for (int32_t w = PISTOL_WEAPON; w < MAX_WEAPONS; ++w)
        {
            P_AddAmmo(ps, w, ps->max_ammo_amount[w]);
            ps->gotweapon |= 1u << w;
        }
    }
    OSD_Printf("SV: every player has every weapon\n");
    return OSDCMD_OK;
}

static int osdcmd_sv_lives(osdcmdptr_t parm)
{
    if (!g_survivalMode || parm->numparms != 1)
        return OSDCMD_SHOWHELP;
    if (s_state == SV_STATE_GAMEOVER || s_state == SV_STATE_VICTORY || s_state == SV_STATE_ENDED)
    {
        OSD_Printf("sv_lives: the game is over\n");
        return OSDCMD_OK;
    }
    s_lives = clamp<int32_t>(Batol(parm->parms[0]), 0, 99);
    return OSDCMD_OK;
}

static int osdcmd_sv_maxalive(osdcmdptr_t parm)
{
    if (parm->numparms == 1)
        s_maxAlive = clamp<int32_t>(Batol(parm->parms[0]), 4, SV_MAX_ENEMIES);
    OSD_Printf("sv_maxalive %d\n", s_maxAlive);
    return OSDCMD_OK;
}


static int osdcmd_sv_testkill(osdcmdptr_t parm)
{
    if (parm->numparms >= 1)
        s_testKillDist = max<int32_t>(0, Batol(parm->parms[0]));
    if (parm->numparms >= 2)
        s_testKillSight = max<int32_t>(0, Batol(parm->parms[1])) * SV_METER;
    OSD_Printf("sv_testkill %d (in sight: %d m)\n", s_testKillDist, s_testKillSight > 0 ? s_testKillSight / SV_METER : 20);
    return OSDCMD_OK;
}

// sv_shrinkinfo: every Survival enemy's health, size and shrinker hits (test aid).
static int osdcmd_sv_shrinkinfo(osdcmdptr_t parm)
{
    UNREFERENCED_CONST_PARAMETER(parm);
    for (int32_t i = 0; i < s_enemyCount; ++i)
    {
        SvEnemy_t const &e = s_enemy[i];
        spritetype const *const s = &sprite[e.sprite];
        OSD_Printf("SV: shrink info: %s (sprite %d, tile %d, pal %d) health %d of %d, size %d x %d, shrinker hits %d of %d\n",
                   s_kinds[e.kind].name, (int32_t)e.sprite, (int32_t)s->picnum, (int32_t)s->pal, (int32_t)s->extra, e.fullHealth,
                   (int32_t)s->xrepeat, (int32_t)s->yrepeat, (int32_t)e.shrinkHits, (int32_t)s_shrinkHitsNeeded[e.kind]);
    }
    return OSDCMD_OK;
}

// sv_emperorfield [x1 y1 [x2 y2 ...] | none]: sets this map's Cycloid Emperor field for this game
// (the next wave 10 brings it there), then prints the field (each point's sector, the room there,
// its spawn points the Emperor fits at) and the Emperor while it lives.
static int osdcmd_sv_emperorfield(osdcmdptr_t parm)
{
    if (!g_survivalMode)
        return OSDCMD_OK;
    if (parm->numparms == 1 && !Bstrcasecmp(parm->parms[0], "none"))
        Sv_SetEmperorField(nullptr, 0);
    else if (parm->numparms >= 2)
    {
        vec2_t points[SV_MAX_FIELD_POINTS];
        int32_t count = 0;
        for (int32_t i = 0; i + 1 < parm->numparms && count < SV_MAX_FIELD_POINTS; i += 2)
            points[count++] = { Batol(parm->parms[i]), Batol(parm->parms[i + 1]) };
        Sv_SetEmperorField(points, count);
    }
    else if (parm->numparms == 1)
        return OSDCMD_SHOWHELP;

    if (!Sv_HasEmperorField())
        OSD_Printf("SV: emperor field: none on level %d (wave 10 has no Cycloid Emperor)\n", s_level);
    for (int32_t i = 0; i < s_fieldPointCount; ++i)
    {
        int32_t const sectNum = s_fieldPointSect[i];
        vec2_t const p = s_fieldPoint[i];
        if (sectNum < 0)
        {
            OSD_Printf("SV: emperor field: point %d at %d,%d: in no sector\n", i + 1, p.x, p.y);
            continue;
        }
        int32_t const floorZ = getflorzofslope(sectNum, p.x, p.y);
        int32_t const gap = floorZ - getceilzofslope(sectNum, p.x, p.y);
        int32_t spots = 0, fits = 0;
        for (int32_t k = 0; k < s_candCount; ++k)
            if (s_cand[k].sect == sectNum)
                ++spots, fits += Sv_EmperorFits(s_cand[k]);
        OSD_Printf("SV: emperor field: point %d at %d,%d: sect %d (floor %d, %.1f m to the ceiling, %.1f m needed; %d spawn point(s), %d the Emperor fits at)\n",
                   i + 1, p.x, p.y, sectNum, floorZ, gap / (16.0 * SV_METER), (s_emperorHalfH + 1024 + 512) / (16.0 * SV_METER), spots, fits);
    }
    for (int32_t i = 0; i < s_enemyCount; ++i)
    {
        SvEnemy_t const &e = s_enemy[i];
        spritetype const *const s = &sprite[e.sprite];
        if (e.kind == SVK_EMPEROR)
            OSD_Printf("SV: emperor field: the Cycloid Emperor (sprite %d) at %d,%d,%d, sect %d (%s), angle %d, health %d of %d\n", e.sprite, s->x,
                       s->y, s->z, (int32_t)s->sectnum, Sv_EmperorSector(s->sectnum) ? "on its field" : "OFF its field", (int32_t)s->ang,
                       (int32_t)s->extra, e.fullHealth);
    }
    return OSDCMD_OK;
}

static int osdcmd_sv_log(osdcmdptr_t parm)
{
    if (parm->numparms == 1)
        g_survivalLog = max<int32_t>(0, Batol(parm->parms[0]));
    OSD_Printf("sv_log %d\n", g_survivalLog);
    return OSDCMD_OK;
}

// sv_spotscan [file] [step] [offset]: the map's floor on a grid (step build units, 512 by default,
// shifted by offset: half a step keeps the points off walls laid on the grid), for
// choosing spawn spots outside the game. Each point: its sector, floor, ceiling, room for a walker
// and a full size boss, and which viewpoints see an enemy standing there (its feet, middle, head or
// where a flyer comes in). The viewpoints are every other point of the grid, at a player's eye
// height, then the player starts (test aid).
static int osdcmd_sv_spotscan(osdcmdptr_t parm)
{
    if (!g_survivalMode)
        return OSDCMD_OK;
    char const *const fileName = parm->numparms >= 1 ? parm->parms[0] : "svspots.txt";
    int32_t const step = parm->numparms >= 2 ? max<int32_t>(128, Batol(parm->parms[1])) : 512;
    int32_t const offset = parm->numparms >= 3 ? Batol(parm->parms[2]) : 0;
    FILE *const fp = fopen(fileName, "w");
    if (!fp)
        return OSDCMD_OK;

    struct ScanPoint { int32_t x, y, floorZ, ceilZ; int16_t sect; int16_t viewer; };
    static ScanPoint pts[49152];
    static vec3_t eye[16384];
    static int16_t eyeSect[16384];
    int32_t count = 0, viewers = 0;
    uint32_t const startMs = timerGetTicks();

    for (int32_t s = 0; s < numsectors; ++s)
    {
        int32_t const lotag = sector[s].lotag;
        if (lotag == ST_2_UNDERWATER)
            continue;
        int32_t minX = INT32_MAX, minY = INT32_MAX, maxX = INT32_MIN, maxY = INT32_MIN;
        for (int32_t w = sector[s].wallptr, end = w + sector[s].wallnum; w < end; ++w)
        {
            minX = min<int32_t>(minX, wall[w].x); maxX = max<int32_t>(maxX, wall[w].x);
            minY = min<int32_t>(minY, wall[w].y); maxY = max<int32_t>(maxY, wall[w].y);
        }
        int32_t const x0 = (int32_t)(floorf((float)minX / step) * step) + offset, y0 = (int32_t)(floorf((float)minY / step) * step) + offset;
        for (int32_t x = x0; x <= maxX; x += step)
            for (int32_t y = y0; y <= maxY; y += step)
            {
                if (count >= (int32_t)ARRAY_SIZE(pts) || inside(x, y, s) != 1)
                    continue;
                ScanPoint &p = pts[count++];
                p.x = x, p.y = y, p.sect = (int16_t)s;
                p.floorZ = getflorzofslope(s, x, y);
                p.ceilZ = getceilzofslope(s, x, y);
                p.viewer = -1;
                int32_t const even = (((x - offset) / step) & 1) == 0 && (((y - offset) / step) & 1) == 0;
                if (even && lotag != ST_1_ABOVE_WATER && !s_hazard[s] && p.floorZ - p.ceilZ >= (44 << 8) && viewers < (int32_t)ARRAY_SIZE(eye))
                {
                    p.viewer = (int16_t)viewers;
                    eye[viewers] = { x, y, max<int32_t>(p.floorZ - PHEIGHT, p.ceilZ + (4 << 8)) };
                    eyeSect[viewers++] = (int16_t)s;
                }
            }
    }
    int32_t const gridViewers = viewers;
    for (int32_t i = 0; i < g_playerSpawnCnt && viewers < (int32_t)ARRAY_SIZE(eye); ++i)
    {
        int32_t const s = g_playerSpawnPoints[i].sect;
        if ((unsigned)s >= (unsigned)numsectors)
            continue;
        vec3_t const &pos = g_playerSpawnPoints[i].xyz;
        eye[viewers] = { pos.x, pos.y, getflorzofslope(s, pos.x, pos.y) - PHEIGHT };
        eyeSect[viewers++] = (int16_t)s;
    }

    fprintf(fp, "scan level %d step %d points %d viewers %d grid %d offset %d\n", s_level, step, count, viewers, gridViewers, offset);
    for (int32_t v = 0; v < viewers; ++v)
        fprintf(fp, "viewer %d %d %d %d %d %d\n", v, eye[v].x, eye[v].y, eye[v].z, (int32_t)eyeSect[v], v >= gridViewers);

    int32_t const walkHalf = s_classInfo[SV_CLASS_WALK].halfH, flyHalf = s_classInfo[SV_CLASS_FLY].halfH;
    static char bits[16384 / 4 + 8];
    int64_t checks = 0;
    for (int32_t i = 0; i < count; ++i)
    {
        ScanPoint const &p = pts[i];
        int32_t const top = p.ceilZ + 512;
        int32_t const flyZ = max<int32_t>(p.ceilZ + 2 * flyHalf + 1024, p.floorZ - (40 << 8)) - flyHalf;
        int32_t const heights[4] = { max(p.floorZ - (24 << 8), top), max(p.floorZ - walkHalf, top), max(p.floorZ - 2 * walkHalf, top),
                                     max(flyZ, top) };
        int32_t seen = 0, seenStarts = 0;
        int32_t px = p.x, py = p.y;
        Sv_OffSectorLine(px, py, p.sect);
        Bmemset(bits, '0', (viewers + 3) / 4);
        bits[(viewers + 3) / 4] = 0;
        for (int32_t v = 0; v < viewers; ++v)
        {
            int32_t yes = 0;
            for (int32_t k = 0; k < 4 && !yes; ++k)
            {
                ++checks;
                yes = cansee(eye[v].x, eye[v].y, eye[v].z, eyeSect[v], px, py, heights[k], p.sect);
            }
            if (!yes)
                continue;
            seen += v < gridViewers;
            seenStarts += v >= gridViewers;
            char &c = bits[v / 4];
            int32_t const val = (c <= '9' ? c - '0' : c - 'a' + 10) | (1 << (v & 3));
            c = (char)(val < 10 ? '0' + val : 'a' + val - 10);
        }
        vec2_t const pos = { p.x, p.y };
        int32_t const clearance = Arena_Active() ? Sv_ClearanceWithNeighbours(p.sect, p.x, p.y) : Sv_Clearance(p.sect, p.x, p.y);
        fprintf(fp, "point %d %d %d %d %d %d %d %d %d %d %d %d %d %s\n", i, (int32_t)p.sect, p.x, p.y, p.floorZ, p.ceilZ, clearance,
                Sv_RoomAt(SV_CLASS_WALK, p.sect, pos), Sv_BigRoom(p.sect, p.x, p.y, p.floorZ), (int32_t)Arena_SectorAllowed(p.sect),
                (int32_t)p.viewer, seen, seenStarts, bits);
    }
    fclose(fp);
    OSD_Printf("SV: spot scan: %d points, %d viewpoints (%d starts), %lld sight checks in %u ms: %s\n", count, viewers, viewers - gridViewers,
               (long long)checks, timerGetTicks() - startMs, fileName);
    return OSDCMD_OK;
}

// sv_spotshow <file> | table | used | off | check: a still Assault Trooper (no actor) on each spot
// listed in the file (lines "x y z sect ang", z the floor) or in this map's spawn spot list
// (svspots/; used: only the spots in use), for screenshots of where spawn spots are; "check": which
// of them each player sees now (test aid).
static int16_t s_showSprite[256];
static int32_t s_showCount;

static void Sv_ShowSpot(int32_t const x, int32_t const y, int32_t const sect, int32_t const ang)
{
    if ((unsigned)sect >= (unsigned)numsectors || s_showCount >= (int32_t)ARRAY_SIZE(s_showSprite))
        return;
    int32_t const spriteNum = insertsprite(sect, STAT_DEFAULT);
    if ((unsigned)spriteNum >= MAXSPRITES)
        return;
    spritetype *const s = &sprite[spriteNum];
    s->x = x, s->y = y, s->z = getflorzofslope(sect, x, y);
    s->cstat = 0;
    s->picnum = LIZTROOP;
    s->shade = 0;
    s->pal = 0;
    s->clipdist = 0;
    s->xrepeat = s->yrepeat = 40;
    s->xoffset = s->yoffset = 0;
    s->ang = (int16_t)(ang & 2047);
    s->owner = -1;
    s->xvel = s->yvel = s->zvel = 0;
    s->lotag = s->hitag = 0;
    s->extra = 0;
    Bmemset(&actor[spriteNum], 0, sizeof(actor[spriteNum]));
    actor[spriteNum].bpos = *(vec3_t *)s;  // drawn between bpos and where it is (still sprites are interpolated)
    s_showSprite[s_showCount++] = (int16_t)spriteNum;
}

static int osdcmd_sv_spotshow(osdcmdptr_t parm)
{
    if (!g_survivalMode || parm->numparms < 1)
        return OSDCMD_SHOWHELP;
    if (!Bstrcasecmp(parm->parms[0], "check"))
    {
        int32_t total = 0;
        for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
        {
            if (!Sv_PlayerAlive(p))
                continue;
            DukePlayer_t const *const ps = g_player[p].ps;
            for (int32_t k = 0; k < s_showCount; ++k)
            {
                spritetype const *const s = &sprite[s_showSprite[k]];
                int32_t const midZ = s->z - s_classInfo[SV_CLASS_WALK].halfH, headZ = s->z - 2 * s_classInfo[SV_CLASS_WALK].halfH;
                if (!cansee(ps->pos.x, ps->pos.y, ps->pos.z, ps->cursectnum, s->x, s->y, midZ, s->sectnum)
                    && !cansee(ps->pos.x, ps->pos.y, ps->pos.z, ps->cursectnum, s->x, s->y, headZ, s->sectnum)
                    && !cansee(ps->pos.x, ps->pos.y, ps->pos.z, ps->cursectnum, s->x, s->y, s->z - (24 << 8), s->sectnum))
                    continue;
                ++total;
                OSD_Printf("SV: spot %d (sect %d) seen by player %d, %d m away%s\n", k, (int32_t)s->sectnum, p + 1,
                           FindDistance2D(s->x - ps->pos.x, s->y - ps->pos.y) / SV_METER, Sv_PointInViewCone(s->x, s->y, midZ, s->sectnum) ? ", in view" : "");
            }
        }
        OSD_Printf("SV: spot check: %d of %d spots seen\n", total, s_showCount);
        return OSDCMD_OK;
    }

    for (int32_t k = 0; k < s_showCount; ++k)
        if ((unsigned)s_showSprite[k] < MAXSPRITES && sprite[s_showSprite[k]].statnum == STAT_DEFAULT && sprite[s_showSprite[k]].picnum == LIZTROOP)
            deletesprite(s_showSprite[k]);
    s_showCount = 0;
    if (!Bstrcasecmp(parm->parms[0], "off"))
        return OSDCMD_OK;
    int32_t const usedOnly = !Bstrcasecmp(parm->parms[0], "used");
    if (usedOnly || !Bstrcasecmp(parm->parms[0], "table"))
    {
        if (SvSpotMap_t const *const map = Sv_FindSpotMap())
            for (int32_t k = 0; k < map->count && k < SV_MAX_SPOT_DEFS; ++k)
                if (!usedOnly || (s_spotCand[k] >= 0 && s_cand[s_spotCand[k]].classes))
                    Sv_ShowSpot(map->spots[k].x, map->spots[k].y, map->spots[k].sect, map->spots[k].ang);
        OSD_Printf("SV: spot show: %d spots from the list of level %d\n", s_showCount, s_level);
        return OSDCMD_OK;
    }

    FILE *const fp = fopen(parm->parms[0], "r");
    if (!fp)
    {
        OSD_Printf("SV: spot show: no file %s\n", parm->parms[0]);
        return OSDCMD_OK;
    }
    char line[256];
    while (fgets(line, sizeof(line), fp) && s_showCount < (int32_t)ARRAY_SIZE(s_showSprite))
    {
        int32_t x, y, z, sect, ang;
        if (sscanf(line, "%d %d %d %d %d", &x, &y, &z, &sect, &ang) == 5)
            Sv_ShowSpot(x, y, sect, ang);
    }
    fclose(fp);
    OSD_Printf("SV: spot show: %d spots from %s\n", s_showCount, parm->parms[0]);
    return OSDCMD_OK;
}

// Sample eye points for how exposed a spawn spot is (sv_spotcheck, sv_spotsuggest): a 4 m grid over
// the floor players fight on (what walks to a good start; on the arena maps, the street level),
// every player start and every automatic spawn point, at a player's eye height.
struct SvEye_t
{
    int32_t x, y, z;
    int16_t sect;
    uint8_t kind;  // 0: the grid, 1: a player start, 2: an automatic spawn point
};
#define SV_MAX_EYES 8192
static SvEye_t s_eye[SV_MAX_EYES];
static int32_t s_eyeCount, s_eyeKinds[3];
static int32_t s_eyeMidX, s_eyeMidY, s_eyeFloor;  // the middle of the grid and its usual floor (zones)
static uint8_t s_playFloor[MAXSECTORS];           // the floor players fight on

static void Sv_AddEye(int32_t const x, int32_t const y, int32_t const sectNum, int32_t const kind)
{
    if (s_eyeCount >= SV_MAX_EYES || (unsigned)sectNum >= (unsigned)numsectors)
        return;
    SvEye_t &e = s_eye[s_eyeCount++];
    e.x = x, e.y = y, e.sect = (int16_t)sectNum, e.kind = (uint8_t)kind;
    e.z = max<int32_t>(getflorzofslope(sectNum, x, y) - PHEIGHT, getceilzofslope(sectNum, x, y) + (4 << 8));
    ++s_eyeKinds[kind];
}

static int Sv_CompareInt(void const *const a, void const *const b)
{
    int32_t const x = *(int32_t const *)a, y = *(int32_t const *)b;
    return x < y ? -1 : x > y;
}

static void Sv_BuildEyes(void)
{
    s_eyeCount = 0;
    s_eyeKinds[0] = s_eyeKinds[1] = s_eyeKinds[2] = 0;
    Bmemset(s_playFloor, 0, sizeof(s_playFloor));
    for (int32_t i = 0; i < g_playerSpawnCnt && i < MAXPLAYERS; ++i)
    {
        playerspawn_t const &sp = g_playerSpawnPoints[i];
        if (s_spawnPoor[i] || !Sv_FlowSearch(sp.sect, { sp.xyz.x, sp.xyz.y }, SV_CLASS_WALK, s_scratchCost, s_scratchNext))
            continue;
        for (int32_t s = 0; s < numsectors; ++s)
            s_playFloor[s] |= s_scratchCost[s] < SV_UNREACHABLE;
    }

    int32_t const step = 4 * SV_METER;
    int64_t sumX = 0, sumY = 0;
    for (int32_t s = 0; s < numsectors; ++s)
    {
        sectortype const *const sec = &sector[s];
        if (!s_playFloor[s] || sec->lotag == ST_2_UNDERWATER || s_hazard[s] || !Arena_SectorAllowed(s) || sec->floorz - sec->ceilingz < (44 << 8))
        {
            s_playFloor[s] = 0;
            continue;
        }
        int32_t minX = INT32_MAX, minY = INT32_MAX, maxX = INT32_MIN, maxY = INT32_MIN;
        for (int32_t w = sec->wallptr, end = w + sec->wallnum; w < end; ++w)
        {
            minX = min<int32_t>(minX, wall[w].x); maxX = max<int32_t>(maxX, wall[w].x);
            minY = min<int32_t>(minY, wall[w].y); maxY = max<int32_t>(maxY, wall[w].y);
        }
        int32_t const x0 = (int32_t)floorf((float)minX / step) * step + step / 2, y0 = (int32_t)floorf((float)minY / step) * step + step / 2;
        for (int32_t x = x0; x <= maxX; x += step)
            for (int32_t y = y0; y <= maxY; y += step)
                if (inside(x, y, s) == 1)
                {
                    Sv_AddEye(x, y, s, 0);
                    sumX += x, sumY += y;
                }
    }
    int32_t const grid = s_eyeCount;
    static int32_t floors[SV_MAX_EYES];
    for (int32_t i = 0; i < grid; ++i)
        floors[i] = s_eye[i].z + PHEIGHT;
    qsort(floors, grid, sizeof(floors[0]), Sv_CompareInt);
    s_eyeFloor = grid > 0 ? floors[grid / 2] : 0;
    s_eyeMidX = grid > 0 ? (int32_t)(sumX / grid) : 0;
    s_eyeMidY = grid > 0 ? (int32_t)(sumY / grid) : 0;

    for (int32_t i = 0; i < g_playerSpawnCnt; ++i)
        Sv_AddEye(g_playerSpawnPoints[i].xyz.x, g_playerSpawnPoints[i].xyz.y, g_playerSpawnPoints[i].sect, 1);
    for (int32_t i = 0; i < s_curatedFirst; ++i)
        Sv_AddEye(s_cand[i].x, s_cand[i].y, s_cand[i].sect, 2);
}

// Does the segment a-b pass through the square of half size half around c?
static int32_t Sv_SegmentHitsBox(int32_t const ax, int32_t const ay, int32_t const bx, int32_t const by, int32_t const cx, int32_t const cy, int32_t const half)
{
    float t0 = 0.f, t1 = 1.f;
    float const d[2] = { (float)(bx - ax), (float)(by - ay) };
    float const o[2] = { (float)(ax - cx), (float)(ay - cy) };
    for (int32_t k = 0; k < 2; ++k)
    {
        if (fabsf(d[k]) < 0.001f)
        {
            if (o[k] < -half || o[k] > half)
                return 0;
            continue;
        }
        float ta = (-half - o[k]) / d[k], tb = (half - o[k]) / d[k];
        if (ta > tb)
        {
            float const t = ta;
            ta = tb, tb = t;
        }
        t0 = max(t0, ta);
        t1 = min(t1, tb);
        if (t0 > t1)
            return 0;
    }
    return 1;
}

struct SvExposure_t
{
    int32_t eyes, seen, nearSeen, covered, nearest;
};

// How exposed an enemy of this class is at the spot: the share of the eye points (Sv_BuildEyes)
// that see it at one of Sv_CandidateSeen's heights, in tenths of a percent. Also how many of those
// are within 20 m, how many of their lines pass a big prop (cansee ignores sprites: hidden after all,
// maybe) and the nearest, in metres. Eye points within 2 m of the spot don't count.
static int32_t Sv_MeasureExposure(SvCandidate_t const &c, int32_t const cls, SvExposure_t *const pOut)
{
    SvExposure_t x = { 0, 0, 0, 0, -1 };
    int32_t const halfH = s_classInfo[cls].halfH, ceilZ = c.z - c.gap + 512;
    int32_t heights[6], nh = 0;
    heights[nh++] = Sv_CandidateEyeZ(c);
    heights[nh++] = max(c.z - (24 << 8), ceilZ);
    heights[nh++] = max(c.z - halfH, ceilZ);
    heights[nh++] = max(c.z - 2 * halfH, ceilZ);
    if (cls == SV_CLASS_FLY)
    {
        int32_t const flyZ = max<int32_t>(c.z - c.gap + 2 * halfH + 1024, c.z - (40 << 8));
        heights[nh++] = flyZ - halfH;
        heights[nh++] = max(flyZ - 2 * halfH, ceilZ);
    }
    int32_t cx = c.x, cy = c.y;
    Sv_OffSectorLine(cx, cy, c.sect);
    for (int32_t i = 0; i < s_eyeCount; ++i)
    {
        SvEye_t const &e = s_eye[i];
        int32_t const dist = FindDistance2D(e.x - c.x, e.y - c.y);
        if (dist < 2 * SV_METER)
            continue;
        ++x.eyes;
        int32_t yes = 0;
        for (int32_t k = 0; k < nh && !yes; ++k)
            yes = cansee(e.x, e.y, e.z, e.sect, cx, cy, heights[k], c.sect);
        if (!yes)
            continue;
        ++x.seen;
        x.nearSeen += dist < 20 * SV_METER;
        if (x.nearest < 0 || dist / SV_METER < x.nearest)
            x.nearest = dist / SV_METER;
        for (int32_t k = 0; k < s_blockerCountAll; ++k)
            if (s_blocker[k].half >= 128 && Sv_SegmentHitsBox(e.x, e.y, c.x, c.y, s_blocker[k].x, s_blocker[k].y, s_blocker[k].half))
            {
                ++x.covered;
                break;
            }
    }
    if (pOut)
        *pOut = x;
    return x.eyes > 0 ? x.seen * 1000 / x.eyes : 0;
}

// The zone sv_spotsuggest proposes: the octant around the middle of the floor players fight on,
// plus 8 when the spot is 4 m or more above its usual floor.
static int32_t Sv_SuggestZone(int32_t const x, int32_t const y, int32_t const z)
{
    int32_t const octant = ((getangle(x - s_eyeMidX, y - s_eyeMidY) + 128) & 2047) / 256;
    return octant + (z < s_eyeFloor - ((4 * SV_METER) << 4) ? 8 : 0);
}

// sv_spotcheck [file]: this map's own spawn spots as the game loaded them (in use, with the classes
// that came through, or dropped and why) and each one's exposure measured now next to the list's;
// then the automatic spawn points' exposure and the sectors to list as open ground (test aid).
static int osdcmd_sv_spotcheck(osdcmdptr_t parm)
{
    if (!g_survivalMode)
        return OSDCMD_OK;
    char const *const fileName = parm->numparms >= 1 ? parm->parms[0] : "svspotcheck.txt";
    FILE *const fp = fopen(fileName, "w");
    if (!fp)
        return OSDCMD_OK;
    uint32_t const startMs = timerGetTicks();
    SvSpotMap_t const *const map = Sv_FindSpotMap();
    Sv_BuildEyes();
    fprintf(fp, "level %d sectors %d walls %d list %s", s_level, numsectors, numwalls, !map ? "none" : s_spotMap ? "matches" : "does-not-match");
    if (map)
        fprintf(fp, " guard %d %d", map->numSectors, map->numWalls);
    fprintf(fp, "\neyes %d grid %d starts %d automatic %d\n", s_eyeCount, s_eyeKinds[0], s_eyeKinds[1], s_eyeKinds[2]);
    fprintf(fp, "# spot n sect x y classes exposure listed nearSeen nearestM covered zone kind status\n");

    int32_t inUse = 0, dropped = 0, over = 0;
    for (int32_t k = 0; map && k < map->count && k < SV_MAX_SPOT_DEFS; ++k)
    {
        SvSpotDef_t const &d = map->spots[k];
        int32_t const i = s_spotCand[k];
        SvCandidate_t c;
        if (i >= 0)
            c = s_cand[i];
        else
            Sv_SpotDefCandidate(d, k, c);
        int32_t const measurable = (unsigned)d.sect < (unsigned)numsectors && inside(d.x, d.y, d.sect) == 1;
        SvExposure_t x = { 0, 0, 0, 0, -1 };
        int32_t const exposure = measurable ? Sv_MeasureExposure(c, (d.classes & SVS_WALK) ? SV_CLASS_WALK : SV_CLASS_FLY, &x) : -1;
        int32_t const used = i >= 0 && s_cand[i].classes;
        char const *const status = !s_spotMap ? "list not loaded" : used ? "in use" : s_spotDrop[k] ? s_spotDrop[k] : "dropped";
        fprintf(fp, "spot %d %d %d %d %d %d %d %d %d %d %d %d %s\n", k, (int32_t)d.sect, d.x, d.y, used ? (int32_t)s_cand[i].classes : 0, exposure,
                (int32_t)d.exposure, x.nearSeen, x.nearest, x.covered, (int32_t)d.zone, (int32_t)d.kind, status);
        inUse += used;
        dropped += !used;
        if (!used)
            OSD_Printf("SV: spot %d (sect %d): %s\n", k, (int32_t)d.sect, status);
        if (exposure > Sv_SpotExposureLimit(d.kind))
        {
            ++over;
            OSD_Printf("SV: spot %d (sect %d): seen from %d.%d %% of the map now (listed %d.%d %%), over its kind's %d %%\n", k, (int32_t)d.sect,
                       exposure / 10, exposure % 10, d.exposure / 10, d.exposure % 10, Sv_SpotExposureLimit(d.kind) / 10);
        }
    }

    static int32_t sectExposure[MAXSECTORS];
    for (int32_t s = 0; s < numsectors; ++s)
        sectExposure[s] = -1;
    for (int32_t i = 0; i < s_curatedFirst; ++i)
    {
        SvCandidate_t const &c = s_cand[i];
        int32_t const exposure = Sv_MeasureExposure(c, c.flyOnly ? SV_CLASS_FLY : SV_CLASS_WALK, nullptr);
        sectExposure[c.sect] = max(sectExposure[c.sect], exposure);
        fprintf(fp, "auto %d %d %d %d %d %d %d\n", i, (int32_t)c.sect, c.x, c.y, exposure, (int32_t)c.flyOnly, (int32_t)c.exposed);
    }
    int32_t open = 0;
    fprintf(fp, "exposedsuggest");
    for (int32_t s = 0; s < numsectors; ++s)
        if (sectExposure[s] > 120)
            fprintf(fp, " %d", s), ++open;
    fprintf(fp, "\n");
    fclose(fp);
    OSD_Printf("SV: spot check of level %d: %d spots in use, %d dropped, %d over their exposure limit now; %d eye points; %d sectors "
               "to list as open ground; %u ms: %s\n", s_level, inUse, dropped, over, s_eyeCount, open, timerGetTicks() - startMs, fileName);
    return OSDCMD_OK;
}

// sv_spotsuggest [file] [showfile]: places that might make good spawn spots: just inside the doors
// enemies come through, corridor ends, the back of rooms with one or two ways in, secret rooms,
// ledges 2 m or more above the floor players fight on (flyers), the far side of big props, beside
// transporter exit pads, and the automatic spawn points. Each with its measurements: room for each
// class, whether walkers and flyers get to a good start (and the walkers' way, in metres),
// exposure as sv_spotcheck measures it, open ground, a zone and a facing. showfile gets
// "x y z sect ang" lines for sv_spotshow (test aid).
enum { SVSG_DOOR, SVSG_CORRIDOR, SVSG_ROOM, SVSG_SECRET, SVSG_LEDGE, SVSG_PROP, SVSG_PAD, SVSG_AUTO };
static char const *const s_suggestSource[] = { "door", "corridor", "room", "secret", "ledge", "prop", "pad", "auto" };
struct SvSuggest_t
{
    int32_t x, y;
    int16_t sect;
    uint8_t source;
};
#define SV_MAX_SUGGEST 2048
static SvSuggest_t s_suggest[SV_MAX_SUGGEST];
static int32_t s_suggestCount;

static void Sv_Suggest(int32_t const x, int32_t const y, int32_t const sectNum, int32_t const source)
{
    if (s_suggestCount >= SV_MAX_SUGGEST || (unsigned)sectNum >= (unsigned)numsectors || inside(x, y, sectNum) != 1)
        return;
    for (int32_t i = 0; i < s_suggestCount; ++i)
        if (s_suggest[i].sect == sectNum && FindDistance2D(s_suggest[i].x - x, s_suggest[i].y - y) < SV_METER)
            return;
    s_suggest[s_suggestCount++] = { x, y, (int16_t)sectNum, (uint8_t)source };
}

// A point len units into the sector from the middle of its wall w.
static int32_t Sv_IntoSector(int32_t const sectNum, int32_t const w, int32_t const len, vec2_t *const pOut)
{
    vec2_t const a = { wall[w].x, wall[w].y }, b = { wall[wall[w].point2].x, wall[wall[w].point2].y };
    int32_t const dx = b.x - a.x, dy = b.y - a.y, l = max<int32_t>(1, FindDistance2D(dx, dy));
    vec2_t const mid = { (a.x + b.x) / 2, (a.y + b.y) / 2 };
    for (int32_t side = 1; side >= -1; side -= 2)
    {
        vec2_t const p = { mid.x - (int32_t)((int64_t)dy * len / l) * side, mid.y + (int32_t)((int64_t)dx * len / l) * side };
        if (inside(p.x, p.y, sectNum) == 1)
        {
            *pOut = p;
            return 1;
        }
    }
    return 0;
}

// The point of the sector farthest from its openings (with none: with the most room), on a 1 m
// grid, with room for a walker.
static int32_t Sv_SectorBack(int32_t const sectNum, vec2_t *const pOut)
{
    sectortype const *const sec = &sector[sectNum];
    int32_t minX = INT32_MAX, minY = INT32_MAX, maxX = INT32_MIN, maxY = INT32_MIN;
    for (int32_t w = sec->wallptr, end = w + sec->wallnum; w < end; ++w)
    {
        minX = min<int32_t>(minX, wall[w].x); maxX = max<int32_t>(maxX, wall[w].x);
        minY = min<int32_t>(minY, wall[w].y); maxY = max<int32_t>(maxY, wall[w].y);
    }
    int32_t best = -1;
    for (int32_t x = minX + SV_METER / 2; x <= maxX; x += SV_METER)
        for (int32_t y = minY + SV_METER / 2; y <= maxY; y += SV_METER)
        {
            if (inside(x, y, sectNum) != 1)
                continue;
            int32_t const clearance = Sv_Clearance(sectNum, x, y);
            if (clearance < s_classInfo[SV_CLASS_WALK].radius + 64)
                continue;
            int32_t nearest = INT32_MAX;
            for (int32_t w = sec->wallptr, end = w + sec->wallnum; w < end; ++w)
                if (wall[w].nextsector >= 0)
                    nearest = min(nearest, Sv_PointSegmentDist(x, y, wall[w].x, wall[w].y, wall[wall[w].point2].x, wall[wall[w].point2].y));
            int32_t const score = nearest == INT32_MAX ? clearance : nearest + clearance / 4;
            if (score > best)
                best = score, *pOut = { x, y };
        }
    return best >= 0;
}

// sv_spotwhy [file]: why each spawn point can or can't take a squad of walkers (and of flyers)
// right now, at relax 0, 2 and 4: the first rule each one fails (Sv_PickPass), and the counts.
static int osdcmd_sv_spotwhy(osdcmdptr_t parm)
{
    if (!g_survivalMode)
        return OSDCMD_SHOWHELP;
    FILE *const fp = parm->numparms >= 1 ? Bfopen(parm->parms[0], "w") : nullptr;
    static uint8_t why[SV_MAX_CANDIDATES];
    static int32_t const classes[3] = { SV_CLASS_WALK, SV_CLASS_JUMP, SV_CLASS_FLY };  // (jumpers form their own squads)
    static int32_t const relaxes[4] = { 0, 2, 4, -1 };  // -1: relax 0 in open ground (the last resort)
    for (int32_t const cls : classes)
        for (int32_t const pass : relaxes)
        {
            int32_t const relax = max<int32_t>(pass, 0);
            SvPick_t o = Sv_Pick(cls);
            o.maxRelax = pass < 0 ? 1 : relax;
            o.openGround = pass < 0;
            o.squadRules = 1;
            SvPickBest_t best = { -1, INT32_MIN, -1, 0 };
            Bmemset(why, SV_WHY_EXCLUDED, sizeof(why));
            s_pickWhy = why;
            Sv_PickPass(o, relax, 0, best, nullptr);
            s_pickWhy = nullptr;
            int32_t count[SV_WHY_COUNT] = {};
            for (int32_t i = 0; i < s_candCount; ++i)
            {
                ++count[why[i]];
                if (!fp)
                    continue;
                SvCandidate_t const &c = s_cand[i];
                vec2_t const pos = { c.x, c.y };
                int32_t const path = Sv_NearestPathCost(cls, c.sect, pos, nullptr);
                fprintf(fp, "why class %d relax %d%s cand %d sect %d %s %d m away, way %d m: %s\n", cls, relax, pass < 0 ? " open" : "", i, (int32_t)c.sect,
                        c.curated ? "listed" : "automatic", Sv_NearestPlayerDist(c.x, c.y, Sv_CandidateEyeZ(c)) / SV_METER,
                        path < SV_UNREACHABLE ? path / SV_METER : -1, s_whyName[why[i]]);
            }
            char line[512];
            int32_t len = Bsnprintf(line, sizeof(line), "SV: spot why (class %d, relax %d%s):", cls, relax, pass < 0 ? ", open ground" : "");
            for (int32_t r = 0; r < SV_WHY_COUNT && len < (int32_t)sizeof(line) - 64; ++r)
                if (count[r])
                    len += Bsnprintf(line + len, sizeof(line) - len, " %s %d,", s_whyName[r], count[r]);
            OSD_Printf("%s\n", line);
            if (fp)
                fprintf(fp, "%s\n", line);
        }
    if (fp)
        fclose(fp);
    return OSDCMD_OK;
}

static int osdcmd_sv_spotsuggest(osdcmdptr_t parm)
{
    if (!g_survivalMode)
        return OSDCMD_OK;
    char const *const fileName = parm->numparms >= 1 ? parm->parms[0] : "svsuggest.txt";
    FILE *const fp = fopen(fileName, "w");
    if (!fp)
        return OSDCMD_OK;
    FILE *const show = parm->numparms >= 2 ? fopen(parm->parms[1], "w") : nullptr;
    uint32_t const startMs = timerGetTicks();
    Sv_BuildEyes();

    s_suggestCount = 0;
    vec2_t p;
    for (int32_t s = 0; s < numsectors; ++s)
    {
        sectortype const *const sec = &sector[s];
        if (sec->lotag == ST_2_UNDERWATER || sec->lotag == ST_1_ABOVE_WATER || s_hazard[s] || Sv_IsDoorLotag(sec->lotag) || s_teleDest[s] >= 0
            || !Arena_SectorAllowed(s) || sec->floorz - sec->ceilingz < (32 << 8))
            continue;
        int32_t openings = 0, ledge = 0;
        int32_t minX = INT32_MAX, minY = INT32_MAX, maxX = INT32_MIN, maxY = INT32_MIN;
        for (int32_t w = sec->wallptr, end = w + sec->wallnum; w < end; ++w)
        {
            minX = min<int32_t>(minX, wall[w].x); maxX = max<int32_t>(maxX, wall[w].x);
            minY = min<int32_t>(minY, wall[w].y); maxY = max<int32_t>(maxY, wall[w].y);
            int32_t const next = wall[w].nextsector;
            if (next < 0)
                continue;
            ++openings;
            if (Sv_IsDoorLotag(sector[next].lotag) && (Sv_DoorEnemyOpenable(next) || (sector[next].lotag & 0xff) == ST_23_SWINGING_DOOR)
                && Sv_IntoSector(s, w, 3 * SV_METER / 2, &p))
                Sv_Suggest(p.x, p.y, s, SVSG_DOOR);
            if (s_playFloor[next] && sector[next].floorz - sec->floorz >= ((2 * SV_METER) << 4))
                ledge = 1;
        }
        int32_t const width = maxX - minX, height = maxY - minY;
        if (openings == 2 && max(width, height) >= 3 * max<int32_t>(1, min(width, height)))
            for (int32_t w = sec->wallptr, end = w + sec->wallnum; w < end; ++w)
                if (wall[w].nextsector >= 0 && Sv_IntoSector(s, w, 3 * SV_METER / 2, &p))
                    Sv_Suggest(p.x, p.y, s, SVSG_CORRIDOR);
        if (sec->lotag == 32767 && Sv_SectorBack(s, &p))
            Sv_Suggest(p.x, p.y, s, SVSG_SECRET);
        else if (openings >= 1 && openings <= 2 && Sv_SectorBack(s, &p))
            Sv_Suggest(p.x, p.y, s, SVSG_ROOM);
        if (ledge && !s_playFloor[s] && Sv_SectorBack(s, &p))
            Sv_Suggest(p.x, p.y, s, SVSG_LEDGE);
    }
    int32_t const behind = s_classInfo[SV_CLASS_WALK].radius + 160;
    for (int32_t s = 0; s < numsectors; ++s)
        for (int32_t k = s_blockerFirst[s], end = k + s_blockerCount[s]; k < end; ++k)
        {
            SvBlocker_t const &b = s_blocker[k];
            if (b.half < 160)
                continue;
            for (int32_t a = 0; a < 4; ++a)
            {
                int32_t const px = b.x + (a == 0 ? b.half + behind : a == 2 ? -b.half - behind : 0);
                int32_t const py = b.y + (a == 1 ? b.half + behind : a == 3 ? -b.half - behind : 0);
                int16_t sect = (int16_t)s;
                updatesector(px, py, &sect);
                if (sect >= 0 && !s_hazard[sect] && sector[sect].lotag != ST_2_UNDERWATER && Arena_SectorAllowed(sect))
                    Sv_Suggest(px, py, sect, SVSG_PROP);
            }
        }
    for (int32_t s = 0; s < numsectors; ++s)
    {
        if (s_teleDest[s] < 0 || (unsigned)s_teleSprite[s] >= MAXSPRITES || (unsigned)sprite[s_teleSprite[s]].owner >= MAXSPRITES)
            continue;
        spritetype const *const e = &sprite[sprite[s_teleSprite[s]].owner];
        for (int32_t a = 0; a < 2048; a += 256)
        {
            int32_t const px = e->x + mulscale14(2 * SV_METER, sintable[(a + 512) & 2047]), py = e->y + mulscale14(2 * SV_METER, sintable[a & 2047]);
            int16_t sect = e->sectnum;
            updatesector(px, py, &sect);
            if (sect >= 0 && s_teleDest[sect] < 0 && !s_hazard[sect] && Arena_SectorAllowed(sect))
                Sv_Suggest(px, py, sect, SVSG_PAD);
        }
    }
    for (int32_t i = 0; i < s_curatedFirst; ++i)
        Sv_Suggest(s_cand[i].x, s_cand[i].y, s_cand[i].sect, SVSG_AUTO);

    // The ways to the good starts: walkers (the shortest, and where it goes first) and flyers.
    static int32_t way[MAXSECTORS];
    static int16_t wayNext[MAXSECTORS];
    static uint8_t flyReach[MAXSECTORS];
    for (int32_t s = 0; s < numsectors; ++s)
        way[s] = SV_UNREACHABLE, wayNext[s] = -1, flyReach[s] = 0;
    for (int32_t i = 0; i < g_playerSpawnCnt && i < MAXPLAYERS; ++i)
    {
        playerspawn_t const &sp = g_playerSpawnPoints[i];
        if (s_spawnPoor[i])
            continue;
        if (Sv_FlowSearch(sp.sect, { sp.xyz.x, sp.xyz.y }, SV_CLASS_WALK, s_scratchCost, s_scratchNext))
            for (int32_t s = 0; s < numsectors; ++s)
                if (s_scratchCost[s] < way[s])
                    way[s] = s_scratchCost[s], wayNext[s] = s_scratchNext[s];
        if (Sv_FlowSearch(sp.sect, { sp.xyz.x, sp.xyz.y }, SV_CLASS_FLY, s_scratchCost, s_scratchNext))
            for (int32_t s = 0; s < numsectors; ++s)
                flyReach[s] |= s_scratchCost[s] < SV_UNREACHABLE;
    }

    fprintf(fp, "level %d sectors %d walls %d eyes %d grid %d suggestions %d\n", s_level, numsectors, numwalls, s_eyeCount, s_eyeKinds[0], s_suggestCount);
    fprintf(fp, "# suggest n source x y z sect ang walk fly big clearance reachWalk reachFly wayM exposure nearSeen nearestM covered open zone\n");
    for (int32_t n = 0; n < s_suggestCount; ++n)
    {
        SvSuggest_t const &sg = s_suggest[n];
        SvCandidate_t c;
        Bmemset(&c, 0, sizeof(c));
        c.x = sg.x, c.y = sg.y, c.sect = sg.sect;
        c.z = getflorzofslope(sg.sect, sg.x, sg.y);
        c.gap = c.z - getceilzofslope(sg.sect, sg.x, sg.y);
        c.clearance = (int16_t)min<int32_t>(32767, Arena_Active() ? Sv_ClearanceWithNeighbours(sg.sect, sg.x, sg.y) : Sv_Clearance(sg.sect, sg.x, sg.y));
        c.bigRoom = (uint8_t)Sv_BigRoom(sg.sect, sg.x, sg.y, c.z);
        int32_t const walk = Sv_CandidateFits(c, SV_CLASS_WALK) && Sv_RoomAt(SV_CLASS_WALK, sg.sect, { sg.x, sg.y });
        int32_t const fly = Sv_CandidateFits(c, SV_CLASS_FLY);
        int32_t const big = Sv_CandidateFits(c, SV_CLASS_BIG);
        int32_t const reachWalk = way[sg.sect] < SV_UNREACHABLE, reachFly = flyReach[sg.sect];
        SvExposure_t x;
        int32_t const exposure = Sv_MeasureExposure(c, walk && reachWalk ? SV_CLASS_WALK : SV_CLASS_FLY, &x);
        sectortype const *const sec = &sector[sg.sect];
        int32_t minX = INT32_MAX, minY = INT32_MAX, maxX = INT32_MIN, maxY = INT32_MIN;
        for (int32_t w = sec->wallptr, end = w + sec->wallnum; w < end; ++w)
        {
            minX = min<int32_t>(minX, wall[w].x); maxX = max<int32_t>(maxX, wall[w].x);
            minY = min<int32_t>(minY, wall[w].y); maxY = max<int32_t>(maxY, wall[w].y);
        }
        int32_t const open = (int64_t)(maxX - minX) * (maxY - minY) > (int64_t)12288 * 12288 || sec->lotag == 3;
        int32_t ang = -1;
        int32_t const next = wayNext[sg.sect];
        if (next >= 0)
        {
            vec2_t const mid = Sv_WallMid(next);
            ang = getangle(mid.x - sg.x, mid.y - sg.y);
        }
        else if (next <= -2 && (unsigned)(-next - 2) < MAXSPRITES)
            ang = getangle(sprite[-next - 2].x - sg.x, sprite[-next - 2].y - sg.y);
        fprintf(fp, "suggest %d %s %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d\n", n, s_suggestSource[sg.source], sg.x, sg.y, c.z,
                (int32_t)sg.sect, ang, walk, fly, big, (int32_t)c.clearance, reachWalk, (int32_t)reachFly,
                reachWalk ? way[sg.sect] / SV_METER : -1, exposure, x.nearSeen, x.nearest, x.covered, open, Sv_SuggestZone(sg.x, sg.y, c.z));
        if (show)
            fprintf(show, "%d %d %d %d %d\n", sg.x, sg.y, c.z, (int32_t)sg.sect, ang);
    }
    fclose(fp);
    if (show)
        fclose(show);
    OSD_Printf("SV: %d spawn spot suggestions for level %d (%d eye points) in %u ms: %s\n", s_suggestCount, s_level, s_eyeCount,
               timerGetTicks() - startMs, fileName);
    return OSDCMD_OK;
}

// sv_dumpnav [file]: the map as the enemies see it, for looking at paths outside the game.
static int osdcmd_sv_dumpnav(osdcmdptr_t parm)
{
    if (!g_survivalMode)
        return OSDCMD_OK;

    char const *const fileName = parm->numparms >= 1 ? parm->parms[0] : "svnav.txt";
    FILE *const fp = fopen(fileName, "w");
    if (!fp)
        return OSDCMD_OK;

    fprintf(fp, "tic %d\n", s_tic);
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
        if (Sv_PlayerAlive(p))
        {
            DukePlayer_t const *const ps = g_player[p].ps;
            fprintf(fp, "player %d %d %d %d %d\n", p, ps->pos.x, ps->pos.y, ps->pos.z, (int32_t)sprite[ps->i].sectnum);
        }
    for (int32_t s = 0; s < numsectors; ++s)
    {
        sectortype const *const sec = &sector[s];
        fprintf(fp, "sector %d %d %d %d %d %d %d %d %d %d %d %d\n", s, (int32_t)sec->wallptr, (int32_t)sec->wallnum, (int32_t)sec->floorz,
                (int32_t)sec->ceilingz, (int32_t)sec->lotag, (int32_t)sec->hitag, (int32_t)s_hazard[s], (int32_t)s_teleDest[s],
                (int32_t)Sv_DoorEnemyOpenable(s), (int32_t)sec->ceilingstat, (int32_t)sec->floorstat);
    }
    for (int32_t s = 0; s < numsectors; ++s)
        for (int32_t k = s_blockerFirst[s], end = k + s_blockerCount[s]; k < end; ++k)
            fprintf(fp, "blocker %d %d %d %d\n", s, s_blocker[k].x, s_blocker[k].y, s_blocker[k].half);
    for (int32_t c = 0; c < SV_CLASSES; ++c)
        for (int32_t s = 0; s < numsectors; ++s)
            for (int32_t k = s_pinchFirst[c][s], end = k + s_pinchCount[c][s]; k < end; ++k)
                fprintf(fp, "pinch %d %d %d %d %d %d\n", c, s, s_pinch[k].a.x, s_pinch[k].a.y, s_pinch[k].b.x, s_pinch[k].b.y);
    for (int32_t w = 0; w < numwalls; ++w)
    {
        walltype const *const wl = &wall[w];
        fprintf(fp, "wall %d %d %d %d %d %d %d", w, (int32_t)wl->x, (int32_t)wl->y, (int32_t)wl->point2, (int32_t)wl->nextsector,
                (int32_t)wl->nextwall, (int32_t)wl->cstat);
        for (int32_t c = 0; c < SV_CLASSES; ++c)
        {
            int32_t pass = 0, penalty = 0;
            if (wl->nextsector >= 0)
            {
                // From the sector the wall belongs to.
                int32_t sectNum = sectorofwall(w);
                pass = Sv_EdgePassable(c, sectNum, w, &penalty);
            }
            fprintf(fp, " %d:%d", pass, penalty);
        }
        fprintf(fp, "\n");
    }
    for (int32_t p = 0; p < SV_MAX_HUMANS; ++p)
        for (int32_t c = 0; c < SV_CLASSES; ++c)
        {
            if (!s_flowValid[p][c])
                continue;
            fprintf(fp, "flow %d %d", p, c);
            for (int32_t s = 0; s < numsectors; ++s)
                fprintf(fp, " %d:%d", s_flowCost[p][c][s] >= SV_UNREACHABLE ? -1 : s_flowCost[p][c][s], (int32_t)s_flowNext[p][c][s]);
            fprintf(fp, "\n");
        }
    for (int32_t s = 0; s < numsectors; ++s)
    {
        if (!Sv_IsDoorLotag(sector[s].lotag))
            continue;
        for (int32_t SPRITES_OF_SECT(s, j))
            fprintf(fp, "doorsprite %d %d %d %d %d %d\n", s, j, (int32_t)sprite[j].picnum, (int32_t)sprite[j].statnum, (int32_t)sprite[j].lotag,
                    (int32_t)sprite[j].hitag);
    }
    for (int32_t i = 0; i < s_candCount; ++i)
    {
        SvCandidate_t const &c = s_cand[i];
        // ... z, the map's own spot (its index in the list, -1: automatic), never used, flyers only,
        // classes, zone, exposure
        fprintf(fp, "cand %d %d %d %d %d %d %d %d %d %d %d %d %d %d\n", i, c.x, c.y, (int32_t)c.sect, (int32_t)c.clearance, c.enclosed, c.gap, c.z,
                c.curated ? (int32_t)c.spotIndex : -1, (int32_t)c.exposed, (int32_t)c.flyOnly, (int32_t)c.classes, (int32_t)c.zone, (int32_t)c.exposure);
    }
    for (int32_t i = 0; i < s_enemyCount; ++i)
    {
        SvEnemy_t const &e = s_enemy[i];
        spritetype const *const s = &sprite[e.sprite];
        actor_t const *const a = &actor[e.sprite];
        fprintf(fp, "enemy %d %d %d %d %d %d %d %d %d %d %d %d %d %d\n", e.sprite, (int32_t)e.kind, (int32_t)s->x, (int32_t)s->y, (int32_t)s->z,
                (int32_t)s->sectnum, (int32_t)s->ang, a->lastv.x, a->lastv.y, e.direct, e.stuck, e.lastWall, (int32_t)AC_AI_ID(a->t_data),
                (int32_t)AC_MOVE_ID(a->t_data));
    }
    // Sprites that block walkers (rocks, pillars made of sprites, parked enemies).
    for (int32_t j = 0; j < MAXSPRITES; ++j)
        if (sprite[j].statnum < MAXSTATUS && (sprite[j].cstat & 1) && sprite[j].picnum != APLAYER)
            fprintf(fp, "blocker %d %d %d %d %d %d %d %d %d\n", j, (int32_t)sprite[j].picnum, (int32_t)sprite[j].x, (int32_t)sprite[j].y,
                    (int32_t)sprite[j].z, (int32_t)sprite[j].sectnum, (int32_t)sprite[j].cstat, (int32_t)sprite[j].clipdist, (int32_t)sprite[j].statnum);
    fclose(fp);
    OSD_Printf("SV: navigation written to %s\n", fileName);
    return OSDCMD_OK;
}

void Survival_RegisterOsdCommands(void)
{
    OSD_RegisterFunction("sv_status", "sv_status: prints the Survival wave and enemy states", osdcmd_sv_status);
    OSD_RegisterFunction("sv_start", "sv_start [players] [map: E4L2 or (episode - 1) * 64 + level - 1] [difficulty 0-3] [wave]: starts a Survival game", osdcmd_sv_start);
    OSD_RegisterFunction("sv_log", "sv_log [level]: Survival log level", osdcmd_sv_log);
    if (!g_testMode)
        return;
    OSD_RegisterFunction("sv_spotscan", "sv_spotscan [file] [step] [offset]: the map's floor on a grid, with what sees each point, for choosing spawn spots (test aid)", osdcmd_sv_spotscan);
    OSD_RegisterFunction("sv_spotshow", "sv_spotshow <file> | table | used | off | check: a still trooper on each spot of the file or of this map's list, or which of them the players see (test aid)", osdcmd_sv_spotshow);
    OSD_RegisterFunction("sv_dumpnav", "sv_dumpnav [file]: writes the enemy navigation data (debugging)", osdcmd_sv_dumpnav);
    OSD_RegisterFunction("sv_spotsuggest", "sv_spotsuggest [file] [showfile]: places that might make good spawn spots, with how exposed each is (test aid)", osdcmd_sv_spotsuggest);
    OSD_RegisterFunction("sv_spotcheck", "sv_spotcheck [file]: this map's own spawn spots as loaded, and how exposed each is now (test aid)", osdcmd_sv_spotcheck);
    OSD_RegisterFunction("sv_spotwhy", "sv_spotwhy [file]: why each spawn point can or can't take a squad now, at relax 0, 2 and 4, and in open ground (test aid)", osdcmd_sv_spotwhy);
    OSD_RegisterFunction("sv_killall", "sv_killall [n]: kills every Survival enemy but the n farthest (test aid)", osdcmd_sv_killall);
    OSD_RegisterFunction("sv_nosight", "sv_nosight [0/1]: enemies in the player's sector go round to them, not to places in sight (test aid)", osdcmd_sv_nosight);
    OSD_RegisterFunction("sv_nosteer", "sv_nosteer [0/1]: the game's own enemy steering only (test aid)", osdcmd_sv_nosteer);
    OSD_RegisterFunction("sv_trapinfo", "sv_trapinfo: every player and Survival enemy, with what the trapped rules see (test aid)", osdcmd_sv_trapinfo);
    OSD_RegisterFunction("sv_wave", "sv_wave <1-10>: jumps to that wave (test aid)", osdcmd_sv_wave);
    OSD_RegisterFunction("sv_killplayer", "sv_killplayer <1-4>: kills that player (test aid)", osdcmd_sv_killplayer);
    OSD_RegisterFunction("sv_warp", "sv_warp <player> <x> <y> <sector> [angle]: puts that player there (test aid)", osdcmd_sv_warp);
    OSD_RegisterFunction("sv_open", "sv_open <1-4>: as if that player pressed Open (test aid)", osdcmd_sv_open);
    OSD_RegisterFunction("sv_camera", "sv_camera <1-4> <prev | next>: as if that player pressed LB / RB, a down player's camera (test aid)", osdcmd_sv_camera);
    OSD_RegisterFunction("sv_camshot", "sv_camshot <1-4> <0-5>: that player's cinematic camera shows only this kind of shot (0 any; 1 by an enemy, 2 low behind, 3 low in front, 4 high, 5 still) (test aid)", osdcmd_sv_camshot);
    OSD_RegisterFunction("sv_camturn", "sv_camturn <1-4> <degrees> [degrees up 3-56]: as if that player turned the camera behind with the right stick (test aid)", osdcmd_sv_camturn);
    OSD_RegisterFunction("sv_leave", "sv_leave <player>: that player leaves the game, as with Disconnect Player (test aid)", osdcmd_sv_leave);
    OSD_RegisterFunction("sv_extralife", "sv_extralife [here]: places the extra life now (test aid)", osdcmd_sv_extralife);
    OSD_RegisterFunction("sv_lives", "sv_lives <n>: sets the shared lives (test aid)", osdcmd_sv_lives);
    OSD_RegisterFunction("sv_giveall","sv_giveall: every player gets every weapon and full ammo (test aid)", osdcmd_sv_giveall);
    OSD_RegisterFunction("sv_maxalive", "sv_maxalive [n]: enemies alive at once", osdcmd_sv_maxalive);
    OSD_RegisterFunction("sv_testkill", "sv_testkill [distance] [metres in sight]: enemies that get this close to a player (or this close in sight, 20 m by default; any distance after 30 s standing in sight) die (soak tests)", osdcmd_sv_testkill);
    OSD_RegisterFunction("sv_shrinkinfo", "sv_shrinkinfo: every enemy's health, size and shrinker hits (test aid)", osdcmd_sv_shrinkinfo);
    OSD_RegisterFunction("sv_emperorfield", "sv_emperorfield [x1 y1 [x2 y2 ...] | none]: sets this map's Cycloid Emperor field for this game, prints it and the Emperor (test aid)",
                         osdcmd_sv_emperorfield);
    OSD_RegisterFunction("sv_speed", "sv_speed [1-16]: game tics per frame (test aid)", osdcmd_sv_speed);
}

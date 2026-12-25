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

// Survival: ten waves of enemies on a Duke Match map, for 1-4 split-screen players.
//
// Everything lives in survival.cpp. The rest of the game only calls in through the small hooks
// below, and every hook does nothing unless a Survival game is running (g_survivalMode).

#ifndef survival_h_
#define survival_h_

#include "compat.h"
#include "build.h"

#define SURVIVAL_WAVES 10

// What a game is started with (a menu, the command line or the console fills it).
typedef struct
{
    int32_t players;       // 1-4
    int32_t level;         // episode * MAXLEVELS + level, both from 0 (Survival_Level lists the maps)
    int32_t difficulty;    // 0-3
    int32_t friendlyFire;  // 0: team mates cannot hurt each other
    int32_t startWave;     // 1-10
} SurvivalOptions_t;

extern SurvivalOptions_t g_survivalOptions;
extern int32_t g_survivalMode;   // 1 while a Survival game runs
extern int32_t g_survivalLog;    // sv_log: 1 = wave events and periodic status, 2 = also enemy steering
extern int32_t g_survivalViewer; // whose view G_DrawRooms draws (-1: the only one's)
extern int32_t g_survivalSpeed;  // sv_speed: game tics per frame (soak tests)

// Starting and leaving.
int32_t Survival_Level(int32_t index);  // the maps this game has, one after the other (-1: no more)
void Survival_StartGame(int32_t samePlayers = 0);  // with g_survivalOptions; samePlayers: the ones who are in now
void Survival_OnNewGame(void);          // G_NewGame: any other new game ends Survival
void Survival_EndForLoad(void);         // loading a saved game ends Survival
void Survival_EndForMenu(char const *why);  // the menu starts another game or goes back to the title
void Survival_OnLevelEntered(void);
void Survival_AddMapItems(void);        // G_EnterLevel: after the arena patch, before prelevel (Survival's own pickups)
void Survival_Tick(void);               // once per game tic, before the world moves
void Survival_MainLoopUpdate(void);
int32_t Survival_LevelEnded(void);      // G_EndOfLevel, after the results: 1 play again, 2 back to the menu

// Gameplay hooks.
void Survival_SteerActor(int32_t spriteNum, int32_t playerNum, int32_t moveFlags);  // VM_Move
int32_t Survival_SteeringOwnsAngle(int32_t spriteNum);  // VM_Move: no face_player turns while following a path
void Survival_RetargetPlayer(int32_t spriteNum, int32_t *pPlayerNum, int32_t *pPlayerDist);  // A_Execute: the player it chases
int32_t Survival_EnemyClipDist(int32_t spriteNum, int32_t clipDist);              // A_MoveSprite
int32_t Survival_EnemySpeed(int32_t spriteNum, int32_t xvel);                     // VM_Move
int32_t Survival_EnemyFlySpeed(int32_t spriteNum, int32_t zvel);                  // VM_Move
int32_t Survival_KeepOutOfWater(int32_t spriteNum);                               // A_MoveSprite: no walking into water
int32_t Survival_StepOnHead(int32_t spriteNum);                                   // A_GetZLimits: no sliding off a head in a jump up a ledge
int32_t Survival_OwnStorey(int32_t spriteNum, int32_t sectNum, int32_t midZ);     // A_MoveSprite: no landing on another storey
int32_t Survival_KeepOutOfWall(int32_t spriteNum, int32_t newSect);               // A_MoveSprite: no slipping under a ledge
int32_t Survival_KeepOutOfPocket(int32_t spriteNum, int32_t newSect);             // A_MoveSprite: no stepping off into a pocket
int32_t Survival_EmperorMayEnter(int32_t sectNum);                                // A_MoveSprite: the Cycloid Emperor's field
int32_t Survival_ScalePlayerDamage(int32_t playerNum, int32_t attackerSprite, int32_t damage, int32_t hitPicnum);
int32_t Survival_PlayerProtected(int32_t playerNum, int32_t attackerSprite);       // A_IncurDamage: drop the hit whole
int32_t Survival_ScaleEnemyDamage(int32_t targetSprite, int32_t attackerSprite, int32_t damage);  // A_IncurDamage
int32_t Survival_ShrinkHit(int32_t spriteNum);  // A_IncurDamage: 0 = a shrinker hit that only adds up (no shrinking yet)
void Survival_EnemyStomped(int32_t spriteNum, int32_t playerNum);                 // P_ProcessInput: a shrunk enemy stomped
int32_t Survival_EnemyAimSpread(int32_t angRange);                                // A_PreFireHitscan
int32_t Survival_CheckRespawn(int32_t playerNum, int32_t pressed);                // CON's ifhitspace, for a dead player
int32_t Survival_RefuseAi(int32_t spriteNum, int32_t ai);                         // CON "ai": the Assault Captain never cloaks, a Battlelord fires in sight only
int32_t Survival_LyingPigGetsUp(int32_t spriteNum);                               // CON "ifgapzl": even under a table
int32_t Survival_BigBossCorpse(int32_t spriteNum);                                // CON "ifspritepal 0": a dead big boss becomes a corpse
int32_t Survival_GodBlocked(int32_t playerNum);                                   // G_MovePlayers: sv_killplayer under god
int32_t Survival_KeepDoorOpen(int32_t sectNum);                                   // G_OperateSectors: swinging doors stay open
int32_t Survival_HoldDoor(int32_t sectNum);                                       // SE10: a door an enemy stands in waits
int32_t Survival_WatchedPlayer(int32_t playerNum);                                // a dead player's view: this team mate's
int32_t Survival_DownCamera(int32_t playerNum);                                   // 1 behind, 2 cinematic, 0 first person
void Survival_DownCameraTurn(int32_t playerNum, int32_t smoothRatio, int32_t *yaw, int32_t *tilt);  // the camera behind, as the right stick turned it
int32_t Survival_CameraPlace(int32_t target, int32_t smoothRatio, vec3_t *pos, int16_t *sect, fix16_t *ang, fix16_t *horiz);  // G_DrawRooms: 1 = placed
int32_t Survival_CameraDuke(int32_t playerNum);                                   // G_DoSpriteAnimations: that camera is on this Duke (1 solid, 2 see-through)
void Survival_ViewDrawn(vec3_t const &pos, fix16_t ang, fix16_t horiz, int32_t smoothRatio);  // G_DrawRooms: the view just drawn, for the marks
int32_t Survival_ViewPoint(int32_t playerNum, float x, float y, float z, float *out);  // a point in the view just drawn
int32_t Survival_ViewSmoothRatio(int32_t playerNum);                              // -1: no view drawn
void Survival_ViewDone(int32_t playerNum);
int32_t Survival_DownCameraTestShot(int32_t playerNum);                           // sv_camshot: the cinematic camera's only kind of shot (0 any)
void Survival_TeamKill(int32_t killer, int32_t victim);                           // a player killed a team mate
int32_t Survival_RespawnBesideTeam(int32_t playerNum, vec3_t *pos, int16_t *sect, int32_t *ang);  // P_MoveToRandomSpawnPoint: between waves
int32_t Survival_GameTic(void);                                                   // game tics since the level started
void Survival_AfterEnemyDamage(int32_t spriteNum, int32_t attackerSprite, int32_t damage); // zero health means dead; kill credit
void Survival_EnemySquished(int32_t spriteNum);                                   // VM_CheckSquished: which sector crushed it (log)
void Survival_OnEnemyShot(int32_t spriteNum);                                     // A_Shoot: an enemy fires
void Survival_ReconPilot(int32_t reconSprite); // a Recon Patrol Vehicle crashed: its pilot (a Pig Cop) comes out and joins the wave
int32_t Survival_PickPlayerSpawn(int32_t playerNum);                              // P_MoveToRandomSpawnPoint
int32_t Survival_PlayerSpawnAngle(int32_t playerNum, int32_t ang);                // P_MoveToRandomSpawnPoint: face the open way
int32_t Survival_DropArsenal(int32_t playerNum);                                  // P_DropWeapon: 1 = handled
int32_t Survival_LifeSymbolTSprite(tspriteptr_t t, int32_t spriteNum, int32_t viewAng); // G_DoSpriteAnimations: 1 = a piece of the extra life

// Players joining and leaving (splitscreen.cpp). A player who joins during a wave is "parked":
// hidden, view black, until they enter for one life or the wave ends.
void Survival_PlayerJoined(int32_t playerNum);
void Survival_PlayerLeaves(int32_t playerNum);
int32_t Survival_PlayerParked(int32_t playerNum);
int32_t Survival_HideCrosshair(int32_t playerNum);  // dead or waiting to enter

// HUD (drawn by survival_hud.cpp).
int32_t Survival_HudLines(int32_t playerNum, char lines[][32], int32_t maxLines);
int32_t Survival_HudBanner(int32_t playerNum, char *line1, char *line2, int32_t size);
int32_t Survival_HudStreak(int32_t playerNum, int32_t *alpha, int32_t *popTics);  // the kill streak: number (0: none), opacity 0-255, tics since it went up

// Markers: each remaining enemy the player should look for: a pointer over it (through walls), or
// a double chevron at the view's edge when it is off the view; the extra life only while the player
// sees it, and only its pointer (on the view).
#define SURVIVAL_MARKER_LIFE  0
#define SURVIVAL_MARKER_ENEMY 1
#define SURVIVAL_MARKER_ALLY  2  // a team mate out of plain view (sprite: their player sprite)
typedef struct
{
    int32_t x, y, z;
    int32_t kind;
    int32_t dist;    // metres by the way there
    int32_t height;  // 1 well above, -1 well below
    int32_t here;    // the extra life: right here
    int32_t sprite;  // the enemy (or the extra life)
    int32_t halfH;   // half its height as drawn (z units): the pointer goes over it
    int32_t gapZ;    // how far over its top the pointer's tip goes (z units)
    int32_t shiftX, shiftY, shiftZ;  // add to where it is: a diver's view is the map's under water copy, far from the surface
} SurvivalMarker_t;
int32_t Survival_HudMarkers(int32_t playerNum, SurvivalMarker_t *markers, int32_t maxMarkers);
int32_t Survival_AllyMarkSpot(int32_t viewer, int32_t ally, vec3_t *shift);  // 1: mark that team mate (*shift: add to where they are)
void Survival_SkipRestButton(int32_t playerNum, int32_t held);  // splitscreen_input.cpp: the button that ends the break between waves early

// Results screen (survival_hud.cpp).
char const *Survival_ResultTitle(void);
void Survival_ResultPrompts(char *again, char *menu, int32_t size);
int32_t Survival_ResultChoice(void);  // 1 play again, 2 back to the menu, 0 nothing pressed yet
int32_t Survival_ResultVictory(void);
int32_t Survival_ResultWaves(void);
int32_t Survival_ResultKills(void);
int32_t Survival_ResultOtherKills(void);  // kills credited to no player
int32_t Survival_ResultLives(void);
int32_t Survival_ResultExtraLives(void);
int32_t Survival_ResultSeconds(void);
char const *Survival_ResultDifficulty(void);
int32_t Survival_ResultPlayerKills(int32_t playerNum);
int32_t Survival_ResultPlayerDeaths(int32_t playerNum);
int32_t Survival_ResultPlayerLivesFound(int32_t playerNum);
int32_t Survival_ResultPlayerBestStreak(int32_t playerNum);

// Drawing (survival_hud.cpp).
void Survival_DrawHud(int32_t playerNum, int32_t x, int32_t y, int32_t width, int32_t height);  // over a player's view
int32_t Survival_CoopMarks(void);  // the co-op campaign in split screen: only the marks on team mates
void Survival_DrawCoopMarks(int32_t playerNum, int32_t x, int32_t y, int32_t width, int32_t height);
void Survival_ResultsScreen(void);

// Command line and console.
int32_t Survival_ParseCommandLineArg(char const *arg, int32_t argc, char const * const *argv, int32_t *index);
int32_t Survival_ConsumeCommandLineStart(void);
void Survival_RegisterOsdCommands(void);

#endif

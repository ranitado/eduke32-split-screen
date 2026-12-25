//-------------------------------------------------------------------------
/*
Copyright (C) 2026 Duke Nukem 64 split-screen mod contributors

This file is part of the split-screen mod for EDuke32.

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License version 2
as published by the Free Software Foundation.
*/
//-------------------------------------------------------------------------

// Local DukeMatch: match rules and Duke Bots.
//
// Player slots in a local DukeMatch:
//   0 .. 3    split-screen humans, as in every split-screen game (a slot can be empty)
//   4 .. 13   Duke Bots
// ud.multimode covers all the slots in use and the connect chain links the players that are there.
// g_fakeMultiMode stays the number of human views (0 with one human).

#ifndef dukematch_h_
#define dukematch_h_

#include "compat.h"
#include "player.h"

enum DukeMatchType_t
{
    DM_TYPE_NORMAL    = 0,
    DM_TYPE_TIMELIMIT = 1,
    DM_TYPE_FRAGLIMIT = 2,
    DM_TYPE_SURVIVOR  = 3,
};

#define DUKEMATCH_MAX_BOTS  10
#define DUKEMATCH_FIRST_BOT 4  // the slots before are for humans

// What a match is started with. g_dukeMatchOptions keeps the last one: a menu can show and change
// it, and the config can remember it.
typedef struct
{
    int32_t humans;    // 1..4
    int32_t bots;      // 0..10
    int32_t botSkill;  // 0..3
    int32_t type;      // DukeMatchType_t
    int32_t limit;     // minutes (time limit), frags (kill count) or lives (survivor); -1: the default
    int32_t level;     // episode * MAXLEVELS + level, both from 0
} dukematch_options_t;

extern dukematch_options_t g_dukeMatchOptions;
extern int32_t g_dukeMatchMode;  // 1: a match is running. The old split-screen Duke Match does not set it.
extern int32_t g_dukeMatchLog;

int32_t DukeMatch_HumanCount(void);
int32_t DukeMatch_BotCount(void);
int32_t DukeMatch_IsBot(int32_t playerNum);
int32_t DukeMatch_BotControlsPlayer(int32_t playerNum);

// True for any local game with more than one player (split-screen humans, Duke Bots or both) and for
// Survival, also with one player: a dead player comes back and the level goes on.
// Use it for gameplay rules; screen layout code keeps using g_fakeMultiMode (the human count).
int32_t RedSplit_LocalMatch(void);

int32_t DukeMatch_LimitDefault(int32_t type);
int32_t DukeMatch_LevelExists(int32_t level);
int32_t DukeMatch_Rotation(int16_t *levels, int32_t maxLevels);  // returns how many
void DukeMatch_StartMatch(dukematch_options_t options, int32_t samePlayers = 0);
void DukeMatch_EndForMenu(char const *reason);  // the bots leave and the campaign's rules come back
void DukeMatch_OnLevelEntered(void);
void DukeMatch_Tick(void);
void DukeMatch_AddMissingStarts(void);
void DukeMatch_Frag(int32_t killer, int32_t victim);
void DukeMatch_OnStomp(int32_t stomper, int32_t victim);
void DukeMatch_OnHitscanShot(int32_t shooterSprite, int32_t hitSprite);
void DukeMatch_OnHumanJoined(int32_t playerNum);
void DukeMatch_OnHumanLeft(int32_t playerNum);
char const *DukeMatch_QuoteText(DukePlayer_t const *ps, char const *text);
int32_t DukeMatch_CanRespawn(int32_t playerNum);
int32_t DukeMatch_IsEliminated(int32_t playerNum);
int32_t DukeMatch_MatchOver(void);
int32_t DukeMatch_PickSpawnPoint(int32_t playerNum);  // -1: the game's own choice

void DukeBot_GetInput(int32_t playerNum, input_t *out);
void DukeBot_ResetAll(void);

// HUD and scoreboard data.
int32_t DukeMatch_GetScore(int32_t playerNum);
int32_t DukeMatch_GetDeaths(int32_t playerNum);
int32_t DukeMatch_GetRank(int32_t playerNum, int32_t *outOf);
int32_t DukeMatch_TimeLeftSeconds(void);
int32_t DukeMatch_LivesLeft(int32_t playerNum);
int32_t DukeMatch_ScoreboardVisible(void);
void DukeMatch_DrawScoreboard(void);

// Command line and console.
int32_t DukeMatch_ParseCommandLineArg(char const *arg, int32_t argc, char const *const *argv, int32_t *index);
int32_t DukeMatch_ConsumeCommandLineStart(void);
int32_t DukeMatch_ParseLevel(char const *text);  // a map as in E3L9, or its number; -1: not a map
void DukeMatch_RegisterOsdCommands(void);
void DukeMatch_MainLoopUpdate(void);
int32_t DukeMatch_ViewPlayer(void);

#endif

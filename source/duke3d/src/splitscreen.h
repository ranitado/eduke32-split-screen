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

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
*/
//-------------------------------------------------------------------------

#ifndef splitscreen_h_
#define splitscreen_h_

#include "compat.h"

// The version of the mod: the title screen and the update check show it.
#define SPLITSCREEN_MOD_VERSION "v0.8"
// Raise by one for every published Windows build, also when only the files of an existing
// release are replaced, and put the same number in the GitHub release title as "(build N)".
// The update check offers a release of the same version when its build number is higher.
#define SPLITSCREEN_MOD_BUILD 1

typedef struct splitscreen_viewport_s
{
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
} splitscreen_viewport_t;

// What each local player uses right now (SPLITSCREEN_INPUT_*), NONE for players not in the game. Never saved:
// ud.config.SplitScreenPlayerInput has what the players chose, NONE there meaning Auto.
extern int32_t g_splitScreenActiveInput[4];

extern int32_t G_HaveSplitScreen(void);
extern int32_t G_GetConfiguredSplitScreenPlayerCount(void);
extern int32_t G_GetSplitScreenPlayerCount(void);
extern int32_t G_GetSplitScreenPlayer(int32_t viewIndex);
extern int32_t G_GetSplitScreenViewForPlayer(int32_t playerNum);
extern int32_t G_IsSplitScreenPlayerActive(int32_t playerNum);
extern void G_SplitScreenGameLoaded(void);
extern int32_t G_AddSplitScreenPlayer(int32_t playerNum);
extern int32_t G_DisconnectSplitScreenPlayer(int32_t playerNum);
extern int32_t G_GetSplitScreenViewport(int32_t viewIndex, splitscreen_viewport_t *viewport);
extern int32_t G_GetAutomapMode(int32_t playerNum);
extern void G_ToggleAutomap(int32_t playerNum);
extern void G_CloseAutomap(int32_t playerNum);
extern int32_t G_IsTallViewport(splitscreen_viewport_t const &viewport);
extern int32_t G_GetTallViewportYOffset(splitscreen_viewport_t const &viewport);
extern void G_SetConfiguredSplitScreenPlayerCount(int32_t playerCount);
extern void G_SetActiveSplitScreenPlayerCount(int32_t playerCount);
// The players in the game, bit 0: player 1. Used by saves: after somebody left there may be gaps.
extern uint32_t G_GetActiveSplitScreenPlayerMask(void);
extern void G_SetActiveSplitScreenPlayerMask(uint32_t playerMask);
// Set when the game was started by one player: whoever joins makes it co-op.
extern int32_t g_splitScreenStartedAlone;

// Gives every player in the game their chosen input again, and the Auto ones what they had, or a free one.
// changedPlayer: the one whose choice was changed in the menu.
extern void G_RebuildActiveInputs(int32_t changedPlayer = -1);
// No input, a pad that is off, or a keyboard that isn't there.
extern int32_t G_SplitScreenPlayerNeedsInput(int32_t playerNum);
// A player's own choice: nobody else keeps that input, and it is saved.
extern void G_ChooseSplitScreenInput(int32_t playerNum, int32_t input, char const *reason);
extern int32_t G_GetSavedSplitScreenInputOwner(int32_t input); // -1: nobody
// For a player whose pad is off. Not saved.
extern void G_LendKeyboardToPlayer(int32_t playerNum);
// The player who has the keyboard only while this pad is off, or -1.
extern int32_t G_GetPlayerAwaitingPad(int32_t input);
extern void G_RefreshSplitScreenPlayers(void);  // after the bots of a Duke Match changed

#endif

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
#define SPLITSCREEN_MOD_VERSION "v0.7"
// Raise by one for every published Windows build, also when only the files of an existing
// release are replaced, and put the same number in the GitHub release title as "(build N)".
// The update check offers a release of the same version when its build number is higher.
#define SPLITSCREEN_MOD_BUILD 5

typedef struct splitscreen_viewport_s
{
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
} splitscreen_viewport_t;

extern int32_t G_HaveSplitScreen(void);
extern int32_t G_GetConfiguredSplitScreenPlayerCount(void);
extern int32_t G_GetSplitScreenPlayerCount(void);
extern int32_t G_GetSplitScreenPlayer(int32_t viewIndex);
extern int32_t G_GetSplitScreenViewForPlayer(int32_t playerNum);
extern int32_t G_IsSplitScreenPlayerActive(int32_t playerNum);
extern int32_t G_AddSplitScreenPlayer(int32_t playerNum);
extern int32_t G_DisconnectSplitScreenPlayer(int32_t playerNum);
extern int32_t G_GetSplitScreenViewport(int32_t viewIndex, splitscreen_viewport_t *viewport);
extern int32_t G_GetAutomapMode(int32_t playerNum);
extern void G_ToggleAutomap(int32_t playerNum);
extern int32_t G_IsTallViewport(splitscreen_viewport_t const &viewport);
extern int32_t G_GetTallViewportYOffset(splitscreen_viewport_t const &viewport);
extern void G_SetConfiguredSplitScreenPlayerCount(int32_t playerCount);
extern void G_SetActiveSplitScreenPlayerCount(int32_t playerCount);

#endif

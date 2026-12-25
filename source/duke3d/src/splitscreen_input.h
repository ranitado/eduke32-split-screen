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

#ifndef splitscreen_input_h_
#define splitscreen_input_h_

#include "compat.h"
#include "player.h"

extern void G_UpdateSplitScreenLocalInputs(void);
extern void G_FillSplitScreenInputsForTic(void);
extern void G_DrawSplitScreenConfigMenus(void);
extern int32_t G_CopySplitScreenLocalInput(int32_t playerNum, input_t *input);
// In split-screen play, player 1's START opens their simplified menu instead of the pause menu.
extern int32_t G_SplitScreenStartOpensPlayerMenu(void);
// Player playerNum's simplified menu: its page (0: closed), the selected entry and that entry's text.
extern int32_t G_GetSplitScreenConfigMenu(int32_t playerNum, int32_t *entry, char *text, int32_t textSize);
// On the player's own pad, as set in their controller settings.
extern int32_t G_PlayerHoldsPadFunction(int32_t playerNum, int32_t gameFunction);
extern int32_t G_PlayerHasKeyboard(int32_t playerNum);  // (now: not what the settings say)
// The player's button or key for a game function, in capitals ("X", "SPACE"), or the function's name if it has none.
extern void G_GetPlayerButtonName(int32_t playerNum, int32_t gameFunction, char *name, int32_t size);
// Called when a cutscene ends: buttons held then don't count as presses in split-screen input.
extern void G_SplitScreenIgnoreHeldButtons(void);

#endif

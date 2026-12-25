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

// The changes Survival makes to a map: parts of it closed, ledges nobody comes back from blocked,
// locked doors opened. The patch edits the board right after it is loaded and before prelevel
// spawns anything; no other mode sees it.

#ifndef arena_h_
#define arena_h_

#include "compat.h"

void    Arena_ApplyBoardPatch(void);          // G_EnterLevel: after the board is loaded, before prelevel
void    Arena_Reset(void);                    // no patch
int32_t Arena_Active(void);                   // a patch was applied to the current board
int32_t Arena_SectorAllowed(int32_t sectNum); // not in a part of the map the patch closed
int32_t Arena_OriginalBoard(int32_t level);   // the level's file is the Atomic Edition's board (an add-on may have its own)

#endif

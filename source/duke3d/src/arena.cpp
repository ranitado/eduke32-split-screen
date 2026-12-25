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

#include "duke3d.h"
#include "arena.h"
#include "survival.h"

enum { AC_CLOSE, AC_TAG };      // the doorway shut for good (the ceiling down to the floor), another lotag

struct ArenaSector { int16_t sect, expectLotag, op, lotag; };
struct ArenaWall { int16_t wall, expectNext; };   // blocked, both sides
enum { AS_DELETE, AS_LOTAG };
struct ArenaSprite { int16_t sprite, expectPic, op, value; };

struct ArenaPatch
{
    int16_t level, numSectors, numWalls;              // guard: the board of the Atomic Edition
    int16_t startSect; int32_t startX, startY, startAng;  // the board's start (-1: its own)
    ArenaSector const *sectors; int32_t sectorCount;
    ArenaWall const *walls; int32_t wallCount;
    ArenaSprite const *sprites; int32_t spriteCount;
    int16_t const *closedFrom; int32_t closedCount;   // a sector of each part closed
};

static ArenaPatch const s_arenaPatches[] = {
    { -1, 0, 0, -1, 0, 0, 0, nullptr, 0, nullptr, 0, nullptr, 0, nullptr, 0 },
};

static uint8_t s_closed[MAXSECTORS];
static int32_t s_arenaActive;

int32_t Arena_Active(void) { return s_arenaActive && g_survivalMode; }

int32_t Arena_SectorAllowed(int32_t const sectNum)
{
    return (unsigned)sectNum < (unsigned)numsectors && !(Arena_Active() && s_closed[sectNum]);
}

void Arena_Reset(void)
{
    s_arenaActive = 0;
    Bmemset(s_closed, 0, sizeof(s_closed));
}

// Everything the closed doorways and blocked walls cut off, from a sector in there.
static int32_t Arena_CloseFrom(int32_t const first)
{
    static int16_t queue[MAXSECTORS];
    int32_t count = 0;
    if ((unsigned)first >= (unsigned)numsectors || s_closed[first])
        return 0;
    s_closed[first] = 1;
    queue[count++] = first;
    for (int32_t k = 0; k < count; ++k)
    {
        sectortype const &sec = sector[queue[k]];
        for (int32_t w = sec.wallptr; w < sec.wallptr + sec.wallnum; ++w)
        {
            int32_t const next = wall[w].nextsector;
            if (next < 0 || s_closed[next] || (wall[w].cstat & 1) || s_closed[queue[k]] == 2)
                continue;
            s_closed[next] = 1;
            queue[count++] = next;
        }
    }
    return count;
}

void Arena_ApplyBoardPatch(void)
{
    Arena_Reset();
    if (!g_survivalMode)
        return;

    // No jetpacks: no enemy but a trooper follows a player who hovers.
    for (int32_t i = 0; i < MAXSPRITES; ++i)
        if (sprite[i].statnum < MAXSTATUS && sprite[i].picnum == JETPACK)
            deletesprite(i);

    int32_t const level = ud.volume_number * MAXLEVELS + ud.level_number;
    for (ArenaPatch const &p : s_arenaPatches)
    {
        if (p.level != level)
            continue;
        if (numsectors != p.numSectors || numwalls != p.numWalls)
        {
            OSD_Printf("SV: the map's changes are left out: the board has %d sectors and %d walls, not %d and %d\n", numsectors, numwalls,
                       p.numSectors, p.numWalls);
            return;
        }

        int32_t done = 0, skipped = 0, closed = 0;
        for (int32_t k = 0; k < p.sectorCount; ++k)
        {
            ArenaSector const &e = p.sectors[k];
            sectortype &sec = sector[e.sect];
            if (sec.lotag != e.expectLotag)
            {
                OSD_Printf("SV: map change: sector %d has lotag %d, not %d\n", e.sect, sec.lotag, e.expectLotag);
                ++skipped;
                continue;
            }
            sec.lotag = e.lotag;
            if (e.op == AC_CLOSE)
            {
                sec.ceilingz = sec.floorz;
                sec.ceilingstat &= ~2;  // flat, so it meets the (flat) floor everywhere
                s_closed[e.sect] = 2;
            }
            ++done;
        }
        for (int32_t k = 0; k < p.wallCount; ++k)
        {
            ArenaWall const &e = p.walls[k];
            if (wall[e.wall].nextsector != e.expectNext)
            {
                OSD_Printf("SV: map change: wall %d leads to sector %d, not %d\n", e.wall, wall[e.wall].nextsector, e.expectNext);
                ++skipped;
                continue;
            }
            wall[e.wall].cstat |= 1;
            if (wall[e.wall].nextwall >= 0)
                wall[wall[e.wall].nextwall].cstat |= 1;
            ++done;
        }
        for (int32_t k = 0; k < p.spriteCount; ++k)
        {
            ArenaSprite const &e = p.sprites[k];
            spritetype &s = sprite[e.sprite];
            if (s.statnum >= MAXSTATUS || s.picnum != e.expectPic)
            {
                OSD_Printf("SV: map change: sprite %d is tile %d, not %d\n", e.sprite, s.picnum, e.expectPic);
                ++skipped;
                continue;
            }
            if (e.op == AS_DELETE)
                deletesprite(e.sprite);
            else
                s.lotag = e.value;
            ++done;
        }
        for (int32_t k = 0; k < p.closedCount; ++k)
            closed += Arena_CloseFrom(p.closedFrom[k]);

        if (p.startSect >= 0)
        {
            DukePlayer_t &ps = *g_player[0].ps;
            ps.pos.x = p.startX;
            ps.pos.y = p.startY;
            ps.pos.z = getflorzofslope(p.startSect, p.startX, p.startY) - PHEIGHT;
            ps.q16ang = fix16_from_int(p.startAng);
            ps.cursectnum = p.startSect;
        }

        s_arenaActive = 1;
        OSD_Printf("SV: map changes: %d done, %d skipped, %d sectors out of play\n", done, skipped, closed);
        return;
    }
}

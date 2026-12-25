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

// The ceiling down to the floor, a door locked for good, another lotag, another floor height, a
// closed door standing inside another sector taken away.
enum { AC_CLOSE, AC_LOCK, AC_TAG, AC_FLOOR, AC_REMOVE };

struct ArenaSector { int16_t sect, expectLotag, op; int32_t value; };
struct ArenaWall { int16_t wall, expectNext; };   // blocked, both sides
enum { AS_DELETE, AS_LOTAG };
struct ArenaSprite { int16_t sprite, expectPic, op, value; };

struct ArenaPatch
{
    int16_t level, numSectors, numWalls;              // guard: the board of the Atomic Edition
    ArenaSector const *sectors; int32_t sectorCount;
    ArenaWall const *walls; int32_t wallCount;
    ArenaSprite const *sprites; int32_t spriteCount;
};

#define ARENA_LEVEL(e, l) (((e)-1) * MAXLEVELS + (l)-1)
#define ARENA_LIST(a) a, (int32_t)ARRAY_SIZE(a)

// What is shut for good on each map: crawl spaces, secret rooms and ledges a player gets into and
// enemies don't, and ways down with no way back.

// Hollywood Holocaust
static ArenaSector const s_hollywoodSectors[] = {
    { 94, 0, AC_CLOSE, 0 },   // the vent from the projection booth's stairs
    { 263, 0, AC_CLOSE, 0 },  // its other end, above the restroom
    { 299, 17, AC_TAG, 0 },   // the lobby's lift up to a secret room: it stays down
    { 55, 17, AC_TAG, 0 },    // the cinema's lift up to the machine room, where nobody could follow: it stays up
    { 259, 0, AC_FLOOR, -49152 },  // the shaft in the cinema's roof, a way in only: level with the roof
};
static ArenaSprite const s_hollywoodSprites[] = {
    { 544, ACTIVATOR__, AS_DELETE, 0 },  // the wall of that secret room
    { 591, ACTIVATOR__, AS_DELETE, 0 },  // the shaft's lift
};

// Red Light District
static ArenaSector const s_redLightSectors[] = {
    { 67, 30, AC_REMOVE, 0 },  // book store: the revolving door in its entrance
    { 81, 27, AC_REMOVE, 0 },  // the gate across the street: enemies came down behind it and stayed there
    { 82, 27, AC_REMOVE, 0 },  // its other half
    { 54, 20, AC_LOCK, 0 },    // book store: the combination lock's door, to the building across the street
    { 213, 20, AC_LOCK, 0 },   // club: the door to the sewers
    { 227, 0, AC_FLOOR, -1024 }, { 230, 0, AC_FLOOR, -1024 }, { 231, 0, AC_FLOOR, -1024 },  // building site: the slits
                                   // behind the card slot's wall, where the switches are: an Assault Commander sank in one
    { 91, 32767, AC_CLOSE, 0 },    // the vent between the stage and the bar
    { 193, 0, AC_CLOSE, 0 },   // its other end
    { 194, 0, AC_CLOSE, 0 },   // the vent between the entrance and the kitchen
    { 195, 0, AC_CLOSE, 0 },   // its other end
    { 9, 0, AC_CLOSE, 0 },     // book store: the space on top of the shelves along its walls
    { 164, 0, AC_CLOSE, 0 }, { 165, 0, AC_CLOSE, 0 }, { 242, 0, AC_CLOSE, 0 }, { 243, 0, AC_CLOSE, 0 },
};
static ArenaWall const s_redLightWalls[] = {
    { 221, 7 }, { 222, 7 }, { 223, 7 }, { 224, 7 },  // book store: the tops of the two shelves in the middle
    { 668, 114 },  // the window from the roofs into the level's exit: a Protector Drone jumped in there and never got out
    { 982, 8 }, { 983, 8 }, { 984, 8 }, { 985, 8 },
};
static ArenaSprite const s_redLightSprites[] = {
    { 344, ACTIVATORLOCKED__, AS_DELETE, 0 },  // the combination lock
    { 49, ACTIVATORLOCKED__, AS_DELETE, 0 },   // the sewer door's lock
    { 300, DIPSWITCH2__, AS_DELETE, 0 },       // the gate's switches
    { 304, LOCKSWITCH1__, AS_DELETE, 0 },
};

// Movie Set
static ArenaSector const s_movieSetSectors[] = {
    { 89, 0, AC_CLOSE, 0 },  // the secret room beside the moon, a way into the vents
    { 91, 0, AC_CLOSE, 0 }, { 93, 0, AC_CLOSE, 0 }, { 99, 0, AC_CLOSE, 0 },  // the vents' other mouths, high over the stages
    { 100, 0, AC_CLOSE, 0 }, { 124, 0, AC_CLOSE, 0 }, { 126, 0, AC_CLOSE, 0 },
    { 153, 0, AC_FLOOR, 0 }, // the moon's stage: no deeper than enemies climb out of (it was 12288)
};
static ArenaWall const s_movieSetWalls[] = {
    { 492, 81 },                                         // the top of the steps, a way into the vents
    { 947, 109 }, { 948, 109 }, { 958, 143 },            // the crater in the yard: no way back up
    { 1075, 132 }, { 1076, 132 }, { 1077, 132 }, { 1078, 132 }, { 1079, 132 },  // the shelf by the reactor
};
static ArenaSprite const s_movieSetSprites[] = {
    { 184, ACTIVATOR__, AS_DELETE, 0 },   // the way down to the end of the level
    { 157, 686, AS_DELETE, 0 },           // a cactus by the high ledge: whoever dropped in behind it stayed there
    { 171, 685, AS_DELETE, 0 },           // another, in the corner of a balcony
    { 300, TOUCHPLATE__, AS_DELETE, 0 },  // the crater's explosion
    { 335, TOUCHPLATE__, AS_DELETE, 0 },  // the room behind the first billboard
};

// Hotel Hell
static ArenaSector const s_hotelSectors[] = {
    { 98, 0, AC_CLOSE, 0 },   // the bathroom behind the wall that only opens from inside it
    { 103, 1, AC_CLOSE, 0 },  // its bath
    { 110, 0, AC_CLOSE, 0 },  // the hole in its wall
    { 135, 23, AC_REMOVE, 0 },  // the key card's door: open, it left a gap that crowds jammed in
    { 149, 0, AC_CLOSE, 0 },  // the flooded room
    { 189, 0, AC_CLOSE, 0 },  // the vent between the bathrooms
    { 190, 0, AC_CLOSE, 0 },  // its other end
};

// Duke-Burger
static ArenaSector const s_dukeBurgerSectors[] = {
    { 46, 0, AC_CLOSE, 0 },   // the vents above the kitchen: from the store room
    { 158, 0, AC_CLOSE, 0 },  // from the kitchen
    { 132, 0, AC_CLOSE, 0 },  // and from the restaurant
    { 320, 20, AC_LOCK, 0 },  // the secret room above the restroom
    { 101, 20, AC_LOCK, 0 },  // the secret room above a cell
    { 318, 0, AC_CLOSE, 0 },  // the way up into the secret store room by the gate
    { 313, 32767, AC_CLOSE, 0 },  // the closet behind the morgue's turning wall (its switch is off, below)
};
static ArenaSprite const s_dukeBurgerSprites[] = {
    { 339, TOUCHPLATE__, AS_DELETE, 0 },  // the dumpster that takes a player up to the prison's wall
    { 743, ACTIVATOR__, AS_DELETE, 0 },   // the secret room's switch
    { 733, ACTIVATOR__, AS_DELETE, 0 },   // the turning wall's: enemies in the closet behind it never got out
    { 368, MASKWALL4__, AS_DELETE, 0 }, { 369, MASKWALL4__, AS_DELETE, 0 },  // the barred doors of three cells: enemies
    { 370, MASKWALL4__, AS_DELETE, 0 }, { 371, MASKWALL4__, AS_DELETE, 0 },  // came in behind them, shut in until somebody
    { 378, MASKWALL4__, AS_DELETE, 0 }, { 379, MASKWALL4__, AS_DELETE, 0 },  // shoots the door down
};

static ArenaPatch const s_arenaPatches[] = {
    { ARENA_LEVEL(1, 1), 325, 1975, ARENA_LIST(s_hollywoodSectors), nullptr, 0, ARENA_LIST(s_hollywoodSprites) },
    { ARENA_LEVEL(1, 2), 278, 1759, ARENA_LIST(s_redLightSectors), ARENA_LIST(s_redLightWalls), ARENA_LIST(s_redLightSprites) },
    { ARENA_LEVEL(3, 5), 209, 1399, ARENA_LIST(s_movieSetSectors), ARENA_LIST(s_movieSetWalls), ARENA_LIST(s_movieSetSprites) },
    { ARENA_LEVEL(3, 8), 359, 2454, ARENA_LIST(s_hotelSectors), nullptr, 0, nullptr, 0 },
    { ARENA_LEVEL(4, 2), 385, 2468, ARENA_LIST(s_dukeBurgerSectors), nullptr, 0, ARENA_LIST(s_dukeBurgerSprites) },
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

static int32_t Arena_IsDoor(int32_t const lotag)
{
    return isanearoperator(lotag) && ((lotag & 0xff) < ST_15_WARP_ELEVATOR || (lotag & 0xff) > ST_19_ELEVATOR_UP);
}

// The same on every map. No jetpacks: no enemy but a trooper follows a player who hovers. No
// diving: enemies don't follow there either. Doors that open with a key card or as somebody walks
// by are doors like any other, for players and enemies.
static void Arena_CommonChanges(void)
{
    for (int32_t i = 0; i < MAXSPRITES; ++i)
    {
        if (sprite[i].statnum == MAXSTATUS)
            continue;
        int32_t const lotag = sector[sprite[i].sectnum].lotag;
        if (sprite[i].picnum == ACCESSCARD || sprite[i].picnum == JETPACK || (sprite[i].picnum == MASTERSWITCH && Arena_IsDoor(lotag))
            || (sprite[i].picnum == SECTOREFFECTOR && sprite[i].lotag == SE_7_TELEPORT
                && (lotag == ST_1_ABOVE_WATER || lotag == ST_2_UNDERWATER)))
        {
            deletesprite(i);
            continue;
        }
        if (sprite[i].picnum != ACCESSSWITCH && sprite[i].picnum != ACCESSSWITCH2)
            continue;
        for (int32_t j = 0; j < MAXSPRITES; ++j)
            if (sprite[j].statnum < MAXSTATUS && sprite[j].picnum == ACTIVATORLOCKED && sprite[j].lotag == sprite[i].lotag)
                deletesprite(j);
        deletesprite(i);
    }
}

int32_t Arena_OriginalBoard(int32_t const level)
{
    for (ArenaPatch const &p : s_arenaPatches)
    {
        if (p.level != level)
            continue;

        buildvfs_kfd const file = kopen4loadfrommod(g_mapInfo[level].filename, 0);
        if (file == buildvfs_kfd_invalid)
            return 0;

        // A version 7 board: version, start position, angle and sector (20 bytes), sectors of 40 bytes, walls.
        int16_t sectorCount = 0, wallCount = 0;
        klseek(file, 20, SEEK_SET);
        kread(file, &sectorCount, 2);
        sectorCount = B_LITTLE16(sectorCount);
        klseek(file, 22 + sectorCount * 40, SEEK_SET);
        kread(file, &wallCount, 2);
        kclose(file);

        return sectorCount == p.numSectors && B_LITTLE16(wallCount) == p.numWalls;
    }

    return 0;
}

void Arena_ApplyBoardPatch(void)
{
    Arena_Reset();
    if (!g_survivalMode)
        return;

    Arena_CommonChanges();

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

        int32_t done = 0, skipped = 0;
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
            if (e.op == AC_TAG)
                sec.lotag = e.value;
            else if (e.op == AC_FLOOR)
            {
                int32_t const change = e.value - sec.floorz;
                sec.floorz = e.value;
                for (int32_t SPRITES_OF_SECT(e.sect, j))
                    sprite[j].z += change;
            }
            else if (e.op == AC_REMOVE)
            {
                sectortype const &outer = sector[wall[sec.wallptr].nextsector];
                sec.lotag = 0;
                sec.floorz = outer.floorz, sec.floorpicnum = outer.floorpicnum, sec.floorshade = outer.floorshade;
                sec.floorstat = outer.floorstat, sec.floorxpanning = outer.floorxpanning, sec.floorypanning = outer.floorypanning;
                sec.ceilingz = outer.ceilingz, sec.ceilingpicnum = outer.ceilingpicnum, sec.ceilingshade = outer.ceilingshade;
                sec.ceilingstat = outer.ceilingstat, sec.ceilingxpanning = outer.ceilingxpanning, sec.ceilingypanning = outer.ceilingypanning;
                int32_t next;
                for (int32_t SPRITES_OF_SECT_SAFE(e.sect, j, next))
                    deletesprite(j);
            }
            else
            {
                s_closed[e.sect] = 1;
                if (e.op == AC_LOCK)
                    sec.lotag |= 16384;
                else
                {
                    sec.ceilingz = sec.floorz;
                    sec.ceilingstat &= ~2;  // flat, so it meets the (flat) floor everywhere
                }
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
        s_arenaActive = 1;
        OSD_Printf("SV: map changes: %d done, %d skipped\n", done, skipped);
        return;
    }
}

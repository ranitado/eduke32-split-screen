//-------------------------------------------------------------------------
/*
Copyright (C) 2026 Duke Nukem 64 split-screen mod contributors

This file is part of the split-screen mod for EDuke32. It comes from the Duke Nukem 64
split-screen mod for Rednukem and keeps its order and names, so that fixes can go both ways.

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License version 2
as published by the Free Software Foundation.
*/
//-------------------------------------------------------------------------

// Local DukeMatch: match rules, Duke Bots and their console commands.
//
// Duke Bots are driven through the normal input path: every game tic each bot fills an input_t
// exactly like a gamepad would, so they obey the same movement, weapon and pickup rules as humans.
//
// Navigation uses the sector graph: a Dijkstra search from the bot's sector over red walls the
// player can pass (steps, jumps, doors) and teleporters. The first edge of the path gives the
// point to steer to; the search distances also rank items and enemies to go for.

#include "duke3d.h"
#include "osd.h"
#include "premap.h"
#include "menus.h"
#include "screens.h"
#include "savegame.h"
#include "splitscreen.h"
#include "splitscreen_input.h"
#include "cmdline.h"
#include "survival.h"
#include "dukematch.h"
#include "dukematch_compat.h"

int32_t g_dukeMatchMode;
dukematch_options_t g_dukeMatchOptions = { 1, 3, 1, DM_TYPE_NORMAL, 0, DM_MAP(3, 9) };

// Console and command line (dm_log, dm_botplay).
int32_t g_dukeMatchLog      = 0;  // 1 = match events and periodic status, 2 = also bot decisions
int32_t g_dukeMatchBotPlay  = 0;  // the bot AI also plays the human slots (soak tests)
static int32_t const g_dukeMatchStatusSeconds = 10;

// The maps of the automatic rotation, best first: the ones where bots get around well. Every other
// map can be chosen too, but the rotation never goes to it. An add-on's own maps come after these.
static int16_t const s_dukeMatchLevels[] =
{
    DM_MAP(3, 9),  DM_MAP(1, 1), DM_MAP(2, 11), DM_MAP(1, 8), DM_MAP(4, 2), DM_MAP(3, 8), DM_MAP(3, 4),
    DM_MAP(1, 7),  DM_MAP(4, 6), DM_MAP(3, 11), DM_MAP(1, 5), DM_MAP(3, 1), DM_MAP(1, 6), DM_MAP(4, 5),
    DM_MAP(2, 2),  DM_MAP(3, 2), DM_MAP(2, 6),  DM_MAP(4, 3), DM_MAP(4, 4), DM_MAP(2, 10),
};
static int16_t const s_dukeMatchLevelsDC[] = { DM_MAP(3, 1), DM_MAP(3, 3), DM_MAP(3, 5), DM_MAP(3, 4), DM_MAP(3, 6) };
static int16_t const s_dukeMatchLevelsNW[] = { DM_MAP(2, 8), DM_MAP(2, 2), DM_MAP(2, 6), DM_MAP(2, 3) };
static int16_t const s_dukeMatchLevelsVaca[] =
{
    DM_MAP(2, 4), DM_MAP(2, 2), DM_MAP(2, 3), DM_MAP(2, 1), DM_MAP(3, 8), DM_MAP(3, 7), DM_MAP(3, 1),
};

//////////////////////////////////////////////////////////////////////////////
// Player slots
//////////////////////////////////////////////////////////////////////////////

int32_t DukeMatch_HumanCount(void)
{
    return G_GetSplitScreenPlayerCount();
}

int32_t DukeMatch_BotCount(void)
{
    return g_redSplitDukeMatchMode ? clamp<int32_t>(g_redSplitDukeMatchBots, 0, DUKEMATCH_MAX_BOTS) : 0;
}

int32_t DukeMatch_IsBot(int32_t const playerNum)
{
    return playerNum >= DUKEMATCH_FIRST_BOT && playerNum < DUKEMATCH_FIRST_BOT + DukeMatch_BotCount();
}

int32_t RedSplit_LocalMatch(void)
{
    return g_fakeMultiMode > 1 || ((g_redSplitDukeMatchMode || g_survivalMode) && numplayers < 2);
}

int32_t DukeMatch_BotControlsPlayer(int32_t const playerNum)
{
    if (DukeMatch_IsBot(playerNum))
        return 1;

    return g_dukeMatchBotPlay && g_redSplitDukeMatchMode && G_IsSplitScreenPlayerActive(playerNum) && g_player[playerNum].ps != nullptr;
}

static inline int32_t DukeMatch_PlayerValid(int32_t const playerNum)
{
    // Slots can be empty: humans have 0 to 3, bots the ones after.
    return (DukeMatch_IsBot(playerNum) || G_IsSplitScreenPlayerActive(playerNum)) && g_player[playerNum].ps != nullptr
           && (unsigned)g_player[playerNum].ps->i < MAXSPRITES;
}

static inline int32_t DukeMatch_PlayerAlive(int32_t const playerNum)
{
    if (!DukeMatch_PlayerValid(playerNum))
        return 0;

    DukePlayer_t const *const ps = g_player[playerNum].ps;
    spritetype const *const   s  = &sprite[ps->i];
    return s->extra > 0 && ps->dead_flag == 0 && s->statnum != MAXSTATUS && (s->cstat & 32768) == 0;
}

// Turned to ice: not dead yet, it thaws after a few seconds unless a hit or a kick shatters it.
static inline int32_t DukeMatch_PlayerFrozen(int32_t const playerNum)
{
    if (!DukeMatch_PlayerValid(playerNum))
        return 0;

    DukePlayer_t const *const ps = g_player[playerNum].ps;
    spritetype const *const   s  = &sprite[ps->i];
    return s->extra <= 0 && ps->dead_flag == 0 && s->pal == 1 && (s->cstat & 32768) == 0;
}

static char const *DukeMatch_PlayerName(int32_t const playerNum)
{
    if ((unsigned)playerNum >= MAXPLAYERS)
        return "?";

    if (g_player[playerNum].user_name[0] != '\0' && (playerNum > 0 || DukeMatch_HumanCount() < 2 || Bstrcasecmp(g_player[0].user_name, "Player")))
        return g_player[playerNum].user_name;

    static char name[MAXPLAYERS][16];
    Bsnprintf(name[playerNum], sizeof(name[playerNum]), "Player %d", playerNum + 1);
    return name[playerNum];
}

static int32_t DukeMatch_BotColor(int32_t const playerNum)
{
    // Player palettes 9..16; humans keep theirs, bots take the free ones first.
    int32_t used = 0;
    for (int32_t i = 0; i < DUKEMATCH_FIRST_BOT; ++i)
    {
        if (!G_IsSplitScreenPlayerActive(i))
            continue;

        int32_t const pal = g_player[i].pcolor != 0 ? g_player[i].pcolor : 9 + i;
        if (pal >= 9 && pal <= 16)
            used |= 1 << (pal - 9);
    }

    int32_t const botIndex = playerNum - DUKEMATCH_FIRST_BOT;
    int32_t freeCount = 0;
    int32_t freePal[8];
    for (int32_t pal = 9; pal <= 16; ++pal)
        if ((used & (1 << (pal - 9))) == 0)
            freePal[freeCount++] = pal;

    return freePal[botIndex % freeCount];
}

//////////////////////////////////////////////////////////////////////////////
// Logging
//////////////////////////////////////////////////////////////////////////////

#define DMLOG(level, ...) do { if (g_dukeMatchLog >= (level)) OSD_Printf("DM: " __VA_ARGS__); } while (0)

static int32_t s_matchTics;         // game tics played in the current match
static int32_t s_matchOver;
static int32_t s_matchOverTics;
static int32_t s_matchWinner = -1;  // -1: draw
static int32_t s_nextLevel;         // chosen when the match ends: it takes a look at the files of every map
static int32_t s_pendingNextMap;
static int32_t s_lives[MAXPLAYERS];
static int32_t s_deaths[MAXPLAYERS];  // by others (the count in frags[][] is a byte)
static int32_t s_scoreboardHeld[MAXPLAYERS];
static int32_t s_humanFireWasDown[MAXPLAYERS];
static int32_t s_deadTics[MAXPLAYERS];
static int32_t s_openWasDown[MAXPLAYERS];
static int32_t s_wantsRespawn[MAXPLAYERS];

static int32_t s_botFireTics[MAXPLAYERS];  // statistics for the status log
static int32_t s_botStuckEvents[MAXPLAYERS];

// Aim statistics for the status log, per player, kept for the whole match: bullets and pellets
// fired (hitscan weapons), how many hit a player, how many of those hit within a second of the
// shooter spotting its target, and the tics a bot had a visible target.
static int32_t s_statShots[MAXPLAYERS];
static int32_t s_statHits[MAXPLAYERS];
static int32_t s_statQuickHits[MAXPLAYERS];
static int32_t s_statEngagedTics[MAXPLAYERS];

// Test aid (dm_botskill): a bot's own skill plus 1 instead of the match's; 0 = the match's.
static int32_t s_botSkill[MAXPLAYERS];
static uint64_t s_botThinkNanos;  // time spent in the bot AI since the last status line
static int32_t s_botThinkCalls;

// Sound load for the status log, sampled every tic while logging: playing voices (peak since the
// last status line) and the tics with every voice busy.
static int32_t s_soundVoicesPeak, s_soundFullTics;

//////////////////////////////////////////////////////////////////////////////
// Bot randomness (kept apart from the game's random seed)
//////////////////////////////////////////////////////////////////////////////

static uint32_t s_botSeed = 0x2545F491u;

static uint32_t DukeBot_Rand(void)
{
    s_botSeed ^= s_botSeed << 13;
    s_botSeed ^= s_botSeed >> 17;
    s_botSeed ^= s_botSeed << 5;
    return s_botSeed;
}

static int32_t DukeBot_RandRange(int32_t const n)
{
    return n > 0 ? (int32_t)(DukeBot_Rand() % (uint32_t)n) : 0;
}

static int32_t DukeBot_RandSigned(int32_t const n)
{
    return n > 0 ? DukeBot_RandRange(2 * n + 1) - n : 0;
}

//////////////////////////////////////////////////////////////////////////////
// Navigation
//////////////////////////////////////////////////////////////////////////////

enum
{
    NAV_ACT_NONE    = 0,
    NAV_ACT_JUMP    = 1,  // step too high to walk up
    NAV_ACT_OPEN    = 2,  // door in the way
    NAV_ACT_CROUCH  = 4,  // low opening
    NAV_ACT_DIVE    = 8,  // water surface transporter
    NAV_ACT_SURFACE = 16, // underwater transporter
    NAV_ACT_LIFT    = 32, // lift: call it and wait
    NAV_ACT_RIDE    = 64, // warp elevator: use it from inside and wait
    NAV_ACT_BREAK   = 128, // glass or a grate: kick it in
};

#define NAV_STEP_HEIGHT  (19 << 8)  // autostep is 20, and a player can stand up to one lower than he should
#define NAV_JUMP_HEIGHT  (70 << 8)  // the jump and the step at its top
#define NAV_WATER_JUMP   (36 << 8)  // out of the water
#define NAV_STAND_HEIGHT (45 << 8)  // PHEIGHT and what clipmove keeps clear above it
#define NAV_CROUCH_HEIGHT (26 << 8)
#define NAV_UNREACHABLE  0x3fffffff

static int16_t s_navTeleDest[MAXSECTORS];    // destination sector of a transporter in this sector
static int16_t s_navTeleSprite[MAXSECTORS];  // the transporter sprite
static int16_t s_navTeleOut[MAXSECTORS];     // and the one it leads to
static uint8_t s_navTeleAction[MAXSECTORS];
static uint8_t s_navHazard[MAXSECTORS];      // 1: lava, slime... 2: a piston
static int32_t s_navNoTele = -1;             // came out here and there is no way to step out and in again
static int32_t s_navWeak;                    // for a player who a long fall could kill
static uint8_t s_navNoHands[MAXSECTORS];     // a door or lift that players can't use by hand, only a switch
static uint8_t s_navTouchplate[MAXWALLS];    // into such a door from the side where a touchplate opens it
static int16_t s_navBarrier[MAXWALLS];       // what stands across an opening: a swinging door's sector, or MAXSECTORS + a sprite
static uint8_t s_navSwitched[MAXSECTORS + MAXWALLS];  // doors, and force fields (walls), taken as opened with their switch
static uint8_t s_navTight[MAXWALLS];         // openings without room for a player at the start of the level

// Switches that open or unlock doors, or turn off force fields (MAXSECTORS + the wall), with one press.
#define NAV_MAX_SWITCHES 64
static struct
{
    int16_t spriteNum, sectNum;
    int16_t doors[8];
    int32_t doorCount;
    int32_t pressedUntil;
    vec2_t  pos;  // where to stand
} s_navSwitch[NAV_MAX_SWITCHES];
static int32_t s_navSwitchCount;

static int32_t s_navWallPenalty[MAXWALLS];  // learned: openings bots got stuck at

static int32_t s_navStamp;
static int32_t s_navVisit[MAXSECTORS];
static int32_t s_navClosed[MAXSECTORS];
static int32_t s_navCost[MAXSECTORS];
static int16_t s_navParent[MAXSECTORS];
static int16_t s_navParentWall[MAXSECTORS];
static int16_t s_navParentTele[MAXSECTORS];
static uint8_t s_navParentAction[MAXSECTORS];
static vec2_t  s_navEntry[MAXSECTORS];

struct NavHeapNode_t
{
    int32_t cost;
    int16_t sect;
};

static NavHeapNode_t s_navHeap[MAXWALLS + MAXSECTORS];
static int32_t       s_navHeapSize;

static void NavHeap_Push(int32_t const cost, int16_t const sect)
{
    if (s_navHeapSize >= (int32_t)ARRAY_SIZE(s_navHeap))
        return;

    int32_t i = s_navHeapSize++;
    while (i > 0)
    {
        int32_t const parent = (i - 1) >> 1;
        if (s_navHeap[parent].cost <= cost)
            break;
        s_navHeap[i] = s_navHeap[parent];
        i = parent;
    }
    s_navHeap[i].cost = cost;
    s_navHeap[i].sect = sect;
}

static NavHeapNode_t NavHeap_Pop(void)
{
    NavHeapNode_t const top  = s_navHeap[0];
    NavHeapNode_t const last = s_navHeap[--s_navHeapSize];

    int32_t i = 0;
    for (;;)
    {
        int32_t child = 2 * i + 1;
        if (child >= s_navHeapSize)
            break;
        if (child + 1 < s_navHeapSize && s_navHeap[child + 1].cost < s_navHeap[child].cost)
            ++child;
        if (s_navHeap[child].cost >= last.cost)
            break;
        s_navHeap[i] = s_navHeap[child];
        i = child;
    }
    if (s_navHeapSize > 0)
        s_navHeap[i] = last;

    return top;
}

static inline int32_t Nav_IsDoorLotag(int32_t const lotag)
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

static inline int32_t Nav_IsLiftLotag(int32_t const lotag)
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

static int32_t Nav_SectorIsHazard(int32_t const sectNum)
{
    sectortype const *const sec = &sector[sectNum];

    switch (DYNAMICTILEMAP(sec->floorpicnum))
    {
        case HURTRAIL__STATIC:
        case FLOORSLIME__STATIC:
        case FLOORPLASMA__STATIC:
            return 1;
    }

    if (sec->floorpicnum == PURPLELAVA || sec->ceilingpicnum == PURPLELAVA)
        return 1;

    if (G_CheckForSpaceFloor(sectNum) || G_CheckForSpaceCeiling(sectNum))
        return 1;

    // Pistons crush whoever stands under them.
    for (int32_t i = headspritesect[sectNum]; i >= 0; i = nextspritesect[i])
        if (sprite[i].picnum == SECTOREFFECTOR && sprite[i].lotag == SE_25_PISTON)
            return 2;

    return 0;
}

// The warp elevator's effector in this sector, or -1.
static int32_t Nav_WarpLiftSprite(int32_t const sectNum)
{
    if ((sector[sectNum].lotag & 0xff) != ST_15_WARP_ELEVATOR)
        return -1;

    for (int32_t i = headspritesect[sectNum]; i >= 0; i = nextspritesect[i])
        if (sprite[i].picnum == SECTOREFFECTOR && sprite[i].lotag == SE_17_WARP_ELEVATOR)
            return i;
    return -1;
}

static int32_t Nav_EdgePassable(int32_t fromSect, int32_t wallNum, uint8_t *pAction, int32_t *pPenalty);

// A star trek door's leaves meet at the middle of its sector (see G_OperateSectors).
static int32_t Nav_StDoorClosed(int32_t const sectNum)
{
    int32_t const startWall = sector[sectNum].wallptr, count = sector[sectNum].wallnum;
    int64_t x = 0, y = 0;
    for (int32_t w = startWall; w < startWall + count; ++w)
        x += wall[w].x, y += wall[w].y;
    for (int32_t w = startWall; w < startWall + count; ++w)
        if (wall[w].nextsector < 0 && FindDistance2D(wall[w].x - (int32_t)(x / count), wall[w].y - (int32_t)(y / count)) < 160)
            return 1;
    return 0;
}

static int32_t DukeBot_SpriteIsObstacle(int32_t spriteNum, int32_t floorZ = INT32_MAX);
static void Nav_Search(int32_t startSect, vec2_t startPos, int32_t const *blockedWalls, int32_t blockedCount);
static int32_t Nav_Reached(int32_t sectNum);

// P_CheckSectors doesn't operate a sector with one of these sprites in it. A touchplate opens it for
// whoever comes over it to the door, any other switch has to be pressed.
static void Nav_FindSwitchDoor(int32_t const sectNum)
{
    s_navNoHands[sectNum] = 0;
    if (!Nav_IsDoorLotag(sector[sectNum].lotag) && !Nav_IsLiftLotag(sector[sectNum].lotag))
        return;

    int32_t lotag = 0;
    for (int32_t i = headspritesect[sectNum]; i >= 0; i = nextspritesect[i])
        if (sprite[i].picnum == ACTIVATOR || sprite[i].picnum == MASTERSWITCH)
        {
            s_navNoHands[sectNum] = 1;
            lotag = sprite[i].lotag;
        }

    for (int32_t j = 0; j < MAXSPRITES && s_navNoHands[sectNum]; ++j)
    {
        spritetype const *const s = &sprite[j];
        if (s->statnum == MAXSTATUS || s->picnum != TOUCHPLATE || s->lotag != lotag || s->hitag != 0)
            continue;
        for (int32_t w = sector[sectNum].wallptr; w < sector[sectNum].wallptr + sector[sectNum].wallnum; ++w)
        {
            int64_t const dx = wall[wall[w].point2].x - wall[w].x, dy = wall[wall[w].point2].y - wall[w].y;
            if (wall[w].nextwall >= 0 && (s->x - wall[w].x) * dy - (s->y - wall[w].y) * dx > 0
                && FindDistance2D(s->x - wall[w].x, s->y - wall[w].y) < 4096)
                s_navTouchplate[wall[w].nextwall] = 1;
        }
    }
}

// Does the segment p-q cross a-b?
static int32_t Nav_SegmentsCross(vec2_t const p, vec2_t const q, vec2_t const a, vec2_t const b)
{
    auto const side = [](vec2_t const &o, vec2_t const &d, vec2_t const &r) {
        return (int64_t)(d.x - o.x) * (r.y - o.y) - (int64_t)(d.y - o.y) * (r.x - o.x) > 0;
    };
    return side(p, q, a) != side(p, q, b) && side(a, b, p) != side(a, b, q);
}

// The leaves of a swinging door turn inside a room, and so do fences: they are not in the opening itself but
// close to it. Finds what covers all of an opening.
static int32_t Nav_FindBarrier(int32_t const sectNum, int32_t const wallNum)
{
    walltype const *const w = &wall[wallNum];
    int32_t const dx = wall[w->point2].x - w->x, dy = wall[w->point2].y - w->y;
    int32_t const len = max(1, FindDistance2D(dx, dy));
    int32_t const sects[2] = { sectNum, w->nextsector };
    vec2_t const mid = { w->x + dx / 2, w->y + dy / 2 };
    int32_t const floorZ = min(getflorzofslope(sectNum, mid.x, mid.y), getflorzofslope(w->nextsector, mid.x, mid.y));
    int32_t barrier = -1;

    for (int32_t k = 1; k < 8; ++k)
    {
        vec2_t const at = { w->x + dx * k / 8, w->y + dy * k / 8 };
        vec2_t const p = { at.x - dy * 200 / len, at.y + dx * 200 / len };
        vec2_t const q = { at.x + dy * 200 / len, at.y - dx * 200 / len };
        int32_t found = -1;

        for (int32_t const s : sects)
        {
            for (int32_t i = sector[s].wallptr; found < 0 && i < sector[s].wallptr + sector[s].wallnum; ++i)
                if (wall[i].nextsector >= 0 && (sector[wall[i].nextsector].lotag & 0x80ff) == ST_23_SWINGING_DOOR
                    && Nav_SegmentsCross(p, q, { wall[i].x, wall[i].y }, { wall[wall[i].point2].x, wall[wall[i].point2].y }))
                    found = wall[i].nextsector;

            for (int32_t i = headspritesect[s]; found < 0 && i >= 0; i = nextspritesect[i])
            {
                if ((sprite[i].cstat & 48) != 16 || !DukeBot_SpriteIsObstacle(i, floorZ))
                    continue;
                int32_t const half = tilesiz[sprite[i].picnum].x * sprite[i].xrepeat / 8;
                int32_t const ux = mulscale14(sintable[sprite[i].ang & 2047], half), uy = mulscale14(sintable[(sprite[i].ang + 1536) & 2047], half);
                if (Nav_SegmentsCross(p, q, { sprite[i].x - ux, sprite[i].y - uy }, { sprite[i].x + ux, sprite[i].y + uy }))
                    found = MAXSECTORS + i;
            }
        }

        if (found < 0)
            return -1;
        barrier = found;
    }
    return barrier;
}

// Glass or a fan in an opening, or a grate in front of it: a kick breaks it.
static int32_t Nav_Breakable(int32_t const wallNum)
{
    walltype const *const w = &wall[wallNum];
    if (w->cstat & 1)
        return (w->cstat & (16 | 64)) == (16 | 64) && (w->overpicnum == GLASS || w->overpicnum == STAINGLASS1 || w->overpicnum == FANSPRITE);

    if (s_navBarrier[wallNum] < MAXSECTORS)
        return 0;

    int32_t const picnum = sprite[s_navBarrier[wallNum] - MAXSECTORS].picnum;
    return picnum == GRATE1 || picnum == FANSPRITE || picnum == CIRCLEPANNEL || picnum == PANNEL1 || picnum == PANNEL2 || picnum == PANNEL3;
}

// Is there room for a player at some point of this opening? A wall close behind it on either side closes
// it as well as one across it.
static int32_t Nav_OpeningFits(int32_t const sectNum, int32_t const wallNum)
{
    walltype const *const w = &wall[wallNum];
    int32_t const dx = wall[w->point2].x - w->x, dy = wall[w->point2].y - w->y;
    int32_t const len = FindDistance2D(dx, dy);
    int32_t const samples = clamp(len / 16, 4, 48) & ~1;
    int32_t const sects[2] = { sectNum, w->nextsector };

    for (int32_t k = 1; k < samples; ++k)
    {
        vec2_t const p = { w->x + dx * k / samples, w->y + dy * k / samples };
        int32_t fits = 1;

        for (int32_t const s : sects)
            for (int32_t i = sector[s].wallptr; fits && i < sector[s].wallptr + sector[s].wallnum; ++i)
            {
                uint8_t action;
                int32_t penalty;
                int32_t const leaf = wall[i].nextsector >= 0 && (sector[wall[i].nextsector].lotag & 0xff) == ST_23_SWINGING_DOOR;
                if (i != wallNum && i != w->nextwall && !leaf && clipinsidebox(p, i, 160)
                    && (!Nav_EdgePassable(s, i, &action, &penalty) || ((action & NAV_ACT_JUMP) && penalty >= 1024)))
                    fits = 0;
            }

        if (fits)
            return 1;
    }

    return 0;
}

static int32_t Nav_HasRoom(vec2_t p, int32_t sectNum);

static void Nav_FindSwitches(void)
{
    // The combination locks (dip, tech and alien switches) only count when there is a single one.
    int32_t const switchPics[] = { ACCESSSWITCH, ACCESSSWITCH2, SLOTDOOR, LIGHTSWITCH, LIGHTSWITCH2, SPACEDOORSWITCH, SPACELIGHTSWITCH, FRANKENSTINESWITCH,
                                   DIPSWITCH2, DIPSWITCH3, HANDSWITCH, PULLSWITCH, POWERSWITCH1, POWERSWITCH2, LOCKSWITCH1, DIPSWITCH, TECHSWITCH, ALIENSWITCH };
    int32_t const firstDip = ARRAY_SSIZE(switchPics) - 3;

    s_navSwitchCount = 0;
    for (int32_t i = headspritestat[STAT_DEFAULT]; i >= 0 && s_navSwitchCount < NAV_MAX_SWITCHES; i = nextspritestat[i])
    {
        spritetype const *const s = &sprite[i];
        int32_t kind = 0;
        while (kind < ARRAY_SSIZE(switchPics) && s->picnum != switchPics[kind] && (kind < 2 || s->picnum != switchPics[kind] + 1))
            ++kind;
        if (kind == ARRAY_SSIZE(switchPics) || s->lotag == 0 || (uint16_t)s->lotag == UINT16_MAX)
            continue;

        int32_t dips = 0;
        for (int32_t j = kind >= firstDip ? headspritestat[STAT_DEFAULT] : -1; j >= 0; j = nextspritestat[j])
            dips += sprite[j].lotag == s->lotag && (sprite[j].picnum == s->picnum || klabs(sprite[j].picnum - switchPics[kind]) <= 1);
        if (dips > 1)
            continue;

        auto &sw = s_navSwitch[s_navSwitchCount];
        sw.spriteNum = i;
        sw.sectNum = s->sectnum;
        sw.doorCount = 0;
        sw.pressedUntil = 0;
        for (int32_t j = 0; j < MAXSPRITES && sw.doorCount < ARRAY_SSIZE(sw.doors); ++j)
            if (sprite[j].statnum != MAXSTATUS && (sprite[j].picnum == ACTIVATOR || sprite[j].picnum == ACTIVATORLOCKED) && sprite[j].lotag == s->lotag)
                sw.doors[sw.doorCount++] = sprite[j].sectnum;
        for (int32_t w = 0; w < numwalls && sw.doorCount < ARRAY_SSIZE(sw.doors); ++w)
            if (wall[w].lotag == s->lotag && wall[w].nextwall > w && (G_GetForcefieldPicnum(w) == W_FORCEFIELD || wall[w].overpicnum == BIGFORCE))
                sw.doors[sw.doorCount++] = MAXSECTORS + w;

        static int32_t const distances[] = { 300, 200, 450 };
        for (int32_t const dist : distances)
        {
            sw.pos = { s->x + mulscale14(sintable[(s->ang + 512) & 2047], dist), s->y + mulscale14(sintable[s->ang & 2047], dist) };
            if (sw.doorCount > 0 && Nav_HasRoom(sw.pos, sw.sectNum))
            {
                ++s_navSwitchCount;
                break;
            }
        }
    }
}

// Is this a door that has to be opened or unlocked with its switch now?
static int32_t Nav_NeedsSwitch(int32_t const sectNum)
{
    if (sectNum >= MAXSECTORS)
        return wall[sectNum - MAXSECTORS].cstat & 1;
    int32_t const lotag = sector[sectNum].lotag;
    if (lotag & 0x4000)
        return 1;
    if ((lotag & 0xff) == ST_23_SWINGING_DOOR || (lotag & 0xff) == ST_25_SLIDING_DOOR)
        return s_navNoHands[sectNum] && (lotag & 0x8000) == 0;
    return (s_navNoHands[sectNum] || lotag == 0) && sector[sectNum].floorz - sector[sectNum].ceilingz < NAV_CROUCH_HEIGHT;
}

// Does one of the switch's doors lead from the part of the map that the last search reached to another?
static int32_t Nav_SwitchIsUseful(int32_t const index)
{
    for (int32_t i = 0; i < s_navSwitch[index].doorCount; ++i)
    {
        int32_t const door = s_navSwitch[index].doors[i];
        if (!Nav_NeedsSwitch(door))
            continue;
        if (door >= MAXSECTORS)
        {
            walltype const *const w = &wall[door - MAXSECTORS];
            if (Nav_Reached(w->nextsector) != Nav_Reached(wall[w->nextwall].nextsector))
                return 1;
            continue;
        }

        int32_t const swinging = (sector[door].lotag & 0xff) == ST_23_SWINGING_DOOR;
        int32_t const room = swinging ? wall[sector[door].wallptr].nextsector : door;
        int32_t sides = 0;
        for (int32_t w = room >= 0 ? sector[room].wallptr : 0; room >= 0 && w < sector[room].wallptr + sector[room].wallnum; ++w)
        {
            if (wall[w].nextsector < 0 || (swinging && s_navBarrier[w] != door))
                continue;
            sides |= Nav_Reached(wall[w].nextsector) ? 1 : 2;
            if (swinging)
                sides |= Nav_Reached(room) ? 1 : 2;
        }
        if (sides == 3)
            return 1;
    }
    return 0;
}

// What can be reached when the bots press the switches they come by.
static void Nav_SearchWithSwitches(int32_t const startSect, vec2_t const startPos)
{
    int32_t found;
    do
    {
        found = 0;
        Nav_Search(startSect, startPos, nullptr, 0);
        for (int32_t i = 0; i < s_navSwitchCount; ++i)
            for (int32_t j = 0; j < s_navSwitch[i].doorCount && Nav_Reached(s_navSwitch[i].sectNum); ++j)
            {
                int32_t const door = s_navSwitch[i].doors[j];
                if (!s_navSwitched[door] && Nav_NeedsSwitch(door))
                    s_navSwitched[door] = found = 1;
            }
    } while (found);
    Bmemset(s_navSwitched, 0, sizeof(s_navSwitched));
}

static void Nav_BuildLevelData(void)
{
    for (int32_t i = 0; i < MAXSECTORS; ++i)
    {
        s_navTeleDest[i]   = -1;
        s_navTeleSprite[i] = -1;
        s_navTeleOut[i]    = -1;
        s_navTeleAction[i] = NAV_ACT_NONE;
        s_navHazard[i]     = 0;
        s_navVisit[i]      = 0;
        s_navClosed[i]     = 0;
    }
    s_navStamp = 0;
    Bmemset(s_navWallPenalty, 0, sizeof(s_navWallPenalty));
    Bmemset(s_navTouchplate, 0, sizeof(s_navTouchplate));
    Bmemset(s_navTight, 0, sizeof(s_navTight));

    for (int32_t i = 0; i < numsectors; ++i)
    {
        s_navHazard[i] = Nav_SectorIsHazard(i);
        Nav_FindSwitchDoor(i);
    }
    for (int32_t i = 0; i < numsectors; ++i)
        for (int32_t w = sector[i].wallptr; w < sector[i].wallptr + sector[i].wallnum; ++w)
            s_navBarrier[w] = wall[w].nextsector >= 0 ? Nav_FindBarrier(i, w) : -1;

    Bmemset(s_navSwitched, 0, sizeof(s_navSwitched));
    Nav_FindSwitches();

    int32_t tightCount = 0;
    for (int32_t i = 0; i < numsectors; ++i)
        for (int32_t w = sector[i].wallptr; w < sector[i].wallptr + sector[i].wallnum; ++w)
        {
            uint8_t action;
            int32_t penalty;
            if (Nav_EdgePassable(i, w, &action, &penalty) && !Nav_IsDoorLotag(sector[i].lotag)
                && !Nav_IsDoorLotag(sector[wall[w].nextsector].lotag) && !Nav_OpeningFits(i, w))
            {
                s_navTight[w] = 1;
                ++tightCount;
            }
        }

    int32_t teleCount = 0;
    for (int32_t spriteNum = headspritestat[STAT_TRANSPORT]; spriteNum >= 0; spriteNum = nextspritestat[spriteNum])
    {
        int32_t const owner = sprite[spriteNum].owner;
        if (owner == spriteNum || (unsigned)owner >= MAXSPRITES)
            continue;

        int32_t const sectNum = sprite[spriteNum].sectnum;
        int32_t const destSect = sprite[owner].sectnum;
        if ((unsigned)sectNum >= (unsigned)numsectors || (unsigned)destSect >= (unsigned)numsectors)
            continue;

        int32_t const lotag = sector[sectNum].lotag;
        uint8_t action = NAV_ACT_NONE;
        if (lotag == ST_1_ABOVE_WATER)
            action = NAV_ACT_DIVE;
        else if (lotag == ST_2_UNDERWATER)
            action = NAV_ACT_SURFACE;
        else if (lotag != 0)
            continue;
        else if (!actor[spriteNum].t_data[4])
        {
            // Not on the floor: it takes players whose eyes are near its height. Usable only if
            // standing on the floor is enough (the others are for falling through).
            int32_t const eyeZ = getflorzofslope(sectNum, sprite[spriteNum].x, sprite[spriteNum].y) - PHEIGHT;
            int32_t usable = klabs(sprite[spriteNum].z - eyeZ) < 6144 - 512;
            for (int32_t i = headspritesect[sectNum]; i >= 0; i = nextspritesect[i])
                if ((sprite[i].cstat & 49) == 33)  // a lid over it
                    usable = 0;
            if (!usable)
                continue;
        }

        s_navTeleDest[sectNum]   = destSect;
        s_navTeleSprite[sectNum] = spriteNum;
        s_navTeleOut[sectNum]    = owner;
        s_navTeleAction[sectNum] = action;
        ++teleCount;
    }

    // Warp elevators: the floors have the same effector hitag, and the sectors' hitags count them.
    // Used from inside they go to the next floor, or from the last one to the floor before
    // (G_ActivateWarpElevators).
    int32_t liftCount = 0;
    for (int32_t i = 0; i < numsectors; ++i)
    {
        int32_t const lift = Nav_WarpLiftSprite(i);
        int32_t dest = -1;
        for (int32_t j = lift >= 0 ? headspritestat[STAT_EFFECTOR] : -1; j >= 0; j = nextspritestat[j])
        {
            if (j == lift || sprite[j].lotag != SE_17_WARP_ELEVATOR || sprite[j].hitag != sprite[lift].hitag)
                continue;
            int32_t const floors = sector[sprite[j].sectnum].hitag - sector[i].hitag;
            if (floors == 1 || (floors == -1 && dest < 0))
                dest = j;
        }
        if (dest < 0)
            continue;

        s_navTeleDest[i]   = sprite[dest].sectnum;
        s_navTeleSprite[i] = lift;
        s_navTeleOut[i]    = dest;
        s_navTeleAction[i] = NAV_ACT_RIDE;
        ++liftCount;
    }

    DMLOG(1, "navigation: %d sectors, %d walls, %d tight openings, %d transporters, %d warp elevator floors, %d switches, %d spawn points\n",
          numsectors, numwalls, tightCount, teleCount, liftCount, s_navSwitchCount, g_playerSpawnCnt);
}

static inline vec2_t Nav_WallMid(int32_t const wallNum)
{
    walltype const *const w = &wall[wallNum];
    vec2_t const mid = { (w->x + wall[w->point2].x) >> 1, (w->y + wall[w->point2].y) >> 1 };
    return mid;
}

// How much higher the next sector's floor is, at 0..1024 along the opening.
static int32_t Nav_StepUp(int32_t const fromSect, int32_t const wallNum, int32_t const at)
{
    walltype const *const w = &wall[wallNum];
    int32_t const x = w->x + (int32_t)((int64_t)(wall[w->point2].x - w->x) * at >> 10);
    int32_t const y = w->y + (int32_t)((int64_t)(wall[w->point2].y - w->y) * at >> 10);
    return getflorzofslope(fromSect, x, y) - getflorzofslope(w->nextsector, x, y);
}

// Can a player go from sector fromSect through red wall wallNum? Fills the action needed.
static int32_t Nav_EdgePassable(int32_t const fromSect, int32_t const wallNum, uint8_t *const pAction, int32_t *const pPenalty)
{
    walltype const *const w = &wall[wallNum];
    int32_t const toSect = w->nextsector;

    *pAction  = NAV_ACT_NONE;
    *pPenalty = 0;

    if ((unsigned)toSect >= (unsigned)numsectors)
        return 0;

    if (w->cstat & 1)  // blocking (invisible barrier, railing)
    {
        if (s_navSwitched[MAXSECTORS + min<int32_t>(wallNum, w->nextwall)])
            *pPenalty += 512;
        else if (Nav_Breakable(wallNum))
            *pAction |= NAV_ACT_BREAK, *pPenalty += 512;
        else
            return 0;
    }

    // Openings too narrow for a player (164 units each way from its center). An opening can be
    // made of several red walls in a row; a short one between solid walls is too narrow.
    int32_t const wallLen = FindDistance2D(wall[w->point2].x - w->x, wall[w->point2].y - w->y);
    if (wallLen < 340)
    {
        int32_t prev = wallNum - 1;
        if (prev < sector[fromSect].wallptr || wall[prev].point2 != wallNum)
        {
            prev = wallNum;
            while (wall[prev].point2 != wallNum)
                prev = wall[prev].point2;
        }
        if (wall[prev].nextsector < 0 && wall[w->point2].nextsector < 0)
            return 0;
    }

    int32_t const toLotag = sector[toSect].lotag;
    int32_t const fromLotag = sector[fromSect].lotag;

    vec2_t const mid = Nav_WallMid(wallNum);
    int32_t const toFloor   = getflorzofslope(toSect, mid.x, mid.y);
    int32_t const toCeil    = getceilzofslope(toSect, mid.x, mid.y);
    int32_t fromFloor = getflorzofslope(fromSect, mid.x, mid.y);
    int32_t fromCeil  = getceilzofslope(fromSect, mid.x, mid.y);

    // Out of a door that is closed now: it is open by the time the bot stands in it.
    if (fromFloor - fromCeil < NAV_STAND_HEIGHT && Nav_IsDoorLotag(fromLotag))
    {
        if ((fromLotag & 0xff) != ST_21_FLOOR_DOOR)
            fromCeil = min(fromCeil, toCeil);
        if ((fromLotag & 0xff) == ST_21_FLOOR_DOOR || (fromLotag & 0xff) == ST_22_SPLITTING_DOOR)
            fromFloor = max(fromFloor, toFloor);
    }

    if ((toLotag & 0xff) == ST_23_SWINGING_DOOR)  // the leaf itself; it turns inside the room
        return 0;

    int32_t const noHands = s_navNoHands[toSect] && !s_navTouchplate[wallNum] && !s_navSwitched[toSect];
    int32_t const locked = (toLotag & 0x4000) && !s_navSwitched[toSect];
    int32_t const barrier = s_navBarrier[wallNum];
    if (barrier >= MAXSECTORS && DukeBot_SpriteIsObstacle(barrier - MAXSECTORS, min(fromFloor, toFloor)))
    {
        if (!Nav_Breakable(wallNum))
            return 0;
        *pAction |= NAV_ACT_BREAK, *pPenalty += 512;
    }
    if ((unsigned)barrier < MAXSECTORS && (sector[barrier].lotag & 0x8000) == 0)
    {
        if (((sector[barrier].lotag & 0x4000) || s_navNoHands[barrier]) && !s_navSwitched[barrier])
            return 0;
        *pPenalty += 512;
    }

    // Water: underwater sectors are only entered through transporters.
    if ((toLotag == ST_2_UNDERWATER) != (fromLotag == ST_2_UNDERWATER))
        return 0;

    // These doors move sideways: 0x8000 is set while a sliding door is open.
    if (((toLotag & 0xff) == ST_25_SLIDING_DOOR && (toLotag & 0x8000) == 0) || ((toLotag & 0xff) == ST_9_SLIDING_ST_DOOR && Nav_StDoorClosed(toSect)))
    {
        if (locked || noHands)
            return 0;
        *pAction |= NAV_ACT_OPEN, *pPenalty += 512;
    }

    int32_t const gap = min(fromFloor, toFloor) - max(fromCeil, toCeil);
    int32_t const byLift = (Nav_IsLiftLotag(toLotag) && !noHands) || (Nav_IsLiftLotag(fromLotag) && !s_navNoHands[fromSect]);

    if (gap < NAV_CROUCH_HEIGHT)
    {
        if (Nav_IsDoorLotag(toLotag) && !locked && !noHands)
            *pAction |= NAV_ACT_OPEN, *pPenalty += 512;
        else if (s_navSwitched[toSect] || s_navSwitched[fromSect])
            *pPenalty += 512;
        else if (byLift)
            *pAction |= NAV_ACT_LIFT, *pPenalty += 2048;
        else
            return 0;
    }
    else if (gap < NAV_STAND_HEIGHT)
        *pAction |= NAV_ACT_CROUCH, *pPenalty += 256;

    // A slope can be lower at one end of the opening.
    int32_t stepUp = fromFloor - toFloor;
    if (stepUp > NAV_STEP_HEIGHT && ((sector[fromSect].floorstat | sector[toSect].floorstat) & 2))
        stepUp = min(stepUp, min(Nav_StepUp(fromSect, wallNum, 160), Nav_StepUp(fromSect, wallNum, 864)));
    if (stepUp > (fromLotag == ST_1_ABOVE_WATER ? 1 << 8 : NAV_STEP_HEIGHT) && (*pAction & (NAV_ACT_OPEN|NAV_ACT_LIFT)) == 0)
    {
        if (stepUp <= (fromLotag == ST_1_ABOVE_WATER ? NAV_WATER_JUMP : NAV_JUMP_HEIGHT))
            *pAction |= NAV_ACT_JUMP, *pPenalty += stepUp > (56 << 8) ? 1024 : 384;  // hard to do, or easy
        else if (byLift)
            *pAction |= NAV_ACT_LIFT, *pPenalty += 2048;
        else
            return 0;
    }
    else if (stepUp < -(96 << 8))
        *pPenalty += s_navWeak ? 16384 : 1536;  // long drop: allowed, but not the first choice

    if (s_navHazard[toSect])
        *pPenalty += 16384;

    return 1;
}

// Dijkstra from startSect, entering at startPos. Fills s_navCost/s_navParent* for reached sectors.
static void Nav_Search(int32_t const startSect, vec2_t const startPos, int32_t const *const blockedWalls, int32_t const blockedCount)
{
    if (++s_navStamp == 0x7fffffff)
    {
        Bmemset(s_navVisit, 0, sizeof(s_navVisit));
        Bmemset(s_navClosed, 0, sizeof(s_navClosed));
        s_navStamp = 1;
    }

    s_navHeapSize = 0;

    if ((unsigned)startSect >= (unsigned)numsectors)
        return;

    s_navVisit[startSect]        = s_navStamp;
    s_navCost[startSect]         = 0;
    s_navParent[startSect]       = -1;
    s_navParentWall[startSect]   = -1;
    s_navParentTele[startSect]   = -1;
    s_navParentAction[startSect] = NAV_ACT_NONE;
    s_navEntry[startSect]        = startPos;
    NavHeap_Push(0, startSect);

    while (s_navHeapSize > 0)
    {
        NavHeapNode_t const node = NavHeap_Pop();
        int32_t const sectNum = node.sect;

        if (s_navClosed[sectNum] == s_navStamp || node.cost > s_navCost[sectNum])
            continue;
        s_navClosed[sectNum] = s_navStamp;

        vec2_t const entry = s_navEntry[sectNum];
        int32_t const startWall = sector[sectNum].wallptr;
        int32_t const endWall   = startWall + sector[sectNum].wallnum;

        for (int32_t wallNum = startWall; wallNum < endWall; ++wallNum)
        {
            int32_t const nextSect = wall[wallNum].nextsector;
            if ((unsigned)nextSect >= (unsigned)numsectors || s_navClosed[nextSect] == s_navStamp)
                continue;

            int32_t blocked = 0;
            for (int32_t b = 0; b < blockedCount; ++b)
                if (blockedWalls[b] == wallNum)
                    blocked = 1;
            if (blocked)
                continue;

            uint8_t action;
            int32_t penalty;
            if (!Nav_EdgePassable(sectNum, wallNum, &action, &penalty))
                continue;
            if (s_navTight[wallNum] && !Nav_OpeningFits(sectNum, wallNum))  // walls move and glass breaks
                continue;

            vec2_t const mid = Nav_WallMid(wallNum);
            int32_t const cost = node.cost + FindDistance2D(mid.x - entry.x, mid.y - entry.y) + penalty + s_navWallPenalty[wallNum] + 16;

            if (s_navVisit[nextSect] != s_navStamp || cost < s_navCost[nextSect])
            {
                s_navVisit[nextSect]        = s_navStamp;
                s_navCost[nextSect]         = cost;
                s_navParent[nextSect]       = sectNum;
                s_navParentWall[nextSect]   = wallNum;
                s_navParentTele[nextSect]   = -1;
                s_navParentAction[nextSect] = action;
                s_navEntry[nextSect]        = mid;
                NavHeap_Push(cost, nextSect);
            }
        }

        int32_t const teleDest = s_navTeleDest[sectNum];
        if (teleDest >= 0 && sectNum != s_navNoTele && s_navClosed[teleDest] != s_navStamp)
        {
            spritetype const *const tele = &sprite[s_navTeleSprite[sectNum]];
            spritetype const *const dest = &sprite[s_navTeleOut[sectNum]];
            int32_t const cost = node.cost + FindDistance2D(tele->x - entry.x, tele->y - entry.y)
                                 + ((s_navTeleAction[sectNum] & NAV_ACT_RIDE) ? 4096 : 256);

            if (s_navVisit[teleDest] != s_navStamp || cost < s_navCost[teleDest])
            {
                s_navVisit[teleDest]        = s_navStamp;
                s_navCost[teleDest]         = cost;
                s_navParent[teleDest]       = sectNum;
                s_navParentWall[teleDest]   = -1;
                s_navParentTele[teleDest]   = s_navTeleSprite[sectNum];
                s_navParentAction[teleDest] = s_navTeleAction[sectNum];
                s_navEntry[teleDest].x      = dest->x;
                s_navEntry[teleDest].y      = dest->y;
                NavHeap_Push(cost, teleDest);
            }
        }
    }
}

static int32_t Nav_Reached(int32_t const sectNum)
{
    return (unsigned)sectNum < (unsigned)numsectors && s_navVisit[sectNum] == s_navStamp;
}

static int32_t Nav_CostTo(int32_t const sectNum, vec2_t const pos)
{
    if (!Nav_Reached(sectNum))
        return NAV_UNREACHABLE;

    return s_navCost[sectNum] + FindDistance2D(pos.x - s_navEntry[sectNum].x, pos.y - s_navEntry[sectNum].y);
}

//////////////////////////////////////////////////////////////////////////////
// Items
//////////////////////////////////////////////////////////////////////////////

static int32_t DukeBot_HasWeapon(DukePlayer_t const *const ps, int32_t const weaponNum)
{
    return (unsigned)weaponNum < MAX_WEAPONS && (ps->gotweapon & (1 << weaponNum)) && ps->ammo_amount[weaponNum] > 0;
}

static int32_t DukeBot_AmmoFraction(DukePlayer_t const *const ps, int32_t const weaponNum)
{
    if ((unsigned)weaponNum >= MAX_WEAPONS || ps->max_ammo_amount[weaponNum] <= 0)
        return 100;

    return scale(ps->ammo_amount[weaponNum], 100, ps->max_ammo_amount[weaponNum]);
}

static int32_t DukeBot_WeaponPickupValue(DukePlayer_t const *const ps, int32_t const weaponNum, int32_t const base)
{
    if (!(ps->gotweapon & (1 << weaponNum)))
        return base;

    int32_t const ammo = DukeBot_AmmoFraction(ps, weaponNum);
    return ammo >= 90 ? 0 : (base * (100 - ammo)) / 250;
}

static int32_t DukeBot_AmmoPickupValue(DukePlayer_t const *const ps, int32_t const weaponNum, int32_t const base)
{
    if (!(ps->gotweapon & (1 << weaponNum)))
        return base / 4;

    int32_t const ammo = DukeBot_AmmoFraction(ps, weaponNum);
    return ammo >= 95 ? 0 : (base * (100 - ammo)) / 100;
}

// How much a bot wants a pickup (0 = not at all).
static int32_t DukeBot_ItemValue(DukePlayer_t const *const ps, int32_t const spriteNum)
{
    spritetype const *const s = &sprite[spriteNum];
    int32_t const health    = sprite[ps->i].extra;
    int32_t const maxHealth = ps->max_player_health > 0 ? ps->max_player_health : 100;
    int32_t const hurt      = clamp<int32_t>(maxHealth - health, 0, maxHealth);

    switch (DYNAMICTILEMAP(s->picnum))
    {
        case RPGSPRITE__STATIC:        return DukeBot_WeaponPickupValue(ps, RPG_WEAPON, 95);
        case DEVISTATORSPRITE__STATIC: return DukeBot_WeaponPickupValue(ps, DEVISTATOR_WEAPON, 90);
        case CHAINGUNSPRITE__STATIC:   return DukeBot_WeaponPickupValue(ps, CHAINGUN_WEAPON, 85);
        case SHOTGUNSPRITE__STATIC:    return DukeBot_WeaponPickupValue(ps, SHOTGUN_WEAPON, 80);
        case FREEZESPRITE__STATIC:     return DukeBot_WeaponPickupValue(ps, FREEZE_WEAPON, 70);
        case SHRINKERSPRITE__STATIC:   return DukeBot_WeaponPickupValue(ps, SHRINKER_WEAPON, 60);
        case GROWSPRITEICON__STATIC:   return DukeBot_WeaponPickupValue(ps, GROW_WEAPON, 50);
        case FIRSTGUNSPRITE__STATIC:   return DukeBot_WeaponPickupValue(ps, PISTOL_WEAPON, 25);
        case TRIPBOMBSPRITE__STATIC:   return 5;
        case HBOMBAMMO__STATIC:        return 10;

        case RPGAMMO__STATIC:          return DukeBot_AmmoPickupValue(ps, RPG_WEAPON, 55);
        case DEVISTATORAMMO__STATIC:   return DukeBot_AmmoPickupValue(ps, DEVISTATOR_WEAPON, 50);
        case BATTERYAMMO__STATIC:      return DukeBot_AmmoPickupValue(ps, CHAINGUN_WEAPON, 45);
        case SHOTGUNAMMO__STATIC:      return DukeBot_AmmoPickupValue(ps, SHOTGUN_WEAPON, 45);
        case FREEZEAMMO__STATIC:       return DukeBot_AmmoPickupValue(ps, FREEZE_WEAPON, 40);
        case CRYSTALAMMO__STATIC:      return DukeBot_AmmoPickupValue(ps, SHRINKER_WEAPON, 30);
        case GROWAMMO__STATIC:         return DukeBot_AmmoPickupValue(ps, GROW_WEAPON, 25);
        case AMMO__STATIC:
        case AMMOLOTS__STATIC:         return DukeBot_AmmoPickupValue(ps, PISTOL_WEAPON, 20);

        case ATOMICHEALTH__STATIC:     return 20 + hurt;
        case FIRSTAID__STATIC:         return ps->inv_amount[GET_FIRSTAID] < 100 ? 25 + hurt / 2 : 0;
        case SIXPAK__STATIC:           return hurt > 0 ? 10 + hurt : 0;
        case COLA__STATIC:             return hurt > 0 ? 5 + hurt / 3 : 0;
        case SHIELD__STATIC:           return ps->inv_amount[GET_SHIELD] < (ps->max_shield_amount > 0 ? ps->max_shield_amount : 100) ? 45 : 0;
        case STEROIDS__STATIC:         return ps->inv_amount[GET_STEROIDS] == 0 ? 15 : 0;
        case HOLODUKE__STATIC:
        case JETPACK__STATIC:
        case HEATSENSOR__STATIC:
        case BOOTS__STATIC:
        case AIRTANK__STATIC:          return 4;
    }

    return 0;
}

static inline int32_t DukeBot_ItemAvailable(int32_t const spriteNum)
{
    spritetype const *const s = &sprite[spriteNum];
    return s->statnum != MAXSTATUS && (s->cstat & 32768) == 0 && s->xrepeat > 0 && (unsigned)s->sectnum < (unsigned)numsectors;
}

//////////////////////////////////////////////////////////////////////////////
// Weapons
//////////////////////////////////////////////////////////////////////////////

enum
{
    TARGET_NORMAL = 0,
    TARGET_SHRUNK,
    TARGET_FROZEN,
};

struct DukeBotWeaponInfo_t
{
    int32_t base;      // preference
    int32_t minDist;   // too close below this (splash hurts the shooter too)
    int32_t maxDist;   // useless beyond this
    int32_t idealDist; // distance the bot tries to keep
    int32_t splash;
    int32_t projSpeed; // 0 = hitscan
};

static DukeBotWeaponInfo_t DukeBot_WeaponInfo(int32_t const weaponNum)
{
    DukeBotWeaponInfo_t info = { 0, 0, 0, 2048, 0, 0 };

    switch (DYNAMICWEAPONMAP(weaponNum))
    {
        case KNEE_WEAPON__STATIC:        info = { 5,    0,   420,   256, 0,   0 }; break;
        case PISTOL_WEAPON__STATIC:      info = { 30,   0,  9000,  2500, 0,   0 }; break;
        case SHOTGUN_WEAPON__STATIC:     info = { 70,   0,  3500,  1200, 0,   0 }; break;
        case CHAINGUN_WEAPON__STATIC:    info = { 75,   0,  9000,  2200, 0,   0 }; break;
        case RPG_WEAPON__STATIC:         info = { 85, 2100, 14000, 3800, 1, 644 }; break;  // blast radius 1780
        case DEVISTATOR_WEAPON__STATIC:  info = { 82, 1600, 9000,  3000, 1, 644 }; break;
        case FREEZE_WEAPON__STATIC:      info = { 72,   0,  8000,  2600, 0, 644 }; break;
        case SHRINKER_WEAPON__STATIC:    info = { 62,   0,  7000,  2400, 0, 768 }; break;
        case GROW_WEAPON__STATIC:        info = { 55,   0,  7000,  2400, 0,   0 }; break;
        default: break;  // pipe bombs, trip bombs and the remote: not used by bots
    }

    return info;
}

static int32_t DukeBot_WeaponScore(DukePlayer_t const *const ps, int32_t const weaponNum, int32_t const targetDist, int32_t const targetState)
{
    if (weaponNum != KNEE_WEAPON && !DukeBot_HasWeapon(ps, weaponNum))
        return -1;

    DukeBotWeaponInfo_t const info = DukeBot_WeaponInfo(weaponNum);
    if (info.base <= 0)
        return -1;

    int32_t score = info.base;

    if (targetDist >= 0)
    {
        if (targetDist < info.minDist)
            score -= 70;
        if (targetDist > info.maxDist)
            score -= 40;
        if (weaponNum == SHOTGUN_WEAPON && targetDist < 1600)
            score += 20;
        if (weaponNum == KNEE_WEAPON && targetDist < 360)
            score += 40;
    }

    if (targetState == TARGET_SHRUNK && (weaponNum == SHRINKER_WEAPON || weaponNum == GROW_WEAPON))
        score -= 60;
    if (targetState == TARGET_FROZEN && weaponNum == FREEZE_WEAPON)
        score -= 60;  // more ice does nothing to it

    if (ps->ammo_amount[weaponNum] <= 2 && weaponNum != KNEE_WEAPON)
        score -= 10;

    return score;
}

//////////////////////////////////////////////////////////////////////////////
// Bot state
//////////////////////////////////////////////////////////////////////////////

#define DUKEBOT_MAX_BLOCKED 4
#define DUKEBOT_RUN_SPEED   80  // same as a gamepad held fully forward while running

enum
{
    BOTGOAL_NONE = 0,
    BOTGOAL_ITEM,
    BOTGOAL_ENEMY,
    BOTGOAL_ROAM,
    BOTGOAL_LASTSEEN,
    BOTGOAL_SWITCH,
};

#define DUKEBOT_MAX_PATH 48

struct DukeBotState_t
{
    int32_t target;
    int32_t targetVisible;
    int32_t targetLastSeen;
    vec3_t  targetLastPos;
    int16_t targetLastSect;
    int32_t reaction;
    int32_t aimErrorAng, aimErrorHoriz, aimErrorTimer;
    int32_t acquireClock;  // when the target was last spotted after being out of sight
    int32_t settle, settleSide;  // aim that starts off to one side after spotting the target
    int32_t burstTimer, burstPause;

    int32_t goalKind;
    int32_t goalSprite;
    int32_t goalPlayer;
    vec2_t  goalPos;
    int16_t goalSect;
    int32_t goalTimer;
    int32_t replanTimer;
    int16_t planSect;

    int16_t stepSect;      // next sector on the path, -1 = go straight to the goal
    int16_t stepWall;      // wall of our sector leading to stepSect
    int16_t stepTele;      // transporter sprite leading to stepSect
    uint8_t stepAction;

    // The planned path, kept per bot: the search buffers are shared by all bots.
    int32_t pathLen;
    int32_t pathAhead, aheadTimer;  // the farthest step that can be walked to straight away
    int16_t pathSect[DUKEBOT_MAX_PATH];
    int16_t pathWall[DUKEBOT_MAX_PATH];
    int16_t pathTele[DUKEBOT_MAX_PATH];
    uint8_t pathAction[DUKEBOT_MAX_PATH];

    vec2_t  detour;        // corner to go round when the straight line is blocked
    int32_t detourTimer, detourRetry;
    int32_t detourValid;
    int32_t noWay;         // no way round was found

    vec3_t  stuckPos;
    int32_t stuckTimer, stuckLevel, stuckClock, unstickTics, unstickAng;
    int32_t arrivedTics;  // standing on an item it cannot take (shrunk, or out of reach)
    int32_t avoidSprite[DUKEBOT_MAX_BLOCKED];  // items it could not get to
    int32_t avoidUntil[DUKEBOT_MAX_BLOCKED];
    int32_t blockedWall[DUKEBOT_MAX_BLOCKED];
    int32_t blockedUntil[DUKEBOT_MAX_BLOCKED];

    int32_t strafeDir, strafeTimer;
    int32_t openTimer;
    int32_t doorWait;
    int32_t respawnWait;
    int32_t jumpTimer;
    int32_t itemUseTimer;
    int32_t weaponTimer;
    int32_t lastHealth;
    int32_t lastAttacker;
    int32_t lastHurtClock;
    int32_t wasDead;
};

static DukeBotState_t s_bot[MAXPLAYERS];

static void DukeBot_ResetState(int32_t const playerNum)
{
    DukeBotState_t &b = s_bot[playerNum];
    Bmemset(&b, 0, sizeof(b));
    b.target = -1;
    b.goalSprite = -1;
    b.goalPlayer = -1;
    b.goalSect = -1;
    b.planSect = -1;
    b.stepSect = -1;
    b.stepWall = -1;
    b.stepTele = -1;
    b.lastAttacker = -1;
    for (int32_t i = 0; i < DUKEBOT_MAX_BLOCKED; ++i)
        b.avoidSprite[i] = -1;
    b.strafeDir = (DukeBot_Rand() & 1) ? 1 : -1;
    b.respawnWait = -1;
    b.replanTimer = playerNum;  // spread the path searches over different tics
}

void DukeBot_ResetAll(void)
{
    for (int32_t i = 0; i < MAXPLAYERS; ++i)
        DukeBot_ResetState(i);
}

static int32_t DukeBot_Skill(int32_t const botNum)
{
    int32_t const own = (unsigned)botNum < MAXPLAYERS ? s_botSkill[botNum] : 0;
    return clamp<int32_t>(own > 0 ? own - 1 : g_redSplitDukeMatchBotSkill, 0, 3);
}

static int32_t DukeBot_SkillTurnRate(int32_t const skill)
{
    static int32_t const rates[4] = { 36, 60, 96, 160 };
    return rates[skill];
}

// Bots shoot with auto aim, which puts a bullet on a target up to AUTO_AIM_ANGLE (48) away from
// where they point. So only an aim error beyond that cone misses: the steady error of the lower
// skills is larger than the cone, and skill 3's stays inside it.
static int32_t DukeBot_SkillAimError(int32_t const skill)
{
    static int32_t const errors[4] = { 150, 110, 75, 10 };
    return errors[skill];
}

// After spotting a target (also one that comes out of cover), the aim starts this far off to one
// side and closes in over the given tics, so the first shots tend to miss.
static int32_t DukeBot_SkillSettleError(int32_t const skill)
{
    static int32_t const errors[4] = { 260, 200, 130, 30 };
    return errors[skill];
}

static int32_t DukeBot_SkillSettleTics(int32_t const skill)
{
    static int32_t const tics[4] = { 45, 36, 24, 8 };
    return tics[skill];
}

// Tics of fire and of pause: the lower skills shoot in bursts. Skill 3 holds the trigger.
static int32_t DukeBot_SkillBurst(int32_t const skill, int32_t const pause)
{
    static int32_t const fireTics[4] = { 14, 21, 34, 0 };
    static int32_t const pauseTics[4] = { 12, 9, 6, 0 };
    return pause ? pauseTics[skill] : fireTics[skill];
}

static int32_t DukeBot_SkillReaction(int32_t const skill)
{
    static int32_t const tics[4] = { 24, 16, 9, 4 };
    return tics[skill];
}

static int32_t DukeBot_SkillViewCone(int32_t const skill)
{
    // Half angle of what the bot notices without being shot at (2048 = full turn).
    static int32_t const cones[4] = { 300, 380, 460, 560 };
    return cones[skill];
}

//////////////////////////////////////////////////////////////////////////////
// Senses
//////////////////////////////////////////////////////////////////////////////

static inline vec3_t DukeBot_Eye(DukePlayer_t const *const ps)
{
    return ps->pos;
}

static inline vec3_t DukeBot_Chest(int32_t const playerNum)
{
    DukePlayer_t const *const ps = g_player[playerNum].ps;
    vec3_t chest = ps->pos;
    spritetype const *const s = &sprite[ps->i];

    // A shrunk player is a small target near the floor.
    if (s->yrepeat < 32)
        chest.z = s->z - (4 << 8);
    else
        chest.z += (12 << 8);

    return chest;
}

static int32_t DukeBot_CanSeePlayer(int32_t const botNum, int32_t const otherNum)
{
    DukePlayer_t const *const ps = g_player[botNum].ps;
    DukePlayer_t const *const os = g_player[otherNum].ps;
    vec3_t const eye   = DukeBot_Eye(ps);
    vec3_t const chest = DukeBot_Chest(otherNum);
    spritetype const *const otherSprite = &sprite[os->i];

    if (cansee(eye.x, eye.y, eye.z, ps->cursectnum, chest.x, chest.y, chest.z, otherSprite->sectnum))
        return 1;

    // Head check: someone behind a low wall.
    return cansee(eye.x, eye.y, eye.z, ps->cursectnum, os->pos.x, os->pos.y, os->pos.z, otherSprite->sectnum);
}

// Is the first thing along the aim line a wall/floor closer than minDist? (splash weapons)
static int32_t DukeBot_AimBlockedWithin(DukePlayer_t const *const ps, int32_t const ang, int32_t const minDist)
{
    hitdata_t hit;
    vec3_t const start = ps->pos;
    int32_t const zvel = fix16_to_int(F16(100) - ps->q16horiz - ps->q16horizoff) << 11;

    hitscan(&start, ps->cursectnum, sintable[(ang + 512) & 2047], sintable[ang & 2047], zvel, &hit, CLIPMASK1);

    if (hit.sprite >= 0 && sprite[hit.sprite].picnum == APLAYER)
        return 0;

    return FindDistance2D(hit.x - start.x, hit.y - start.y) < minDist;
}

static int32_t DukeBot_PickTarget(int32_t const botNum, int32_t *const pVisible)
{
    DukePlayer_t const *const ps = g_player[botNum].ps;
    DukeBotState_t &b = s_bot[botNum];
    int32_t const myAng = fix16_to_int(ps->q16ang) & 2047;
    int32_t const cone = DukeBot_SkillViewCone(DukeBot_Skill(botNum));

    int32_t best = -1;
    int64_t bestScore = INT64_MAX;

    for (int32_t TRAVERSE_CONNECT(other))
    {
        if (other == botNum || !(DukeMatch_PlayerAlive(other) || DukeMatch_PlayerFrozen(other)) || DukeMatch_IsEliminated(other))
            continue;

        DukePlayer_t const *const os = g_player[other].ps;
        int32_t const dx = os->pos.x - ps->pos.x;
        int32_t const dy = os->pos.y - ps->pos.y;
        int32_t const dist = FindDistance2D(dx, dy);

        int32_t const angDelta = klabs(G_GetAngleDelta(myAng, getangle(dx, dy)));
        int32_t const attackedRecently = b.lastAttacker == other && (int32_t)(g_moveThingsCount - b.lastHurtClock) < REALGAMETICSPERSEC * 3;
        int32_t const current = b.target == other && b.targetVisible;

        // Notice: inside the view cone, very close (heard), shot at us, or already our target.
        if (angDelta > cone && dist > 1536 && !attackedRecently && !current)
            continue;

        if (!DukeBot_CanSeePlayer(botNum, other))
            continue;

        int64_t score = dist;
        if (current)
            score -= 2048;
        if (attackedRecently)
            score -= 3072;
        if (sprite[os->i].yrepeat < 32 || DukeMatch_PlayerFrozen(other))  // shrunk or frozen: easy frag
            score -= 1024;

        if (score < bestScore)
        {
            bestScore = score;
            best = other;
        }
    }

    *pVisible = best >= 0;
    return best;
}

//////////////////////////////////////////////////////////////////////////////
// Planning
//////////////////////////////////////////////////////////////////////////////

static void DukeBot_ExpireBlocks(DukeBotState_t &b, int32_t *const blocked, int32_t *const blockedCount)
{
    *blockedCount = 0;
    for (int32_t i = 0; i < DUKEBOT_MAX_BLOCKED; ++i)
    {
        if (b.blockedUntil[i] > (int32_t)g_moveThingsCount && b.blockedWall[i] >= 0)
            blocked[(*blockedCount)++] = b.blockedWall[i];
        else
            b.blockedWall[i] = -1;
    }
}

static void DukeBot_BlockWall(DukeBotState_t &b, int32_t const wallNum)
{
    if (wallNum < 0)
        return;

    int32_t slot = 0;
    for (int32_t i = 0; i < DUKEBOT_MAX_BLOCKED; ++i)
        if (b.blockedUntil[i] < b.blockedUntil[slot])
            slot = i;

    b.blockedWall[slot] = wallNum;
    b.blockedUntil[slot] = g_moveThingsCount + REALGAMETICSPERSEC * 8;
}

static void DukeBot_AvoidSprite(DukeBotState_t &b, int32_t const spriteNum)
{
    if (spriteNum < 0)
        return;

    int32_t slot = 0;
    for (int32_t i = 0; i < DUKEBOT_MAX_BLOCKED; ++i)
    {
        if (b.avoidSprite[i] == spriteNum || b.avoidSprite[i] < 0 || (int32_t)(b.avoidUntil[i] - g_moveThingsCount) <= 0)
        {
            slot = i;
            break;
        }
        if (b.avoidUntil[i] < b.avoidUntil[slot])
            slot = i;
    }

    b.avoidSprite[slot] = spriteNum;
    b.avoidUntil[slot] = g_moveThingsCount + REALGAMETICSPERSEC * (sprite[spriteNum].picnum == APLAYER ? 10 : 40);
}

static int32_t DukeBot_Avoided(DukeBotState_t const &b, int32_t const spriteNum)
{
    for (int32_t i = 0; i < DUKEBOT_MAX_BLOCKED; ++i)
        if (b.avoidSprite[i] == spriteNum && (int32_t)(b.avoidUntil[i] - g_moveThingsCount) > 0)
            return 1;
    return 0;
}

static int32_t DukeBot_HealthLow(DukePlayer_t const *const ps)
{
    return sprite[ps->i].extra < 45;
}

static int32_t DukeBot_ArmedWell(DukePlayer_t const *const ps)
{
    static int32_t const goodWeapons[] = { SHOTGUN_WEAPON, CHAINGUN_WEAPON, RPG_WEAPON, DEVISTATOR_WEAPON, FREEZE_WEAPON };
    for (int32_t const w : goodWeapons)
        if (DukeBot_HasWeapon(ps, w) && ps->ammo_amount[w] >= 5)
            return 1;
    return 0;
}

// Copies the path to the goal out of the shared search buffers, first step first.
static void DukeBot_StorePath(int32_t const botNum)
{
    DukeBotState_t &b = s_bot[botNum];
    int32_t const startSect = b.planSect;

    b.pathLen = 0;
    b.pathAhead = 0;
    b.aheadTimer = 0;
    if (b.goalSect < 0 || b.goalSect == startSect || !Nav_Reached(b.goalSect))
        return;

    static int16_t chain[MAXSECTORS];
    int32_t chainLen = 0;
    for (int32_t sectNum = b.goalSect; sectNum >= 0 && sectNum != startSect && chainLen < MAXSECTORS; sectNum = s_navParent[sectNum])
        chain[chainLen++] = sectNum;

    // Long paths keep their first part; the bot plans again long before it gets to the end.
    for (int32_t i = chainLen - 1; i >= 0 && b.pathLen < DUKEBOT_MAX_PATH; --i)
    {
        int32_t const sectNum = chain[i];
        b.pathSect[b.pathLen]   = sectNum;
        b.pathWall[b.pathLen]   = s_navParentWall[sectNum];
        b.pathTele[b.pathLen]   = s_navParentTele[sectNum];
        b.pathAction[b.pathLen] = s_navParentAction[sectNum];
        ++b.pathLen;
    }

    // Two openings into the same sector often cost about the same, and the cheaper one changes
    // as the bot walks: keep the one it was already heading for, so it does not turn back and forth.
    int32_t const oldWall = b.stepWall;
    if (b.pathLen > 0 && oldWall >= 0 && b.stepTele < 0 && b.pathTele[0] < 0 && b.pathSect[0] == b.stepSect
        && b.pathWall[0] != oldWall && oldWall >= sector[startSect].wallptr
        && oldWall < sector[startSect].wallptr + sector[startSect].wallnum && wall[oldWall].nextsector == b.stepSect
        && s_navWallPenalty[oldWall] == 0)
    {
        int32_t blockedNow = 0;
        for (int32_t i = 0; i < DUKEBOT_MAX_BLOCKED; ++i)
            if (b.blockedWall[i] == oldWall && b.blockedUntil[i] > (int32_t)g_moveThingsCount)
                blockedNow = 1;

        uint8_t action;
        int32_t penalty;
        if (!blockedNow && Nav_EdgePassable(startSect, oldWall, &action, &penalty))
        {
            b.pathWall[0] = oldWall;
            b.pathAction[0] = action;
        }
    }
}

// Choose what to walk to: an item, an enemy, or a random spot. Runs a path search.
static void DukeBot_Plan(int32_t const botNum)
{
    DukePlayer_t const *const ps = g_player[botNum].ps;
    DukeBotState_t &b = s_bot[botNum];

    int32_t blocked[DUKEBOT_MAX_BLOCKED];
    int32_t blockedCount;
    DukeBot_ExpireBlocks(b, blocked, &blockedCount);

    vec2_t const myPos = { ps->pos.x, ps->pos.y };
    s_navNoTele = ps->transporter_hold != 0 && s_navTeleDest[ps->cursectnum] >= 0 && s_navTeleAction[ps->cursectnum] == NAV_ACT_NONE ? ps->cursectnum : -1;
    for (int32_t w = sector[ps->cursectnum].wallptr; s_navNoTele >= 0 && w < sector[ps->cursectnum].wallptr + sector[ps->cursectnum].wallnum; ++w)
    {
        uint8_t action;
        int32_t penalty;
        if (wall[w].nextsector >= 0 && Nav_EdgePassable(ps->cursectnum, w, &action, &penalty))
            s_navNoTele = -1;
    }
    s_navWeak = sprite[ps->i].extra <= 25;
    Nav_Search(ps->cursectnum, myPos, blocked, blockedCount);
    s_navNoTele = -1;
    s_navWeak = 0;
    b.planSect = ps->cursectnum;

    int32_t const armed = DukeBot_ArmedWell(ps);
    int32_t const healthLow = DukeBot_HealthLow(ps);
    int32_t const shrunk = sprite[ps->i].yrepeat < 32;

    int32_t bestKind = BOTGOAL_NONE, bestSprite = -1, bestPlayer = -1, bestSect = -1, bestCost = 0;
    vec2_t bestPos = myPos;
    int64_t bestScore = 0;

    // Keep the current goal unless something clearly better turns up.
    int32_t const keepBonus = 130;

    static int32_t const itemStats[] = { STAT_ACTOR, STAT_ZOMBIEACTOR };
    for (int32_t const statNum : itemStats)
    {
        for (int32_t spriteNum = headspritestat[statNum]; spriteNum >= 0; spriteNum = nextspritestat[spriteNum])
        {
            if (!DukeBot_ItemAvailable(spriteNum) || DukeBot_Avoided(b, spriteNum))
                continue;

            int32_t value = DukeBot_ItemValue(ps, spriteNum);
            if (value <= 0)
                continue;

            if (healthLow)
            {
                switch (DYNAMICTILEMAP(sprite[spriteNum].picnum))
                {
                    case ATOMICHEALTH__STATIC:
                    case FIRSTAID__STATIC:
                    case SIXPAK__STATIC:
                    case COLA__STATIC:
                    case SHIELD__STATIC:
                        value *= 2;
                        break;
                }
            }

            spritetype const *const s = &sprite[spriteNum];
            vec2_t const pos = { s->x, s->y };
            int32_t const cost = Nav_CostTo(s->sectnum, pos);
            if (cost >= NAV_UNREACHABLE || s_navHazard[s->sectnum] == 2 || (healthLow && s_navHazard[s->sectnum]))
                continue;

            int64_t score = (int64_t)value * 100000 / (cost + 1500);
            if (b.goalKind == BOTGOAL_ITEM && b.goalSprite == spriteNum)
                score = score * keepBonus / 100;

            if (score > bestScore)
            {
                bestScore = score;
                bestKind = BOTGOAL_ITEM;
                bestSprite = spriteNum;
                bestPlayer = -1;
                bestSect = s->sectnum;
                bestPos = pos;
                bestCost = cost;
            }
        }
    }

    // Hunt: bots know roughly where everyone is, but the less armed the less they want a fight.
    if (!shrunk)
    {
        int32_t const huntValue = healthLow ? 8 : (armed ? 70 : 30);

        for (int32_t TRAVERSE_CONNECT(other))
        {
            if (other == botNum || !DukeMatch_PlayerAlive(other) || DukeMatch_IsEliminated(other) || DukeBot_Avoided(b, g_player[other].ps->i))
                continue;

            DukePlayer_t const *const os = g_player[other].ps;
            vec2_t const pos = { os->pos.x, os->pos.y };
            int32_t const cost = Nav_CostTo(os->cursectnum, pos);
            if (cost >= NAV_UNREACHABLE)
                continue;

            int32_t value = huntValue;
            if (sprite[os->i].yrepeat < 32)
                value += 60;  // shrunk: go stomp
            if (b.lastAttacker == other && (int32_t)(g_moveThingsCount - b.lastHurtClock) < REALGAMETICSPERSEC * 5)
                value += 30;

            int64_t score = (int64_t)value * 100000 / (cost + 1500);
            if (b.goalKind == BOTGOAL_ENEMY && b.goalPlayer == other)
                score = score * keepBonus / 100;

            if (score > bestScore)
            {
                bestScore = score;
                bestKind = BOTGOAL_ENEMY;
                bestSprite = -1;
                bestPlayer = other;
                bestSect = os->cursectnum;
                bestPos = pos;
                bestCost = cost;
            }
        }
    }

    // A switch that opens the way to more of the map.
    for (int32_t i = 0; i < s_navSwitchCount; ++i)
    {
        auto const &sw = s_navSwitch[i];
        if (sw.pressedUntil > (int32_t)g_moveThingsCount || DukeBot_Avoided(b, sw.spriteNum))
            continue;
        int32_t const cost = Nav_CostTo(sw.sectNum, sw.pos);
        if (cost >= NAV_UNREACHABLE || !Nav_SwitchIsUseful(i))
            continue;

        int64_t score = (int64_t)45 * 100000 / (cost + 1500);
        if (b.goalKind == BOTGOAL_SWITCH && b.goalSprite == sw.spriteNum)
            score = score * keepBonus / 100;
        if (score > bestScore)
        {
            bestScore = score;
            bestKind = BOTGOAL_SWITCH;
            bestSprite = sw.spriteNum;
            bestPlayer = -1;
            bestSect = sw.sectNum;
            bestPos = sw.pos;
            bestCost = cost;
        }
    }

    // Chase the last place we saw our target for a while.
    if (b.target >= 0 && !b.targetVisible && (int32_t)(g_moveThingsCount - b.targetLastSeen) < REALGAMETICSPERSEC * 4
        && !shrunk && !healthLow
        && (ps->cursectnum != b.targetLastSect || FindDistance2D(b.targetLastPos.x - ps->pos.x, b.targetLastPos.y - ps->pos.y) >= 512))
    {
        vec2_t const pos = { b.targetLastPos.x, b.targetLastPos.y };
        int32_t const cost = Nav_CostTo(b.targetLastSect, pos);
        if (cost < NAV_UNREACHABLE)
        {
            int64_t const score = (int64_t)90 * 100000 / (cost + 1500);
            if (score > bestScore)
            {
                bestScore = score;
                bestKind = BOTGOAL_LASTSEEN;
                bestSprite = -1;
                bestPlayer = -1;
                bestSect = b.targetLastSect;
                bestPos = pos;
                bestCost = cost;
            }
        }
    }

    if (bestKind == BOTGOAL_NONE)
    {
        // Roam to a random reachable spawn point.
        if (b.goalKind == BOTGOAL_ROAM && b.goalTimer > 0 && Nav_Reached(b.goalSect))
        {
            DukeBot_StorePath(botNum);
            return;
        }

        for (int32_t tries = 0; tries < 8 && g_playerSpawnCnt > 0; ++tries)
        {
            playerspawn_t const &spawn = g_playerSpawnPoints[DukeBot_RandRange(g_playerSpawnCnt)];
            if (spawn.sect != ps->cursectnum && Nav_Reached(spawn.sect))
            {
                bestKind = BOTGOAL_ROAM;
                bestSect = spawn.sect;
                bestPos.x = spawn.x;
                bestPos.y = spawn.y;
                bestCost = Nav_CostTo(spawn.sect, bestPos);
                break;
            }
        }

        if (bestKind == BOTGOAL_NONE)
        {
            b.goalKind = BOTGOAL_NONE;
            b.goalSect = -1;
            return;
        }
    }

    if (bestKind != b.goalKind || bestSprite != b.goalSprite || bestPlayer != b.goalPlayer)
    {
        // Time to get there: a running player covers about 24 units a tic; plus some slack.
        b.goalTimer = clamp<int32_t>(REALGAMETICSPERSEC * 3 + bestCost / 20, REALGAMETICSPERSEC * 4, REALGAMETICSPERSEC * 25);
        DMLOG(2, "%s goal %s %d (sector %d)\n", DukeMatch_PlayerName(botNum),
              bestKind == BOTGOAL_ITEM ? "item" : bestKind == BOTGOAL_ENEMY ? "enemy" : bestKind == BOTGOAL_LASTSEEN ? "lastseen" : bestKind == BOTGOAL_SWITCH ? "switch" : "roam",
              bestSprite >= 0 ? sprite[bestSprite].picnum : bestPlayer, bestSect);
    }

    b.goalKind   = bestKind;
    b.goalSprite = bestSprite;
    b.goalPlayer = bestPlayer;
    b.goalSect   = bestSect;
    b.goalPos    = bestPos;

    DukeBot_StorePath(botNum);
}

// Recompute the next step towards the current goal from the last search.
#define DUKEBOT_RADIUS 140  // a bit less than the player's 164

static void DukeBot_SetStep(DukeBotState_t &b, int32_t const index)
{
    int32_t const onPath = index >= 0 && index < b.pathLen;  // else: straight to the goal
    b.stepSect   = onPath ? b.pathSect[index] : -1;
    b.stepWall   = onPath ? b.pathWall[index] : -1;
    b.stepTele   = onPath ? b.pathTele[index] : -1;
    b.stepAction = onPath ? b.pathAction[index] : NAV_ACT_NONE;
}

static vec2_t DukeBot_StepPoint(int32_t botNum, int32_t *pFinal);
static int32_t DukeBot_LineClear(vec2_t from, int32_t fromSect, vec2_t to, int32_t toSect, int32_t okWall);

static void DukeBot_UpdateStep(int32_t const botNum)
{
    DukePlayer_t const *const ps = g_player[botNum].ps;
    DukeBotState_t &b = s_bot[botNum];

    if (b.stepWall >= 0 && ps->cursectnum == b.stepSect)
        s_navWallPenalty[b.stepWall] = 0;  // it can be done

    DukeBot_SetStep(b, -1);

    if (b.goalKind == BOTGOAL_NONE || b.goalSect < 0 || ps->cursectnum == b.goalSect)
        return;

    // Where are we on the path? At its start, or in one of its sectors.
    int32_t next = -1;
    if (ps->cursectnum == b.planSect)
        next = 0;
    else
    {
        for (int32_t i = 0; i < b.pathLen; ++i)
            if (b.pathSect[i] == ps->cursectnum)
            {
                next = i + 1;
                break;
            }
    }

    if (next < 0 || next >= b.pathLen)
    {
        b.replanTimer = 0;  // off the path, or at its end before the goal: search again
        return;
    }

    // The path leads from opening to opening; take the straight line to a later one, or to the goal,
    // when it is free. Openings that need an action are done one by one.
    if (--b.aheadTimer <= 0)
    {
        b.aheadTimer = 4;
        b.pathAhead = next;

        int32_t last = next;
        while (last < b.pathLen && last < next + 4 && b.pathTele[last] < 0 && (b.pathAction[last] & ~NAV_ACT_CROUCH) == 0)
            ++last;
        if (last == b.pathLen && b.pathSect[b.pathLen - 1] != b.goalSect)
            --last;

        vec2_t const me = { ps->pos.x, ps->pos.y };
        int32_t const farthest = last;
        for (; last > next; --last)
        {
            DukeBot_SetStep(b, last);
            int32_t final;
            vec2_t const p = DukeBot_StepPoint(botNum, &final);
            if (DukeBot_LineClear(me, ps->cursectnum, p, b.stepTele >= 0 ? sprite[b.stepTele].sectnum : final ? b.goalSect : b.stepSect, b.stepWall))
            {
                b.pathAhead = last;
                break;
            }
        }

        // No room to stand in the next sector: aim for the one behind it.
        if (last == next && farthest > next && next + 1 < b.pathLen)
        {
            int32_t final;
            DukeBot_SetStep(b, next);
            if (!Nav_HasRoom(DukeBot_StepPoint(botNum, &final), b.stepSect))
                b.pathAhead = next + 1;
        }
    }

    DukeBot_SetStep(b, max(next, b.pathAhead));
}

static double Nav_PointToLine2(double const px, double const py, double const ax, double const ay, double const bx, double const by)
{
    double const dx = bx - ax, dy = by - ay;
    double const len2 = dx * dx + dy * dy;
    double const t = len2 > 0.0 ? clamp(((px - ax) * dx + (py - ay) * dy) / len2, 0.0, 1.0) : 0.0;
    double const ox = ax + t * dx - px, oy = ay + t * dy - py;
    return ox * ox + oy * oy;
}

// A wall that a player cannot stand close to: solid, a high ledge, or a closed door.
static int32_t Nav_WallIsSolid(int32_t const wallNum)
{
    int32_t const nextSect = wall[wallNum].nextsector;
    if (nextSect < 0 || (wall[wallNum].cstat & 1))
        return 1;
    return sector[nextSect].floorz - sector[nextSect].ceilingz < NAV_CROUCH_HEIGHT
           || sector[wall[wall[wallNum].nextwall].nextsector].floorz - sector[nextSect].floorz > NAV_STEP_HEIGHT
           || (sector[nextSect].lotag & 0x80ff) == ST_25_SLIDING_DOOR;
}

static int32_t Nav_HasRoom(vec2_t const p, int32_t const sectNum)
{
    if (inside(p.x, p.y, sectNum) != 1)
        return 0;
    for (int32_t w = sector[sectNum].wallptr; w < sector[sectNum].wallptr + sector[sectNum].wallnum; ++w)
        if (Nav_WallIsSolid(w)
            && Nav_PointToLine2(p.x, p.y, wall[w].x, wall[w].y, wall[wall[w].point2].x, wall[wall[w].point2].y) < (double)(DUKEBOT_RADIUS * DUKEBOT_RADIUS))
            return 0;
    for (int32_t i = headspritesect[sectNum]; i >= 0; i = nextspritesect[i])
        if (DukeBot_SpriteIsObstacle(i) && (sprite[i].cstat & 48) == 0
            && max(klabs(p.x - sprite[i].x), klabs(p.y - sprite[i].y)) < (sprite[i].clipdist << 2) + DUKEBOT_RADIUS)
            return 0;
    return 1;
}

// Point to walk to for the current step.
static vec2_t DukeBot_StepPoint(int32_t const botNum, int32_t *const pFinal)
{
    DukePlayer_t const *const ps = g_player[botNum].ps;
    DukeBotState_t &b = s_bot[botNum];
    vec2_t const me = { ps->pos.x, ps->pos.y };

    *pFinal = 0;

    if (b.stepTele >= 0)
    {
        vec2_t const p = { sprite[b.stepTele].x, sprite[b.stepTele].y };
        return p;
    }

    if (b.stepWall >= 0)
    {
        walltype const *const w = &wall[b.stepWall];
        vec2_t const a = { w->x, w->y };
        vec2_t const c = { wall[w->point2].x, wall[w->point2].y };
        int32_t const dx = c.x - a.x, dy = c.y - a.y;
        int32_t const len = max(1, FindDistance2D(dx, dy));

        // Closest point of the opening, kept away from its ends: the player is 164 units wide
        // each way from its center.
        int64_t t = ((int64_t)(me.x - a.x) * dx + (int64_t)(me.y - a.y) * dy) * 1024 / ((int64_t)len * len);
        int32_t const margin = min(len / 2, 224) * 1024 / len;
        int32_t const nearest = clamp<int64_t>(t, margin, 1024 - margin);

        int32_t const fromSect = wall[w->nextwall].nextsector;
        int32_t const maxStep = !(b.stepAction & NAV_ACT_JUMP) ? NAV_STEP_HEIGHT
                                : sector[fromSect].lotag == ST_1_ABOVE_WATER ? NAV_WATER_JUMP : NAV_JUMP_HEIGHT;

        // Where a solid wall stands right behind it, or a slope is too high, look further along the opening.
        vec2_t best = {};
        for (int32_t k = 0; k <= 16; ++k)
        {
            int32_t const at = nearest + ((k & 1) ? 1 : -1) * ((k + 1) / 2) * 256 * 1024 / len;
            if (k > 0 && (at < margin || at > 1024 - margin))
                continue;
            vec2_t const onWall = { a.x + dx * at / 1024, a.y + dy * at / 1024 };

            // Push the point into the next sector. Sector walls run clockwise on the map (y down), so
            // our own sector is at (-dy, dx) from the wall and the next one at (dy, -dx). Thin
            // sectors (stairs, shelves) get a shorter push, so the point stays in the step's sector.
            static int32_t const pushes[] = { 192, 96, 32 };
            vec2_t p = onWall;
            int32_t inSect = 0, room = 0;
            for (int32_t const push : pushes)
            {
                vec2_t const q = { onWall.x + dy * push / len, onWall.y - dx * push / len };
                room = Nav_HasRoom(q, b.stepSect);
                if (!inSect || room)
                    p = q;
                if (room)
                    break;
                inSect |= inside(q.x, q.y, b.stepSect) == 1;
            }
            if (k == 0)
                best = p;
            if (room
                && ((b.stepAction & (NAV_ACT_OPEN | NAV_ACT_LIFT)) || Nav_StepUp(fromSect, b.stepWall, at) <= maxStep))
                return p;
        }
        return best;
    }

    *pFinal = 1;
    return b.goalPos;
}

// Pillars, crates, ... that a player cannot walk through, under or over, from the floor of its sector or another one.
static int32_t DukeBot_SpriteIsObstacle(int32_t const spriteNum, int32_t const floorZ)
{
    spritetype const *const s = &sprite[spriteNum];
    if ((s->cstat & (1 | 32768)) != 1 || (s->cstat & 48) == 32 || s->statnum == STAT_PLAYER || s->picnum == APLAYER)
        return 0;

    int32_t height;
    int32_t const bottom = s->z + spriteheightofs(spriteNum, &height, 0);
    int32_t const eyeZ = (floorZ != INT32_MAX ? floorZ : getflorzofslope(s->sectnum, s->x, s->y)) - PHEIGHT;
    return bottom > eyeZ - (4 << 8) && bottom - height < eyeZ + (20 << 8);
}

// Is one of these in a sector in the way of the segment a-b?
static int32_t DukeBot_SpriteBlocks(int32_t const sectNum, vec2_t const a, vec2_t const b)
{
    int64_t const rx = b.x - a.x, ry = b.y - a.y;

    for (int32_t i = headspritesect[sectNum]; i >= 0; i = nextspritesect[i])
    {
        if (!DukeBot_SpriteIsObstacle(i))
            continue;
        spritetype const *const s = &sprite[i];

        if ((s->cstat & 48) == 16)
        {
            // Wall sprite: a thin wall of its own.
            int32_t const half = tilesiz[s->picnum].x * s->xrepeat / 8;
            int32_t const ux = sintable[s->ang & 2047], uy = sintable[(s->ang + 1536) & 2047];
            vec2_t const e1 = { s->x - mulscale14(ux, half), s->y - mulscale14(uy, half) };
            vec2_t const e2 = { s->x + mulscale14(ux, half), s->y + mulscale14(uy, half) };
            int64_t const sx = e2.x - e1.x, sy = e2.y - e1.y;
            int64_t const den = rx * sy - ry * sx;
            if (den != 0)
            {
                int64_t const qx = e1.x - a.x, qy = e1.y - a.y;
                double const tt = (double)(qx * sy - qy * sx) / (double)den;
                double const uu = (double)(qx * ry - qy * rx) / (double)den;
                if (tt >= 0.0 && tt <= 1.0 && uu >= -0.05 && uu <= 1.05)
                    return 1;
            }
            continue;
        }

        // The others clip as boxes. From inside one the bot can only walk away.
        int32_t const half = (s->clipdist << 2) + 150;
        int32_t const ox = a.x - s->x, oy = a.y - s->y;
        int32_t blocked = 0;
        if (klabs(ox) < half && klabs(oy) < half)
            blocked = ox * rx + oy * ry < 0;
        else
        {
            double t1 = 0.0, t2 = 1.0;
            int32_t const o[2] = { ox, oy };
            int64_t const r[2] = { rx, ry };
            for (int32_t k = 0; k < 2; ++k)
            {
                if (r[k] == 0)
                {
                    if (klabs(o[k]) >= half)
                        t2 = -1.0;
                    continue;
                }
                double const e1 = (double)(-half - o[k]) / (double)r[k], e2 = (double)(half - o[k]) / (double)r[k];
                t1 = max(t1, min(e1, e2));
                t2 = min(t2, max(e1, e2));
            }
            blocked = t1 < t2;
        }
        if (blocked)
            return 1;
    }
    return 0;
}

static inline int32_t Nav_ClosedSwingingDoor(int32_t const sectNum)
{
    return (sector[sectNum].lotag & 0xc0ff) == ST_23_SWINGING_DOOR;  // 0x8000: open, 0x4000: locked
}

static inline int32_t Nav_OpenSwingingDoor(int32_t const sectNum)
{
    return sectNum >= 0 && (sector[sectNum].lotag & 0x80ff) == (0x8000 | ST_23_SWINGING_DOOR);
}

// Can the bot walk straight from (from, fromSect) to (to, toSect)? Follows the segment through the
// sectors it crosses: every crossing must be a walkable opening (no wall, railing, high step or low
// ceiling), and no blocking sprite may stand in the way. okWall may need a jump, a door or a lift:
// that is the opening of the planned step, the bot takes care of it there.
// Returns 2 when there is a closed swinging door in the way.
static int32_t DukeBot_LineClear(vec2_t const from, int32_t const fromSect, vec2_t const to, int32_t const toSect, int32_t const okWall)
{
    if ((unsigned)fromSect >= (unsigned)numsectors || (unsigned)toSect >= (unsigned)numsectors)
        return 0;

    int64_t const rx = to.x - from.x, ry = to.y - from.y;

    // The body has to fit up to the opening of the step: its jambs are near by nature.
    vec2_t bodyTo = to;
    double jamb = 0.0;
    if (okWall >= 0)
    {
        vec2_t const p1 = { wall[okWall].x, wall[okWall].y };
        int64_t const sx = wall[wall[okWall].point2].x - p1.x, sy = wall[wall[okWall].point2].y - p1.y;
        int64_t const den = rx * sy - ry * sx;
        double const t = den != 0 ? (double)((p1.x - from.x) * sy - (p1.y - from.y) * sx) / (double)den : 1.0;
        if (t >= 0.0 && t < 1.0)
        {
            bodyTo.x = from.x + (int32_t)(rx * t);
            bodyTo.y = from.y + (int32_t)(ry * t);
            jamb = max(0.0, min((double)DUKEBOT_RADIUS, sqrt((double)(sx * sx + sy * sy)) * 0.5) - 24.0);
        }
    }

    int32_t const lowX = min(from.x, to.x) - DUKEBOT_RADIUS, highX = max(from.x, to.x) + DUKEBOT_RADIUS;
    int32_t const lowY = min(from.y, to.y) - DUKEBOT_RADIUS, highY = max(from.y, to.y) + DUKEBOT_RADIUS;
    int32_t sectNum = fromSect;
    int32_t doors = 0;
    double tPos = 0.0;

    for (int32_t guard = 0; guard < 32; ++guard)
    {
        if (DukeBot_SpriteBlocks(sectNum, from, to))
            return 0;

        // Where does the segment leave this sector?
        int32_t exitWall = -1;
        double exitT = 2.0, exitU = 0.0;
        int32_t const inDoor = Nav_ClosedSwingingDoor(sectNum);
        int32_t const startWall = sector[sectNum].wallptr;
        int32_t const endWall = startWall + sector[sectNum].wallnum;

        for (int32_t w = startWall; w < endWall; ++w)
        {
            vec2_t const p1 = { wall[w].x, wall[w].y };
            vec2_t const p2 = { wall[wall[w].point2].x, wall[wall[w].point2].y };
            if (max(p1.x, p2.x) < lowX || min(p1.x, p2.x) > highX || max(p1.y, p2.y) < lowY || min(p1.y, p2.y) > highY)
                continue;

            int64_t const sx = p2.x - p1.x, sy = p2.y - p1.y;
            int64_t const den = rx * sy - ry * sx;
            if (den != 0)
            {
                int64_t const qx = p1.x - from.x, qy = p1.y - from.y;
                double const t = (double)(qx * sy - qy * sx) / (double)den;
                double const u = (double)(qx * ry - qy * rx) / (double)den;
                if (u >= 0.0 && u <= 1.0 && t >= 0.0 && t <= 1.0)
                {
                    if (t > tPos + 1e-6 && t < exitT)
                    {
                        exitT = t;
                        exitU = u;
                        exitWall = w;
                    }
                    continue;
                }
            }

            // The segment passes by this wall: is there room for the body between its ends?
            if (w == okWall || inDoor)
                continue;
            double const atStart = sqrt(Nav_PointToLine2(from.x, from.y, p1.x, p1.y, p2.x, p2.y));
            double const atEnd   = sqrt(Nav_PointToLine2(bodyTo.x, bodyTo.y, p1.x, p1.y, p2.x, p2.y));
            double const between = sqrt(min(Nav_PointToLine2(p1.x, p1.y, from.x, from.y, bodyTo.x, bodyTo.y), Nav_PointToLine2(p2.x, p2.y, from.x, from.y, bodyTo.x, bodyTo.y)));
            if (min(between, atEnd) >= (double)DUKEBOT_RADIUS)
                continue;
            // An open leaf can stand across the opening.
            if (between >= (Nav_OpenSwingingDoor(wall[w].nextsector) ? atStart : min(atStart, atEnd)) - 24.0 && atEnd >= jamb)
                continue;
            if (wall[w].nextsector >= 0)
            {
                uint8_t action;
                int32_t penalty;
                if (Nav_ClosedSwingingDoor(wall[w].nextsector) || (Nav_EdgePassable(sectNum, w, &action, &penalty) && (action & ~NAV_ACT_CROUCH) == 0))
                    continue;
            }
            return 0;
        }

        if (exitWall < 0)
            return sectNum == toSect ? 1 + doors : 0;  // the segment ends in this sector

        int32_t const nextSect = wall[exitWall].nextsector;
        if (nextSect < 0 || (s_navHazard[nextSect] && !s_navHazard[sectNum] && exitWall != okWall && nextSect != toSect))
            return 0;

        if (Nav_ClosedSwingingDoor(nextSect))
            doors = 1;
        else if (!inDoor)
        {
            uint8_t action;
            int32_t penalty;
            if (!Nav_EdgePassable(sectNum, exitWall, &action, &penalty))
                return 0;
            if (action != 0 && exitWall != okWall)
                return 0;
            if (action == 0 && ((sector[sectNum].floorstat | sector[nextSect].floorstat) & 2)
                && Nav_StepUp(sectNum, exitWall, (int32_t)(exitU * 1024.0)) > NAV_STEP_HEIGHT)
                return 0;
        }
        if (exitWall == okWall && nextSect == toSect)
        {
            // Through the opening; a thin sector can end before the segment does. An open leaf of a
            // swinging door can stand right behind it, or something else.
            if (DukeBot_SpriteBlocks(nextSect, from, to))
                return 0;
            for (int32_t w = sector[nextSect].wallptr; w < sector[nextSect].wallptr + sector[nextSect].wallnum; ++w)
            {
                vec2_t const p1 = { wall[w].x, wall[w].y };
                vec2_t const p2 = { wall[wall[w].point2].x, wall[wall[w].point2].y };
                if (Nav_OpenSwingingDoor(wall[w].nextsector)
                    && min(min(Nav_PointToLine2(bodyTo.x, bodyTo.y, p1.x, p1.y, p2.x, p2.y), Nav_PointToLine2(to.x, to.y, p1.x, p1.y, p2.x, p2.y)),
                           min(Nav_PointToLine2(p1.x, p1.y, bodyTo.x, bodyTo.y, to.x, to.y), Nav_PointToLine2(p2.x, p2.y, bodyTo.x, bodyTo.y, to.x, to.y)))
                           < (double)(DUKEBOT_RADIUS * DUKEBOT_RADIUS))
                    return 0;
            }
            return 1 + doors;
        }

        sectNum = nextSect;
        tPos = exitT;
    }

    return 0;
}

// Sectors are often not convex (L-shaped rooms, pillars, crates): when the straight line to the
// steering point is blocked, find the way there round the corners of our sector and the sprites
// standing in it, and walk to its first point.
#define DUKEBOT_MAX_CORNERS 192

static struct
{
    vec2_t  pos;
    int32_t cost, toTarget;
    int16_t parent;
    uint8_t done;
} s_corner[DUKEBOT_MAX_CORNERS];
static int32_t s_cornerCount;

static int32_t DukeBot_AddCorner(int32_t const x, int32_t const y, int32_t const sectNum, vec2_t const target)
{
    if (s_cornerCount >= DUKEBOT_MAX_CORNERS || inside(x, y, sectNum) != 1)
        return 0;
    auto &c = s_corner[s_cornerCount++];
    c.pos.x = x;
    c.pos.y = y;
    c.cost = INT32_MAX;
    c.toTarget = FindDistance2D(target.x - x, target.y - y);
    c.done = 0;
    return 1;
}

static int32_t DukeBot_FindDetour(int32_t const botNum, vec2_t const target, int32_t const targetSect, int32_t const okWall, vec2_t *const pOut)
{
    DukePlayer_t const *const ps = g_player[botNum].ps;
    int32_t const sectNum = ps->cursectnum;
    vec2_t const me = { ps->pos.x, ps->pos.y };

    int32_t const startWall = sector[sectNum].wallptr;
    int32_t const endWall   = startWall + sector[sectNum].wallnum;

    s_cornerCount = 0;
    for (int32_t w = startWall; w < endWall; ++w)
    {
        // Corner at the start of wall w; the previous wall of the same loop ends there.
        int32_t prev = w - 1;
        if (prev < startWall || wall[prev].point2 != w)
        {
            // w starts a loop: find the loop's last wall.
            prev = w;
            while (wall[prev].point2 != w && prev + 1 < endWall)
                ++prev;
        }

        int32_t const d1x = wall[w].x - wall[prev].x, d1y = wall[w].y - wall[prev].y;
        int32_t const d2x = wall[wall[w].point2].x - wall[w].x, d2y = wall[wall[w].point2].y - wall[w].y;
        int32_t const l1 = max(1, FindDistance2D(d1x, d1y)), l2 = max(1, FindDistance2D(d2x, d2y));

        // Inward normals of both walls, summed: points into the sector, away from the corner.
        int32_t const nx = -d1y * 1024 / l1 - d2y * 1024 / l2;
        int32_t const ny = d1x * 1024 / l1 + d2x * 1024 / l2;
        int32_t const nl = FindDistance2D(nx, ny);
        // (less far away from it on a narrow ledge)
        static int32_t const offsets[] = { 280, 140, 48 };
        for (int32_t i = 0; nl >= 64 && i < ARRAY_SSIZE(offsets); ++i)
        {
            vec2_t const p = { wall[w].x + nx * offsets[i] / nl, wall[w].y + ny * offsets[i] / nl };
            if ((i == 0 || Nav_HasRoom(p, sectNum)) && DukeBot_AddCorner(p.x, p.y, sectNum, target))
                break;
        }
    }

    for (int32_t i = headspritesect[sectNum]; i >= 0; i = nextspritesect[i])
    {
        spritetype const *const s = &sprite[i];
        if (!DukeBot_SpriteIsObstacle(i))
            continue;
        int32_t const r = (s->cstat & 48) == 16 ? tilesiz[s->picnum].x * s->xrepeat / 8 + 200 : (s->clipdist << 2) + 200;
        for (int32_t k = 0; k < 9; ++k)
            if (k != 4)
                DukeBot_AddCorner(s->x + (k % 3 - 1) * r, s->y + (k / 3 - 1) * r, sectNum, target);
    }

    for (int32_t i = 0; i < s_cornerCount; ++i)
    {
        int32_t const d = FindDistance2D(s_corner[i].pos.x - me.x, s_corner[i].pos.y - me.y);
        int32_t const clear = DukeBot_LineClear(me, sectNum, s_corner[i].pos, sectNum, -1);
        if (clear)
        {
            s_corner[i].cost = d + (clear - 1) * 2048;
            s_corner[i].parent = -1;
        }
    }

    for (int32_t guard = 0; guard < 32; ++guard)
    {
        int32_t best = -1;
        for (int32_t i = 0; i < s_cornerCount; ++i)
            if (!s_corner[i].done && s_corner[i].cost != INT32_MAX
                && (best < 0 || s_corner[i].cost + s_corner[i].toTarget < s_corner[best].cost + s_corner[best].toTarget))
                best = i;
        if (best < 0)
            break;

        auto &c = s_corner[best];
        c.done = 1;
        if (DukeBot_LineClear(c.pos, sectNum, target, targetSect, okWall))
        {
            // The first point of the way; the next one when we are standing at it already.
            vec2_t next = target;
            for (int32_t i = best; i >= 0; i = s_corner[i].parent)
            {
                int32_t const d = FindDistance2D(s_corner[i].pos.x - me.x, s_corner[i].pos.y - me.y);
                if (d >= 100 || (d >= 16 && (i == best || !DukeBot_LineClear(me, sectNum, next, sectNum, -1))))
                    next = s_corner[i].pos;
            }
            *pOut = next;
            return 1;
        }

        for (int32_t i = 0; i < s_cornerCount; ++i)
        {
            if (s_corner[i].done)
                continue;
            int32_t const cost = c.cost + FindDistance2D(s_corner[i].pos.x - c.pos.x, s_corner[i].pos.y - c.pos.y);
            int32_t const clear = cost < s_corner[i].cost ? DukeBot_LineClear(c.pos, sectNum, s_corner[i].pos, sectNum, -1) : 0;
            if (clear && cost + (clear - 1) * 2048 < s_corner[i].cost)
            {
                s_corner[i].cost = cost + (clear - 1) * 2048;
                s_corner[i].parent = best;
            }
        }
    }

    return 0;
}

// The leaves of a swinging door stand inside a room, closed or open.
static int32_t DukeBot_SwingingDoorMoves(int32_t const sectNum)
{
    for (int32_t i = headspritesect[sectNum]; i >= 0; i = nextspritesect[i])
        if (sprite[i].picnum == SECTOREFFECTOR && sprite[i].lotag == SE_11_SWINGING_DOOR && actor[i].t_data[4] != 0)
            return 1;
    return 0;
}

//////////////////////////////////////////////////////////////////////////////
// Input
//////////////////////////////////////////////////////////////////////////////

static void DukeBot_SetMove(input_t *const out, DukePlayer_t const *const ps, int32_t const moveAng, int32_t const speed)
{
    int32_t const facing = fix16_to_int(ps->q16ang) & 2047;

    out->fvel = mulscale9(speed, sintable[(moveAng + 512) & 2047]) + ps->fric.x;
    out->svel = mulscale9(speed, sintable[moveAng & 2047]) + ps->fric.y;

    if (speed != 0)
    {
        int32_t const rel = (moveAng - facing) & 2047;
        int32_t const fwd = sintable[(rel + 512) & 2047];
        int32_t const side = sintable[rel];
        out->extbits = (fwd > 4096) | ((fwd < -4096) << 1) | ((side > 4096) << 2) | ((side < -4096) << 3);
    }
}

static void DukeBot_Turn(input_t *const out, DukePlayer_t const *const ps, int32_t const wantAng, int32_t const rate)
{
    int32_t const facing = fix16_to_int(ps->q16ang) & 2047;
    int32_t const delta = G_GetAngleDelta(facing, wantAng & 2047);
    out->q16avel = fix16_from_int(clamp<int32_t>(delta, -rate, rate));
}

static void DukeBot_Pitch(input_t *const out, DukePlayer_t const *const ps, int32_t const wantHoriz)
{
    int32_t const horiz = fix16_to_int(ps->q16horiz);
    int32_t const delta = clamp<int32_t>(wantHoriz, 0, 200) - horiz;
    out->q16horz = fix16_from_int(clamp<int32_t>(delta / 2 + ksgn(delta), -24, 24));
}

static int32_t DukeBot_ChooseWeapon(int32_t const botNum, int32_t const targetDist, int32_t const targetState)
{
    DukePlayer_t const *const ps = g_player[botNum].ps;

    int32_t bestWeapon = -1, bestScore = -1;
    for (int32_t weaponNum = 0; weaponNum < MAX_WEAPONS; ++weaponNum)
    {
        int32_t score = DukeBot_WeaponScore(ps, weaponNum, targetDist, targetState);
        if (weaponNum == ps->curr_weapon && score >= 0)
            score += 12;  // hysteresis
        if (score > bestScore)
        {
            bestScore = score;
            bestWeapon = weaponNum;
        }
    }

    return bestWeapon;
}

static void DukeBot_SelectWeapon(int32_t const botNum, int32_t const weaponNum)
{
    DukePlayer_t *const ps = g_player[botNum].ps;
    DukeBotState_t &b = s_bot[botNum];

    if (weaponNum < 0 || weaponNum == ps->curr_weapon || b.weaponTimer > 0)
        return;

    if (ps->kickback_pic != 0 || ps->weapon_pos != 0 || ps->holster_weapon || ps->wantweaponfire >= 0)
        return;

    // Same as picking it on the weapon wheel: P_HandleKeys/P_CheckWeapon do the switch.
    ps->wantweaponfire = weaponNum;
    b.weaponTimer = REALGAMETICSPERSEC;
    DMLOG(2, "%s switches to weapon %d\n", DukeMatch_PlayerName(botNum), weaponNum);
}

static void DukeBot_DeadInput(int32_t const botNum, input_t *const out)
{
    DukeBotState_t &b = s_bot[botNum];

    if (!b.wasDead)
    {
        b.wasDead = 1;
        b.respawnWait = REALGAMETICSPERSEC * 2 + 6 + DukeBot_RandRange(REALGAMETICSPERSEC);
        b.target = -1;
        b.goalKind = BOTGOAL_NONE;
    }

    if (b.respawnWait > 0)
    {
        --b.respawnWait;
        return;
    }

    // The respawn button is edge triggered: tap it.
    if ((g_moveThingsCount & 3) == 0)
        out->bits |= BIT(SK_OPEN);
}

// Would moving this way soon end in lava or slime, or under a piston?
static int32_t DukeBot_HazardAhead(DukePlayer_t const *const ps, int32_t const ang)
{
    int16_t sectNum = ps->cursectnum;
    if (ps->inv_amount[GET_BOOTS] > 0)
        return 0;
    updatesector(ps->pos.x + (sintable[(ang + 512) & 2047] >> 5), ps->pos.y + (sintable[ang & 2047] >> 5), &sectNum);
    return sectNum >= 0 && s_navHazard[sectNum];
}

static void DukeBot_Think(int32_t const botNum, input_t *const out)
{
    DukePlayer_t *const ps = g_player[botNum].ps;
    spritetype const *const mySprite = &sprite[ps->i];
    DukeBotState_t &b = s_bot[botNum];

    if (b.wasDead)
    {
        b.wasDead = 0;
        b.lastHealth = mySprite->extra;
        b.stuckLevel = 0;
        b.replanTimer = 0;
        b.planSect = -1;
    }

    // Who hurt us?
    if (mySprite->extra < b.lastHealth)
    {
        int32_t const attacker = ps->frag_ps;
        if ((unsigned)attacker < MAXPLAYERS && attacker != botNum)
        {
            b.lastAttacker = attacker;
            b.lastHurtClock = g_moveThingsCount;
        }
    }
    b.lastHealth = mySprite->extra;

    if (b.weaponTimer > 0)
        --b.weaponTimer;
    if (b.goalTimer > 0)
        --b.goalTimer;
    if (b.itemUseTimer > 0)
        --b.itemUseTimer;

    int32_t const skill  = DukeBot_Skill(botNum);
    int32_t const shrunk = mySprite->yrepeat < 32;
    int32_t const facing = fix16_to_int(ps->q16ang) & 2047;
    int32_t const underwater = (unsigned)ps->cursectnum < (unsigned)numsectors && sector[ps->cursectnum].lotag == ST_2_UNDERWATER;

    out->bits |= BIT(SK_AIMMODE);

    // --- Target ---
    int32_t visible = 0;
    int32_t const target = DukeBot_PickTarget(botNum, &visible);

    if (target >= 0)
    {
        if (target != b.target || !b.targetVisible)
        {
            b.reaction = DukeBot_SkillReaction(skill) + DukeBot_RandRange(DukeBot_SkillReaction(skill) / 2 + 1);
            b.acquireClock = g_moveThingsCount;
            b.settle = DukeBot_SkillSettleTics(skill);
            b.settleSide = (DukeBot_Rand() & 1) ? 1 : -1;
            b.aimErrorTimer = 0;
            b.burstPause = 0;
            b.burstTimer = DukeBot_SkillBurst(skill, 0);
            if (target != b.target)
                DMLOG(2, "%s sees %s\n", DukeMatch_PlayerName(botNum), DukeMatch_PlayerName(target));
        }
        b.target = target;
        b.targetVisible = 1;
        b.targetLastSeen = g_moveThingsCount;
        b.targetLastPos = g_player[target].ps->pos;
        b.targetLastSect = g_player[target].ps->cursectnum;
    }
    else
    {
        b.targetVisible = 0;
        if (b.target >= 0 && (!DukeMatch_PlayerAlive(b.target) || (int32_t)(g_moveThingsCount - b.targetLastSeen) > REALGAMETICSPERSEC * 4))
            b.target = -1;
    }

    if (b.reaction > 0)
        --b.reaction;

    // --- Planning ---
    int32_t goalGone = 0;
    if (b.goalKind == BOTGOAL_ITEM && (b.goalSprite < 0 || !DukeBot_ItemAvailable(b.goalSprite) || DukeBot_ItemValue(ps, b.goalSprite) <= 0))
        goalGone = 1;
    if (b.goalKind == BOTGOAL_ENEMY && !DukeMatch_PlayerAlive(b.goalPlayer))
        goalGone = 1;
    if (b.goalKind == BOTGOAL_ENEMY && DukeMatch_PlayerAlive(b.goalPlayer))
    {
        b.goalPos.x = g_player[b.goalPlayer].ps->pos.x;
        b.goalPos.y = g_player[b.goalPlayer].ps->pos.y;
        if (g_player[b.goalPlayer].ps->cursectnum != b.goalSect)
        {
            b.goalSect = g_player[b.goalPlayer].ps->cursectnum;
            b.replanTimer = 0;  // goal moved to another sector: search again
        }
    }
    if ((b.goalKind == BOTGOAL_ROAM || b.goalKind == BOTGOAL_LASTSEEN) && ps->cursectnum == b.goalSect
        && FindDistance2D(b.goalPos.x - ps->pos.x, b.goalPos.y - ps->pos.y) < 512)
        goalGone = 1;
    if (b.goalTimer <= 0 && b.goalKind != BOTGOAL_NONE)
    {
        // Out of time: an item it did not get to is skipped for a while.
        if (b.goalSprite >= 0 && !goalGone)
        {
            DukeBot_AvoidSprite(b, b.goalSprite);
            DMLOG(2, "%s gives up on item %d\n", DukeMatch_PlayerName(botNum), b.goalSprite);
        }
        goalGone = 1;
    }

    if (--b.replanTimer <= 0 || goalGone)
    {
        if (goalGone)
            b.goalKind = BOTGOAL_NONE;
        DukeBot_Plan(botNum);
        b.replanTimer = REALGAMETICSPERSEC / 2 + (botNum & 3);
    }

    DukeBot_UpdateStep(botNum);

    // --- Movement target ---
    int32_t finalStep = 0;
    vec2_t steer = DukeBot_StepPoint(botNum, &finalStep);
    int32_t wantMove = b.goalKind != BOTGOAL_NONE;

    // Just came out of the transporter we want to take: it only works again once we leave its
    // sector, so step out through the nearest opening first.
    if (wantMove && b.stepTele >= 0 && ps->transporter_hold != 0 && ps->cursectnum == sprite[b.stepTele].sectnum)
    {
        int32_t bestDist = INT32_MAX;
        int32_t const startWall = sector[ps->cursectnum].wallptr;
        for (int32_t w = startWall; w < startWall + sector[ps->cursectnum].wallnum; ++w)
        {
            uint8_t action;
            int32_t penalty;
            if (wall[w].nextsector < 0 || !Nav_EdgePassable(ps->cursectnum, w, &action, &penalty) || (action & ~NAV_ACT_CROUCH))
                continue;

            vec2_t const mid = Nav_WallMid(w);
            int32_t const d = FindDistance2D(mid.x - ps->pos.x, mid.y - ps->pos.y);
            if (d < bestDist)
            {
                int32_t const dx = wall[wall[w].point2].x - wall[w].x, dy = wall[wall[w].point2].y - wall[w].y;
                int32_t const len = max(1, FindDistance2D(dx, dy));
                bestDist = d;
                steer.x = mid.x + dy * 256 / len;
                steer.y = mid.y - dx * 256 / len;
            }
        }
        finalStep = 0;
    }

    // Doors, jumps and the like are done at the opening itself, wherever the detours go.
    int32_t const stepPointDist = FindDistance2D(steer.x - ps->pos.x, steer.y - ps->pos.y);
    int32_t const stepPointAng = getangle(steer.x - ps->pos.x, steer.y - ps->pos.y);

    if (wantMove && (b.stepTele < 0 || ps->transporter_hold == 0))
    {
        vec2_t const me = { ps->pos.x, ps->pos.y };
        int32_t const steerSect = b.stepTele >= 0 ? sprite[b.stepTele].sectnum : finalStep ? b.goalSect : b.stepSect;

        if (b.detourValid && ((g_moveThingsCount + botNum) & 3) == 0 && !DukeBot_LineClear(me, ps->cursectnum, b.detour, ps->cursectnum, -1))
            b.detourValid = b.detourRetry = 0;
        if (b.detourValid && (b.detourTimer <= 0 || FindDistance2D(b.detour.x - me.x, b.detour.y - me.y) < 150))
            b.detourValid = 0;
        if (b.detourTimer > 0)
            --b.detourTimer;

        // Look again every few tics: a straight line wins as soon as it is free.
        if (((g_moveThingsCount + botNum) & 3) == 0 || !b.detourValid)
        {
            if (DukeBot_LineClear(me, ps->cursectnum, steer, steerSect, b.stepWall))
                b.detourValid = b.noWay = 0;
            else if (!b.detourValid && --b.detourRetry <= 0)
            {
                b.detourRetry = 8;
                b.noWay = !DukeBot_FindDetour(botNum, steer, steerSect, b.stepWall, &b.detour);
                if (!b.noWay)
                {
                    b.detourValid = 1;
                    b.detourRetry = 0;
                    b.detourTimer = REALGAMETICSPERSEC * 4;
                }
            }
        }

        if (b.detourValid)
        {
            steer = b.detour;
            finalStep = 0;
        }
    }
    else
        b.detourValid = 0;

    // In the warp elevator: use it once it stands still, and wait inside until it gets there.
    int32_t const riding = wantMove && (b.stepAction & NAV_ACT_RIDE) && ps->cursectnum == sprite[b.stepTele].sectnum
                           && stepPointDist < 256;
    if (riding)
    {
        wantMove = 0;
        if (actor[b.stepTele].t_data[0] == 0 && ++b.openTimer >= 10)
        {
            out->bits |= BIT(SK_OPEN);
            b.openTimer = 0;
        }
    }

    int32_t const steerDist = FindDistance2D(steer.x - ps->pos.x, steer.y - ps->pos.y);
    int32_t moveAng = getangle(steer.x - ps->pos.x, steer.y - ps->pos.y);
    int32_t speed = DUKEBOT_RUN_SPEED;

    if (b.detourValid && steerDist < 250)
        speed = max(20, speed * steerDist / 250);  // take the corner without missing it

    if (finalStep && steerDist < 64)
    {
        wantMove = 0;

        // On the item and it is still there: a shrunk player cannot take items, and some sit
        // out of reach above or below. Skip it for a while.
        if (b.goalSprite >= 0 && ++b.arrivedTics > REALGAMETICSPERSEC)
        {
            DMLOG(2, "%s cannot take item %d\n", DukeMatch_PlayerName(botNum), b.goalSprite);
            DukeBot_AvoidSprite(b, b.goalSprite);
            b.goalKind = BOTGOAL_NONE;
            b.replanTimer = 0;
            b.arrivedTics = 0;
        }
    }
    else
        b.arrivedTics = 0;

    // A swinging door in the way, or an open leaf of one: use it, from out of reach of its leaves.
    int16_t swingingDoor = -1;
    int32_t swingingDoorDist = 0;
    if (wantMove)
    {
        int16_t unusedWall, unusedSprite;
        neartag(ps->pos.x, ps->pos.y, ps->pos.z, ps->cursectnum, moveAng, &swingingDoor, &unusedWall, &unusedSprite, &swingingDoorDist,
                clamp(steerDist + (finalStep || b.detourValid ? 0 : 300), 200, 1200), 1 | 4, nullptr);
    }
    int32_t const doorMoves = swingingDoor >= 0 && (sector[swingingDoor].lotag & 0xff) == ST_23_SWINGING_DOOR
                              && DukeBot_SwingingDoorMoves(swingingDoor);
    if (swingingDoor >= 0 && (doorMoves || Nav_ClosedSwingingDoor(swingingDoor) || (Nav_OpenSwingingDoor(swingingDoor) && swingingDoorDist < 500)))
    {
        if (swingingDoorDist < 1000 && !doorMoves && klabs(G_GetAngleDelta(facing, moveAng)) < 200 && ++b.openTimer >= 6)
        {
            out->bits |= BIT(SK_OPEN);
            b.openTimer = -DukeBot_RandRange(8);  // two bots at a door would open and close it in the same tic
        }
        if (swingingDoorDist < 800)
            speed = 0;
        if (++b.doorWait > REALGAMETICSPERSEC * 4)
        {
            // It does not open: another way.
            DMLOG(2, "%s gives up on the door in sector %d\n", DukeMatch_PlayerName(botNum), swingingDoor);
            b.doorWait = 0;
            if (b.stepWall >= 0)
            {
                DukeBot_BlockWall(b, b.stepWall);
                s_navWallPenalty[b.stepWall] = min(s_navWallPenalty[b.stepWall] + 6000, 60000);
            }
            DukeBot_AvoidSprite(b, b.goalSprite);
            b.goalKind = BOTGOAL_NONE;
            b.replanTimer = 0;
        }
    }
    else
        b.doorWait = 0;

    // --- Combat ---
    int32_t faceAng = moveAng;
    int32_t wantHoriz = 100;
    int32_t fire = 0;
    int32_t const targetFrozen = b.target >= 0 && DukeMatch_PlayerFrozen(b.target);
    int32_t const targetAlive = b.target >= 0 && (targetFrozen || DukeMatch_PlayerAlive(b.target));

    if (targetAlive && b.targetVisible)
    {
        ++s_statEngagedTics[botNum];

        DukePlayer_t const *const ts = g_player[b.target].ps;
        vec3_t const chest = DukeBot_Chest(b.target);
        int32_t const dx = chest.x - ps->pos.x;
        int32_t const dy = chest.y - ps->pos.y;
        int32_t const dist = max(1, FindDistance2D(dx, dy));
        int32_t const targetShrunk = sprite[ts->i].yrepeat < 32;

        int32_t const weaponNum = DukeBot_ChooseWeapon(botNum, dist, targetFrozen ? TARGET_FROZEN : targetShrunk ? TARGET_SHRUNK : TARGET_NORMAL);
        DukeBot_SelectWeapon(botNum, weaponNum);
        DukeBotWeaponInfo_t const info = DukeBot_WeaponInfo(ps->curr_weapon);

        // Lead moving targets with slow projectiles.
        int32_t aimX = chest.x, aimY = chest.y;
        if (info.projSpeed > 0 && skill >= 1)
        {
            int32_t const leadTics = min(dist / info.projSpeed, 24);
            aimX += mulscale14(ts->vel.x, leadTics);
            aimY += mulscale14(ts->vel.y, leadTics);
        }

        if (--b.aimErrorTimer <= 0)
        {
            int32_t const err = DukeBot_SkillAimError(skill);
            b.aimErrorAng = DukeBot_RandSigned(err);
            b.aimErrorHoriz = DukeBot_RandSigned(err / 6);
            b.aimErrorTimer = 6 + DukeBot_RandRange(12);
        }

        int32_t settleError = 0;
        if (b.settle > 0)
        {
            settleError = b.settleSide * DukeBot_SkillSettleError(skill) * b.settle / DukeBot_SkillSettleTics(skill);
            --b.settle;
        }

        int32_t const aimAng = (getangle(aimX - ps->pos.x, aimY - ps->pos.y) + b.aimErrorAng + settleError) & 2047;
        faceAng = aimAng;
        wantHoriz = 100 - scale(chest.z - ps->pos.z, 8, dist) + b.aimErrorHoriz;

        int32_t const aimDelta = klabs(G_GetAngleDelta(facing, aimAng));
        int32_t const fireCone = 48 + (info.splash ? 0 : 16);

        if ((targetShrunk || targetFrozen) && !shrunk)
        {
            // Run over and stomp it instead of wasting ammo. Ice shatters with any other weapon, and
            // next to it the game kicks by itself.
            steer.x = ts->pos.x;
            steer.y = ts->pos.y;
            moveAng = getangle(steer.x - ps->pos.x, steer.y - ps->pos.y);
            wantMove = 1;
            fire = targetFrozen ? ps->curr_weapon != FREEZE_WEAPON && aimDelta < fireCone && info.base > 0
                                      && dist >= info.minDist && (ps->curr_weapon != KNEE_WEAPON || dist < info.maxDist)
                                : dist > 3000 && ps->curr_weapon != SHRINKER_WEAPON && ps->curr_weapon != GROW_WEAPON;
        }
        else if (!shrunk && b.reaction <= 0 && aimDelta < fireCone && s_matchTics > REALGAMETICSPERSEC * 3 / 2)
        {
            fire = 1;

            if (info.splash && (dist < info.minDist || DukeBot_AimBlockedWithin(ps, facing, info.minDist)))
                fire = 0;
            if (ps->curr_weapon == KNEE_WEAPON && dist > 420)
                fire = 0;
            // Pipe bombs, trip bombs, the remote: a pickup can switch to them; never use them.
            if (info.base <= 0 && ps->curr_weapon != KNEE_WEAPON)
                fire = 0;

            // Bursts: hold the trigger, then let go for a moment.
            if (fire && DukeBot_SkillBurst(skill, 0) > 0)
            {
                if (--b.burstTimer <= 0)
                {
                    b.burstPause = !b.burstPause;
                    int32_t const length = DukeBot_SkillBurst(skill, b.burstPause);
                    b.burstTimer = length + DukeBot_RandRange(length / 2 + 1);
                }
                if (b.burstPause)
                    fire = 0;
            }
        }

        // Fight movement: keep the weapon's distance and strafe, unless we are going for an item or out of lava.
        if (!shrunk && !targetShrunk && !targetFrozen && !s_navHazard[ps->cursectnum] && (b.goalKind != BOTGOAL_ITEM || (!DukeBot_HealthLow(ps) && DukeBot_ArmedWell(ps))))
        {
            if (--b.strafeTimer <= 0)
            {
                b.strafeDir = -b.strafeDir;
                b.strafeTimer = 12 + DukeBot_RandRange(skill >= 2 ? 30 : 50);
            }

            int32_t const toTarget = getangle(dx, dy);
            int32_t radial = 0;
            if (dist > info.idealDist * 5 / 4)
                radial = 1;
            else if (dist < info.idealDist * 3 / 4)
                radial = -1;

            int32_t mx = 0, my = 0;
            if (radial > 0 && b.goalKind == BOTGOAL_ENEMY && b.goalPlayer == b.target && !finalStep)
            {
                // Target is not straight ahead on the path: follow the path.
                mx += sintable[(moveAng + 512) & 2047];
                my += sintable[moveAng & 2047];
            }
            else
            {
                mx += radial * sintable[(toTarget + 512) & 2047];
                my += radial * sintable[toTarget & 2047];
            }
            mx += b.strafeDir * sintable[(toTarget + 1024) & 2047] * 3 / 4;
            my += b.strafeDir * sintable[(toTarget + 512) & 2047] * 3 / 4;

            moveAng = getangle(mx, my);
            wantMove = 1;
            if (DukeBot_HazardAhead(ps, moveAng))
            {
                b.strafeDir = -b.strafeDir;
                moveAng = (toTarget + b.strafeDir * 512) & 2047;
                wantMove = !DukeBot_HazardAhead(ps, moveAng);
            }

            if (skill >= 2 && b.jumpTimer <= 0 && DukeBot_RandRange(100) < 3)
            {
                out->bits |= BIT(SK_JUMP);
                b.jumpTimer = REALGAMETICSPERSEC;
            }
        }
    }
    else if (b.target >= 0 && !b.targetVisible && b.goalKind != BOTGOAL_ITEM)
    {
        // Look where we last saw it.
        faceAng = getangle(b.targetLastPos.x - ps->pos.x, b.targetLastPos.y - ps->pos.y);
        if (FindDistance2D(b.targetLastPos.x - ps->pos.x, b.targetLastPos.y - ps->pos.y) > 4096)
            faceAng = moveAng;
    }
    else
    {
        // No fight: get the best weapon out for later.
        DukeBot_SelectWeapon(botNum, DukeBot_ChooseWeapon(botNum, 2500, TARGET_NORMAL));
    }

    if (b.goalKind == BOTGOAL_SWITCH && finalStep && steerDist < 200 && ps->cursectnum == b.goalSect && !(targetAlive && b.targetVisible))
    {
        faceAng = getangle(sprite[b.goalSprite].x - ps->pos.x, sprite[b.goalSprite].y - ps->pos.y);
        if (klabs(G_GetAngleDelta(facing, faceAng)) < 60 && ++b.openTimer >= 6)
        {
            out->bits |= BIT(SK_OPEN);
            b.openTimer = 0;
            DMLOG(2, "%s presses the switch %d\n", DukeMatch_PlayerName(botNum), b.goalSprite);
            for (int32_t i = 0; i < s_navSwitchCount; ++i)
                if (s_navSwitch[i].spriteNum == b.goalSprite)
                    s_navSwitch[i].pressedUntil = g_moveThingsCount + REALGAMETICSPERSEC * 8;
            DukeBot_AvoidSprite(b, b.goalSprite);
            b.goalKind = BOTGOAL_NONE;
            b.replanTimer = REALGAMETICSPERSEC / 2;
        }
    }

    if (shrunk && targetAlive && !targetFrozen)
    {
        // Small and helpless: run away from the target.
        DukePlayer_t const *const ts = g_player[b.target].ps;
        moveAng = (getangle(ts->pos.x - ps->pos.x, ts->pos.y - ps->pos.y) + 1024 + b.strafeDir * 200) & 2047;
        faceAng = moveAng;
        wantMove = 1;
    }

    if (fire)
    {
        out->bits |= BIT(SK_FIRE);
        ++s_botFireTics[botNum];
    }

    int32_t doorOpens = 0;
    int32_t const liftSect = (b.stepAction & NAV_ACT_LIFT) && b.stepSect >= 0 && Nav_IsLiftLotag(sector[b.stepSect].lotag) ? b.stepSect : ps->cursectnum;
    int32_t const liftMoves = (unsigned)liftSect < (unsigned)numsectors
                              && (GetAnimationGoal(&sector[liftSect].floorz) >= 0 || GetAnimationGoal(&sector[liftSect].ceilingz) >= 0);

    // --- Path actions: doors, jumps, crouching, water ---
    if (b.stepSect >= 0)
    {
        int32_t const toStep = b.stepTele < 0 ? stepPointDist : INT32_MAX;

        // A door right behind a sill has to be opened from down here: there is no room to get up first.
        int32_t doorSect = (b.stepAction & NAV_ACT_OPEN) ? b.stepSect : -1;
        for (int32_t i = 0; (b.stepAction & NAV_ACT_JUMP) && doorSect < 0 && i + 1 < b.pathLen; ++i)
            if (b.pathWall[i] == b.stepWall && b.stepWall >= 0 && (b.pathAction[i + 1] & NAV_ACT_OPEN))
            {
                vec2_t const p = Nav_WallMid(b.pathWall[i]), q = Nav_WallMid(b.pathWall[i + 1]);
                if (FindDistance2D(p.x - q.x, p.y - q.y) < 164)
                    doorSect = b.pathSect[i + 1];
            }
        int32_t const sill = doorSect >= 0 && doorSect != b.stepSect;

        if (doorSect >= 0 && toStep < 900)
        {
            // Face the door to use it, and tap the use button; not while it moves, nor once it is
            // open or opening (bit 0x8000; a ceiling door would close again on the bot).
            if (!(targetAlive && b.targetVisible))
                faceAng = stepPointAng;
            sectortype *const door = &sector[doorSect];
            int32_t moving = GetAnimationGoal(&door->ceilingz) >= 0 || GetAnimationGoal(&door->floorz) >= 0;
            for (int32_t w = door->wallptr; (door->lotag & 0xff) == ST_9_SLIDING_ST_DOOR && w < door->wallptr + door->wallnum; ++w)
                moving |= GetAnimationGoal(&wall[w].x) >= 0 || GetAnimationGoal(&wall[w].y) >= 0;
            int32_t const open = (door->lotag & 0x8000) != 0;
            doorOpens = moving || ((door->lotag & 0xff) == ST_25_SLIDING_DOOR && open);
            if (!moving && !open && klabs(G_GetAngleDelta(facing, stepPointAng)) < 200 && ++b.openTimer >= 6)
            {
                out->bits |= BIT(SK_OPEN);
                b.openTimer = -DukeBot_RandRange(8);
            }
            if (toStep < 300)
                speed /= 3;
        }
        if ((b.stepAction & NAV_ACT_LIFT) && toStep < 700 && !liftMoves && Nav_WarpLiftSprite(ps->cursectnum) < 0)
        {
            if (++b.openTimer >= 10)
            {
                out->bits |= BIT(SK_OPEN);
                b.openTimer = 0;
            }
        }
        if ((b.stepAction & NAV_ACT_BREAK) && toStep < 700)
        {
            if (!(targetAlive && b.targetVisible))
                faceAng = stepPointAng;
            if (klabs(G_GetAngleDelta(facing, stepPointAng)) < 100 && Nav_Breakable(b.stepWall))
                out->bits |= BIT(SK_QUICK_KICK);
        }
        // Up into a vent: jump, and crouch once on its edge (both together don't jump).
        int32_t const onEdge = ps->on_ground && ps->truefz - ps->pos.z > PHEIGHT + NAV_STEP_HEIGHT;
        int32_t const crouch = (b.stepAction & NAV_ACT_CROUCH) && (!(b.stepAction & NAV_ACT_JUMP) || onEdge);
        // (at the step's foot the point is 164 + 192 units away)
        if ((b.stepAction & NAV_ACT_JUMP) && toStep < 448 && b.jumpTimer <= 0 && !crouch && !sill)
        {
            out->bits |= BIT(SK_JUMP);
            b.jumpTimer = 12;
        }
        if (crouch && toStep < 512)
            out->bits |= BIT(SK_CROUCH);
        if (b.stepAction & NAV_ACT_DIVE)
            out->bits |= BIT(SK_CROUCH);
        if (b.stepAction & NAV_ACT_SURFACE)
            out->bits |= BIT(SK_JUMP);
    }

    // Under a low ceiling a player who stands is held at every seam between two sectors.
    if (!underwater && !(b.stepAction & NAV_ACT_JUMP) && ps->truefz - ps->truecz < NAV_STAND_HEIGHT)
        out->bits |= BIT(SK_CROUCH);

    // Underwater: jump swims up and crouch swims down. Swim to the height of the next opening,
    // of the item or of the enemy; go up for air before drowning.
    if (underwater && !(b.stepAction & (NAV_ACT_DIVE | NAV_ACT_SURFACE)))
    {
        int32_t wantZ = INT32_MIN;
        int32_t const needAir = !ps->scuba_on && ps->airleft < REALGAMETICSPERSEC * 4;

        if (needAir)
            wantZ = INT32_MIN;
        else if (b.stepWall >= 0 && b.stepTele < 0 && !finalStep && (unsigned)wall[b.stepWall].nextsector < (unsigned)numsectors)
        {
            int32_t const nextSect = wall[b.stepWall].nextsector;
            vec2_t const mid = Nav_WallMid(b.stepWall);
            int32_t const top = max(getceilzofslope(ps->cursectnum, mid.x, mid.y), getceilzofslope(nextSect, mid.x, mid.y));
            int32_t const bottom = min(getflorzofslope(ps->cursectnum, mid.x, mid.y), getflorzofslope(nextSect, mid.x, mid.y));
            wantZ = (top + bottom) / 2;
        }
        else if (targetAlive && b.targetVisible)
            wantZ = g_player[b.target].ps->pos.z;
        else if (b.goalKind == BOTGOAL_ITEM && b.goalSprite >= 0 && sprite[b.goalSprite].sectnum == ps->cursectnum)
            wantZ = sprite[b.goalSprite].z - (12 << 8);
        else if (b.goalKind == BOTGOAL_ENEMY && DukeMatch_PlayerAlive(b.goalPlayer))
            wantZ = g_player[b.goalPlayer].ps->pos.z;

        if (wantZ == INT32_MIN)
        {
            if (needAir || b.stepTele < 0)
                out->bits |= BIT(SK_JUMP);
        }
        else if (ps->pos.z > wantZ + 2048)
            out->bits |= BIT(SK_JUMP);
        else if (ps->pos.z < wantZ - 2048)
            out->bits |= BIT(SK_CROUCH);
    }

    if (b.jumpTimer > 0)
        --b.jumpTimer;

    // --- Stuck handling ---
    // A bot that wants to go somewhere has to get away from where it was; fighting does not count.
    if (wantMove && speed != 0 && !liftMoves && !doorOpens && !(targetAlive && b.targetVisible)
        && FindDistance2D(ps->pos.x - b.stuckPos.x, ps->pos.y - b.stuckPos.y) + (klabs(ps->pos.z - b.stuckPos.z) >> 6) < 512)
    {
        if (++b.stuckTimer >= (b.stuckLevel ? 12 : 20))
        {
            b.stuckTimer = 0;
            if (ps->knee_incs == 0 && ps->access_incs == 0 && b.unstickTics <= 0)
            {
                ++b.stuckLevel;
                b.stuckClock = g_moveThingsCount;
                if (b.noWay && b.stuckLevel > 1)
                    b.stuckLevel = 4;
                ++s_botStuckEvents[botNum];
                DMLOG(2, "%s stuck (level %d) in sector %d\n", DukeMatch_PlayerName(botNum), b.stuckLevel, ps->cursectnum);
                DMLOG(3, "  pos %d,%d,%d steer %d,%d (dist %d, final %d, detour %d) step %d/%d/%d act %d goal %d/%d at %d,%d hold %d\n",
                      ps->pos.x, ps->pos.y, ps->pos.z, steer.x, steer.y, steerDist, finalStep, b.detourValid, b.stepSect, b.stepWall,
                      b.stepTele, b.stepAction, b.goalKind, b.goalSect, b.goalPos.x, b.goalPos.y, ps->transporter_hold);

                switch (b.stuckLevel)
                {
                    case 1:
                        out->bits |= BIT(SK_JUMP);
                        b.jumpTimer = 12;
                        break;
                    case 2:
                    case 3:
                        // Something in the way: use it (a door?), then step aside and try again.
                        out->bits |= BIT(b.stuckLevel == 2 ? SK_OPEN : SK_JUMP);
                        b.unstickTics = 10 + DukeBot_RandRange(12);
                        b.unstickAng = (moveAng + ((b.stuckLevel == 2) == (b.strafeDir > 0) ? 512 : -512) + DukeBot_RandSigned(200)) & 2047;
                        break;
                    default:
                        // Give up on this way: block the opening, or the goal, and plan again.
                        if (b.stepWall >= 0)
                        {
                            DukeBot_BlockWall(b, b.stepWall);
                            s_navWallPenalty[b.stepWall] = min(s_navWallPenalty[b.stepWall] + 6000, 60000);
                            DMLOG(2, "%s gives up on wall %d (penalty now %d)\n", DukeMatch_PlayerName(botNum), b.stepWall,
                                  s_navWallPenalty[b.stepWall]);
                        }
                        // (an enemy in this sector, and no way to him within it)
                        DukeBot_AvoidSprite(b, b.goalKind == BOTGOAL_ENEMY && b.stepWall < 0 ? g_player[b.goalPlayer].ps->i : b.goalSprite);
                        b.goalKind = BOTGOAL_NONE;
                        b.replanTimer = 0;
                        b.detourValid = 0;
                        b.stuckLevel = 0;
                        break;
                }
            }
        }
    }
    else
    {
        b.stuckTimer = 0;
        b.stuckPos = ps->pos;
        // Stepping aside is not getting on: the next try may end at the same place.
        if ((int32_t)(g_moveThingsCount - b.stuckClock) > REALGAMETICSPERSEC * 4)
            b.stuckLevel = 0;
    }

    if (b.unstickTics > 0)
    {
        --b.unstickTics;
        moveAng = b.unstickAng;
        wantMove = 1;
    }

    // --- Items ---
    if (b.itemUseTimer <= 0 && mySprite->extra < 40 && ps->inv_amount[GET_FIRSTAID] > 0)
    {
        out->bits |= BIT(SK_MEDKIT);
        b.itemUseTimer = REALGAMETICSPERSEC;
    }

    // --- Output ---
    if (wantMove)
    {
        DukeBot_SetMove(out, ps, moveAng, speed);
        out->bits |= BIT(SK_RUN);
    }

    DukeBot_Turn(out, ps, faceAng, DukeBot_SkillTurnRate(skill));
    DukeBot_Pitch(out, ps, (targetAlive && b.targetVisible) ? wantHoriz : 100);
}

static input_t s_lastBotInput[MAXPLAYERS];

static void DukeBot_BuildInput(int32_t const playerNum, input_t *const out)
{
    if (!DukeMatch_PlayerValid(playerNum) || (unsigned)g_player[playerNum].ps->cursectnum >= (unsigned)numsectors)
        return;

    DukePlayer_t *const ps = g_player[playerNum].ps;

    if (DukeMatch_MatchOver() || ((ps->gm & MODE_GAME) == 0 && playerNum != myconnectindex))
        return;

    if (sprite[ps->i].extra <= 0 || ps->dead_flag)
    {
        DukeBot_DeadInput(playerNum, out);
        return;
    }

    DukeBot_Think(playerNum, out);
}

void DukeBot_GetInput(int32_t const playerNum, input_t *const out)
{
    uint64_t const start = timerGetNanoTicks();
    Bmemset(out, 0, sizeof(input_t));
    DukeBot_BuildInput(playerNum, out);
    s_botThinkNanos += timerGetNanoTicks() - start;
    ++s_botThinkCalls;
    if ((unsigned)playerNum < MAXPLAYERS)
        s_lastBotInput[playerNum] = *out;
}

//////////////////////////////////////////////////////////////////////////////
// Match rules
//////////////////////////////////////////////////////////////////////////////

int32_t DukeMatch_LimitDefault(int32_t const type)
{
    switch (type)
    {
        case DM_TYPE_TIMELIMIT: return 10;  // minutes
        case DM_TYPE_FRAGLIMIT: return 20;  // frags
        case DM_TYPE_SURVIVOR:  return 3;   // lives
    }
    return 0;
}

int32_t DukeMatch_GetScore(int32_t const playerNum)
{
    if ((unsigned)playerNum >= MAXPLAYERS || g_player[playerNum].ps == nullptr)
        return 0;

    DukePlayer_t const *const ps = g_player[playerNum].ps;
    return (int32_t)ps->frag - (int32_t)ps->fraggedself;
}

int32_t DukeMatch_GetDeaths(int32_t const playerNum)
{
    if ((unsigned)playerNum >= MAXPLAYERS || g_player[playerNum].ps == nullptr)
        return 0;

    return s_deaths[playerNum] + g_player[playerNum].ps->fraggedself;
}

int32_t DukeMatch_LivesLeft(int32_t const playerNum)
{
    if (g_redSplitDukeMatchType != DM_TYPE_SURVIVOR || (unsigned)playerNum >= MAXPLAYERS)
        return -1;

    return s_lives[playerNum];
}

int32_t DukeMatch_IsEliminated(int32_t const playerNum)
{
    return g_redSplitDukeMatchMode && g_redSplitDukeMatchType == DM_TYPE_SURVIVOR && g_redSplitDukeMatchLimit > 0
           && (unsigned)playerNum < MAXPLAYERS && s_lives[playerNum] <= 0;
}

int32_t DukeMatch_MatchOver(void)
{
    return g_redSplitDukeMatchMode && s_matchOver;
}

int32_t DukeMatch_CanRespawn(int32_t const playerNum)
{
    if (!g_redSplitDukeMatchMode)
        return 1;

    return !s_matchOver && !DukeMatch_IsEliminated(playerNum);
}

int32_t DukeMatch_TimeLeftSeconds(void)
{
    if (!g_redSplitDukeMatchMode || g_redSplitDukeMatchType != DM_TYPE_TIMELIMIT || g_redSplitDukeMatchLimit <= 0)
        return -1;

    int32_t const total = g_redSplitDukeMatchLimit * 60 * REALGAMETICSPERSEC;
    return max(0, (total - s_matchTics + REALGAMETICSPERSEC - 1) / REALGAMETICSPERSEC);
}

static int32_t DukeMatch_CompareRank(int32_t const a, int32_t const b)
{
    if (g_redSplitDukeMatchType == DM_TYPE_SURVIVOR)
    {
        int32_t const la = s_lives[a], lb = s_lives[b];
        if (la != lb)
            return lb - la;
    }

    int32_t const sa = DukeMatch_GetScore(a), sb = DukeMatch_GetScore(b);
    if (sa != sb)
        return sb - sa;

    int32_t const da = DukeMatch_GetDeaths(a), db = DukeMatch_GetDeaths(b);
    if (da != db)
        return da - db;

    return a - b;
}

static int32_t DukeMatch_SortedPlayers(int32_t *const order)
{
    int32_t count = 0;
    for (int32_t TRAVERSE_CONNECT(i))
        if (g_player[i].ps != nullptr)
            order[count++] = i;

    for (int32_t i = 1; i < count; ++i)
    {
        int32_t const value = order[i];
        int32_t j = i - 1;
        while (j >= 0 && DukeMatch_CompareRank(order[j], value) > 0)
        {
            order[j + 1] = order[j];
            --j;
        }
        order[j + 1] = value;
    }

    return count;
}

int32_t DukeMatch_GetRank(int32_t const playerNum, int32_t *const outOf)
{
    int32_t order[MAXPLAYERS];
    int32_t const count = DukeMatch_SortedPlayers(order);

    if (outOf)
        *outOf = count;

    // Ties share the better rank.
    int32_t rank = 1;
    for (int32_t i = 0; i < count; ++i)
    {
        if (i > 0 && DukeMatch_CompareRank(order[i - 1], order[i]) != 0
            && !(DukeMatch_GetScore(order[i - 1]) == DukeMatch_GetScore(order[i])
                 && (g_redSplitDukeMatchType != DM_TYPE_SURVIVOR || s_lives[order[i - 1]] == s_lives[order[i]])))
            rank = i + 1;
        if (order[i] == playerNum)
            return rank;
    }

    return count;
}

static void DukeMatch_QuoteAllHumans(char const *const text)
{
    if (apStrings[QUOTE_RESERVED4] == NULL)
        apStrings[QUOTE_RESERVED4] = (char *)Xcalloc(MAXQUOTELEN, sizeof(uint8_t));
    Bstrncpyz(apStrings[QUOTE_RESERVED4], text, MAXQUOTELEN);
    for (int32_t i = 0; i < DUKEMATCH_FIRST_BOT; ++i)
        if (G_IsSplitScreenPlayerActive(i) && g_player[i].ps != nullptr)
            P_DoQuote(QUOTE_RESERVED4, g_player[i].ps);
}

static int32_t DukeMatch_NextLevel(int32_t levelNum);

static void DukeMatch_EndMatch(char const *const reason)
{
    if (s_matchOver)
        return;

    s_matchOver = 1;
    s_matchOverTics = 0;
    s_nextLevel = DukeMatch_NextLevel(g_redSplitDukeMatchLevel);

    for (int32_t TRAVERSE_CONNECT(i))
        if (g_player[i].ps != nullptr && g_player[i].ps->ftq == QUOTE_DEAD)
            g_player[i].ps->fta = 0;

    int32_t order[MAXPLAYERS];
    int32_t const count = DukeMatch_SortedPlayers(order);

    s_matchWinner = count > 0 ? order[0] : -1;
    if (count > 1 && DukeMatch_GetScore(order[0]) == DukeMatch_GetScore(order[1])
        && (g_redSplitDukeMatchType != DM_TYPE_SURVIVOR || s_lives[order[0]] == s_lives[order[1]]))
        s_matchWinner = -1;

    char text[96];
    if (s_matchWinner >= 0)
        Bsnprintf(text, sizeof(text), "%s wins!", DukeMatch_PlayerName(s_matchWinner));
    else
        Bsnprintf(text, sizeof(text), "Draw!");
    DukeMatch_QuoteAllHumans(text);

    OSD_Printf("DM: match over (%s) after %d s: %s\n", reason, s_matchTics / REALGAMETICSPERSEC, text);
    for (int32_t i = 0; i < count; ++i)
        OSD_Printf("DM:   %d. %-16s score %3d  deaths %3d%s\n", i + 1, DukeMatch_PlayerName(order[i]),
                   DukeMatch_GetScore(order[i]), DukeMatch_GetDeaths(order[i]), DukeMatch_IsBot(order[i]) ? "  (bot)" : "");
}

// "Killed by ..." and "Killed ...": a text for every player, bots included, so that a bot's kills
// never change what a human reads.
static char s_killText[MAXPLAYERS][64];

static void DukeMatch_KillQuotes(int32_t const killer, int32_t const victim)
{
    Bsnprintf(s_killText[victim], sizeof(s_killText[0]), "Killed by %s", DukeMatch_PlayerName(killer));
    Bsnprintf(s_killText[killer], sizeof(s_killText[0]), "Killed %s", DukeMatch_PlayerName(victim));
    P_DoQuote(QUOTE_RESERVED, g_player[victim].ps);
    P_DoQuote(QUOTE_RESERVED2, g_player[killer].ps);
}

// Somebody died. killer == victim: by himself.
void DukeMatch_Frag(int32_t const killer, int32_t const victim)
{
    if (s_matchOver)
        return;

    if (killer != victim)
    {
        ++g_player[killer].ps->frag;
        ++g_player[killer].frags[victim];
        ++g_player[victim].frags[victim];  // deaths
        ++s_deaths[victim];
        DukeMatch_KillQuotes(killer, victim);
    }
    else
    {
        ++g_player[victim].ps->fraggedself;
        if (ud.obituaries && g_numSelfObituaries > 0)
        {
            Bsnprintf(tempbuf, sizeof(tempbuf), apStrings[SUICIDEQUOTEINDEX + (krand() % g_numSelfObituaries)], DukeMatch_PlayerName(victim));
            G_AddUserQuote(tempbuf);
        }
    }

    if (killer == victim)
        DMLOG(1, "%s died (score %d)\n", DukeMatch_PlayerName(victim), DukeMatch_GetScore(victim));
    else
        DMLOG(1, "%s fragged %s (weapon %d, score %d)\n", DukeMatch_PlayerName(killer), DukeMatch_PlayerName(victim),
              (unsigned)killer < MAXPLAYERS && g_player[killer].ps ? g_player[killer].ps->curr_weapon : -1, DukeMatch_GetScore(killer));

    if (g_redSplitDukeMatchType == DM_TYPE_SURVIVOR && g_redSplitDukeMatchLimit > 0 && (unsigned)victim < MAXPLAYERS)
    {
        if (s_lives[victim] > 0 && --s_lives[victim] == 0)
        {
            if (g_player[victim].ps != nullptr && g_player[victim].ps->ftq == QUOTE_DEAD)
                g_player[victim].ps->fta = 0;
            char text[96];
            Bsnprintf(text, sizeof(text), "%s is out!", DukeMatch_PlayerName(victim));
            DukeMatch_QuoteAllHumans(text);
            DMLOG(1, "%s eliminated\n", DukeMatch_PlayerName(victim));
        }
    }

    if (g_redSplitDukeMatchType == DM_TYPE_FRAGLIMIT && g_redSplitDukeMatchLimit > 0 && (unsigned)killer < MAXPLAYERS
        && killer != victim && DukeMatch_GetScore(killer) >= g_redSplitDukeMatchLimit)
        DukeMatch_EndMatch("frag limit");
}

void DukeMatch_OnStomp(int32_t const stomper, int32_t const victim)
{
    if (g_redSplitDukeMatchMode)
        DMLOG(1, "%s stomped %s\n", DukeMatch_PlayerName(stomper), DukeMatch_PlayerName(victim));
}

char const *DukeMatch_QuoteText(DukePlayer_t const *const ps, char const *const text)
{
    int32_t const playerNum = (unsigned)ps->i < MAXSPRITES ? P_Get(ps->i) : -1;
    if (!g_redSplitDukeMatchMode || (unsigned)playerNum >= MAXPLAYERS)
        return text;

    switch (ps->ftq)
    {
        case QUOTE_RESERVED:
        case QUOTE_RESERVED2:
            return s_killText[playerNum];
        case QUOTE_DEAD:
            return DukeMatch_CanRespawn(playerNum) ? text : "";
    }
    return text;
}

void DukeMatch_OnHitscanShot(int32_t const shooterSprite, int32_t const hitSprite)
{
    if (!g_redSplitDukeMatchMode || (unsigned)shooterSprite >= MAXSPRITES || sprite[shooterSprite].picnum != APLAYER)
        return;

    int32_t const shooter = P_Get(shooterSprite);
    if ((unsigned)shooter >= MAXPLAYERS)
        return;

    ++s_statShots[shooter];

    if ((unsigned)hitSprite < MAXSPRITES && hitSprite != shooterSprite && sprite[hitSprite].picnum == APLAYER)
    {
        ++s_statHits[shooter];
        if ((int32_t)(g_moveThingsCount - s_bot[shooter].acquireClock) < REALGAMETICSPERSEC)
            ++s_statQuickHits[shooter];
    }
}

// The settings a match changes and the campaign goes on with.
static struct
{
    int32_t coop, marker, noexits, monstersOff, respawnMonsters, respawnItems, respawnInventory, playerSkill;
} s_savedRules;

static void DukeMatch_SaveRules(void)
{
    s_savedRules = { ud.m_coop, ud.m_marker, ud.m_noexits, ud.m_monsters_off, ud.m_respawn_monsters, ud.m_respawn_items,
                     ud.m_respawn_inventory, ud.m_player_skill };
}

void DukeMatch_EndForMenu(char const *const reason)
{
    if (!g_redSplitDukeMatchMode)
        return;

    DMLOG(1, "match ended (%s), %d bot(s) leave\n", reason, DukeMatch_BotCount());

    for (int32_t i = DUKEMATCH_FIRST_BOT; i < MAXPLAYERS; ++i)
    {
        g_player[i].playerquitflag = 0;
        g_player[i].pcolor = g_player[i].pteam = 0;
        g_player[i].user_name[0] = '\0';
        g_player[i].input = {};
        Bmemset(&inputfifo[0][i], 0, sizeof(input_t));
    }

    g_redSplitDukeMatchMode = 0;
    G_RefreshSplitScreenPlayers();
    DukeBot_ResetAll();

    s_matchOver = 0;
    s_pendingNextMap = 0;
    Bmemset(s_scoreboardHeld, 0, sizeof(s_scoreboardHeld));

    ud.m_coop              = ud.coop              = s_savedRules.coop;
    ud.m_marker            = ud.marker            = s_savedRules.marker;
    ud.m_noexits           = ud.noexits           = s_savedRules.noexits;
    ud.m_monsters_off      = ud.monsters_off      = s_savedRules.monstersOff;
    ud.m_respawn_monsters  = ud.respawn_monsters  = s_savedRules.respawnMonsters;
    ud.m_respawn_items     = ud.respawn_items     = s_savedRules.respawnItems;
    ud.m_respawn_inventory = ud.respawn_inventory = s_savedRules.respawnInventory;
    ud.m_player_skill      = ud.player_skill      = s_savedRules.playerSkill;
}

// The scoreboard shows while a player holds the button or key of the map (BACK) or of Show Scoreboard.
static void DukeMatch_UpdateScoreboardHeld(void)
{
    Bmemset(s_scoreboardHeld, 0, sizeof(s_scoreboardHeld));
    s_scoreboardHeld[myconnectindex] = BUTTON(gamefunc_Show_Scoreboard) || BUTTON(gamefunc_Map);

    for (int32_t i = 0; i < DUKEMATCH_FIRST_BOT; ++i)
        if (G_IsSplitScreenPlayerActive(i)
            && (G_PlayerHoldsPadFunction(i, gamefunc_Map) || G_PlayerHoldsPadFunction(i, gamefunc_Show_Scoreboard)))
            s_scoreboardHeld[i] = 1;
}

int32_t DukeMatch_ScoreboardVisible(void)
{
    if (!g_redSplitDukeMatchMode)
        return 0;

    if (s_matchOver && s_matchOverTics > REALGAMETICSPERSEC)
        return 1;

    for (int32_t i = 0; i < MAXPLAYERS; ++i)
        if (s_scoreboardHeld[i])
            return 1;

    return 0;
}

//////////////////////////////////////////////////////////////////////////////
// Spawning
//////////////////////////////////////////////////////////////////////////////

// Many campaign maps are split by doors that only a switch opens. With bots in the match everybody
// starts in the biggest part of the map its starts can be walked between.
static uint8_t s_spawnUsed[MAXPLAYERS];

static void DukeMatch_ChooseSpawnPoints(void)
{
    static uint8_t reach[MAXPLAYERS][MAXPLAYERS];
    int32_t sectors[MAXPLAYERS] = {};
    int32_t const count = min<int32_t>(g_playerSpawnCnt, MAXPLAYERS);

    Bmemset(reach, 0, sizeof(reach));
    for (int32_t i = 0; i < count; ++i)
    {
        // Two starts at the same place count once.
        s_spawnUsed[i] = 1;
        for (int32_t j = 0; j < i; ++j)
            if (g_playerSpawnPoints[i].x == g_playerSpawnPoints[j].x && g_playerSpawnPoints[i].y == g_playerSpawnPoints[j].y)
                s_spawnUsed[i] = 0;
    }

    if (DukeMatch_BotCount() == 0)
        return;

    for (int32_t i = 0; i < count; ++i)
    {
        Nav_SearchWithSwitches(g_playerSpawnPoints[i].sect, g_playerSpawnPoints[i].xy);
        for (int32_t s = 0; s < numsectors; ++s)
            sectors[i] += Nav_Reached(s);
        for (int32_t j = 0; j < count; ++j)
            reach[i][j] = s_spawnUsed[i] && s_spawnUsed[j] && Nav_Reached(g_playerSpawnPoints[j].sect);
    }

    // The largest group of starts that reach each other. On some maps the starts are far apart
    // behind switches and glass: then the one with the largest part of the map.
    int32_t best = -1, bestCount = 0;
    for (int32_t i = 0; i < count; ++i)
    {
        int32_t group = 0;
        for (int32_t j = 0; j < count; ++j)
            group += reach[i][j] && reach[j][i];
        if (group > max(bestCount, 3) || (group > 0 && bestCount < 4 && (best < 0 || group * sectors[i] > bestCount * sectors[best])))
        {
            bestCount = group;
            best = i;
        }
    }

    if (best < 0)
        return;

    for (int32_t j = 0; j < count; ++j)
        s_spawnUsed[j] = reach[best][j] && reach[j][best];

    // Too few for a match: players come in at places of items as well.
    int32_t added = 0;
    for (int32_t i = 0; i < MAXSPRITES && bestCount + added < 8 && g_playerSpawnCnt < MAXPLAYERS; ++i)
    {
        if (sprite[i].statnum != STAT_ACTOR && sprite[i].statnum != STAT_ZOMBIEACTOR)
            continue;
        spritetype const *const s = &sprite[i];
        if (!DukeBot_ItemAvailable(i) || s->sectnum < 0 || sector[s->sectnum].lotag != 0 || s_navHazard[s->sectnum]
            || klabs(getflorzofslope(s->sectnum, s->x, s->y) - s->z) > (8 << 8) || !Nav_HasRoom({ s->x, s->y }, s->sectnum))
            continue;

        int32_t nearest = INT32_MAX;
        for (int32_t j = 0; j < g_playerSpawnCnt; ++j)
            if (s_spawnUsed[j])
                nearest = min(nearest, FindDistance2D(s->x - g_playerSpawnPoints[j].x, s->y - g_playerSpawnPoints[j].y));
        if (nearest < 3072)
            continue;

        Nav_SearchWithSwitches(g_playerSpawnPoints[best].sect, g_playerSpawnPoints[best].xy);
        if (!Nav_Reached(s->sectnum))
            continue;
        Nav_SearchWithSwitches(s->sectnum, { s->x, s->y });
        if (!Nav_Reached(g_playerSpawnPoints[best].sect))
            continue;

        playerspawn_t &spawn = g_playerSpawnPoints[g_playerSpawnCnt];
        spawn.xyz  = { s->x, s->y, getflorzofslope(s->sectnum, s->x, s->y) - PHEIGHT };
        spawn.ang  = DukeBot_RandRange(2048);
        spawn.sect = s->sectnum;
        s_spawnUsed[g_playerSpawnCnt++] = 1;
        ++added;
    }

    DMLOG(1, "%d of %d starts used, %d places of items added\n", bestCount, count, added);
}

// A map can have fewer starts than there are players. Every player needs a body; the match puts it
// at one of the map's starts afterwards.
void DukeMatch_AddMissingStarts(void)
{
    DukePlayer_t const *const ps = g_player[0].ps;
    if (!g_redSplitDukeMatchMode || ps->cursectnum < 0)
        return;

    int32_t starts = 1;  // G_ResetAllPlayers adds player 1's
    for (int32_t i = headspritestat[STAT_PLAYER]; i >= 0; i = nextspritestat[i])
        ++starts;

    for (; starts < ud.multimode; ++starts)
        A_InsertSprite(ps->cursectnum, ps->pos.x, ps->pos.y, ps->pos.z, APLAYER, 0, 0, 0, fix16_to_int(ps->q16ang), 0, 0, 0, STAT_PLAYER);
}

static int32_t DukeMatch_SpawnPointScore(int32_t const spawnIndex, int32_t const playerNum)
{
    playerspawn_t const &spawn = g_playerSpawnPoints[spawnIndex];
    int32_t nearest = INT32_MAX;

    for (int32_t TRAVERSE_CONNECT(other))
    {
        if (other == playerNum || !DukeMatch_PlayerAlive(other))
            continue;

        DukePlayer_t const *const os = g_player[other].ps;
        int32_t dist = FindDistance2D(os->pos.x - spawn.x, os->pos.y - spawn.y) + (klabs(os->pos.z - spawn.z) >> 4);

        // Someone who can see the spot counts as much closer.
        if (cansee(os->pos.x, os->pos.y, os->pos.z, os->cursectnum, spawn.x, spawn.y, spawn.z - (24 << 8), spawn.sect))
            dist /= 2;

        nearest = min(nearest, dist);
    }

    return nearest;
}

int32_t DukeMatch_PickSpawnPoint(int32_t const playerNum)
{
    if (!g_redSplitDukeMatchMode || g_playerSpawnCnt <= 0)
        return -1;

    int32_t scores[MAXPLAYERS];
    int32_t bestScore = -1;

    for (int32_t i = 0; i < g_playerSpawnCnt; ++i)
    {
        scores[i] = s_spawnUsed[i] ? DukeMatch_SpawnPointScore(i, playerNum) : -1;
        bestScore = max(bestScore, scores[i]);
    }

    // Random among the spots that are nearly as safe as the safest one.
    int32_t candidates[MAXPLAYERS];
    int32_t candidateCount = 0;
    int64_t const threshold = (int64_t)bestScore * 7 / 10;

    for (int32_t i = 0; i < g_playerSpawnCnt; ++i)
        if (scores[i] >= 0 && scores[i] >= threshold)
            candidates[candidateCount++] = i;

    if (candidateCount == 0)
        return -1;

    return candidates[DukeBot_RandRange(candidateCount)];
}

static void DukeMatch_PlaceAtSpawn(int32_t const playerNum, int32_t const spawnIndex)
{
    DukePlayer_t *const ps = g_player[playerNum].ps;
    playerspawn_t const &spawn = g_playerSpawnPoints[spawnIndex];

    ps->pos = spawn.xyz;
    ps->opos = spawn.xyz;
    ps->bobpos.x = spawn.x;
    ps->bobpos.y = spawn.y;
    ps->q16ang = ps->oq16ang = fix16_from_int(spawn.ang);
    ps->cursectnum = spawn.sect;

    spritetype *const s = &sprite[ps->i];
    vec3_t const spritePos = { spawn.x, spawn.y, spawn.z + PHEIGHT };
    setsprite(ps->i, &spritePos);
    s->ang = spawn.ang;
    actor[ps->i].bpos = spritePos;
}

static void DukeMatch_SpreadStartPositions(void)
{
    int32_t usable = 0;
    for (int32_t i = 0; i < g_playerSpawnCnt; ++i)
        usable += s_spawnUsed[i];

    if (usable <= 1)
        return;

    // Shuffled spawn order, then each player takes the free spot farthest from those placed already.
    uint8_t used[MAXPLAYERS] = {};
    int32_t placed[MAXPLAYERS];
    int32_t placedCount = 0;

    for (int32_t TRAVERSE_CONNECT(playerNum))
    {
        if (!DukeMatch_PlayerValid(playerNum))
            continue;

        int32_t best = -1, bestDist = -1;
        int32_t const start = DukeBot_RandRange(g_playerSpawnCnt);

        for (int32_t k = 0; k < g_playerSpawnCnt; ++k)
        {
            int32_t const i = (start + k) % g_playerSpawnCnt;
            if (!s_spawnUsed[i] || (used[i] && placedCount < usable))
                continue;

            int32_t nearest = INT32_MAX;
            for (int32_t p = 0; p < placedCount; ++p)
            {
                playerspawn_t const &other = g_playerSpawnPoints[placed[p]];
                nearest = min(nearest, FindDistance2D(other.x - g_playerSpawnPoints[i].x, other.y - g_playerSpawnPoints[i].y));
            }

            if (nearest > bestDist)
            {
                bestDist = nearest;
                best = i;
            }
        }

        if (best < 0)
            continue;

        used[best] = 1;
        placed[placedCount++] = best;
        DukeMatch_PlaceAtSpawn(playerNum, best);
    }
}

//////////////////////////////////////////////////////////////////////////////
// Starting, ticking and level changes
//////////////////////////////////////////////////////////////////////////////

static int32_t s_cmdStartPending;
static dukematch_options_t s_cmdOptions = { 1, 3, 1, DM_TYPE_NORMAL, -1, DM_MAP(3, 9) };
static int32_t s_cmdView = -1;
static int32_t s_cmdSpeed = 1;
static int32_t s_lastStatusSecond;

int32_t DukeMatch_LevelExists(int32_t const levelNum)
{
    if ((unsigned)levelNum >= MAXVOLUMES * MAXLEVELS || g_mapInfo[levelNum].filename == nullptr || g_mapInfo[levelNum].name == nullptr)
        return 0;

    buildvfs_kfd const file = kopen4loadfrommod(g_mapInfo[levelNum].filename, 0);
    if (file == buildvfs_kfd_invalid)
        return 0;

    kclose(file);
    return 1;
}

// An add-on puts its own maps in the place of some of the main game's.
static int32_t DukeMatch_MainGameLevel(int32_t const levelNum)
{
    int32_t const volumeNum = levelNum / MAXLEVELS;
    if (g_addonNum == ADDON_NWINTER && volumeNum == 1)
        return 0;  // (under the same file names)

    char filename[16];
    Bsnprintf(filename, sizeof(filename), "E%dL%d.map", volumeNum + 1, levelNum % MAXLEVELS + 1);
    char const *const name = g_mapInfo[levelNum].filename;
    return g_addonNum == ADDON_NONE || (name != nullptr && Bstrcasecmp(name[0] == '/' ? name + 1 : name, filename) == 0);
}

// The maps of the rotation that this copy of the game has, the main game's before the loaded add-on's; every
// map if it has none of them.
int32_t DukeMatch_Rotation(int16_t *const levels, int32_t const maxLevels)
{
    int16_t const *list = nullptr;
    int32_t listCount = 0;
    switch (g_addonNum)
    {
        case ADDON_DUKEDC:    list = s_dukeMatchLevelsDC;   listCount = ARRAY_SIZE(s_dukeMatchLevelsDC); break;
        case ADDON_NWINTER:   list = s_dukeMatchLevelsNW;   listCount = ARRAY_SIZE(s_dukeMatchLevelsNW); break;
        case ADDON_CARIBBEAN: list = s_dukeMatchLevelsVaca; listCount = ARRAY_SIZE(s_dukeMatchLevelsVaca); break;
    }

    int32_t count = 0;
    for (int32_t const level : s_dukeMatchLevels)
        if (count < maxLevels && DukeMatch_MainGameLevel(level) && DukeMatch_LevelExists(level))
            levels[count++] = level;

    for (int32_t i = 0; i < listCount && count < maxLevels; ++i)
        if (DukeMatch_LevelExists(list[i]))
            levels[count++] = list[i];

    for (int32_t i = 0; count == 0 && i < MAXVOLUMES * MAXLEVELS; ++i)
        for (; i < MAXVOLUMES * MAXLEVELS && count < maxLevels; ++i)
            if (DukeMatch_LevelExists(i))
                levels[count++] = i;

    return count;
}

static int32_t DukeMatch_ValidLevel(int32_t const levelNum)
{
    if (DukeMatch_LevelExists(levelNum))
        return levelNum;

    int16_t levels[MAXLEVELS];
    return DukeMatch_Rotation(levels, ARRAY_SIZE(levels)) > 0 ? levels[0] : 0;
}

static int32_t DukeMatch_NextLevel(int32_t const levelNum)
{
    int16_t levels[MAXLEVELS];
    int32_t const count = DukeMatch_Rotation(levels, ARRAY_SIZE(levels));
    for (int32_t i = 0; i < count; ++i)
        if (levels[i] == levelNum)
            return levels[(i + 1) % count];

    return count > 0 ? levels[0] : levelNum;
}

// What makes a bot slot a bot: the level start copies player 1 into every slot, so this runs after it too.
static void DukeMatch_SetupBotPlayer(int32_t const playerNum)
{
    DukePlayer_t *const ps = g_player[playerNum].ps;
    if (ps == nullptr)
        return;

    ps->team         = g_player[playerNum].pteam;
    ps->palookup     = g_player[playerNum].pcolor;
    ps->weaponswitch = 3;
    ps->auto_aim     = 1;
    ps->aim_mode     = 1;
}

static void DukeMatch_SetupBotSlot(int32_t const playerNum)
{
    G_MaybeAllocPlayer(playerNum);

    playerdata_t *const pd = &g_player[playerNum];
    pd->pcolor = DukeMatch_BotColor(playerNum);
    pd->pteam = playerNum & 1;
    Bmemset(pd->frags, 0, sizeof(pd->frags));
    Bsnprintf(pd->user_name, sizeof(pd->user_name), "Duke Bot %d", playerNum - DUKEMATCH_FIRST_BOT + 1);

    DukeMatch_SetupBotPlayer(playerNum);
    DukeBot_ResetState(playerNum);
}

// samePlayers: with the players who are in the game now, as after the last map.
void DukeMatch_StartMatch(dukematch_options_t options, int32_t const samePlayers)
{
    if (samePlayers)
        options.humans = DukeMatch_HumanCount();
    options.humans = clamp<int32_t>(options.humans, 1, DUKEMATCH_FIRST_BOT);
    options.bots = clamp<int32_t>(options.bots, 0, DUKEMATCH_MAX_BOTS);
    if (options.humans == 1 && options.bots == 0)
        options.bots = 1;  // a DukeMatch needs somebody to frag
    options.type = clamp<int32_t>(options.type, DM_TYPE_NORMAL, DM_TYPE_SURVIVOR);
    options.limit = options.limit < 0 ? DukeMatch_LimitDefault(options.type) : options.limit;
    options.botSkill = clamp<int32_t>(options.botSkill, 0, 3);
    options.level = DukeMatch_ValidLevel(options.level);

    Survival_EndForMenu("a Duke Match");
    if (!g_redSplitDukeMatchMode)
        DukeMatch_SaveRules();

    g_dukeMatchOptions = options;
    g_redSplitDukeMatchMode = 1;

    Bmemset(s_botSkill, 0, sizeof(s_botSkill));
    Bmemset(s_statShots, 0, sizeof(s_statShots));
    Bmemset(s_statHits, 0, sizeof(s_statHits));
    Bmemset(s_statQuickHits, 0, sizeof(s_statQuickHits));
    Bmemset(s_statEngagedTics, 0, sizeof(s_statEngagedTics));

    boardfilename[0] = 0;
    currentboardfilename[0] = 0;
    ud.m_volume_number = options.level / MAXLEVELS;
    ud.m_level_number = options.level % MAXLEVELS;
    // Bot skill is separate: the game skill only decides which items a map places, keep it fixed.
    ud.m_player_skill = 2;
    ud.m_coop = 0;
    ud.m_marker = 1;
    ud.m_noexits = 1;
    ud.m_respawn_monsters = 0;
    ud.m_monsters_off = ud.monsters_off = 1;
    ud.m_respawn_items = 1;
    ud.m_respawn_inventory = 1;
    ud.overhead_on = ud.last_overhead = 0;
    // The cheats of a campaign don't come along: they would be the bots' too, and nobody could die.
    ud.god = ud.noclip = ud.cashman = 0;

    if (!samePlayers)
    {
        G_SetConfiguredSplitScreenPlayerCount(options.humans);
        G_SetActiveSplitScreenPlayerCount(options.humans);
    }

    for (int32_t i = 0; i < options.bots; ++i)
        DukeMatch_SetupBotSlot(DUKEMATCH_FIRST_BOT + i);

    OSD_Printf("DM: starting DukeMatch: %d human(s), %d bot(s), bot skill %d, type %d, limit %d, level E%dL%d\n",
               options.humans, options.bots, options.botSkill, options.type, options.limit, options.level / MAXLEVELS + 1,
               options.level % MAXLEVELS + 1);

    M_ResetReplayCampaignProgress();
    G_NewGame_EnterLevel();
}

void DukeMatch_OnLevelEntered(void)
{
    s_matchTics = 0;
    s_matchOver = 0;
    s_matchOverTics = 0;
    s_matchWinner = -1;
    s_pendingNextMap = 0;
    s_lastStatusSecond = 0;
    Bmemset(s_scoreboardHeld, 0, sizeof(s_scoreboardHeld));
    Bmemset(s_humanFireWasDown, 0, sizeof(s_humanFireWasDown));
    Bmemset(s_deaths, 0, sizeof(s_deaths));
    Bmemset(s_deadTics, 0, sizeof(s_deadTics));
    Bmemset(s_wantsRespawn, 0, sizeof(s_wantsRespawn));
    Bmemset(s_botFireTics, 0, sizeof(s_botFireTics));
    Bmemset(s_botStuckEvents, 0, sizeof(s_botStuckEvents));

    for (int32_t i = 0; i < MAXPLAYERS; ++i)
        s_lives[i] = g_redSplitDukeMatchType == DM_TYPE_SURVIVOR ? max<int32_t>(g_redSplitDukeMatchLimit, 1) : 0;

    DukeBot_ResetAll();

    if (!g_redSplitDukeMatchMode)
        return;

    g_redSplitDukeMatchLevel = ud.volume_number * MAXLEVELS + ud.level_number;
    Nav_BuildLevelData();
    DukeMatch_ChooseSpawnPoints();
    DukeMatch_SpreadStartPositions();

    for (int32_t TRAVERSE_CONNECT(i))
        if (DukeMatch_IsBot(i))
            DukeMatch_SetupBotPlayer(i);

    DMLOG(1, "level E%dL%d entered: %d humans, %d bots, type %d, limit %d\n", ud.volume_number + 1, ud.level_number + 1,
          DukeMatch_HumanCount(), DukeMatch_BotCount(), g_redSplitDukeMatchType, g_redSplitDukeMatchLimit);
}

static void DukeMatch_LogStatus(void)
{
    // Bot AI cost: average per bot per tic, from the nanosecond timer.
    double const thinkUs = s_botThinkCalls > 0 ? (double)s_botThinkNanos * 1000000.0 / (double)timerGetNanoTickRate() / s_botThinkCalls : 0.0;
    OSD_Printf("DM: status t=%ds fps=%.0f players=%d bots=%d sprites=%d ai=%.0fus/bot/tic\n", s_matchTics / REALGAMETICSPERSEC,
               (double)g_frameRate, DukeMatch_HumanCount() + DukeMatch_BotCount(), DukeMatch_BotCount(), Numsprites, thinkUs);
    s_botThinkNanos = 0;
    s_botThinkCalls = 0;

    OSD_Printf("DM:   sound: voices=%d peak=%d/%d full=%dtics\n", FX_SoundsPlaying(), s_soundVoicesPeak, ud.config.NumVoices, s_soundFullTics);
    s_soundVoicesPeak = s_soundFullTics = 0;

    // Aim by bot skill, over the whole match: hit% of bullets and pellets, the share of hits that
    // came within a second of spotting the target, and frags and deaths per minute of play.
    for (int32_t skill = 0; skill < 4; ++skill)
    {
        int32_t bots = 0, shots = 0, hits = 0, quick = 0, engaged = 0, frags = 0, deaths = 0;
        for (int32_t TRAVERSE_CONNECT(i))
            if (DukeMatch_IsBot(i) || g_dukeMatchBotPlay)
                if (DukeBot_Skill(i) == skill)
                {
                    ++bots;
                    shots += s_statShots[i];
                    hits += s_statHits[i];
                    quick += s_statQuickHits[i];
                    engaged += s_statEngagedTics[i];
                    frags += DukeMatch_GetScore(i);
                    deaths += DukeMatch_GetDeaths(i);
                }
        if (bots == 0)
            continue;
        double const minutes = max(1, s_matchTics) / (60.0 * REALGAMETICSPERSEC) * bots;
        OSD_Printf("DM:   skill %d: bots=%d shots=%d hits=%d (%.0f%%) quick=%.0f%% engaged=%.0f%% frags/min=%.2f deaths/min=%.2f\n",
                   skill, bots, shots, hits, shots ? 100.0 * hits / shots : 0.0, hits ? 100.0 * quick / hits : 0.0,
                   100.0 * engaged / max(1.0, minutes * 60.0 * REALGAMETICSPERSEC), frags / minutes, deaths / minutes);
    }

    if (g_dukeMatchLog >= 2)
    {
        // The most common sprites (tile/statnum), to spot sprites that pile up during a match.
        static uint16_t counts[MAXTILES];
        static uint8_t stats[MAXTILES];
        Bmemset(counts, 0, sizeof(counts));
        for (int32_t s = 0; s < MAXSPRITES; ++s)
            if (sprite[s].statnum != MAXSTATUS && (unsigned)sprite[s].picnum < MAXTILES)
            {
                ++counts[sprite[s].picnum];
                stats[sprite[s].picnum] = (uint8_t)sprite[s].statnum;
            }
        char line[256];
        int32_t len = Bsnprintf(line, sizeof(line), "DM:   top sprites:");
        for (int32_t n = 0; n < 8 && len < (int32_t)sizeof(line) - 24; ++n)
        {
            int32_t best = -1;
            for (int32_t t = 0; t < MAXTILES; ++t)
                if (counts[t] > 0 && (best < 0 || counts[t] > counts[best]))
                    best = t;
            if (best < 0)
                break;
            len += Bsnprintf(line + len, sizeof(line) - len, " %d/s%d=%d", best, stats[best], counts[best]);
            counts[best] = 0;
        }
        OSD_Printf("%s\n", line);
    }

    for (int32_t TRAVERSE_CONNECT(i))
    {
        DukePlayer_t const *const ps = g_player[i].ps;
        if (ps == nullptr || (unsigned)ps->i >= MAXSPRITES)
            continue;

        DukeBotState_t const &b = s_bot[i];
        OSD_Printf("DM:   %-12s %s hp=%3d wpn=%2d score=%3d deaths=%3d sect=%4d goal=%d/%d tgt=%d fire=%d stuck=%d size=%d\n",
                   DukeMatch_PlayerName(i), DukeMatch_IsBot(i) ? "bot" : "hum", (int32_t)sprite[ps->i].extra, ps->curr_weapon,
                   DukeMatch_GetScore(i), DukeMatch_GetDeaths(i), ps->cursectnum, b.goalKind, b.goalSect, b.target,
                   s_botFireTics[i], s_botStuckEvents[i], (int32_t)sprite[ps->i].yrepeat);
        if (g_dukeMatchLog >= 3)
        {
            input_t const &in = s_lastBotInput[i];
            OSD_Printf("DM:     gm=%x pos=%d,%d,%d ang=%d in: fvel=%d svel=%d avel=%d bits=%x step=%d/%d act=%d\n", ps->gm,
                       ps->pos.x, ps->pos.y, ps->pos.z, fix16_to_int(ps->q16ang), in.fvel, in.svel, fix16_to_int(in.q16avel),
                       in.bits, b.stepSect, b.stepWall, b.stepAction);
        }
    }
}

// Open brings a dead player back, two seconds after dying at the earliest and with a new press. The
// game's scripts look at the button (ifhitspace), so it is kept from them until then.
static void DukeMatch_UpdateRespawn(int32_t const playerNum)
{
    input_t *const in = &g_player[playerNum].input;

    if (sprite[g_player[playerNum].ps->i].extra > 0 || DukeMatch_PlayerFrozen(playerNum))
    {
        s_deadTics[playerNum] = 0;
        s_openWasDown[playerNum] = 1;
        s_wantsRespawn[playerNum] = 0;
        return;
    }

    int32_t const down = (in->bits & BIT(SK_OPEN)) != 0;
    if (++s_deadTics[playerNum] > REALGAMETICSPERSEC * 2 && down && !s_openWasDown[playerNum])
        s_wantsRespawn[playerNum] = 1;
    s_openWasDown[playerNum] = down;

    if (s_wantsRespawn[playerNum] && DukeMatch_CanRespawn(playerNum))
        in->bits |= BIT(SK_OPEN);
    else
        in->bits &= ~BIT(SK_OPEN);
}

void DukeMatch_Tick(void)
{
    if (!g_redSplitDukeMatchMode || ud.pause_on)
        return;

    if (!s_matchOver)
    {
        ++s_matchTics;

        for (int32_t TRAVERSE_CONNECT(i))
            if (DukeMatch_PlayerValid(i))
                DukeMatch_UpdateRespawn(i);

        if (g_redSplitDukeMatchType == DM_TYPE_TIMELIMIT && g_redSplitDukeMatchLimit > 0
            && s_matchTics >= g_redSplitDukeMatchLimit * 60 * REALGAMETICSPERSEC)
            DukeMatch_EndMatch("time limit");

        if (g_redSplitDukeMatchType == DM_TYPE_SURVIVOR && g_redSplitDukeMatchLimit > 0)
        {
            int32_t standing = 0;
            for (int32_t TRAVERSE_CONNECT(i))
                if (!DukeMatch_IsEliminated(i))
                    ++standing;
            if (standing <= 1)
                DukeMatch_EndMatch("last one standing");
        }

        if (g_dukeMatchLog)
        {
            int32_t const voices = FX_SoundsPlaying();
            s_soundVoicesPeak = max(s_soundVoicesPeak, voices);
            if (voices >= ud.config.NumVoices)
                ++s_soundFullTics;
        }

        if (g_dukeMatchLog && g_dukeMatchStatusSeconds > 0 && s_matchTics / REALGAMETICSPERSEC >= s_lastStatusSecond + g_dukeMatchStatusSeconds)
        {
            s_lastStatusSecond = s_matchTics / REALGAMETICSPERSEC;
            DukeMatch_LogStatus();
        }
        return;
    }

    ++s_matchOverTics;

    // The scoreboard shows the winner: take the quote off the views when it comes up.
    if (s_matchOverTics == REALGAMETICSPERSEC)
        for (int32_t TRAVERSE_CONNECT(i))
            if (g_player[i].ps != nullptr && g_player[i].ps->ftq == QUOTE_RESERVED4)
                g_player[i].ps->fta = 0;

    // Everybody freezes while the scores are up; humans can skip with fire/jump/use after a moment.
    int32_t skip = 0;
    for (int32_t TRAVERSE_CONNECT(i))
    {
        input_t *const in = &g_player[i].input;

        if (!DukeMatch_IsBot(i))
        {
            int32_t const down = (in->bits & (BIT(SK_FIRE) | BIT(SK_JUMP) | BIT(SK_OPEN))) != 0;
            if (down && !s_humanFireWasDown[i] && s_matchOverTics > REALGAMETICSPERSEC * 3)
                skip = 1;
            s_humanFireWasDown[i] = down;
        }

        *in = {};
    }

    if (skip || s_matchOverTics > REALGAMETICSPERSEC * 12)
        s_pendingNextMap = 1;
}

// A human joins in the middle of a match: a new player, without the frags of whoever played there.
void DukeMatch_OnHumanJoined(int32_t const playerNum)
{
    if (!g_redSplitDukeMatchMode || (unsigned)playerNum >= MAXPLAYERS)
        return;

    Bmemset(g_player[playerNum].frags, 0, sizeof(g_player[playerNum].frags));
    for (int32_t i = 0; i < MAXPLAYERS; ++i)
        g_player[i].frags[playerNum] = 0;
    s_deaths[playerNum] = 0;

    // Survivor: s_lives keeps what whoever played there had left (all of them if nobody did), so that leaving and coming
    // back gives no new lives. Someone who was out comes back with the last one.
    if (g_redSplitDukeMatchType == DM_TYPE_SURVIVOR)
        s_lives[playerNum] = max<int32_t>(s_lives[playerNum], 1);
    s_statShots[playerNum] = s_statHits[playerNum] = s_statQuickHits[playerNum] = s_statEngagedTics[playerNum] = 0;
    s_deadTics[playerNum] = 0;
    s_wantsRespawn[playerNum] = 0;
    DukeBot_ResetState(playerNum);
    g_redSplitDukeMatchHumanPlayers = DukeMatch_HumanCount();

    DMLOG(1, "%s joins, %d humans now\n", DukeMatch_PlayerName(playerNum), DukeMatch_HumanCount());
}

void DukeMatch_OnHumanLeft(int32_t const playerNum)
{
    if (!g_redSplitDukeMatchMode || (unsigned)playerNum >= MAXPLAYERS)
        return;

    s_scoreboardHeld[playerNum] = 0;
    g_redSplitDukeMatchHumanPlayers = DukeMatch_HumanCount();

    DMLOG(1, "%s leaves, %d humans now\n", DukeMatch_PlayerName(playerNum), DukeMatch_HumanCount());
}

//////////////////////////////////////////////////////////////////////////////
// Scoreboard
//////////////////////////////////////////////////////////////////////////////

static char const *DukeMatch_LevelName(int32_t const levelNum)
{
    return (unsigned)levelNum < MAXVOLUMES * MAXLEVELS && g_mapInfo[levelNum].name != nullptr ? g_mapInfo[levelNum].name : "DukeMatch";
}

void DukeMatch_DrawScoreboard(void)
{
    if (!DukeMatch_ScoreboardVisible())
        return;

    int32_t order[MAXPLAYERS];
    int32_t const count = DukeMatch_SortedPlayers(order);
    int32_t const survivor = g_redSplitDukeMatchType == DM_TYPE_SURVIVOR && g_redSplitDukeMatchLimit > 0;
    int32_t const orient = 2 + 8 + 16;  // without the scale of the status bar

    // Darken the game behind the table.
    videoFadeToBlack(1);
    int32_t const top = count > 10 ? 14 : 34;

    char text[96];
    if (s_matchOver)
    {
        if (s_matchWinner >= 0)
            Bsnprintf(text, sizeof(text), "%s wins!", DukeMatch_PlayerName(s_matchWinner));
        else
            Bsnprintf(text, sizeof(text), "Draw!");
    }
    else
        Bsnprintf(text, sizeof(text), "DukeMatch");
    gametext_center(top + 4, text);
    gametext_center(top + 14, DukeMatch_LevelName(g_redSplitDukeMatchLevel));

    int32_t const headerY = top + 28;
    minitext(52, headerY, "Name", 8, orient);
    minitext(170, headerY, "Score", 8, orient);
    minitext(206, headerY, "Deaths", 8, orient);
    if (survivor)
        minitext(246, headerY, "Lives", 8, orient);

    int32_t y = headerY + 9;
    for (int32_t i = 0; i < count; ++i, y += 9)
    {
        int32_t const p = order[i];
        int32_t pal = g_player[p].ps != nullptr ? g_player[p].ps->palookup : 0;

        // The dark suits (red, grey, green, blue) would make names that can't be read: the brighter ones.
        switch (pal)
        {
        case 10: pal = 2; break;
        case 13: pal = 12; break;
        case 14: pal = 11; break;
        case 16: pal = 9; break;
        }

        Bsnprintf(text, sizeof(text), "%d. %s", DukeMatch_GetRank(p, nullptr), DukeMatch_PlayerName(p));
        minitext(52, y, text, pal, orient);

        Bsnprintf(text, sizeof(text), "%d", DukeMatch_GetScore(p));
        minitext(170, y, text, 2, orient);

        Bsnprintf(text, sizeof(text), "%d", DukeMatch_GetDeaths(p));
        minitext(206, y, text, 2, orient);

        if (survivor)
        {
            Bsnprintf(text, sizeof(text), DukeMatch_IsEliminated(p) ? "Out" : "%d", s_lives[p]);
            minitext(246, y, text, DukeMatch_IsEliminated(p) ? 2 : 0, orient);
        }
    }

    if (s_matchOver)
    {
        Bsnprintf(text, sizeof(text), "Next: %s", DukeMatch_LevelName(s_nextLevel));
        minitext(52, y + 4, text, 0, orient);
        if (s_matchOverTics > REALGAMETICSPERSEC * 3)
            minitext(206, y + 4, "Fire to continue", 0, orient);
    }
    else if (g_redSplitDukeMatchType == DM_TYPE_TIMELIMIT && g_redSplitDukeMatchLimit > 0)
    {
        int32_t const left = DukeMatch_TimeLeftSeconds();
        Bsnprintf(text, sizeof(text), "Time left %d:%02d", left / 60, left % 60);
        minitext(52, y + 4, text, 0, orient);
    }
    else if (g_redSplitDukeMatchType == DM_TYPE_FRAGLIMIT && g_redSplitDukeMatchLimit > 0)
    {
        Bsnprintf(text, sizeof(text), "Score limit %d", g_redSplitDukeMatchLimit);
        minitext(52, y + 4, text, 0, orient);
    }
}

//////////////////////////////////////////////////////////////////////////////
// Command line, console and test harness
//////////////////////////////////////////////////////////////////////////////

// A map as in E3L9, or its number (episode * MAXLEVELS + level, both from 0); -1: not a map.
int32_t DukeMatch_ParseLevel(char const *const text)
{
    int32_t volume = 0, level = 0;
    if ((text[0] == 'e' || text[0] == 'E') && (Bsscanf(text + 1, "%dL%d", &volume, &level) == 2 || Bsscanf(text + 1, "%dl%d", &volume, &level) == 2)
        && volume >= 1 && volume <= MAXVOLUMES && level >= 1 && level <= MAXLEVELS)
        return DM_MAP(volume, level);

    return isdigit((unsigned char)text[0]) ? Batol(text) : -1;
}

// Options as text, in the order humans, bots, level, skill, type, limit.
static void DukeMatch_SetOption(dukematch_options_t *const options, int32_t const index, char const *const text)
{
    switch (index)
    {
        case 0: options->humans   = Batol(text); break;
        case 1: options->bots     = Batol(text); break;
        case 2: options->level    = DukeMatch_ParseLevel(text); break;
        case 3: options->botSkill = Batol(text); break;
        case 4: options->type     = Batol(text); break;
        case 5: options->limit    = Batol(text); break;
    }
}

// -dukematch humans,bots,level,skill,type,limit   start a DukeMatch right away, e.g. 2,3,E1L1,1,2,20
//                                                (all optional; type 0 normal, 1 time limit in
//                                                minutes, 2 kill count, 3 survivor with lives)
// -dmlog [level]                                 log DukeMatch events to the console/log file, with
//                                                hit rates per bot skill every 10 s; 2 adds bot
//                                                decisions and the most common sprites, 3 bot input
// -dmbotplay                                     the bot AI also plays the human slots (soak test)
// -dmspeed <n>                                   n game tics for each one of the clock (soak test)
int32_t DukeMatch_ParseCommandLineArg(char const *const arg, int32_t const argc, char const *const *const argv, int32_t *const index)
{
    auto nextValue = [&](void) -> char const * {
        if (*index + 1 < argc && argv[*index + 1][0] != '-')
            return argv[++*index];
        return nullptr;
    };

    if (!Bstrcasecmp(arg, "dukematch"))
    {
        s_cmdStartPending = 1;
        g_noLogo = 1;
        char const *p = nextValue();
        for (int32_t i = 0; p != nullptr && i < 6; ++i)
        {
            char const *const comma = Bstrchr(p, ',');
            if (*p != '\0' && p != comma)
                DukeMatch_SetOption(&s_cmdOptions, i, p);
            p = comma != nullptr ? comma + 1 : nullptr;
        }
    }
    else if (!Bstrcasecmp(arg, "dmlog"))
    {
        char const *const value = nextValue();
        g_dukeMatchLog = value ? max<int32_t>(1, Batol(value)) : 1;
    }
    else if (!Bstrcasecmp(arg, "dmbotplay"))
        g_dukeMatchBotPlay = 1;
    else if (!Bstrcasecmp(arg, "dmspeed"))
    {
        char const *const value = nextValue();
        s_cmdSpeed = value ? clamp<int32_t>(Batol(value), 1, 50) : 1;
    }
    else
        return 0;

    ++*index;
    return 1;
}

int32_t DukeMatch_ConsumeCommandLineStart(void)
{
    if (!s_cmdStartPending)
        return 0;

    s_cmdStartPending = 0;
    DukeMatch_StartMatch(s_cmdOptions);
    return 1;
}

void DukeMatch_MainLoopUpdate(void)
{
    if (!g_redSplitDukeMatchMode)
        return;

    if (s_pendingNextMap)
    {
        s_pendingNextMap = 0;
        dukematch_options_t options = g_dukeMatchOptions;
        options.level = s_nextLevel;
        DMLOG(1, "next map: %s\n", DukeMatch_LevelName(options.level));
        DukeMatch_StartMatch(options, 1);
        return;
    }

    DukeMatch_UpdateScoreboardHeld();

    // Test aid (-dmspeed): the tics of the clock since the last time, once more for every step of speed.
    static int32_t lastTic;
    if (s_cmdSpeed > 1)
        for (int32_t i = (g_moveThingsCount - lastTic) * (s_cmdSpeed - 1);
             i > 0 && i < 1000 && !s_pendingNextMap && ready2send && (g_player[myconnectindex].ps->gm & (MODE_GAME | MODE_MENU)) == MODE_GAME; --i)
            G_DoMoveThings();
    lastTic = g_moveThingsCount;
}

// Test aid (dm_view): watch another player (a bot) in the full-screen view.
int32_t DukeMatch_ViewPlayer(void)
{
    return s_cmdView >= 0 && !G_HaveSplitScreen() && DukeMatch_PlayerValid(s_cmdView) ? s_cmdView : myconnectindex;
}

static int osdcmd_dm_status(osdcmdptr_t UNUSED(parm))
{
    UNREFERENCED_CONST_PARAMETER(parm);

    if (!g_redSplitDukeMatchMode)
    {
        OSD_Printf("Not in a DukeMatch.\n");
        return OSDCMD_OK;
    }

    DukeMatch_LogStatus();
    return OSDCMD_OK;
}

static int osdcmd_dm_start(osdcmdptr_t parm)
{
    dukematch_options_t options = { 1, 3, 1, DM_TYPE_NORMAL, -1, DM_MAP(3, 9) };
    for (int32_t i = 0; i < parm->numparms; ++i)
        DukeMatch_SetOption(&options, i, parm->parms[i]);

    DukeMatch_StartMatch(options);
    return OSDCMD_OK;
}

static int osdcmd_dm_humans(osdcmdptr_t parm)
{
    if (parm->numparms != 1 || !g_redSplitDukeMatchMode)
        return OSDCMD_SHOWHELP;

    int32_t const wanted = clamp<int32_t>(Batol(parm->parms[0]), 1, DUKEMATCH_FIRST_BOT);
    for (int32_t i = 1; i < DUKEMATCH_FIRST_BOT && DukeMatch_HumanCount() < wanted; ++i)
        if (!G_IsSplitScreenPlayerActive(i))
            G_AddSplitScreenPlayer(i);
    for (int32_t i = DUKEMATCH_FIRST_BOT - 1; i > 0 && DukeMatch_HumanCount() > wanted; --i)
        if (G_IsSplitScreenPlayerActive(i))
            G_DisconnectSplitScreenPlayer(i);

    OSD_Printf("Humans: %d, bots: %d\n", DukeMatch_HumanCount(), DukeMatch_BotCount());
    return OSDCMD_OK;
}

// Test aid: bots of different skills in one match.
static int osdcmd_dm_botskill(osdcmdptr_t parm)
{
    if (parm->numparms == 1 && !Bstrcasecmp(parm->parms[0], "mix"))
    {
        // Every skill in one match, to compare them against the same opponents.
        int32_t n = 0;
        for (int32_t TRAVERSE_CONNECT(i))
            if (DukeMatch_IsBot(i) || g_dukeMatchBotPlay)
                s_botSkill[i] = (n++ % 4) + 1;
    }
    else if (parm->numparms == 2 && DukeMatch_PlayerValid(Batol(parm->parms[0])))
        s_botSkill[Batol(parm->parms[0])] = clamp<int32_t>(Batol(parm->parms[1]), 0, 3) + 1;
    else
        return OSDCMD_SHOWHELP;

    for (int32_t TRAVERSE_CONNECT(i))
        if (s_botSkill[i] > 0)
            OSD_Printf("DM: %s plays at skill %d\n", DukeMatch_PlayerName(i), s_botSkill[i] - 1);
    return OSDCMD_OK;
}

// Test aid: a hit of the shrinker, the freezer or the expander on a player, as if the shooter had fired it.
static int osdcmd_dm_shrink(osdcmdptr_t parm)
{
    if (parm->numparms < 2)
        return OSDCMD_SHOWHELP;

    int32_t const victim = Batol(parm->parms[0]);
    int32_t const shooter = Batol(parm->parms[1]);
    if (!g_redSplitDukeMatchMode || !DukeMatch_PlayerValid(victim) || !DukeMatch_PlayerValid(shooter) || victim == shooter)
        return OSDCMD_OK;

    int32_t const victimSprite = g_player[victim].ps->i;
    spritetype const *const v = &sprite[victimSprite];
    char const *const kind = parm->numparms > 2 ? parm->parms[2] : "shrink";
    int32_t const tile = !Bstrcasecmp(kind, "freeze") ? FREEZEBLAST : !Bstrcasecmp(kind, "grow") ? GROWSPARK : SHRINKSPARK;
    int32_t const spark = A_InsertSprite(v->sectnum, v->x, v->y, v->z, tile, -16, 28, 28, v->ang, 0, 0,
                                         g_player[shooter].ps->i, STAT_MISC);
    // The pending hit starts at -1. The shrinker's hit does no damage; ice and the expander need a deadly one.
    if (tile == SHRINKSPARK)
    {
        sprite[spark].extra = 1;
        A_DamageObject(victimSprite, spark);
    }
    else
    {
        actor[victimSprite].htpicnum = tile;
        actor[victimSprite].htowner = g_player[shooter].ps->i;
        actor[victimSprite].htextra = 250;
    }
    A_DeleteSprite(spark);

    OSD_Printf("DM: %s hits %s (%s)\n", DukeMatch_PlayerName(shooter), DukeMatch_PlayerName(victim), kind);
    return OSDCMD_OK;
}

// Test aid for the out-of-ammo weapon switch: dm_ammo 0 all 0 2 20 3 30 empties everything but the
// knee, then gives the shotgun 20 and the SMG 30 (slot numbers as in dm_status's wpn=).
static int osdcmd_dm_ammo(osdcmdptr_t parm)
{
    if (parm->numparms < 3 || !(parm->numparms & 1))
        return OSDCMD_SHOWHELP;

    int32_t const playerNum = Batol(parm->parms[0]);
    if (!g_redSplitDukeMatchMode || !DukeMatch_PlayerValid(playerNum))
        return OSDCMD_OK;

    DukePlayer_t *const ps = g_player[playerNum].ps;
    for (int32_t i = 1; i + 1 < parm->numparms; i += 2)
    {
        int32_t const all = !Bstrcasecmp(parm->parms[i], "all");
        int32_t const weaponNum = all ? 1 : Batol(parm->parms[i]);
        int32_t const lastWeapon = all ? MAX_WEAPONS - 1 : weaponNum;
        for (int32_t w = weaponNum; w <= lastWeapon && (unsigned)w < MAX_WEAPONS; ++w)
            ps->ammo_amount[w] = clamp(Batol(parm->parms[i + 1]), 0, ps->max_ammo_amount[w]);
    }

    OSD_Printf("DM: %s ammo now", DukeMatch_PlayerName(playerNum));
    for (int32_t w = 0; w < MAX_WEAPONS; ++w)
        OSD_Printf(" %d", ps->ammo_amount[w]);
    OSD_Printf(" (curr %d)\n", ps->curr_weapon);
    return OSDCMD_OK;
}

static int osdcmd_dm_view(osdcmdptr_t parm)
{
    s_cmdView = parm->numparms > 0 ? Batol(parm->parms[0]) : -1;
    return OSDCMD_OK;
}

static int osdcmd_dm_log(osdcmdptr_t parm)
{
    if (parm->numparms != 1)
        return OSDCMD_SHOWHELP;

    g_dukeMatchLog = Batol(parm->parms[0]);
    return OSDCMD_OK;
}

static int osdcmd_dm_botplay(osdcmdptr_t parm)
{
    if (parm->numparms != 1)
        return OSDCMD_SHOWHELP;

    g_dukeMatchBotPlay = Batol(parm->parms[0]) != 0;
    return OSDCMD_OK;
}

static int osdcmd_dm_endmatch(osdcmdptr_t UNUSED(parm))
{
    UNREFERENCED_CONST_PARAMETER(parm);
    if (g_redSplitDukeMatchMode)
        DukeMatch_EndMatch("console");
    return OSDCMD_OK;
}

void DukeMatch_RegisterOsdCommands(void)
{
    OSD_RegisterFunction("dm_status", "dm_status: prints the DukeMatch players, scores and bot states", osdcmd_dm_status);
    OSD_RegisterFunction("dm_start", "dm_start [humans] [bots] [level, as in E3L9] [skill 0-3] [type 0-3] [limit]: starts a local DukeMatch", osdcmd_dm_start);
    OSD_RegisterFunction("dm_humans", "dm_humans <1-4>: joins or disconnects split-screen humans in the running match", osdcmd_dm_humans);
    OSD_RegisterFunction("dm_shrink", "dm_shrink <player> <shooter> [shrink|freeze|grow]: test aid, a hit on a player", osdcmd_dm_shrink);
    OSD_RegisterFunction("dm_ammo", "dm_ammo <player> <slot|all> <amount> [<slot> <amount>]...: test aid, sets a player's ammo", osdcmd_dm_ammo);
    OSD_RegisterFunction("dm_botskill", "dm_botskill mix | <player> <skill 0-3>: test aid, bots of different skills in one match", osdcmd_dm_botskill);
    OSD_RegisterFunction("dm_log", "dm_log <0-3>: logs match events, bot decisions, bot input", osdcmd_dm_log);
    OSD_RegisterFunction("dm_botplay", "dm_botplay <0|1>: the bot AI also plays the human slots", osdcmd_dm_botplay);
    OSD_RegisterFunction("dm_view", "dm_view [player]: watch another player in the full-screen view (no argument: back to yours)", osdcmd_dm_view);
    OSD_RegisterFunction("dm_endmatch", "dm_endmatch: ends the running DukeMatch now", osdcmd_dm_endmatch);
}

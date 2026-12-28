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

#include "splitscreen.h"
#include "survival.h"

#include "build.h"
#include "cmdline.h"
#include "duke3d.h"
#include "dukematch.h"
#include "game.h"
#include "input.h"
#include "mmulti.h"
#include "premap.h"

int32_t g_splitScreenActiveInput[4] = { SPLITSCREEN_INPUT_NONE, SPLITSCREEN_INPUT_NONE, SPLITSCREEN_INPUT_NONE, SPLITSCREEN_INPUT_NONE };
int32_t g_splitScreenStartedAlone = 1;

namespace
{
static constexpr int32_t MAX_LOCAL_SPLITSCREEN_PLAYERS = 4;
static int32_t g_splitScreenConfiguredPlayerCount = 0;
static int32_t g_splitScreenActivePlayerCount = 0;
static int32_t g_splitScreenActivePlayers[MAX_LOCAL_SPLITSCREEN_PLAYERS] = { 0, 1, 2, 3 };
// The input a player goes back to: not the active one while they have the keyboard because their pad is off,
// or while somebody else's choice passes over their pad in the Player Input menu.
static int32_t g_splitScreenOwnInput[MAX_LOCAL_SPLITSCREEN_PLAYERS] = { SPLITSCREEN_INPUT_NONE, SPLITSCREEN_INPUT_NONE, SPLITSCREEN_INPUT_NONE, SPLITSCREEN_INPUT_NONE };
static uint8_t g_playerAutomapMode[MAXPLAYERS];  // of players 2 to 4; player 1's is ud.overhead_on, which mods know

static int32_t G_GetRequestedFakeMultiplayerCount(void)
{
#ifdef SPLITSCREEN_MOD_HACKS
    if (g_fakeMultiMode > 1)
        return min<int32_t>(g_fakeMultiMode, MAX_LOCAL_SPLITSCREEN_PLAYERS);
#endif

    return 1;
}

static void G_EnsureSplitScreenPlayerCountsInitialized(void)
{
    if (g_splitScreenConfiguredPlayerCount > 0 && g_splitScreenActivePlayerCount > 0)
        return;

    int32_t const requestedPlayerCount = G_GetRequestedFakeMultiplayerCount();
    g_splitScreenConfiguredPlayerCount = clamp(requestedPlayerCount, 1, MAX_LOCAL_SPLITSCREEN_PLAYERS);
    g_splitScreenActivePlayerCount = clamp(requestedPlayerCount, 1, MAX_LOCAL_SPLITSCREEN_PLAYERS);

    for (int i = 0; i < MAX_LOCAL_SPLITSCREEN_PLAYERS; ++i)
        g_splitScreenActivePlayers[i] = i;
}

static int32_t G_GetHighestActiveSplitScreenPlayer(void)
{
    int32_t highestPlayer = 0;

    for (int viewIndex = 0; viewIndex < g_splitScreenActivePlayerCount; ++viewIndex)
        highestPlayer = max(highestPlayer, g_splitScreenActivePlayers[viewIndex]);

    return highestPlayer;
}

static int32_t G_SplitScreenInputsOverlap(int32_t inputA, int32_t inputB)
{
    inputA = G_NormalizeSplitScreenInput(inputA);
    inputB = G_NormalizeSplitScreenInput(inputB);

    if (inputA == SPLITSCREEN_INPUT_NONE || inputB == SPLITSCREEN_INPUT_NONE)
        return 0;

    if (G_SplitScreenInputHasKeyboardMouse(inputA) && G_SplitScreenInputHasKeyboardMouse(inputB))
        return 1;

    int32_t const gamepadA = G_GetSplitScreenInputGamepadIndex(inputA);
    int32_t const gamepadB = G_GetSplitScreenInputGamepadIndex(inputB);
    return gamepadA >= 0 && gamepadA == gamepadB;
}

static int32_t G_IsSplitScreenGamepadIndexConnected(int32_t const gamepadIndex)
{
    if ((unsigned)gamepadIndex >= (unsigned)MAXSPLITSCREENGAMEPADS || gamepadIndex >= joyGetConnectedGamepadCount())
        return 0;

    gamepadstate_t state {};
    return joyGetGamepadState(gamepadIndex, &state) == 0 && state.connected;
}

static bool G_IsInputUsedByActivePlayer(int32_t const input, int32_t const playerToSkip)
{
    for (int viewIndex = 0; viewIndex < g_splitScreenActivePlayerCount; ++viewIndex)
    {
        int32_t const playerNum = g_splitScreenActivePlayers[viewIndex];
        if (playerNum != playerToSkip && G_SplitScreenInputsOverlap(input, g_splitScreenActiveInput[playerNum]))
            return true;
    }

    return false;
}

static char const *G_GetSplitScreenInputName(int32_t const input)
{
    static char name[16];
    int32_t const gamepadIndex = G_GetSplitScreenInputGamepadIndex(input);
    if (gamepadIndex >= 0)
        Bsnprintf(name, sizeof(name), "Pad %d", gamepadIndex + 1);
    else
        Bstrcpy(name, G_SplitScreenInputHasKeyboardMouse(input) ? "KB/Mouse" : "nothing");
    return name;
}

static void G_SetActiveInput(int32_t const playerNum, int32_t const input, char const *const reason)
{
    g_splitScreenOwnInput[playerNum] = input;
    if (g_splitScreenActiveInput[playerNum] == input)
        return;

    g_splitScreenActiveInput[playerNum] = input;
    LOG_F(INFO, "Player %d now uses %s (%s).", playerNum + 1, G_GetSplitScreenInputName(input), reason);
}

// The player's own choice, even if that pad is off: it works again when it comes back.
static int32_t G_FindChosenInput(int32_t const playerNum)
{
    int32_t const input = G_NormalizeSplitScreenInput(ud.config.SplitScreenPlayerInput[playerNum]);
    return G_IsInputUsedByActivePlayer(input, playerNum) ? SPLITSCREEN_INPUT_NONE : input;
}

static bool G_InputWorks(int32_t const input)
{
    return G_SplitScreenInputHasKeyboardMouse(input) ? I_KeyboardIsReal() != 0
                                                     : G_IsSplitScreenGamepadIndexConnected(G_GetSplitScreenInputGamepadIndex(input)) != 0;
}

static bool G_HasLentKeyboard(int32_t const playerNum)
{
    return G_SplitScreenInputHasKeyboardMouse(g_splitScreenActiveInput[playerNum])
        && G_GetSplitScreenInputGamepadIndex(g_splitScreenOwnInput[playerNum]) >= 0;
}

static int32_t G_FindFreePad(int32_t const playerNum)
{
    for (int32_t input = SPLITSCREEN_INPUT_GAMEPAD1; input < SPLITSCREEN_INPUT_GAMEPAD1 + MAXSPLITSCREENGAMEPADS; ++input)
        if (G_InputWorks(input) && !G_IsInputUsedByActivePlayer(input, playerNum))
            return input;

    return SPLITSCREEN_INPUT_NONE;
}

static int32_t G_FindFreeKeyboard(int32_t const playerNum)
{
    return I_KeyboardIsReal() && !G_IsInputUsedByActivePlayer(SPLITSCREEN_INPUT_KEYBOARD_MOUSE, playerNum) ? SPLITSCREEN_INPUT_KEYBOARD_MOUSE
                                                                                                           : SPLITSCREEN_INPUT_NONE;
}

// Name, team, colour and the rest of the player's own setup.
static void G_ApplySplitScreenPlayerSetup(int32_t const playerNum)
{
    if (g_player[playerNum].ps == nullptr)
        return;

    Bstrncpyz(g_player[playerNum].user_name,
              playerNum == myconnectindex ? szPlayerName : ud.config.SplitScreenPlayerName[G_GetSplitScreenPlayerConfigIndex(playerNum)],
              sizeof(g_player[playerNum].user_name));
    g_player[playerNum].ps->team = g_player[playerNum].pteam = G_GetLocalPlayerTeamSetting(playerNum);
    g_player[playerNum].ps->palookup = g_player[playerNum].pcolor = G_GetLocalPlayerColorSetting(playerNum);
    g_player[playerNum].ps->weaponswitch = G_GetLocalPlayerWeaponSwitchSetting(playerNum);
    g_player[playerNum].ps->auto_aim = G_GetLocalPlayerAutoAimSetting(playerNum);
}

static void G_RebuildLocalConnectionChain(void)
{
    connecthead = g_splitScreenActivePlayers[0];

    for (int i = 0; i < MAXPLAYERS; ++i)
    {
        connectpoint2[i] = -1;
        g_player[i].playerquitflag = 0;
    }

    for (int viewIndex = 0; viewIndex < g_splitScreenActivePlayerCount; ++viewIndex)
    {
        int const playerNum = g_splitScreenActivePlayers[viewIndex];
        if ((unsigned)playerNum >= MAXPLAYERS)
            continue;

        g_player[playerNum].playerquitflag = 1;
        connectpoint2[playerNum] = (viewIndex + 1 < g_splitScreenActivePlayerCount) ? g_splitScreenActivePlayers[viewIndex + 1] : -1;
    }

    // The bots of a Duke Match come after the humans.
    int32_t last = g_splitScreenActivePlayers[g_splitScreenActivePlayerCount - 1];
    for (int playerNum = DUKEMATCH_FIRST_BOT; DukeMatch_IsBot(playerNum); ++playerNum)
    {
        g_player[playerNum].playerquitflag = 1;
        connectpoint2[last] = playerNum;
        last = playerNum;
    }
}

static void G_SyncSinglePlayerSettingsFromPrimaryPlayer(void)
{
    ud.auto_run = ud.config.SplitScreenPlayerAlwaysRun[0] != 0;
}

static void G_UpdateSplitScreenMultiplayerState(void)
{
#ifdef SPLITSCREEN_MOD_HACKS
    g_fakeMultiMode = (g_splitScreenActivePlayerCount > 1) ? g_splitScreenActivePlayerCount : 0;
#endif

    int32_t const localPlayerLimit = g_dukeMatchMode ? DUKEMATCH_FIRST_BOT + DukeMatch_BotCount()
                                                     : max<int32_t>(g_splitScreenActivePlayerCount, G_GetHighestActiveSplitScreenPlayer() + 1);
    ud.multimode = localPlayerLimit;
    g_mostConcurrentPlayers = localPlayerLimit;

    if (g_splitScreenActivePlayerCount == 1)
        G_SyncSinglePlayerSettingsFromPrimaryPlayer();

    G_RebuildLocalConnectionChain();
}

static void G_SetPlayerSpriteVisible(int32_t const playerNum, int32_t const visible)
{
    if ((unsigned)playerNum >= MAXPLAYERS || g_player[playerNum].ps == nullptr)
        return;

    int32_t const spriteNum = g_player[playerNum].ps->i;
    if ((unsigned)spriteNum >= MAXSPRITES)
        return;

    if (visible)
        sprite[spriteNum].cstat = CSTAT_SPRITE_BLOCK + CSTAT_SPRITE_BLOCK_HITSCAN;
    else
        sprite[spriteNum].cstat = CSTAT_SPRITE_INVISIBLE;
}

static int32_t G_FindSplitScreenPlayerSprite(int32_t const playerNum)
{
    for (int32_t spriteNum = headspritestat[STAT_PLAYER]; spriteNum >= 0; spriteNum = nextspritestat[spriteNum])
    {
        // (a holoduke has no owner)
        if (sprite[spriteNum].picnum == APLAYER && sprite[spriteNum].yvel == playerNum && sprite[spriteNum].owner >= 0)
            return spriteNum;
    }

    return -1;
}

static int32_t G_EnsureSplitScreenPlayerSprite(int32_t const playerNum)
{
    auto * const ps = g_player[playerNum].ps;
    if (ps == nullptr)
        return -1;

    int32_t spriteNum = ps->i;
    if ((unsigned)spriteNum < MAXSPRITES && sprite[spriteNum].statnum == STAT_PLAYER
        && sprite[spriteNum].picnum == APLAYER && sprite[spriteNum].yvel == playerNum)
        return spriteNum;

    spriteNum = G_FindSplitScreenPlayerSprite(playerNum);
    if (spriteNum >= 0)
    {
        ps->i = spriteNum;
        return spriteNum;
    }

    auto * const primary = g_player[myconnectindex].ps;
    if (primary == nullptr || (unsigned)primary->i >= MAXSPRITES)
        return ps->i;

    // Player 1 can be outside the map (no clipping, a squeeze): the sprite is still in a sector then.
    int32_t const sectNum = primary->cursectnum >= 0 ? primary->cursectnum : sprite[primary->i].sectnum;
    if ((unsigned)sectNum >= (unsigned)numsectors)
        return ps->i;

    spriteNum = A_InsertSprite(sectNum, primary->pos.x, primary->pos.y, primary->pos.z,
                               APLAYER, 0, 0, 0, fix16_to_int(primary->q16ang), 0, 0, 0, STAT_PLAYER);
    if ((unsigned)spriteNum >= MAXSPRITES)
        return ps->i;

    auto &s = sprite[spriteNum];
    s.yvel = playerNum;
    s.owner = spriteNum;
    actor[spriteNum].htowner = spriteNum;
    actor[spriteNum].bpos = s.xyz;
    ps->i = spriteNum;

    return spriteNum;
}

static void G_SetJoinedSplitScreenPlayerPosition(int32_t const playerNum, vec3_t const &pos, int32_t const sectNum, int32_t const ang)
{
    DukePlayer_t * const pPlayer = g_player[playerNum].ps;
    if (pPlayer == nullptr)
        return;

    pPlayer->opos = pPlayer->pos = pos;
    pPlayer->bobpos = pPlayer->pos.xy;
    pPlayer->cursectnum = sectNum;
    pPlayer->oq16ang = pPlayer->q16ang = fix16_from_int(ang);

    int32_t const spriteNum = pPlayer->i;
    if ((unsigned)spriteNum < MAXSPRITES)
    {
        vec3_t spritePos = pPlayer->pos;
        spritePos.z += pPlayer->spritezoffset;
        setsprite(spriteNum, &spritePos);
        actor[spriteNum].bpos = pPlayer->pos;
    }
}

// How far the nearest other player is from here.
static int32_t G_GetNearestPlayerDistance(int32_t const playerNum, vec3_t const &pos)
{
    int32_t nearest = INT32_MAX;

    for (int TRAVERSE_CONNECT(i))
        if (i != playerNum && g_player[i].ps != nullptr)
            nearest = min(nearest, FindDistance2D(pos.x - g_player[i].ps->pos.x, pos.y - g_player[i].ps->pos.y));

    return nearest;
}

// In co-op the player's own start, or another one where nobody stands. In a match the start farthest from everybody.
static int32_t G_FindJoinSpawnPoint(int32_t const playerNum)
{
    constexpr int32_t freeDistance = 768;

    if (g_gametypeFlags[ud.coop] & GAMETYPE_FIXEDRESPAWN)
    {
        for (int i = 0; i < g_playerSpawnCnt; ++i)
        {
            int32_t const spawnNum = (playerNum + i) % g_playerSpawnCnt;
            if (G_GetNearestPlayerDistance(playerNum, g_playerSpawnPoints[spawnNum].xyz) >= freeDistance)
                return spawnNum;
        }
        return -1;
    }

    int32_t spawnNum = -1, distance = -1;
    for (int i = 0; i < g_playerSpawnCnt; ++i)
    {
        int32_t const nearest = G_GetNearestPlayerDistance(playerNum, g_playerSpawnPoints[i].xyz);
        if (nearest > distance)
            spawnNum = i, distance = nearest;
    }
    return spawnNum;
}

static void G_MoveJoinedSplitScreenPlayerToSpawn(int32_t const playerNum)
{
    int32_t const spawnNum = G_FindJoinSpawnPoint(playerNum);
    if (spawnNum >= 0)
    {
        auto const &spawn = g_playerSpawnPoints[spawnNum];
        G_SetJoinedSplitScreenPlayerPosition(playerNum, spawn.xyz, spawn.sect, spawn.ang);
        return;
    }

    DukePlayer_t const * const pAnchor = g_player[myconnectindex].ps;
    if (pAnchor == nullptr || pAnchor->cursectnum < 0)
        return;

    // Every start is taken: beside player 1.
    int32_t const anchorAng = fix16_to_int(pAnchor->q16ang);
    for (int i = 0; i < 8; ++i)
    {
        int32_t const ang = anchorAng + 512 + i * 256;
        vec3_t pos = { pAnchor->pos.x + (sintable[(ang + 512) & 2047] >> 4), pAnchor->pos.y + (sintable[ang & 2047] >> 4), pAnchor->pos.z };
        int16_t sectNum = pAnchor->cursectnum;
        updatesector(pos.x, pos.y, &sectNum);
        if (sectNum < 0 || !cansee(pAnchor->pos.x, pAnchor->pos.y, pAnchor->pos.z, pAnchor->cursectnum, pos.x, pos.y, pos.z, sectNum)
            || klabs(getflorzofslope(sectNum, pos.x, pos.y) - getflorzofslope(pAnchor->cursectnum, pAnchor->pos.x, pAnchor->pos.y)) > (16<<8)
            || G_GetNearestPlayerDistance(playerNum, pos) < 768)
            continue;

        G_SetJoinedSplitScreenPlayerPosition(playerNum, pos, sectNum, anchorAng);
        return;
    }

    G_SetJoinedSplitScreenPlayerPosition(playerNum, pAnchor->pos, pAnchor->cursectnum, anchorAng);
}

static void G_SetupJoinedSplitScreenPlayer(int32_t const playerNum)
{
    if ((unsigned)playerNum >= MAXPLAYERS || g_player[playerNum].ps == nullptr)
        return;

    if (g_player[myconnectindex].ps != nullptr && playerNum != myconnectindex)
    {
        int32_t const spriteNum = G_EnsureSplitScreenPlayerSprite(playerNum);
        Bmemcpy(g_player[playerNum].ps, g_player[myconnectindex].ps, sizeof(DukePlayer_t));
        g_player[playerNum].ps->i = spriteNum;
    }

    G_EnsureSplitScreenPlayerSprite(playerNum);

    G_ApplySplitScreenPlayerSetup(playerNum);

    P_ResetPlayer(playerNum);  // (this gives a match's access cards too)
    P_ResetMultiPlayer(playerNum);
    // Whatever the body was doing when somebody left it (frozen, shrunk...) is over.
    Bmemset(actor[g_player[playerNum].ps->i].t_data, 0, sizeof(actor[0].t_data));
    Bmemset(g_player[playerNum].frags, 0, sizeof(g_player[playerNum].frags));
    g_playerAutomapMode[playerNum] = 0;
    g_player[playerNum].ps->actors_killed = 0;
    g_player[playerNum].ps->secret_rooms = 0;
    G_ResetLocalPickupsOfPlayer(playerNum);
    g_player[playerNum].ps->oq16horiz = g_player[playerNum].ps->q16horiz;
    g_player[playerNum].ps->return_to_center = 0;
    g_player[playerNum].ps->gm = MODE_GAME;
    if (!g_dukeMatchMode)  // P_ResetMultiPlayer chose a start of the match
        G_MoveJoinedSplitScreenPlayerToSpawn(playerNum);
    G_SetPlayerSpriteVisible(playerNum, 1);
    DukeMatch_OnHumanJoined(playerNum);
}
}

void G_RefreshSplitScreenPlayers(void)
{
    G_EnsureSplitScreenPlayerCountsInitialized();
    G_UpdateSplitScreenMultiplayerState();
}

static int32_t G_GetLegacySplitScreenPlayerCount(void)
{
    G_EnsureSplitScreenPlayerCountsInitialized();
    return max<int32_t>(g_splitScreenActivePlayerCount, 1);
}

int32_t G_HaveSplitScreen(void)
{
    return G_GetLegacySplitScreenPlayerCount() > 1;
}

int32_t G_GetConfiguredSplitScreenPlayerCount(void)
{
    G_EnsureSplitScreenPlayerCountsInitialized();
    return max<int32_t>(g_splitScreenConfiguredPlayerCount, 1);
}

int32_t G_GetSplitScreenPlayerCount(void)
{
    return G_GetLegacySplitScreenPlayerCount();
}

int32_t G_GetSplitScreenPlayer(int32_t const viewIndex)
{
    if ((unsigned)viewIndex >= (unsigned)G_GetSplitScreenPlayerCount())
        return -1;

    return g_splitScreenActivePlayers[viewIndex];
}

int32_t G_GetSplitScreenViewForPlayer(int32_t const playerNum)
{
    G_EnsureSplitScreenPlayerCountsInitialized();

    for (int viewIndex = 0; viewIndex < g_splitScreenActivePlayerCount; ++viewIndex)
        if (g_splitScreenActivePlayers[viewIndex] == playerNum)
            return viewIndex;

    return -1;
}

int32_t G_IsSplitScreenPlayerActive(int32_t const playerNum)
{
    return G_GetSplitScreenViewForPlayer(playerNum) >= 0;
}

void G_SetConfiguredSplitScreenPlayerCount(int32_t const playerCount)
{
    G_EnsureSplitScreenPlayerCountsInitialized();

    g_splitScreenConfiguredPlayerCount = clamp(playerCount, 1, MAX_LOCAL_SPLITSCREEN_PLAYERS);

    if (g_splitScreenActivePlayerCount > g_splitScreenConfiguredPlayerCount)
        G_SetActiveSplitScreenPlayerCount(g_splitScreenConfiguredPlayerCount);
}

void G_SetActiveSplitScreenPlayerCount(int32_t const playerCount)
{
    G_EnsureSplitScreenPlayerCountsInitialized();

    int32_t const activePlayerCount = clamp(playerCount, 1, G_GetConfiguredSplitScreenPlayerCount());
    g_splitScreenStartedAlone = activePlayerCount == 1;

    // A new game: a pad that is off isn't waited for, and a pad comes before the keyboard.
    for (int playerNum = 1; playerNum < MAX_LOCAL_SPLITSCREEN_PLAYERS; ++playerNum)
        if (ud.config.SplitScreenPlayerInput[playerNum] == SPLITSCREEN_INPUT_NONE
            && (G_SplitScreenInputHasKeyboardMouse(g_splitScreenActiveInput[playerNum]) || !G_InputWorks(g_splitScreenActiveInput[playerNum])))
            G_SetActiveInput(playerNum, SPLITSCREEN_INPUT_NONE, "new game");

    G_SetActiveSplitScreenPlayerMask((1u << activePlayerCount) - 1);
}

uint32_t G_GetActiveSplitScreenPlayerMask(void)
{
    G_EnsureSplitScreenPlayerCountsInitialized();

    uint32_t playerMask = 0;
    for (int viewIndex = 0; viewIndex < g_splitScreenActivePlayerCount; ++viewIndex)
        playerMask |= 1u << g_splitScreenActivePlayers[viewIndex];
    return playerMask;
}

// The list is always in the order of the players' numbers, and so are the views.
void G_SetActiveSplitScreenPlayerMask(uint32_t playerMask)
{
    G_EnsureSplitScreenPlayerCountsInitialized();

    playerMask |= 1u << myconnectindex;
    g_splitScreenActivePlayerCount = 0;
    for (int playerNum = 0; playerNum < MAX_LOCAL_SPLITSCREEN_PLAYERS; ++playerNum)
        if (playerMask & (1u << playerNum))
            g_splitScreenActivePlayers[g_splitScreenActivePlayerCount++] = playerNum;

    g_splitScreenConfiguredPlayerCount = max(g_splitScreenConfiguredPlayerCount, G_GetHighestActiveSplitScreenPlayer() + 1);

    for (int viewIndex = 0; viewIndex < g_splitScreenActivePlayerCount; ++viewIndex)
        if (g_splitScreenActivePlayers[viewIndex] != myconnectindex)
            G_ApplySplitScreenPlayerSetup(g_splitScreenActivePlayers[viewIndex]);

    G_RebuildActiveInputs();
    G_UpdateSplitScreenMultiplayerState();
}

// The save has brought its own player chain and bodies.
void G_SplitScreenGameLoaded(void)
{
    G_UpdateSplitScreenMultiplayerState();

    for (int playerNum = 0; playerNum < MAX_LOCAL_SPLITSCREEN_PLAYERS; ++playerNum)
    {
        // Up to v0.7, a level with fewer starts than players left the others without a body: they fell forever.
        // Such a player enters as if he joined now.
        if (playerNum != myconnectindex && G_IsSplitScreenPlayerActive(playerNum) && g_player[playerNum].ps != nullptr
            && ((unsigned)g_player[playerNum].ps->i >= MAXSPRITES || sprite[g_player[playerNum].ps->i].statnum != STAT_PLAYER))
            G_SetupJoinedSplitScreenPlayer(playerNum);

        int32_t const spriteNum = G_FindSplitScreenPlayerSprite(playerNum);
        if (spriteNum < 0 || g_player[playerNum].ps == nullptr || g_player[playerNum].ps->i != spriteNum)
            continue;

        if (!G_IsSplitScreenPlayerActive(playerNum))
            G_SetPlayerSpriteVisible(playerNum, 0);
        else if (sprite[spriteNum].cstat == CSTAT_SPRITE_INVISIBLE && sprite[spriteNum].extra > 0)
            G_SetPlayerSpriteVisible(playerNum, 1);
    }
}

void G_RebuildActiveInputs(int32_t const changedPlayer)
{
    G_EnsureSplitScreenPlayerCountsInitialized();

    int32_t previousInput[MAX_LOCAL_SPLITSCREEN_PLAYERS];
    uint32_t playersWithLentKeyboard = 0;
    for (int playerNum = 0; playerNum < MAX_LOCAL_SPLITSCREEN_PLAYERS; ++playerNum)
    {
        previousInput[playerNum] = g_splitScreenActiveInput[playerNum];

        if (playerNum == changedPlayer)
            g_splitScreenOwnInput[playerNum] = SPLITSCREEN_INPUT_NONE;
        else if (G_HasLentKeyboard(playerNum))
            playersWithLentKeyboard |= 1u << playerNum;
        else if (changedPlayer < 0)
            g_splitScreenOwnInput[playerNum] = previousInput[playerNum];

        g_splitScreenActiveInput[playerNum] = SPLITSCREEN_INPUT_NONE;
    }

    auto const giveInputs = [](auto const &findInput)
    {
        for (int viewIndex = 0; viewIndex < g_splitScreenActivePlayerCount; ++viewIndex)
        {
            int32_t const playerNum = g_splitScreenActivePlayers[viewIndex];
            if (g_splitScreenActiveInput[playerNum] == SPLITSCREEN_INPUT_NONE)
                g_splitScreenActiveInput[playerNum] = findInput(playerNum);
        }
    };
    auto const findOwnInput = [](int32_t const playerNum)
    {
        int32_t const input = g_splitScreenOwnInput[playerNum];
        return G_IsInputUsedByActivePlayer(input, playerNum) ? SPLITSCREEN_INPUT_NONE : input;
    };

    giveInputs(G_FindChosenInput);
    // Auto: a player whose pad is off doesn't take the pad another one is playing with.
    giveInputs([&](int32_t const playerNum) { return G_InputWorks(g_splitScreenOwnInput[playerNum]) ? findOwnInput(playerNum) : SPLITSCREEN_INPUT_NONE; });
    giveInputs(G_FindFreePad);
    giveInputs(findOwnInput);
    giveInputs(G_FindFreeKeyboard);

    for (int playerNum = 0; playerNum < MAX_LOCAL_SPLITSCREEN_PLAYERS; ++playerNum)
    {
        if (changedPlayer < 0 || playerNum == changedPlayer)
            g_splitScreenOwnInput[playerNum] = g_splitScreenActiveInput[playerNum];

        // The pad still is off: go on with the keyboard.
        if ((playersWithLentKeyboard & (1u << playerNum)) && G_SplitScreenPlayerNeedsInput(playerNum)
            && G_FindFreeKeyboard(playerNum) != SPLITSCREEN_INPUT_NONE)
            g_splitScreenActiveInput[playerNum] = SPLITSCREEN_INPUT_KEYBOARD_MOUSE;
    }

    for (int playerNum = 0; playerNum < MAX_LOCAL_SPLITSCREEN_PLAYERS; ++playerNum)
        if (g_splitScreenActiveInput[playerNum] != previousInput[playerNum])
            LOG_F(INFO, "Player %d now uses %s.", playerNum + 1, G_GetSplitScreenInputName(g_splitScreenActiveInput[playerNum]));
}

int32_t G_SplitScreenPlayerNeedsInput(int32_t const playerNum)
{
    if (!G_IsSplitScreenPlayerActive(playerNum))
        return 0;

    return !G_InputWorks(g_splitScreenActiveInput[playerNum]);
}

int32_t G_GetSavedSplitScreenInputOwner(int32_t const input)
{
    for (int playerNum = 0; playerNum < MAX_LOCAL_SPLITSCREEN_PLAYERS; ++playerNum)
        if (G_SplitScreenInputsOverlap(input, ud.config.SplitScreenPlayerInput[playerNum]))
            return playerNum;

    return -1;
}

void G_LendKeyboardToPlayer(int32_t const playerNum)
{
    if (!G_IsSplitScreenPlayerActive(playerNum))
        return;

    int32_t const pad = g_splitScreenActiveInput[playerNum];
    G_SetActiveInput(playerNum, SPLITSCREEN_INPUT_KEYBOARD_MOUSE, "pressed a key");
    g_splitScreenOwnInput[playerNum] = pad;
}

int32_t G_GetPlayerAwaitingPad(int32_t const input)
{
    for (int playerNum = 0; playerNum < MAX_LOCAL_SPLITSCREEN_PLAYERS; ++playerNum)
        if (G_HasLentKeyboard(playerNum) && G_SplitScreenInputsOverlap(input, g_splitScreenOwnInput[playerNum]))
            return playerNum;

    return -1;
}

void G_ChooseSplitScreenInput(int32_t const playerNum, int32_t const input, char const *const reason)
{
    if ((unsigned)playerNum >= (unsigned)MAX_LOCAL_SPLITSCREEN_PLAYERS)
        return;

    for (int otherPlayer = 0; otherPlayer < MAX_LOCAL_SPLITSCREEN_PLAYERS; ++otherPlayer)
    {
        if (otherPlayer == playerNum)
            continue;

        if (G_SplitScreenInputsOverlap(input, ud.config.SplitScreenPlayerInput[otherPlayer]))
            ud.config.SplitScreenPlayerInput[otherPlayer] = SPLITSCREEN_INPUT_NONE;
        if (G_SplitScreenInputsOverlap(input, g_splitScreenActiveInput[otherPlayer]))
            G_SetActiveInput(otherPlayer, SPLITSCREEN_INPUT_NONE, reason);
    }

    ud.config.SplitScreenPlayerInput[playerNum] = input;
    if (G_IsSplitScreenPlayerActive(playerNum))
        G_SetActiveInput(playerNum, input, reason);
    CONFIG_WriteSplitScreenInputs();
}

int32_t G_AddSplitScreenPlayer(int32_t const playerNum)
{
    G_EnsureSplitScreenPlayerCountsInitialized();

    if ((unsigned)playerNum >= (unsigned)MAX_LOCAL_SPLITSCREEN_PLAYERS || playerNum == myconnectindex)
        return -1;

    if (G_IsSplitScreenPlayerActive(playerNum) || g_splitScreenActivePlayerCount >= MAX_LOCAL_SPLITSCREEN_PLAYERS)
        return -1;

    g_splitScreenConfiguredPlayerCount = max(g_splitScreenConfiguredPlayerCount, playerNum + 1);

    int viewIndex = g_splitScreenActivePlayerCount++;
    for (; viewIndex > 0 && g_splitScreenActivePlayers[viewIndex - 1] > playerNum; --viewIndex)
        g_splitScreenActivePlayers[viewIndex] = g_splitScreenActivePlayers[viewIndex - 1];
    g_splitScreenActivePlayers[viewIndex] = playerNum;

    int32_t input = G_FindChosenInput(playerNum);
    if (input == SPLITSCREEN_INPUT_NONE)
        input = G_FindFreePad(playerNum);
    G_SetActiveInput(playerNum, input != SPLITSCREEN_INPUT_NONE ? input : G_FindFreeKeyboard(playerNum), "joins");

    if (g_splitScreenStartedAlone && !g_dukeMatchMode && !g_survivalMode)  // (these keep their own rules)
        ud.m_coop = ud.coop = 1;

    G_UpdateSplitScreenMultiplayerState();
    G_SetupJoinedSplitScreenPlayer(playerNum);
    G_UpdateSplitScreenMultiplayerState();
    Survival_PlayerJoined(playerNum);
    G_UpdateScreenArea();
    pub = NUMPAGES;
    pus = NUMPAGES;

    return playerNum;
}

int32_t G_DisconnectSplitScreenPlayer(int32_t const playerNum)
{
    G_EnsureSplitScreenPlayerCountsInitialized();

    int32_t const viewIndex = G_GetSplitScreenViewForPlayer(playerNum);
    if (playerNum == myconnectindex || viewIndex <= 0 || g_splitScreenActivePlayerCount <= 1)
        return -1;

    DukePlayer_t *const pDisconnected = g_player[playerNum].ps;
    DukePlayer_t *const pPrimary = g_player[myconnectindex].ps;
    if (pDisconnected != nullptr && pPrimary != nullptr)
    {
        pPrimary->got_access |= pDisconnected->got_access;
        pDisconnected->got_access = 0;

        // The level still ends when the player who triggered its end leaves during the countdown.
        if (pDisconnected->timebeforeexit > 1 && pPrimary->timebeforeexit == 0)
        {
            pPrimary->timebeforeexit  = pDisconnected->timebeforeexit;
            pPrimary->customexitsound = pDisconnected->customexitsound;
        }
        pDisconnected->timebeforeexit = 0;
        pDisconnected->holoduke_on = -1;  // (takes it out of the level)
    }

    for (int i = viewIndex; i + 1 < g_splitScreenActivePlayerCount; ++i)
        g_splitScreenActivePlayers[i] = g_splitScreenActivePlayers[i + 1];

    --g_splitScreenActivePlayerCount;
    G_SetActiveInput(playerNum, SPLITSCREEN_INPUT_NONE, "leaves");

    Survival_PlayerLeaves(playerNum);
    G_SetPlayerSpriteVisible(playerNum, 0);
    G_UpdateSplitScreenMultiplayerState();
    DukeMatch_OnHumanLeft(playerNum);
    G_UpdateScreenArea();
    pub = NUMPAGES;
    pus = NUMPAGES;

    return 0;
}

int32_t G_GetSplitScreenViewport(int32_t const viewIndex, splitscreen_viewport_t * const viewport)
{
    if (viewport == nullptr)
        return -1;

    auto const playerCount = G_GetSplitScreenPlayerCount();
    if ((unsigned)viewIndex >= (unsigned)playerCount)
        return -1;

    *viewport = { 0, 0, xdim, ydim };

    switch (playerCount)
    {
        case 2:
        {
            if (ud.config.SplitScreenTwoPlayerLayout)
            {
                auto const halfWidth = xdim / 2;
                viewport->x = (viewIndex == 0) ? 0 : halfWidth;
                viewport->width = (viewIndex == 0) ? halfWidth : (xdim - halfWidth);
                break;
            }

            auto const halfHeight = ydim / 2;
            viewport->y = (viewIndex == 0) ? 0 : halfHeight;
            viewport->height = (viewIndex == 0) ? halfHeight : (ydim - halfHeight);
            break;
        }

        case 3:
            if (viewIndex == 0)
            {
                auto const halfHeight = ydim / 2;
                viewport->height = halfHeight;
            }
            else
            {
                auto const halfWidth = xdim / 2;
                auto const halfHeight = ydim / 2;
                viewport->x = (viewIndex == 1) ? 0 : halfWidth;
                viewport->y = halfHeight;
                viewport->width = (viewIndex == 1) ? halfWidth : (xdim - halfWidth);
                viewport->height = ydim - halfHeight;
            }
            break;

        case 4:
        {
            auto const halfWidth = xdim / 2;
            auto const halfHeight = ydim / 2;
            viewport->x = (viewIndex & 1) ? halfWidth : 0;
            viewport->y = (viewIndex >> 1) ? halfHeight : 0;
            viewport->width = (viewIndex & 1) ? (xdim - halfWidth) : halfWidth;
            viewport->height = (viewIndex >> 1) ? (ydim - halfHeight) : halfHeight;
            break;
        }

        default:
            break;
    }

    return 0;
}

// 0: closed, 1: over the view, 2: only the map
int32_t G_GetAutomapMode(int32_t const playerNum)
{
    // (a match has none: its button shows the scoreboard; dead in Survival you look through a camera)
    if (g_dukeMatchMode || Survival_HideCrosshair(playerNum))
        return 0;

    if (playerNum == myconnectindex || (unsigned)playerNum >= MAXPLAYERS || !G_HaveSplitScreen())
        return ud.overhead_on;

    return g_playerAutomapMode[playerNum];
}

// The Map button of a player.
void G_ToggleAutomap(int32_t const playerNum)
{
    if (g_dukeMatchMode)
        return;

    if (playerNum != myconnectindex)
    {
        if ((unsigned)playerNum < MAXPLAYERS)
            g_playerAutomapMode[playerNum] = (g_playerAutomapMode[playerNum] + 1) % 3;
    }
    else if (ud.last_overhead != ud.overhead_on && ud.last_overhead)
    {
        ud.overhead_on = ud.last_overhead;
        ud.last_overhead = 0;
    }
    else
    {
        ud.overhead_on++;
        if (ud.overhead_on == 3) ud.overhead_on = 0;
        ud.last_overhead = ud.overhead_on;
    }
}

void G_CloseAutomap(int32_t const playerNum)
{
    if (playerNum != myconnectindex)
    {
        if ((unsigned)playerNum < MAXPLAYERS)
            g_playerAutomapMode[playerNum] = 0;
        return;
    }

    ud.last_overhead = ud.overhead_on;
    ud.overhead_on   = 0;
    ud.scrollmode    = 0;
}

// The halves of the vertical two-player split. Everything that depends on the shape of a view asks this
// and not the option.
int32_t G_IsTallViewport(splitscreen_viewport_t const &viewport)
{
    return viewport.width * 4 < xdim * 3 && viewport.height * 4 >= ydim * 3;
}

// Sprites scaled to the view (RS_AUTO) follow its width and are centred in its height, so a tall view has
// room above and below. This is how far down (16.16, in their 200 units) y = 200 is the bottom edge again.
int32_t G_GetTallViewportYOffset(splitscreen_viewport_t const &viewport)
{
    if (!G_IsTallViewport(viewport))
        return 0;

    return Blrintf(6553600.f * ((float)xdim * viewport.height / ((float)viewport.width * ydim) - 1.f));
}

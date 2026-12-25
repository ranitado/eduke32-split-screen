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

// What Survival draws: over each player's view, the wave, enemies and lives, and its messages; and
// the results at the end. All in screen pixels, from the view's own rectangle.

#include "duke3d.h"
#include "colmatch.h"
#include "input.h"
#include "menus.h"
#include "screens.h"
#include "splitscreen.h"
#include "survival.h"

struct SvView_t
{
    int32_t x, y, w, h;
    float   unit;  // a hundredth of the size its text goes by
};

// A text line, its letters `height` pixels tall, its top at y.
static int32_t Hud_Text(SvView_t const &v, float const x, float const y, float const height, char const *const text, int32_t const align,
                        int32_t const pal = 0, int32_t const shade = 0, int32_t const alpha = 0)
{
    MenuFont_t const &f = MF_Bluefont;
    int32_t const zoom = (int32_t)(height * 65536.f / 8.f);
    int32_t const o = RS_TOPLEFT | ROTATESPRITE_FULL16;
    int32_t const flags = f.textflags | align | TEXT_NOLOCALE;
    int32_t const x1 = v.x, y1 = v.y, x2 = v.x + v.w - 1, y2 = v.y + v.h - 1;
    int32_t const off = max<int32_t>(1, (int32_t)(height / 8.f)) << 16;
    int32_t const px = (int32_t)(x * 65536.f), py = (int32_t)(y * 65536.f);
    // A shadow under it, for light walls.
    G_ScreenText(f.tilenum, px + off, py + off, zoom, 0, 0, text, 127, 4, o, alpha, f.emptychar.x, f.emptychar.y, f.between.x, f.between.y,
                 flags, x1, y1, x2, y2);
    return G_ScreenText(f.tilenum, px, py, zoom, 0, 0, text, shade, pal, o, alpha, f.emptychar.x, f.emptychar.y, f.between.x, f.between.y,
                        flags, x1, y1, x2, y2).x >> 16;
}

static void Hud_Rect(int32_t const x, int32_t const y, int32_t const w, int32_t const h, int32_t const percent)
{
    if (w <= 0 || h <= 0 || percent <= 0)
        return;
#ifdef USE_OPENGL
    if (videoGetRenderMode() >= REND_POLYMOST)
    {
        renderDisableFog();
        polymost_useColorOnly(true);
        polymostSet2dView();
        buildgl_setDisabled(GL_ALPHA_TEST);
        buildgl_setDisabled(GL_DEPTH_TEST);
        buildgl_setEnabled(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glColor4ub(0, 0, 0, (uint8_t)(percent * 255 / 100));
        glRecti(x, y, x + w, y + h);
        glColor4ub(255, 255, 255, 255);
        polymost_useColorOnly(false);
        renderEnableFog();
        return;
    }
#endif
    // Software renderer: every line, or every other one.
    palette_t const black = { 0, 0, 0, (uint8_t)paletteGetClosestColor(0, 0, 0) };
    for (int32_t i = 0; i < h; i += percent >= 75 ? 1 : 2)
        drawlinergb(x << 12, (y + i) << 12, (x + w - 1) << 12, (y + i) << 12, black);
}

void Survival_DrawHud(int32_t const playerNum, int32_t const x, int32_t const y, int32_t const width, int32_t const height)
{
    if (!g_survivalMode || (unsigned)playerNum >= MAXPLAYERS || g_player[playerNum].ps == nullptr || width <= 0 || height <= 0)
        return;

    SvView_t const v = { x, y, width, height, min(height, width * 3 / 4) / 100.f };
    int32_t const underMenu = (g_player[myconnectindex].ps->gm & MODE_MENU) != 0;

    if (Survival_PlayerParked(playerNum))
        Hud_Rect(x, y, width, height, 100);
    else if (Survival_WatchedPlayer(playerNum) >= 0)
        Hud_Rect(x, y, width, height, 55);

    // The wave, what is left of it and the lives: top right.
    char lines[5][32];
    int32_t const lineCount = Survival_HudLines(playerNum, lines, 5);
    float const textH = v.unit * 4.f;
    for (int32_t i = 0; i < lineCount; ++i)
        Hud_Text(v, x + width - v.unit * 3.f, y + v.unit * 3.f + i * textH * 1.5f, textH, lines[i], TEXT_XRIGHT);

    // Messages, under the crosshair.
    char line1[40], line2[40];
    if (!underMenu && Survival_HudBanner(playerNum, line1, line2, (int32_t)sizeof(line1)))
    {
        float const top = y + height * 0.5f + v.unit * 9.f;
        Hud_Text(v, x + width * 0.5f, top, v.unit * 6.f, line1, TEXT_XCENTER);
        if (line2[0])
            Hud_Text(v, x + width * 0.5f, top + v.unit * 8.f, textH, line2, TEXT_XCENTER);
    }
}

void Survival_ResultsScreen(void)
{
    videoSetViewableArea(0, 0, xdim - 1, ydim - 1);
    P_SetGamePalette(g_player[myconnectindex].ps, BASEPAL, 0);
    KB_FlushKeyboardQueue();
    S_StopMusic();
    FX_StopAllSounds();
    S_ClearSoundLocks();
    if (ud.config.MusicToggle)
        S_PlaySound(BONUSMUSIC);
    I_ClearAllInput();
    totalclock = 0;

    SvView_t const v = { 0, 0, xdim, ydim, min(ydim, xdim * 3 / 4) / 100.f };
    char again[32], menu[32];
    Survival_ResultPrompts(again, menu, (int32_t)sizeof(again));
    int32_t choice = 0;
    while (!choice)
    {
        if (gameHandleEvents() && quitevent)
            break;
        MUSIC_Update();
        if (engineFPSLimit(true))
        {
            videoClearScreen(0);
            Hud_Text(v, xdim * 0.5f, v.unit * 12.f, v.unit * 9.f, Survival_ResultTitle(), TEXT_XCENTER);
            Hud_Text(v, xdim * 0.5f, v.unit * 88.f, v.unit * 4.f, again, TEXT_XCENTER);
            Hud_Text(v, xdim * 0.5f, v.unit * 93.f, v.unit * 4.f, menu, TEXT_XCENTER);
            videoNextPage();
        }
        // (Not at once: a button held from the game.)
        if (totalclock > TICRATE)
            choice = Survival_ResultChoice();
        else
            I_ClearAllInput();
    }
    I_ClearAllInput();
    FX_StopAllSounds();
}

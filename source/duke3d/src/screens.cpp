//-------------------------------------------------------------------------
/*
Copyright (C) 2016 EDuke32 developers and contributors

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

#ifdef __ANDROID__
#include "android.h"
#endif

#include "anim.h"
#include "cmdline.h"
#include "colmatch.h"
#include "compat.h"
#include "demo.h"
#include "duke3d.h"
#include "input.h"
#include "menus.h"
#include "mdsprite.h"
#include "microprofile.h"
#include "sbar.h"
#include "screens.h"
#include "dukematch.h"
#include "splitscreen.h"
#include "splitscreen_input.h"
#include "survival.h"

#define COLOR_RED redcol
#define COLOR_WHITE whitecol

#define quotepulseshade (sintable[((uint32_t)totalclock<<5)&2047]>>11)

palette_t CrosshairColors = { 255, 255, 255, 0 };
palette_t DefaultCrosshairColors = { 0, 0, 0, 0 };
int32_t g_crosshairSum = -1;
// yxaspect and viewingrange just before the 'main' drawrooms call
int32_t dr_yxaspect, dr_viewingrange;
double g_moveActorsTime, g_moveWorldTime;  // in ms, smoothed
int32_t g_noLogoAnim = 0;
int32_t g_noLogo = 0;
int32_t g_startupEscapeExitsGame = 0;

void G_QuitIfStartupEscapePressed(void)
{
    if (g_startupEscapeExitsGame && KB_KeyPressed(sc_Escape))
        G_GameExit();
}

static void G_DrawStartupVersionText(void)
{
    minitext(1, 193, SPLITSCREEN_MOD_VERSION, 0, 2 + 8 + 16 + 128);
}

////////// OFTEN-USED FEW-LINERS //////////
#ifndef EDUKE32_STANDALONE
static void G_HandleEventsWhileNoInput(void)
{
    I_ClearAllInput();

    while (!I_GeneralTrigger())
        gameHandleEvents();

    I_ClearAllInput();
}

static int32_t G_PlaySoundWhileNoInput(int32_t soundnum)
{
    auto const voice = S_PlaySound(soundnum);
    I_ClearAllInput();
    while (FX_SoundActive(voice))
    {
        gameHandleEvents();
        if (I_GeneralTrigger())
        {
            I_ClearAllInput();
            return 1;
        }
    }

    return 0;
}
#endif
//////////

void P_SetGamePalette(DukePlayer_t *player, uint32_t palid, int32_t set)
{
    if (palid >= MAXBASEPALS)
        palid = 0;

    player->palette = palid;

    if (player != g_player[screenpeek].ps)
        return;

    videoSetPalette(ud.brightness>>2, palid, set);
}

void G_GetCrosshairColor(void)
{
    if (FURY)
        return;

    if (DefaultCrosshairColors.f)
        return;

    tileLoad(CROSSHAIR);

    if (!waloff[CROSSHAIR])
        return;

    char const *ptr = (char const *) waloff[CROSSHAIR];

    // find the brightest color in the original 8-bit tile
    int32_t ii = tilesiz[CROSSHAIR].x * tilesiz[CROSSHAIR].y;
    size_t bri = 0, j = 0, i;

    Bassert(ii > 0);

    do
    {
        size_t c = *ptr;
        if (c != 255)
        {
            i = curpalette[c].r + curpalette[c].g + curpalette[c].b;
            if (i > j) { j = i; bri = c; }
        }
        ptr++;
    } while (--ii);

    Bmemcpy(&CrosshairColors, &curpalette[bri], sizeof(palette_t));
    Bmemcpy(&DefaultCrosshairColors, &curpalette[bri], sizeof(palette_t));
    DefaultCrosshairColors.f = 1; // this flag signifies that the color has been detected
}

void G_SetCrosshairColor(int32_t r, int32_t g, int32_t b)
{
    if (FURY)
        return;

    if (g_crosshairSum == r+(g<<8)+(b<<16))
        return;

    tileLoad(CROSSHAIR);

    if (!waloff[CROSSHAIR])
        return;

    if (!DefaultCrosshairColors.f)
        G_GetCrosshairColor();

    g_crosshairSum = r+(g<<8)+(b<<16);
    CrosshairColors.r = r;
    CrosshairColors.g = g;
    CrosshairColors.b = b;

    char *ptr = (char *) waloff[CROSSHAIR];

    int32_t ii = tilesiz[CROSSHAIR].x * tilesiz[CROSSHAIR].y;

    Bassert(ii > 0);

    int32_t i = (videoGetRenderMode() == REND_CLASSIC)
                ? paletteGetClosestColor(CrosshairColors.r, CrosshairColors.g, CrosshairColors.b)
                : paletteGetClosestColor(255, 255, 255);  // use white in GL so we can tint it to the right color

    do
    {
        if (*ptr != 255)
            *ptr = i;
        ptr++;
    } while (--ii);

    paletteMakeLookupTable(CROSSHAIR_PAL, NULL, CrosshairColors.r, CrosshairColors.g, CrosshairColors.b, 1);

#ifdef USE_OPENGL
    // XXX: this makes us also load all hightile textures tinted with the crosshair color!
    polytint_t & crosshairtint = hictinting[CROSSHAIR_PAL];
    crosshairtint.r = CrosshairColors.r;
    crosshairtint.g = CrosshairColors.g;
    crosshairtint.b = CrosshairColors.b;
    crosshairtint.f = HICTINT_USEONART | HICTINT_GRAYSCALE;
#endif
    tileInvalidate(CROSSHAIR, -1, -1);
}

#define SCORESHEETOFFSET -20
static void G_ShowScores(void)
{
    int32_t t, i;

    if (g_mostConcurrentPlayers > 1 && (g_gametypeFlags[ud.coop]&GAMETYPE_SCORESHEET))
    {
        gametext_center(SCORESHEETOFFSET+58+2, "Multiplayer Totals");
        gametext_center(SCORESHEETOFFSET+58+10, g_mapInfo[G_LastMapInfoIndex()].name);

        t = 0;
        minitext(70, SCORESHEETOFFSET+80, "Name", 8, 2+8+16+ROTATESPRITE_MAX);
        minitext(170, SCORESHEETOFFSET+80, "Frags", 8, 2+8+16+ROTATESPRITE_MAX);
        minitext(200, SCORESHEETOFFSET+80, "Deaths", 8, 2+8+16+ROTATESPRITE_MAX);
        minitext(235, SCORESHEETOFFSET+80, "Ping", 8, 2+8+16+ROTATESPRITE_MAX);

        for (i=g_mostConcurrentPlayers-1; i>=0; i--)
        {
            if (!g_player[i].playerquitflag)
                continue;

            minitext(70, SCORESHEETOFFSET+90+t, P_GetPlayerDisplayName(i, tempbuf, sizeof(tempbuf)), g_player[i].ps->palookup, 2+8+16+ROTATESPRITE_MAX);

            Bsprintf(tempbuf, "%-4d", g_player[i].ps->frag);
            minitext(170, SCORESHEETOFFSET+90+t, tempbuf, 2, 2+8+16+ROTATESPRITE_MAX);

            Bsprintf(tempbuf, "%-4d", g_player[i].frags[i] + g_player[i].ps->fraggedself);
            minitext(200, SCORESHEETOFFSET+90+t, tempbuf, 2, 2+8+16+ROTATESPRITE_MAX);

            Bsprintf(tempbuf, "%-4d", g_player[i].ping);
            minitext(235, SCORESHEETOFFSET+90+t, tempbuf, 2, 2+8+16+ROTATESPRITE_MAX);

            t += 7;
        }
    }
}
#undef SCORESHEETOFFSET

////////// TINT ACCUMULATOR //////////

typedef struct {
    int32_t r, g, b;
    // f: 0-63 scale
    int32_t maxf, sumf;
} palaccum_t;

#define PALACCUM_INITIALIZER { 0, 0, 0, 0, 0 }

/* For a picture frame F and n tints C_1, C_2, ... C_n weighted a_1, a_2,
* ... a_n (on a 0-1 scale), the faded frame is calculated as
*
*    F_new := (1-max_i(a_i))*F + d*sum_i(a_i), where
*
*    d := max_i(a_i)/sum_i(a_i).
*
* This means that
*  1) tint application is independent of their order.
*  2) going from n+1 to n tints is continuous when the leaving one has faded.
*
* But note that for more than one tint, the composite tint will in general
* change its hue as the ratio of the weights of the individual ones changes.
*/
static void palaccum_add(palaccum_t *pa, const palette_t *pal, int32_t f)
{
    f = clamp(f, 0, 63);
    if (f == 0)
        return;

    pa->maxf = max(pa->maxf, f);
    pa->sumf += f;

    pa->r += f*clamp(pal->r, 0, 63);
    pa->g += f*clamp(pal->g, 0, 63);
    pa->b += f*clamp(pal->b, 0, 63);
}

static void G_FadePalaccum(const palaccum_t *pa)
{
    videoFadePalette(tabledivide32_noinline(pa->r, pa->sumf)<<2,
        tabledivide32_noinline(pa->g, pa->sumf)<<2,
        tabledivide32_noinline(pa->b, pa->sumf)<<2, pa->maxf<<2);
}


static int32_t gtextsc(int32_t sc)
{
    return scale(sc, ud.textscale, 400);
}

////////// DISPLAYREST //////////

static int32_t G_GetWideSplitScreenCameraViewport(splitscreen_viewport_t * const viewport)
{
#ifdef SPLITSCREEN_MOD_HACKS
    if (viewport == nullptr || !G_HaveSplitScreen())
        return 0;

    int const viewIndex = G_GetSplitScreenViewForPlayer(screenpeek);
    if (viewIndex < 0 || G_GetSplitScreenViewport(viewIndex, viewport) != 0)
        return 0;

    return viewport->width > viewport->height * 2;
#else
    UNREFERENCED_PARAMETER(viewport);
    return 0;
#endif
}

static void G_DrawWideSplitScreenCameraSprite(splitscreen_viewport_t const &viewport, int32_t const x, int32_t const y,
                                              int32_t const z, int16_t const a, int16_t const picnum,
                                              int8_t const dashade, char const dapalnum, int32_t const dastat)
{
    int32_t const scaleToHeight = divscale16(viewport.height, 200);
    int32_t const virtualWidth = mulscale16(320 << 16, scaleToHeight);
    int32_t const originX = (viewport.x << 16) + (((viewport.width << 16) - virtualWidth) >> 1);
    int32_t const originY = viewport.y << 16;
    int32_t const xFull = x < 0 ? -(klabs(x) << 16) : x << 16;
    int32_t const sx = originX + mulscale16(xFull, scaleToHeight);
    int32_t const sy = originY + mulscale16(y << 16, scaleToHeight);
    int32_t const sz = mulscale16(z, scaleToHeight);

    rotatesprite(sx, sy, sz, a, picnum, dashade, dapalnum, dastat & ~RS_AUTO,
                 viewport.x, viewport.y, viewport.x + viewport.width - 1, viewport.y + viewport.height - 1);
}

static int32_t G_DrawWideSplitScreenCameraText(int16_t const i)
{
    splitscreen_viewport_t viewport {};
    if (!G_GetWideSplitScreenCameraViewport(&viewport))
        return 0;

    if (!T1(i))
    {
        G_DrawWideSplitScreenCameraSprite(viewport, 24, 33, 65536L, 0, CAMCORNER, 0, 0, 2);
        G_DrawWideSplitScreenCameraSprite(viewport, 320-26, 34, 65536L, 0, CAMCORNER+1, 0, 0, 2);
        G_DrawWideSplitScreenCameraSprite(viewport, 22, 163, 65536L, 512, CAMCORNER+1, 0, 0, 2+4);
        G_DrawWideSplitScreenCameraSprite(viewport, 310-10, 163, 65536L, 512, CAMCORNER+1, 0, 0, 2);

        if ((int32_t) totalclock&16)
            G_DrawWideSplitScreenCameraSprite(viewport, 46, 32, 65536L, 0, CAMLIGHT, 0, 0, 2);
    }
    else
    {
        int32_t flipbits = ((int32_t) totalclock<<1)&48;

        for (bssize_t x=-64; x<394; x+=64)
            for (bssize_t y=0; y<200; y+=64)
                G_DrawWideSplitScreenCameraSprite(viewport, x, y, 65536L, 0, STATIC, 0, 0, 2+flipbits);
    }

    return 1;
}

static void G_DrawCameraText(int16_t i)
{
    if (VM_OnEvent(EVENT_DISPLAYCAMERAOSD, i, screenpeek) != 0)
        return;

    if (G_DrawWideSplitScreenCameraText(i))
        return;

    if (!T1(i))
    {
        rotatesprite_win(24<<16, 33<<16, 65536L, 0, CAMCORNER, 0, 0, 2);
        rotatesprite_win((320-26)<<16, 34<<16, 65536L, 0, CAMCORNER+1, 0, 0, 2);
        rotatesprite_win(22<<16, 163<<16, 65536L, 512, CAMCORNER+1, 0, 0, 2+4);
        rotatesprite_win((310-10)<<16, 163<<16, 65536L, 512, CAMCORNER+1, 0, 0, 2);

        if ((int32_t) totalclock&16)
            rotatesprite_win(46<<16, 32<<16, 65536L, 0, CAMLIGHT, 0, 0, 2);
    }
    else
    {
        int32_t flipbits = ((int32_t) totalclock<<1)&48;
        splitscreen_viewport_t viewport {};
        bool const tall = G_GetSplitScreenViewport(G_GetSplitScreenViewForPlayer(screenpeek), &viewport) == 0 && G_IsTallViewport(viewport);
        int32_t const extraRows = tall ? 128 : 0;

        for (bssize_t x=-64; x<394; x+=64)
            for (bssize_t y=-extraRows; y<200+extraRows; y+=64)
                rotatesprite_win(ksgn(x)*(klabs(x)<<16), y<<16, 65536L, 0, STATIC, 0, 0, 2+flipbits);
    }
}

static inline void G_MoveClouds(void)
{
    int32_t i;

    if (totalclock <= g_cloudClock && totalclock >= (g_cloudClock-7))
        return;

    g_cloudClock = totalclock+6;

    g_cloudX += sintable[(fix16_to_int(g_player[screenpeek].ps->q16ang)+512)&2047]>>9;
    g_cloudY += sintable[fix16_to_int(g_player[screenpeek].ps->q16ang)&2047]>>9;

    for (i=g_cloudCnt-1; i>=0; i--)
    {
        sector[g_cloudSect[i]].ceilingxpanning = g_cloudX>>6;
        sector[g_cloudSect[i]].ceilingypanning = g_cloudY>>6;
    }
}

static void G_DrawCrosshairForPlayer(int32_t const playerNum)
{
    auto const pPlayer = g_player[playerNum].ps;
    if (pPlayer == nullptr || pPlayer->newowner != -1 || G_GetAutomapMode(playerNum) != 0 || !ud.crosshair || ud.camerasprite != -1
        || Survival_HideCrosshair(playerNum))
        return;

    ud.returnvar[0] = (160 << 16) - (pPlayer->look_ang << 15);
    ud.returnvar[1] = 100 << 16;

    int32_t const crosshairTile = VM_OnEventWithReturn(EVENT_DISPLAYCROSSHAIR, pPlayer->i, playerNum, CROSSHAIR);
    if ((unsigned)crosshairTile >= MAXTILES)
        return;

    vec2_t crosshairPos = { ud.returnvar[0], ud.returnvar[1] };
    uint8_t crosshairPal = CROSSHAIR_PAL;
    uint32_t crosshairBits = 1 | 2;
    uint32_t crosshairScale = divscale16(ud.crosshairscale, 100);

    splitscreen_viewport_t viewport {};
    if (G_GetSplitScreenViewport(G_GetSplitScreenViewForPlayer(playerNum), &viewport) == 0 && G_IsTallViewport(viewport))
        crosshairScale = scale(crosshairScale, xdim, viewport.width);  // single player's size

    auto const oldAspect = yxaspect;
    if (FURY)
    {
        crosshairPos.x = scale(crosshairPos.x - (320 << 15), ydim << 2, xdim * 3) + (320 << 15);
        crosshairPos.y = scale(crosshairPos.y - (200 << 15), (ydim << 2) * 6, (xdim * 3) * 5) + (200 << 15);
        crosshairScale = scale(crosshairScale, ydim << 2, xdim * 3) >> 1;
        crosshairPal = 0;
        crosshairBits |= 1024;
        renderSetAspect(viewingrange, 65536);
    }

    rotatesprite_win(crosshairPos.x, crosshairPos.y, crosshairScale, 0, crosshairTile, 0, crosshairPal, crosshairBits);

    if (FURY)
        renderSetAspect(viewingrange, oldAspect);
}

static void G_DrawSplitScreenQuote(int32_t const playerNum, splitscreen_viewport_t const &viewport)
{
    G_PrintGameQuotesInViewport(playerNum, viewport.x, viewport.y, viewport.x + viewport.width - 1, viewport.y + viewport.height - 1);
}

static void G_DrawSplitScreenTintOverlay(int32_t const playerNum, splitscreen_viewport_t const &viewport)
{
    if (viewport.width <= 0 || viewport.height <= 0)
        return;

    auto const pPlayer = g_player[playerNum].ps;
    if (pPlayer == nullptr)
        return;

    palaccum_t tint = PALACCUM_INITIALIZER;
    static const palette_t waterpal = { 4, 18, 63, 0 };
    static const palette_t slimepal = { 30, 63, 18, 0 };
    static const palette_t loogiepal = { 0, 63, 0, 0 };

    if (pPlayer->palette == WATERPAL)
        palaccum_add(&tint, &waterpal, 18);
    else if (pPlayer->palette == SLIMEPAL)
        palaccum_add(&tint, &slimepal, 18);

    if (ud.screenfade)
    {
        palaccum_add(&tint, &pPlayer->pals, pPlayer->pals.f);
        palaccum_add(&tint, &loogiepal, pPlayer->loogcnt >> 1);
    }

    if (tint.maxf <= 0 || tint.sumf <= 0)
        return;

    int r = clamp(tabledivide32_noinline(tint.r, tint.sumf) << 2, 0, 255);
    int g = clamp(tabledivide32_noinline(tint.g, tint.sumf) << 2, 0, 255);
    int b = clamp(tabledivide32_noinline(tint.b, tint.sumf) << 2, 0, 255);

    if ((r | g | b) == 0)
        return;

#ifdef USE_OPENGL
    if (videoGetRenderMode() >= REND_POLYMOST)
    {
        uint8_t const alpha = (uint8_t)clamp(tint.maxf << 2, 0, 252);

        if (alpha == 0)
            return;

        renderDisableFog();
        polymost_useColorOnly(true);
        polymostSet2dView();

        buildgl_setDisabled(GL_ALPHA_TEST);
        buildgl_setDisabled(GL_DEPTH_TEST);
        buildgl_setEnabled(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glColor4ub((uint8_t)r, (uint8_t)g, (uint8_t)b, alpha);
        glRecti(viewport.x, viewport.y, viewport.x + viewport.width, viewport.y + viewport.height);
        glColor4ub(255, 255, 255, 255);

        polymost_useColorOnly(false);
        renderEnableFog();
        return;
    }
#endif

    if (max(max(r, g), b) < 96)
    {
        if (r >= g && r >= b)
            r = 128;
        else if (g >= r && g >= b)
            g = 128;
        else
            b = 128;
    }

    palette_t overlay = { (uint8_t) r, (uint8_t) g, (uint8_t) b, (uint8_t) paletteGetClosestColor(r, g, b) };
    int const x1 = viewport.x << 12;
    int const x2 = (viewport.x + viewport.width - 1) << 12;
    int const y1 = viewport.y;
    int const y2 = viewport.y + viewport.height;

    for (int y = y1; y < y2; y += 2)
        drawlinergb(x1, y << 12, x2, y << 12, overlay);
}

static int32_t G_ScaleSplitScreenHudCoord(int32_t const origin, int32_t const coord, int32_t const scale)
{
    return (origin << 16) + mulscale16(coord << 16, scale);
}

static int32_t G_ScaleSplitScreenHudY(splitscreen_viewport_t const &viewport, int32_t const coord, int32_t const scale)
{
    return ((viewport.y + viewport.height) << 16) - mulscale16((200 - coord) << 16, scale);
}

static int32_t G_ScaleSplitScreenHudRight(splitscreen_viewport_t const &viewport, int32_t const fromRight, int32_t const scale)
{
    return ((viewport.x + viewport.width) << 16) - mulscale16(fromRight << 16, scale);
}

static int32_t G_ScaleSplitScreenHudRightSprite(splitscreen_viewport_t const &viewport, int32_t const fromRight,
                                                int32_t const layoutScale, int32_t const spriteScale, int32_t const picnum)
{
    int32_t x = G_ScaleSplitScreenHudRight(viewport, fromRight, layoutScale);

    if ((unsigned)picnum < MAXTILES)
        x -= mulscale16(tilesiz[picnum].x << 16, spriteScale);

    return x;
}

static int32_t G_GetSplitScreenMiniHudScale(splitscreen_viewport_t const &viewport)
{
    int32_t scale = min<int32_t>(divscale16(viewport.width, 320), divscale16(viewport.height, 200));

    if (!G_HaveSplitScreen())
        scale = ::scale(scale, 3, 4);
    else if (viewport.x == 0 && viewport.width == xdim && viewport.height < ydim)
        scale = ::scale(scale, 4, 3);
    else if (G_IsTallViewport(viewport))
        scale = ::scale(scale, 6, 5);

    return scale;
}

static void G_DrawSplitScreenHudNumber(int32_t const x, int32_t const y, int32_t const value, int32_t const shade,
                                       int32_t const pal, int32_t const x1, int32_t const y1,
                                       int32_t const x2, int32_t const y2, int32_t const scale)
{
    char numberText[12];
    Bsprintf(numberText, "%d", value);

    // Keep this out of rotatesprite_win's window-relative path; the box artwork is drawn in absolute viewport pixels too.
    int32_t const clipX2 = x2 > x1 ? x2 - 1 : x2;
    G_ScreenText(DIGITALNUM, x, y, scale, 0, 0, numberText, shade, pal,
                 RS_TOPLEFT | RS_ALIGN_L | ROTATESPRITE_FULL16, 0,
                 4 << 16, 8 << 16, 1 << 16, 0,
                 TEXT_XCENTER | TEXT_DIGITALNUMBER, x1, y1, clipX2, y2);
}

static void G_DrawSplitScreenHudMiniText(splitscreen_viewport_t const &viewport, int32_t const x, int32_t const y,
                                         char const * const text, int32_t const pal, int32_t const clipX1,
                                         int32_t const clipY1, int32_t const clipX2, int32_t const clipY2,
                                         int32_t const scale)
{
    if (text == nullptr || text[0] == '\0')
        return;

    G_ScreenText(MF_Minifont.tilenum,
                 G_ScaleSplitScreenHudCoord(viewport.x, x, scale),
                 G_ScaleSplitScreenHudY(viewport, y, scale),
                 mulscale16(MF_Minifont.zoom, scale), 0, 0, text, 0, pal,
                 RS_TOPLEFT | ROTATESPRITE_FULL16, 0,
                 MF_Minifont.emptychar.x, MF_Minifont.emptychar.y,
                 MF_Minifont.between.x, MF_Minifont.between.y,
                 MF_Minifont.textflags, clipX1, clipY1, clipX2, clipY2);
}

static int32_t G_GetSplitScreenInvAmount(DukePlayer_t const * const pPlayer)
{
    switch (pPlayer->inven_icon)
    {
    case ICON_FIRSTAID:
        return pPlayer->inv_amount[GET_FIRSTAID];
    case ICON_STEROIDS:
        return (pPlayer->inv_amount[GET_STEROIDS] + 3) >> 2;
    case ICON_HOLODUKE:
        return (pPlayer->inv_amount[GET_HOLODUKE] + 15) / 24;
    case ICON_JETPACK:
        return (pPlayer->inv_amount[GET_JETPACK] + 15) >> 4;
    case ICON_HEATS:
        return pPlayer->inv_amount[GET_HEATS] / 12;
    case ICON_SCUBA:
        return (pPlayer->inv_amount[GET_SCUBA] + 63) >> 6;
    case ICON_BOOTS:
        return pPlayer->inv_amount[GET_BOOTS] >> 1;
    default:
        return -1;
    }
}

static int32_t G_GetSplitScreenInvOn(DukePlayer_t const * const pPlayer)
{
    switch (pPlayer->inven_icon)
    {
    case ICON_HOLODUKE:
        return pPlayer->holoduke_on;
    case ICON_JETPACK:
        return pPlayer->jetpack_on;
    case ICON_HEATS:
        return pPlayer->heat_on;
    default:
        return 0x80000000;
    }
}

// Duke Match: score, place and time or lives in the top right corner of the player's view.
static void G_DrawDukeMatchHud(int32_t const playerNum, splitscreen_viewport_t const &viewport)
{
    if (!g_dukeMatchMode || DukeMatch_ScoreboardVisible() || (g_player[myconnectindex].ps->gm & MODE_MENU))
        return;

    int32_t const hudScale = G_GetSplitScreenMiniHudScale(viewport);
    int32_t const x2 = viewport.x + viewport.width - 1;
    int32_t const y2 = viewport.y + viewport.height - 1;
    char text[32];
    int32_t line = 0;

    auto const drawText = [&](int32_t const x, int32_t const y, int32_t const flags)
    {
        G_ScreenText(MF_Minifont.tilenum, x, y, mulscale16(MF_Minifont.zoom, hudScale), 0, 0, text, 0, 0,
                     RS_TOPLEFT | ROTATESPRITE_FULL16, 0, MF_Minifont.emptychar.x, MF_Minifont.emptychar.y,
                     MF_Minifont.between.x, MF_Minifont.between.y, MF_Minifont.textflags | flags,
                     viewport.x, viewport.y, x2, y2);
    };
    auto const drawLine = [&](void)
    {
        drawText(G_ScaleSplitScreenHudRight(viewport, 6, hudScale),
                 (viewport.y << 16) + mulscale16((5 + line++ * 8) << 16, hudScale), TEXT_XRIGHT);
    };

    int32_t outOf = 0;
    int32_t const place = DukeMatch_GetRank(playerNum, &outOf);

    Bsnprintf(text, sizeof(text), "Score %d", DukeMatch_GetScore(playerNum));
    drawLine();
    Bsnprintf(text, sizeof(text), "Place %d of %d", place, outOf);
    drawLine();

    int32_t const timeLeft = DukeMatch_TimeLeftSeconds();
    if (timeLeft >= 0)
    {
        Bsnprintf(text, sizeof(text), "Time %d:%02d", timeLeft / 60, timeLeft % 60);
        drawLine();
    }

    int32_t const lives = DukeMatch_LivesLeft(playerNum);
    if (lives > 0)
    {
        Bsnprintf(text, sizeof(text), "Lives %d", lives);
        drawLine();
    }
    else if (DukeMatch_IsEliminated(playerNum))
    {
        Bstrcpy(text, "Eliminated");
        drawText((viewport.x << 16) + (viewport.width << 15), (viewport.y << 16) + viewport.height * (65536 / 4), TEXT_XCENTER);
    }
}

static void G_DrawSplitScreenMiniHud(int32_t const playerNum, splitscreen_viewport_t const &viewport)
{
    static constexpr int32_t SPLITSCREEN_ARMORBOX = 6143;

    auto const pPlayer = g_player[playerNum].ps;
    if (pPlayer == nullptr)
        return;

    int const x1 = viewport.x;
    int const y1 = viewport.y;
    int const x2 = viewport.x + viewport.width - 1;
    int const y2 = viewport.y + viewport.height - 1;

    if (viewport.width <= 0 || viewport.height <= 0)
        return;

    int32_t const hudScale = G_GetSplitScreenMiniHudScale(viewport);
    int32_t const baseY = G_ScaleSplitScreenHudY(viewport, 172, hudScale);

    int const health = (sprite[pPlayer->i].pal == 1 && pPlayer->last_extra < 2) ? 1 : pPlayer->last_extra;
    int ammoWeapon = PWEAPON(playerNum, pPlayer->curr_weapon, WorksLike) == HANDREMOTE_WEAPON ? HANDBOMB_WEAPON : pPlayer->curr_weapon;
    ammoWeapon = clamp<int>(ammoWeapon, 0, MAX_WEAPONS - 1);

    int32_t const healthBoxX = G_ScaleSplitScreenHudCoord(viewport.x, 5, hudScale);
    int32_t const armorBoxX = G_ScaleSplitScreenHudCoord(viewport.x, 37, hudScale);
    int32_t const ammoBoxX = G_ScaleSplitScreenHudCoord(viewport.x, 69, hudScale);
    int32_t const textNudgeX = -mulscale16(2 << 16, hudScale);
    int32_t const healthTextX = G_ScaleSplitScreenHudCoord(viewport.x, 20, hudScale) + textNudgeX;
    int32_t const armorTextX = G_ScaleSplitScreenHudCoord(viewport.x, 53, hudScale) + textNudgeX;
    int32_t const ammoTextX = G_ScaleSplitScreenHudCoord(viewport.x, 85, hudScale) + textNudgeX;
    int32_t const textY = G_ScaleSplitScreenHudY(viewport, 183, hudScale);

    rotatesprite(healthBoxX, baseY, hudScale, 0, HEALTHBOX, 0, 21, RS_TOPLEFT, x1, y1, x2, y2);
    G_DrawSplitScreenHudNumber(healthTextX, textY, health, -16, 0, x1, y1, x2, y2, hudScale);

    rotatesprite(armorBoxX, baseY, hudScale, 0, SPLITSCREEN_ARMORBOX, 0, 21, RS_TOPLEFT, x1, y1, x2, y2);
    G_DrawSplitScreenHudNumber(armorTextX, textY, pPlayer->inv_amount[GET_SHIELD], -16, 0, x1, y1, x2, y2, hudScale);

    rotatesprite(ammoBoxX, baseY, hudScale, 0, AMMOBOX, 0, 21, RS_TOPLEFT, x1, y1, x2, y2);
    G_DrawSplitScreenHudNumber(ammoTextX, textY, pPlayer->ammo_amount[ammoWeapon], -16, 0, x1, y1, x2, y2, hudScale);

    if (pPlayer->inven_icon)
    {
        static int32_t itemIcons[ICON_MAX] = { -1, FIRSTAID_ICON, STEROIDS_ICON, HOLODUKE_ICON,
            JETPACK_ICON, HEAT_ICON, AIRTANK_ICON, BOOT_ICON };

        int32_t const inventoryBoxX = G_ScaleSplitScreenHudCoord(viewport.x, 101, hudScale);
        int32_t const inventoryIconX = G_ScaleSplitScreenHudCoord(viewport.x, 105, hudScale);
        int32_t const inventoryIconY = G_ScaleSplitScreenHudY(viewport, 179, hudScale);
        int32_t const inventoryAmountX = G_ScaleSplitScreenHudCoord(viewport.x, 127, hudScale) + textNudgeX;
        int32_t const inventoryAmountY = G_ScaleSplitScreenHudY(viewport, 188, hudScale);
        int32_t const itemTile = ((unsigned)pPlayer->inven_icon < ICON_MAX) ? itemIcons[pPlayer->inven_icon] : -1;

        rotatesprite(inventoryBoxX, G_ScaleSplitScreenHudY(viewport, 170, hudScale), hudScale, 0, INVENTORYBOX, 0, 21, RS_TOPLEFT, x1, y1, x2, y2);

        if (itemTile >= 0)
            rotatesprite(inventoryIconX, inventoryIconY, hudScale, 0, itemTile, 0, 0, RS_TOPLEFT, x1, y1, x2, y2);

        int32_t const invAmount = G_GetSplitScreenInvAmount(pPlayer);
        if (invAmount >= 0)
        {
            G_DrawSplitScreenHudNumber(inventoryAmountX, inventoryAmountY, invAmount, -16, 0, x1, y1, x2, y2, mulscale16(45056, hudScale));
        }

        int32_t const invOn = G_GetSplitScreenInvOn(pPlayer);
        if (pPlayer->inven_icon >= ICON_SCUBA)
            G_DrawSplitScreenHudMiniText(viewport, 118, 179, "Auto", 2, x1, y1, x2, y2, hudScale);
        else if (invOn > 0)
            G_DrawSplitScreenHudMiniText(viewport, 120, 179, "On", 0, x1, y1, x2, y2, hudScale);
        else if ((uint32_t)invOn != 0x80000000)
            G_DrawSplitScreenHudMiniText(viewport, 120, 179, "Off", 2, x1, y1, x2, y2, hudScale);
    }

    int32_t const accessScale = mulscale16(32768, hudScale);
    int32_t const accessSpacing = mulscale16(14 << 16, hudScale);
    int32_t accessX = G_ScaleSplitScreenHudRightSprite(viewport, 6, hudScale, accessScale, ACCESSCARD);

    if (pPlayer->got_access & 2)
    {
        rotatesprite(accessX, G_ScaleSplitScreenHudY(viewport, 180, hudScale), accessScale, 0, ACCESSCARD, 0, 21, RS_TOPLEFT, x1, y1, x2, y2);
        accessX -= accessSpacing;
    }
    if (pPlayer->got_access & 4)
    {
        rotatesprite(accessX, G_ScaleSplitScreenHudY(viewport, 176, hudScale), accessScale, 0, ACCESSCARD, 0, 23, RS_TOPLEFT, x1, y1, x2, y2);
        accessX -= accessSpacing;
    }
    if (pPlayer->got_access & 1)
        rotatesprite(accessX, G_ScaleSplitScreenHudY(viewport, 180, hudScale), accessScale, 0, ACCESSCARD, 0, 0, RS_TOPLEFT, x1, y1, x2, y2);
}

// Black, opaque.
static void G_FillScreenRect(int32_t const x, int32_t const y, int32_t const width, int32_t const height)
{
#ifdef USE_OPENGL
    if (videoGetRenderMode() >= REND_POLYMOST)
    {
        renderDisableFog();
        polymost_useColorOnly(true);
        polymostSet2dView();

        buildgl_setDisabled(GL_ALPHA_TEST);
        buildgl_setDisabled(GL_DEPTH_TEST);
        buildgl_setDisabled(GL_BLEND);
        glColor4ub(0, 0, 0, 255);
        glRecti(x, y, x + width, y + height);
        glColor4ub(255, 255, 255, 255);

        polymost_useColorOnly(false);
        renderEnableFog();
        return;
    }
#endif

    for (int row = y; row < y + height; ++row)
        renderDrawLine(x << 12, row << 12, (x + width - 1) << 12, row << 12, blackcol);
}

static void G_DrawAutomap(DukePlayer_t *pp, splitscreen_viewport_t const *viewport);

static void G_DrawSplitScreenOverlayForPlayer(int32_t const playerNum)
{
    splitscreen_viewport_t viewport {};
    if ((unsigned)playerNum >= MAXPLAYERS || g_player[playerNum].ps == nullptr)
        return;

    int viewIndex = -1;
    int const splitPlayerCount = G_GetSplitScreenPlayerCount();
    for (int i = 0; i < splitPlayerCount; ++i)
    {
        if (G_GetSplitScreenPlayer(i) == playerNum)
        {
            viewIndex = i;
            break;
        }
    }

    if (viewIndex < 0 || G_GetSplitScreenViewport(viewIndex, &viewport) != 0 || viewport.width <= 0 || viewport.height <= 0)
        return;

    int const savedPeek = screenpeek;

    screenpeek = playerNum;
    videoSetViewableArea(viewport.x, viewport.y, viewport.x + viewport.width - 1, viewport.y + viewport.height - 1);

    auto const pPlayer = g_player[playerNum].ps;

    int32_t const mapMode = G_GetAutomapMode(playerNum);

    // Survival: a player waiting to enter, or a dead one looking from elsewhere, has no HUD of their own.
    if (g_survivalMode && (Survival_PlayerParked(playerNum) || Survival_WatchedPlayer(playerNum) >= 0 || Survival_DownCamera(playerNum)))
    {
        G_DrawSplitScreenQuote(playerNum, viewport);
        Survival_DrawHud(playerNum, viewport.x, viewport.y, viewport.width, viewport.height);
        videoSetViewableArea(viewport.x, viewport.y, viewport.x + viewport.width - 1, viewport.y + viewport.height - 1);
        screenpeek = savedPeek;
        return;
    }

    if (ud.camerasprite == -1 && mapMode != 2)
    {
        if (pPlayer->newowner >= 0)
            G_DrawCameraText(pPlayer->newowner);
        else
        {
            // The weapon, the mask and what a mod draws with them stay at the bottom of a tall view.
            int32_t const tallYOffset = G_GetTallViewportYOffset(viewport);
            rotatesprite_y_offset += tallYOffset;

            P_DisplayWeapon();

            if (pPlayer->over_shoulder_on == 0)
                P_DisplayScuba();

            rotatesprite_y_offset -= tallYOffset;
        }
    }

    if (ud.camerasprite == -1 && mapMode > 0)
        G_DrawAutomap(pPlayer, &viewport);

    if (pPlayer->invdisptime > 0)
        G_DrawInventory(pPlayer);

    if (VM_OnEvent(EVENT_DISPLAYSBAR, pPlayer->i, playerNum) == 0)
    {
        if (ud.config.SplitScreenHudStyle == HUD_STYLE_SPLITSCREEN)
            G_DrawSplitScreenMiniHud(playerNum, viewport);
        else
            G_DrawStatusBar(playerNum);
    }

    videoSetViewableArea(viewport.x, viewport.y, viewport.x + viewport.width - 1, viewport.y + viewport.height - 1);
    G_DrawSplitScreenQuote(playerNum, viewport);
    G_DrawDukeMatchHud(playerNum, viewport);
    G_DrawCrosshairForPlayer(playerNum);
    G_DrawSplitScreenTintOverlay(playerNum, viewport);

    if (g_survivalMode)
        Survival_DrawHud(playerNum, viewport.x, viewport.y, viewport.width, viewport.height);
    else if (Survival_CoopMarks())
        Survival_DrawCoopMarks(playerNum, viewport.x, viewport.y, viewport.width, viewport.height);

    screenpeek = savedPeek;
}

static void G_DrawOverheadMap(int32_t cposx, int32_t cposy, int32_t czoom, int16_t cang, vec2_t const &playerPos)
{
    int32_t i, j, k, l, x1, y1, x2=0, y2=0, x3, y3, x4, y4, ox, oy, xoff, yoff;
    int32_t dax, day, cosang, sinang, xspan, yspan, sprx, spry;
    int32_t xrepeat, yrepeat, z1, z2, startwall, endwall, tilenum, daang;
    int32_t xvect, yvect, xvect2, yvect2;
    int32_t ratio, heinum, sinang2, cosang2;
    int16_t p;
    char col;
    uwallptr_t wal, wal2;
    spritetype *spr;

    int32_t tmpydim = (xdim*5)/8;

    renderSetAspect(65536, divscale16(tmpydim*320, xdim*200));

    xvect = sintable[(-cang)&2047] * czoom;
    yvect = sintable[(1536-cang)&2047] * czoom;
    xvect2 = mulscale16(xvect, yxaspect);
    yvect2 = mulscale16(yvect, yxaspect);

    renderDisableFog();

    //Draw red lines
    for (i=numsectors-1; i>=0; i--)
    {
        if (!bitmap_test(show2dsector, i)) continue;

        startwall = sector[i].wallptr;
        endwall = sector[i].wallptr + sector[i].wallnum;

        z1 = sector[i].ceilingz;
        z2 = sector[i].floorz;

        for (j=startwall, wal=(uwallptr_t)&wall[startwall]; j<endwall; j++, wal++)
        {
            k = wal->nextwall;
            if (k < 0) continue;

            if (sector[wal->nextsector].ceilingz == z1 && sector[wal->nextsector].floorz == z2)
                    if (((wal->cstat|wall[wal->nextwall].cstat)&(16+32)) == 0) continue;

            if (!bitmap_test(show2dsector, wal->nextsector))
                col = editorcolors[7];
            else continue;

            ox = wal->x-cposx;
            oy = wal->y-cposy;
            x1 = dmulscale16(ox, xvect, -oy, yvect)+(xdim<<11);
            y1 = dmulscale16(oy, xvect2, ox, yvect2)+(ydim<<11);

            wal2 = (uwallptr_t)&wall[wal->point2];
            ox = wal2->x-cposx;
            oy = wal2->y-cposy;
            x2 = dmulscale16(ox, xvect, -oy, yvect)+(xdim<<11);
            y2 = dmulscale16(oy, xvect2, ox, yvect2)+(ydim<<11);

            renderDrawLine(x1, y1, x2, y2, col);
        }
    }

    renderEnableFog();

    //Draw sprites
    k = g_player[screenpeek].ps->i;
    if (!FURY) for (i=numsectors-1; i>=0; i--)
    {
        if (!bitmap_test(show2dsector, i)) continue;
        for (j=headspritesect[i]; j>=0; j=nextspritesect[j])
        {
            spr = &sprite[j];

            if (j == k || (spr->cstat&0x8000) || spr->cstat == 257 || spr->xrepeat == 0) continue;

            col = editorcolors[6]; //cyan
            if (spr->cstat&1) col = editorcolors[5]; //magenta

            sprx = spr->x;
            spry = spr->y;

            if ((spr->cstat&257) != 0) switch (spr->cstat & CSTAT_SPRITE_ALIGNMENT)
            {
            case CSTAT_SPRITE_ALIGNMENT_FACING:
                //                    break;

                ox = sprx-cposx;
                oy = spry-cposy;
                x1 = dmulscale16(ox, xvect, -oy, yvect);
                y1 = dmulscale16(oy, xvect2, ox, yvect2);

                ox = (sintable[(spr->ang+512)&2047]>>7);
                oy = (sintable[(spr->ang)&2047]>>7);
                x2 = dmulscale16(ox, xvect, -oy, yvect);
                y2 = dmulscale16(oy, xvect, ox, yvect);

                x3 = mulscale16(x2, yxaspect);
                y3 = mulscale16(y2, yxaspect);

                renderDrawLine(x1-x2+(xdim<<11), y1-y3+(ydim<<11),
                    x1+x2+(xdim<<11), y1+y3+(ydim<<11), col);
                renderDrawLine(x1-y2+(xdim<<11), y1+x3+(ydim<<11),
                    x1+x2+(xdim<<11), y1+y3+(ydim<<11), col);
                renderDrawLine(x1+y2+(xdim<<11), y1-x3+(ydim<<11),
                    x1+x2+(xdim<<11), y1+y3+(ydim<<11), col);
                break;

            case CSTAT_SPRITE_ALIGNMENT_WALL:
                if (spr->picnum == LASERLINE)
                {
                    x1 = sprx;
                    y1 = spry;
                    tilenum = spr->picnum;
                    xoff = picanm[tilenum].xofs + spr->xoffset;
                    if ((spr->cstat&4) > 0) xoff = -xoff;
                    k = spr->ang;
                    l = spr->xrepeat;
                    dax = sintable[k&2047]*l;
                    day = sintable[(k+1536)&2047]*l;
                    l = tilesiz[tilenum].x;
                    k = (l>>1)+xoff;
                    x1 -= mulscale16(dax, k);
                    x2 = x1+mulscale16(dax, l);
                    y1 -= mulscale16(day, k);
                    y2 = y1+mulscale16(day, l);

                    ox = x1-cposx;
                    oy = y1-cposy;
                    x1 = dmulscale16(ox, xvect, -oy, yvect);
                    y1 = dmulscale16(oy, xvect2, ox, yvect2);

                    ox = x2-cposx;
                    oy = y2-cposy;
                    x2 = dmulscale16(ox, xvect, -oy, yvect);
                    y2 = dmulscale16(oy, xvect2, ox, yvect2);

                    renderDrawLine(x1+(xdim<<11), y1+(ydim<<11),
                        x2+(xdim<<11), y2+(ydim<<11), col);
                }

                break;

            case CSTAT_SPRITE_ALIGNMENT_FLOOR:
            case CSTAT_SPRITE_ALIGNMENT_SLOPE:
                heinum = spriteGetSlope(j);
                ratio = ksqrt(heinum * heinum + 16777216);
                tilenum = spr->picnum;
                xoff = picanm[tilenum].xofs;
                yoff = picanm[tilenum].yofs;
                if ((spr->cstat & CSTAT_SPRITE_ALIGNMENT) != CSTAT_SPRITE_ALIGNMENT_SLOPE)
                {
                    xoff += spr->xoffset;
                    yoff += spr->yoffset;
                }
                if ((spr->cstat&4) > 0) xoff = -xoff;
                if ((spr->cstat&8) > 0) yoff = -yoff;

                k = spr->ang;
                cosang = sintable[(k+512)&2047];
                sinang = sintable[k&2047];
                cosang2 = divscale12(cosang, ratio);
                sinang2 = divscale12(sinang, ratio);
                xspan = tilesiz[tilenum].x;
                xrepeat = spr->xrepeat;
                yspan = tilesiz[tilenum].y;
                yrepeat = spr->yrepeat;

                dax = ((xspan>>1)+xoff)*xrepeat;
                day = ((yspan>>1)+yoff)*yrepeat;
                x1 = sprx + dmulscale16(sinang, dax, cosang2, day);
                y1 = spry + dmulscale16(sinang2, day, -cosang, dax);
                l = xspan*xrepeat;
                x2 = x1 - mulscale16(sinang, l);
                y2 = y1 + mulscale16(cosang, l);
                l = yspan*yrepeat;
                k = -mulscale16(cosang2, l);
                x3 = x2+k;
                x4 = x1+k;
                k = -mulscale16(sinang2, l);
                y3 = y2+k;
                y4 = y1+k;

                ox = x1-cposx;
                oy = y1-cposy;
                x1 = dmulscale16(ox, xvect, -oy, yvect);
                y1 = dmulscale16(oy, xvect2, ox, yvect2);

                ox = x2-cposx;
                oy = y2-cposy;
                x2 = dmulscale16(ox, xvect, -oy, yvect);
                y2 = dmulscale16(oy, xvect2, ox, yvect2);

                ox = x3-cposx;
                oy = y3-cposy;
                x3 = dmulscale16(ox, xvect, -oy, yvect);
                y3 = dmulscale16(oy, xvect2, ox, yvect2);

                ox = x4-cposx;
                oy = y4-cposy;
                x4 = dmulscale16(ox, xvect, -oy, yvect);
                y4 = dmulscale16(oy, xvect2, ox, yvect2);

                renderDrawLine(x1+(xdim<<11), y1+(ydim<<11),
                    x2+(xdim<<11), y2+(ydim<<11), col);

                renderDrawLine(x2+(xdim<<11), y2+(ydim<<11),
                    x3+(xdim<<11), y3+(ydim<<11), col);

                renderDrawLine(x3+(xdim<<11), y3+(ydim<<11),
                    x4+(xdim<<11), y4+(ydim<<11), col);

                renderDrawLine(x4+(xdim<<11), y4+(ydim<<11),
                    x1+(xdim<<11), y1+(ydim<<11), col);

                break;
            }
        }
    }

    renderDisableFog();

    //Draw white lines
    for (i=numsectors-1; i>=0; i--)
    {
        if (!bitmap_test(show2dsector, i)) continue;

        startwall = sector[i].wallptr;
        endwall = sector[i].wallptr + sector[i].wallnum;

        k = -1;
        for (j=startwall, wal=(uwallptr_t)&wall[startwall]; j<endwall; j++, wal++)
        {
            if (wal->nextwall >= 0) continue;

            if (tilesiz[wal->picnum].x == 0) continue;
            if (tilesiz[wal->picnum].y == 0) continue;

            if (j == k)
            {
                x1 = x2;
                y1 = y2;
            }
            else
            {
                ox = wal->x-cposx;
                oy = wal->y-cposy;
                x1 = dmulscale16(ox, xvect, -oy, yvect)+(xdim<<11);
                y1 = dmulscale16(oy, xvect2, ox, yvect2)+(ydim<<11);
            }

            k = wal->point2;
            wal2 = (uwallptr_t)&wall[k];
            ox = wal2->x-cposx;
            oy = wal2->y-cposy;
            x2 = dmulscale16(ox, xvect, -oy, yvect)+(xdim<<11);
            y2 = dmulscale16(oy, xvect2, ox, yvect2)+(ydim<<11);

            renderDrawLine(x1, y1, x2, y2, editorcolors[7]);
        }
    }

    renderEnableFog();

    videoSetCorrectedAspect();

    for (TRAVERSE_CONNECT(p))
    {
        if (ud.scrollmode && p == screenpeek && p == myconnectindex) continue;
        if (G_HaveSplitScreen() && !G_IsSplitScreenPlayerActive(p)) continue;

        auto const pPlayer = g_player[p].ps;
        auto const pSprite = (uspriteptr_t)&sprite[pPlayer->i];

        ox = pSprite->x - cposx;
        oy = pSprite->y - cposy;
        daang = (pSprite->ang - cang) & 2047;
        if (p == screenpeek)
        {
            ox = 0;
            oy = 0;
            daang = 0;
        }
        x1 = mulscale16(ox, xvect) - mulscale16(oy, yvect);
        y1 = mulscale16(oy, xvect2) + mulscale16(ox, yvect2);

        if (p == screenpeek || GTFLAGS(GAMETYPE_OTHERPLAYERSINMAP))
        {
            if (pSprite->xvel > 16 && pPlayer->on_ground)
                i = APLAYERTOP+(((int32_t) totalclock>>4)&3);
            else
                i = APLAYERTOP;

            i = VM_OnEventWithReturn(EVENT_DISPLAYOVERHEADMAPPLAYER, pPlayer->i, p, i);

            if (i < 0)
                continue;

            j = max(0, pPlayer->truefz - pPlayer->pos.z) >> 8;
            j = mulscale16(czoom * (pSprite->yrepeat + j), yxaspect);

            if (j < 22000) j = 22000;
            else if (j > (65536<<1)) j = (65536<<1);

            rotatesprite_win(p == screenpeek ? playerPos.x : (x1<<4)+(xdim<<15), p == screenpeek ? playerPos.y : (y1<<4)+(ydim<<15), j, daang, i, pSprite->shade,
                P_GetOverheadPal(pPlayer), 0);
        }
    }
}

// The automap of the player at screenpeek; "viewport": his view in split-screen, else nullptr.
static void G_DrawAutomap(DukePlayer_t * const pp, splitscreen_viewport_t const * const viewport)
{
    int32_t const mapMode = G_GetAutomapMode(screenpeek);
    // smoothratio = min(max(smoothratio,0),65536);
    int32_t const smoothratio = calc_smoothratio(totalclock, ototalclock);
    int32_t cposx, cposy, cang;

    G_DoInterpolations(smoothratio);

    if (ud.scrollmode == 0 || screenpeek != myconnectindex)
    {
        if (pp->newowner == -1 && !ud.pause_on)
        {
            cposx = pp->opos.x + mulscale16(pp->pos.x-pp->opos.x, smoothratio);
            cposy = pp->opos.y + mulscale16(pp->pos.y-pp->opos.y, smoothratio);
            cang = fix16_to_int(pp->oq16ang) + mulscale16((fix16_to_int(pp->q16ang+F16(1024)-pp->oq16ang)&2047)-1024, smoothratio);
        }
        else
        {
            cposx = pp->opos.x;
            cposy = pp->opos.y;
            cang = fix16_to_int(pp->oq16ang);
        }
    }
    else
    {
#ifdef __ANDROID__
        CONTROL_Android_ScrollMap(&ud.fola, &ud.folx, &ud.foly, &pp->zoom);
#else
        if (!ud.pause_on)
        {
            ud.fola += ud.folavel>>3;
            ud.folx += (ud.folfvel*sintable[(512-ud.fola)&2047] + ud.folsvel*sintable[(ud.fola)&2047])>>14;
            ud.foly += (ud.folfvel*sintable[(1024-ud.fola)&2047] + ud.folsvel*sintable[(ud.fola-512)&2047])>>14;
        }
#endif
        cposx = ud.folx;
        cposy = ud.foly;
        cang = ud.fola;
    }

    vec2_t playerPos = { xdim<<15, ydim<<15 };
    int32_t zoom = pp->zoom;

    if (viewport)
    {
        // as much of the map as on a whole screen
        zoom = max<int32_t>(1, Blrintf(zoom * min(viewport->width / (double)xdim, viewport->height / (double)ydim)));

        // The map is drawn around the middle of the screen: take the place there that has the player in
        // the middle of his view.
        playerPos = { (viewport->x<<16) + (viewport->width<<15), (viewport->y<<16) + (viewport->height<<15) };

        double const dx = (playerPos.x - (xdim<<15)) * (16384.0 / 65536.0) / zoom;
        double const dy = (playerPos.y - (ydim<<15)) * (16384.0 / 65536.0) / zoom;
        double const cosine = sintable[(-cang)&2047] * (1.0/16384.0), sine = sintable[(1536-cang)&2047] * (1.0/16384.0);

        cposx -= Blrintf(dx * cosine + dy * sine);
        cposy -= Blrintf(dy * cosine - dx * sine);
    }

    if (mapMode == 2)
    {
        if (viewport)
            G_FillScreenRect(viewport->x, viewport->y, viewport->width, viewport->height);
        else
        {
            videoClearViewableArea(0L);
#ifdef USE_OPENGL
            if (videoGetRenderMode() >= REND_POLYMOST)
            {
                G_DrawBackground(); // Necessary GL fills the entire screen with black
            }
#endif
        }
        renderDrawMapView(cposx, cposy, zoom, cang);
    }
    G_DrawOverheadMap(cposx, cposy, zoom, cang, playerPos);

    G_RestoreInterpolations();

    int32_t const textret = VM_OnEvent(EVENT_DISPLAYOVERHEADMAPTEXT, pp->i, screenpeek);

    if (textret == 0 && mapMode == 2)
    {
        const int32_t a = (ud.screen_size > 0) ? 147 : 179;
        char const * levelname = g_mapInfo[ud.volume_number*MAXLEVELS + ud.level_number].name;
        char const * const volumename = G_HaveUserMap() || (G_GetLogoFlags() & LOGO_HIDEEPISODE) ? NULL : g_volumeNames[ud.volume_number];

        if (G_HaveUserMap())
            levelname = boardfilename;

        if (viewport)
        {
            int32_t const x2 = viewport->x + viewport->width - 1, y2 = viewport->y + viewport->height - 1;
            int32_t const scale = G_GetSplitScreenMiniHudScale(*viewport);
            G_DrawSplitScreenHudMiniText(*viewport, 5, a+6, volumename, 0, viewport->x, viewport->y, x2, y2, scale);
            G_DrawSplitScreenHudMiniText(*viewport, 5, a+6+6, levelname, 0, viewport->x, viewport->y, x2, y2, scale);
        }
        else
        {
            if (volumename)
                minitext(5, a+6, volumename, 0, 2+8+16+256);
            minitext(5, a+6+6, levelname, 0, 2+8+16+256);
        }
    }
}

#define printcoordsline(fmt, ...) do { \
    Bsprintf(tempbuf, fmt, ## __VA_ARGS__); \
    printext256(x, y+=9, COLOR_WHITE, -1, tempbuf, 0); \
} while (0)

#if 1//def DEBUGGINGAIDS
sprstat_t g_spriteStat;
#endif

static void G_PrintCoords(int32_t snum)
{
    const int32_t x = g_Debug ? 288 : 1;
    int32_t y = 0;

    auto const ps = g_player[snum].ps;
    const int32_t sectnum = ps->cursectnum;

    if ((g_gametypeFlags[ud.coop] & GAMETYPE_FRAGBAR))
    {
        if (ud.multimode > 4)
            y = 32;
        else if (g_netServer || ud.multimode > 1)
            y = 24;
    }
    y -= 8;
    printcoordsline("XYZ= (%d, %d, %d)", ps->pos.x, ps->pos.y, ps->pos.z);
    char ang[16], horiz[16], horizoff[16];
    fix16_to_str(ps->q16ang, ang, 2);
    fix16_to_str(ps->q16horiz, horiz, 2);
    fix16_to_str(ps->q16horizoff, horizoff, 2);
    printcoordsline("A/H/HO= %s, %s, %s", ang, horiz, horizoff);
    printcoordsline("VEL= (%d, %d, %d) + (%d, %d, 0)",
        ps->vel.x>>14, ps->vel.y>>14, ps->vel.z, ps->fric.x>>5, ps->fric.y>>5);
    printcoordsline("OG= %d  SBRIDGE=%d SBS=%d", ps->on_ground, ps->spritebridge, ps->sbs);
    if (sectnum >= 0)
        printcoordsline("SECT= %d (LO=%d EX=%d)", sectnum,
            TrackerCast(sector[sectnum].lotag), TrackerCast(sector[sectnum].extra));
    else
        printcoordsline("SECT= %d", sectnum);
    //    Bsprintf(tempbuf,"SEED= %d",randomseed);
    //    printext256(x,y+45,COLOR_WHITE,-1,tempbuf,0);
    printcoordsline("FZ= %d CZ=%d", actor[ps->i].floorz, actor[ps->i].ceilingz);
    printcoordsline("THOLD= %d", ps->transporter_hold);

    if (ud.coords < 2)
        return;

    y += 7;
    printcoordsline("GAMETIC= %u, TOTALCLOCK=%d", g_moveThingsCount, (int32_t) totalclock);
#if 1//def DEBUGGINGAIDS
    printcoordsline("NUMSPRITES= %d", Numsprites);
    if (g_moveThingsCount > g_spriteStat.lastgtic + REALGAMETICSPERSEC)
    {
        g_spriteStat.lastgtic = g_moveThingsCount;
        g_spriteStat.lastnumins = g_spriteStat.numins;
        g_spriteStat.numins = 0;
    }
    printcoordsline("INSERTIONS/s= %u", g_spriteStat.lastnumins);
    printcoordsline("ONSCREEN= %d", g_spriteStat.numonscreen);
#endif

#ifdef USE_OPENGL
    if (ud.coords < 3)
        return;

    y += 7;
    printcoordsline("VR=%.03f  YX=%.03f", (double) dr_viewingrange/65536.0, (double) dr_yxaspect/65536.0);
    //   y=16;

    printcoordsline("rendmode= %d", videoGetRenderMode());
    printcoordsline("r_ambientlight= %.03f", r_ambientlight);

    if (rendmode >= 3)
    {
        if (!polymost_useindexedtextures()
#ifdef POLYMER
            && (rendmode != 4 || pr_artmapping)
#endif
            )
        {
            printcoordsline("r_usenewshading= %d", r_usenewshading);
        }

        if (rendmode == 3)
            printcoordsline("r_useindexedcolortextures= %d", r_useindexedcolortextures);
#ifdef POLYMER
        else
            printcoordsline("r_pr_artmapping= %d", pr_artmapping);
#endif
        printcoordsline("r_usetileshades= %d", r_usetileshades);
        printcoordsline("r_texfilter= %s", glfiltermodes[gltexfiltermode].name);
    }
#endif
}

static void G_ShowCacheLocks(void)
{
    if (offscreenrendering)
        return;

    int k = 0;

#if !defined DEBUG_ALLOCACHE_AS_MALLOC
    auto indexes = g_cache.getIndex();

    for (int i=g_cache.numBlocks()-1; i>=0; i--)
    {
        if ((*indexes[i].lock) != CACHE1D_LOCKED && (*indexes[i].lock) != 1)
        {
            if (k >= ydim-12)
                break;

            Bsprintf(tempbuf, "Locked- %d: Leng:%d, Lock:%d", i, indexes[i].leng, *indexes[i].lock);
            printext256(0L, k, COLOR_WHITE, -1, tempbuf, 1);
            k += 6;
        }
    }
#endif

    if (k < ydim-12)
        k += 6;

    for (int i=10; i>=0; i--)
    {
        if (rts_lumplockbyte[i] >= CACHE1D_LOCKED)
        {
            if (k >= ydim-12)
                break;

            Bsprintf(tempbuf, "RTS Locked %d:", i);
            printext256(0, k, COLOR_WHITE, -1, tempbuf, 1);
            k += 6;
        }
    }

    if (k >= ydim-12 && k<ydim-6)
        printext256(0, k, COLOR_WHITE, -1, "(MORE . . .)", 1);

    // sounds
    if (xdim < 640)
        return;

    k = 0;

    for (int i=0; i<=g_highestSoundIdx; i++)
    {
        if (g_sounds[i]->playing > 0)
        {
            for (int j = 0; j < MAXSOUNDINSTANCES; j++)
            {
                if (k >= ydim-12)
                    return;

                if (g_sounds[i]->voices[j].handle <= 0)
                    continue;

                Bsprintf(tempbuf, "snd %d_%d: voice %d, ow %d", i, j, g_sounds[i]->voices[j].handle, g_sounds[i]->voices[j].owner);
                printext256(160, k, COLOR_WHITE, -1, tempbuf, 1);

                k += 6;
            }
        }
    }
}
#define LOW_FPS (min<unsigned>((unsigned)(r_maxfps - 1), 59))
#define SLOW_VM_TIME 5
#define SLOW_FRAME_TIME (1000.0 / LOW_FPS - SLOW_VM_TIME)

#if defined GEKKO
# define FPS_YOFFSET 16
#else
# define FPS_YOFFSET 0
#endif

#define FPS_COLOR(x) ((x) ? COLOR_RED : COLOR_WHITE)

static void G_PrintFPS(void)
{
    static int32_t frameCount;
    static double cumulativeFrameDelay;
    static double lastFrameTime;
    static float lastFPS, minFPS = std::numeric_limits<float>::max(), maxFPS;
    static double minGameUpdate = std::numeric_limits<double>::max(), maxGameUpdate;

    double frameTime = timerGetFractionalTicks();
    double frameDelay = frameTime - lastFrameTime;
    cumulativeFrameDelay += frameDelay;

    if (frameDelay >= 0)
    {
        int32_t x = (xdim <= 640);

        if (ud.showfps)
        {
            int32_t chars = Bsprintf(tempbuf, "%.1f ms, %5.1f fps", frameDelay, lastFPS);

            printext256(windowxy2.x-(chars<<(3-x))+1, windowxy1.y+2+FPS_YOFFSET, 0, -1, tempbuf, x);
            printext256(windowxy2.x-(chars<<(3-x)), windowxy1.y+1+FPS_YOFFSET,
                FPS_COLOR(lastFPS < LOW_FPS), -1, tempbuf, x);

            if (ud.showfps > 1)
            {
                chars = Bsprintf(tempbuf, "max: %5.1f fps", maxFPS);

                printext256(windowxy2.x-(chars<<(3-x))+1, windowxy1.y+10+2+FPS_YOFFSET, 0, -1, tempbuf, x);
                printext256(windowxy2.x-(chars<<(3-x)), windowxy1.y+10+FPS_YOFFSET,
                    FPS_COLOR(maxFPS < LOW_FPS), -1, tempbuf, x);

                chars = Bsprintf(tempbuf, "min: %5.1f fps", minFPS);

                printext256(windowxy2.x-(chars<<(3-x))+1, windowxy1.y+20+2+FPS_YOFFSET, 0, -1, tempbuf, x);
                printext256(windowxy2.x-(chars<<(3-x)), windowxy1.y+20+FPS_YOFFSET,
                    FPS_COLOR(minFPS < LOW_FPS), -1, tempbuf, x);
            }
            if (ud.showfps > 2)
            {
                if (g_gameUpdateTime > maxGameUpdate) maxGameUpdate = g_gameUpdateTime;
                if (g_gameUpdateTime < minGameUpdate) minGameUpdate = g_gameUpdateTime;

                chars = Bsprintf(tempbuf, "Game Update: %2.2f ms + draw: %2.2f ms", g_gameUpdateTime, g_gameUpdateAndDrawTime);

                printext256(windowxy2.x-(chars<<(3-x))+1, windowxy1.y+30+2+FPS_YOFFSET, 0, -1, tempbuf, x);
                printext256(windowxy2.x-(chars<<(3-x)), windowxy1.y+30+FPS_YOFFSET,
                    FPS_COLOR(g_gameUpdateAndDrawTime >= SLOW_FRAME_TIME), -1, tempbuf, x);

                chars = Bsprintf(tempbuf, "GU min/max/avg: %5.2f/%5.2f/%5.2f ms", minGameUpdate, maxGameUpdate, g_gameUpdateAvgTime);

                printext256(windowxy2.x-(chars<<(3-x))+1, windowxy1.y+40+2+FPS_YOFFSET, 0, -1, tempbuf, x);
                printext256(windowxy2.x-(chars<<(3-x)), windowxy1.y+40+FPS_YOFFSET,
                    FPS_COLOR(maxGameUpdate >= SLOW_FRAME_TIME), -1, tempbuf, x);

                chars = Bsprintf(tempbuf, "G_MoveActors(): %.3f ms", g_moveActorsTime);

                printext256(windowxy2.x-(chars<<(3-x))+1, windowxy1.y+50+2+FPS_YOFFSET, 0, -1, tempbuf, x);
                printext256(windowxy2.x-(chars<<(3-x)), windowxy1.y+50+FPS_YOFFSET,
                    FPS_COLOR(g_moveActorsTime >= SLOW_VM_TIME), -1, tempbuf, x);

                chars = Bsprintf(tempbuf, "G_MoveWorld(): %.3f ms", g_moveWorldTime);

                printext256(windowxy2.x-(chars<<(3-x))+1, windowxy1.y+60+2+FPS_YOFFSET, 0, -1, tempbuf, x);
                printext256(windowxy2.x-(chars<<(3-x)), windowxy1.y+60+FPS_YOFFSET,
                    FPS_COLOR(g_moveWorldTime >= SLOW_VM_TIME), -1, tempbuf, x);
            }

            // lag meter
            if (g_netClientPeer)
            {
                chars = Bsprintf(tempbuf, "%d +- %d ms", (g_netClientPeer->lastRoundTripTime + g_netClientPeer->roundTripTime)/2,
                    (g_netClientPeer->lastRoundTripTimeVariance + g_netClientPeer->roundTripTimeVariance)/2);

                printext256(windowxy2.x-(chars<<(3-x))+1, windowxy1.y+30+2+FPS_YOFFSET, 0, -1, tempbuf, x);
                printext256(windowxy2.x-(chars<<(3-x)), windowxy1.y+30+1+FPS_YOFFSET, FPS_COLOR(g_netClientPeer->lastRoundTripTime > 200), -1, tempbuf, x);
            }
        }

        if (cumulativeFrameDelay >= 1000.0)
        {
            lastFPS = 1000.f * frameCount / cumulativeFrameDelay;
            g_frameRate = Blrintf(lastFPS);
            frameCount = 0;
            cumulativeFrameDelay = 0.0;

            if (ud.showfps > 1)
            {
                if (lastFPS > maxFPS) maxFPS = lastFPS;
                if (lastFPS < minFPS) minFPS = lastFPS;

                static int secondCounter;

                if (++secondCounter >= ud.frameperiod)
                {
                    maxFPS = (lastFPS + maxFPS) * .5f;
                    minFPS = (lastFPS + minFPS) * .5f;
                    maxGameUpdate = (g_gameUpdateTime + maxGameUpdate) * 0.5;
                    minGameUpdate = (g_gameUpdateTime + minGameUpdate) * 0.5;
                    secondCounter = 0;
                }
            }
        }
        frameCount++;
    }
    lastFrameTime = frameTime;
}

#undef FPS_COLOR

void G_DisplayRest(int32_t smoothratio)
{
    MICROPROFILE_SCOPEI("Game", EDUKE32_FUNCTION, MP_YELLOWGREEN);

    int32_t i, j;
    palaccum_t tint = PALACCUM_INITIALIZER;

    auto const pp = g_player[screenpeek].ps;
    bool const haveSplitScreen = G_HaveSplitScreen() != 0;
    // Survival, one player: down, the camera is outside them, and shows no HUD of their own.
    bool const survivalAway = g_survivalMode && (Survival_PlayerParked(screenpeek) || Survival_DownCamera(screenpeek));
#ifdef SPLITSCREEN_MOD_HACKS
    bool const legacySharedSplitTint = !haveSplitScreen;
    auto const pp2View = legacySharedSplitTint ? G_GetSplitScreenPlayer(1) : -1;
    auto const pp2 = pp2View >= 0 ? g_player[pp2View].ps : NULL;
#endif

#ifdef USE_OPENGL
    // this takes care of fullscreen tint for OpenGL
    if (videoGetRenderMode() >= REND_POLYMOST)
    {
        polytint_t & fstint = hictinting[MAXPALOOKUPS-1];

        if (haveSplitScreen)
        {
            fstint.r = 255;
            fstint.g = 255;
            fstint.b = 255;
            fstint.f = 0;
        }
        else if (pp->palette == WATERPAL)
        {
            fstint.r = 224;
            fstint.g = 192;
            fstint.b = 255;
            fstint.f = 0;
        }
        else if (pp->palette == SLIMEPAL)
        {
            fstint.r = 208;
            fstint.g = 255;
            fstint.b = 192;
            fstint.f = 0;
        }
        else
        {
            fstint.r = 255;
            fstint.g = 255;
            fstint.b = 255;
            fstint.f = 0;
        }
    }
#endif  // USE_OPENGL

    palaccum_add(&tint, &pp->pals, pp->pals.f);
#ifdef SPLITSCREEN_MOD_HACKS
    if (pp2)
        palaccum_add(&tint, &pp2->pals, pp2->pals.f);
#endif
    {
        static const palette_t loogiepal = { 0, 63, 0, 0 };

        palaccum_add(&tint, &loogiepal, pp->loogcnt>>1);
#ifdef SPLITSCREEN_MOD_HACKS
        if (pp2)
            palaccum_add(&tint, &loogiepal, pp2->loogcnt>>1);
#endif
    }

    rotatespritesmoothratio = smoothratio;

    if (g_restorePalette)
    {
        // reset a normal palette
        static uint32_t omovethingscnt;

        if (g_restorePalette < 2 || omovethingscnt+1 == g_moveThingsCount)
        {
            int32_t pal = pp->palette;
#ifdef SPLITSCREEN_MOD_HACKS
            const int32_t opal = pal;

            if (pp2)  // splitscreen HACK: BASEPAL trumps all, then it's arbitrary.
                pal = min<int32_t>(pal, pp2->palette);
#endif

            // g_restorePalette < 0: reset tinting, too (e.g. when loading new game)
            if (haveSplitScreen)
                videoSetPalette(ud.brightness>>2, BASEPAL, 2 + (g_restorePalette>0)*16);
            else
                P_SetGamePalette(pp, pal, 2 + (g_restorePalette>0)*16);

#ifdef SPLITSCREEN_MOD_HACKS
            if (pp2)  // keep first player's pal as its member!
                pp->palette = opal;
#endif

            g_restorePalette = 0;
        }
        else
        {
            // delay setting the palette by one game tic
            omovethingscnt = g_moveThingsCount;
        }
    }

    if (ud.show_help)
    {
        switch (ud.show_help)
        {
        case 1:
            rotatesprite_fs(160<<16, 100<<16, 65536L, 0, TEXTSTORY, 0, 0, 10+64);
            break;
        case 2:
            rotatesprite_fs(160<<16, 100<<16, 65536L, 0, F1HELP, 0, 0, 10+64);
            break;
        }

        if (I_ReturnTrigger())
        {
            I_ReturnTriggerClear();
            ud.show_help = 0;
            if ((!g_netServer && ud.multimode < 2) && ud.recstat != 2)
            {
                ready2send = 1;
                totalclock = ototalclock;
            }
            G_UpdateScreenArea();
        }

        return;
    }

    // the automap learns the sectors that any of the players walks through
    for (int viewIndex = 0; viewIndex < (haveSplitScreen ? G_GetSplitScreenPlayerCount() : 1); ++viewIndex)
    {
        i = haveSplitScreen ? g_player[G_GetSplitScreenPlayer(viewIndex)].ps->cursectnum : pp->cursectnum;
        if (i < 0) continue;

        const walltype *wal = &wall[sector[i].wallptr];

        bitmap_set(show2dsector, i);
        for (j=sector[i].wallnum; j>0; j--, wal++)
        {
            i = wal->nextsector;
            if (i < 0) continue;
            if (wal->cstat&0x0071) continue;
            if (wall[wal->nextwall].cstat&0x0071) continue;
            if (sector[i].lotag == 32767) continue;
            if (sector[i].ceilingz >= sector[i].floorz) continue;
            bitmap_set(show2dsector, i);
        }
    }

    if (ud.camerasprite == -1)
    {
        if (G_GetAutomapMode(screenpeek) != 2 || haveSplitScreen)
        {
            if (!haveSplitScreen && !survivalAway)
            {
                if (pp->newowner >= 0)
                    G_DrawCameraText(pp->newowner);
                else
                {
                    P_DisplayWeapon();

                    if (pp->over_shoulder_on == 0)
                        P_DisplayScuba();
                }
            }
            G_MoveClouds();
        }

        if (!haveSplitScreen && G_GetAutomapMode(screenpeek) > 0)
            G_DrawAutomap(pp, nullptr);
    }

    if (haveSplitScreen)
    {
        int const splitPlayerCount = G_GetSplitScreenPlayerCount();
        int const savedPeek = screenpeek;

        for (int viewIndex = 0; viewIndex < splitPlayerCount; ++viewIndex)
        {
            int const playerNum = G_GetSplitScreenPlayer(viewIndex);
            G_DrawSplitScreenOverlayForPlayer(playerNum);
        }

        screenpeek = savedPeek;
        videoSetViewableArea(0, 0, xdim - 1, ydim - 1);

        splitscreen_viewport_t viewport {};
        if (splitPlayerCount == 2 && G_GetSplitScreenViewport(1, &viewport) == 0 && G_IsTallViewport(viewport))
        {
            int32_t const dividerWidth = max<int32_t>(2, xdim / 960);
            G_FillScreenRect(viewport.x - dividerWidth / 2, 0, dividerWidth, ydim);
        }
    }
    else
    {
        if (pp->invdisptime > 0 && !survivalAway) G_DrawInventory(pp);

        if (!survivalAway && VM_OnEvent(EVENT_DISPLAYSBAR, g_player[screenpeek].ps->i, screenpeek) == 0)
        {
            if (ud.config.SplitScreenHudStyle == HUD_STYLE_SPLITSCREEN)
            {
                splitscreen_viewport_t const viewport = { 0, 0, xdim, ydim };
                G_DrawSplitScreenMiniHud(screenpeek, viewport);
            }
            else
                G_DrawStatusBar(screenpeek);
        }

        G_PrintGameQuotes(screenpeek);
        G_DrawDukeMatchHud(screenpeek, { 0, 0, xdim, ydim });

        if (ud.show_level_text && hud_showmapname && g_levelTextTime > 1)
        {
            int32_t o = g_textstat;

            if (g_levelTextTime < 3)
                o |= 1|32;
            else if (g_levelTextTime < 5)
                o |= 1;

            if (g_mapInfo[(ud.volume_number*MAXLEVELS) + ud.level_number].name != NULL)
            {
                char const * const fn = currentboardfilename[0] != 0 &&
                    ud.volume_number == 0 && ud.level_number == 7
                        ? currentboardfilename
                        : g_mapInfo[(ud.volume_number*MAXLEVELS) + ud.level_number].name;

                menutext_(160<<16, (90+16+8)<<16, -g_levelTextTime+22/*quotepulseshade*/, fn, o, TEXT_XCENTER);
            }
        }

        G_DrawCrosshairForPlayer(screenpeek);

        if (g_survivalMode)
            Survival_DrawHud(screenpeek, 0, 0, xdim, ydim);
    }

    if (ud.show_level_text && hud_showmapname && g_levelTextTime > 1 && haveSplitScreen)
    {
        int32_t o = g_textstat;

        if (g_levelTextTime < 3)
            o |= 1|32;
        else if (g_levelTextTime < 5)
            o |= 1;

        if (g_mapInfo[(ud.volume_number*MAXLEVELS) + ud.level_number].name != NULL)
        {
            char const * const fn = currentboardfilename[0] != 0 &&
                ud.volume_number == 0 && ud.level_number == 7
                    ? currentboardfilename
                    : g_mapInfo[(ud.volume_number*MAXLEVELS) + ud.level_number].name;

            for (int viewIndex = 0; viewIndex < G_GetSplitScreenPlayerCount(); ++viewIndex)
            {
                splitscreen_viewport_t viewport {};
                if (G_GetSplitScreenViewport(viewIndex, &viewport) != 0)
                    continue;

                int32_t const scale = G_GetSplitScreenMiniHudScale(viewport);
                G_ScreenText(MF_Redfont.tilenum, (viewport.x << 16) + (viewport.width << 15),
                             (viewport.y << 16) + (viewport.height << 15) + mulscale16((90+16+8-100-12) << 16, scale),
                             mulscale16(MF_Redfont.zoom, scale), 0, 0, fn, -g_levelTextTime+22, MF_Redfont.pal,
                             (o & ~(RS_AUTO | RS_NOCLIP)) | ROTATESPRITE_FULL16, 0, MF_Redfont.emptychar.x, MF_Redfont.emptychar.y,
                             MF_Redfont.between.x, MF_Redfont.between.y, MF_Redfont.textflags | TEXT_LITERALESCAPE | TEXT_XCENTER,
                             viewport.x, viewport.y, viewport.x + viewport.width - 1, viewport.y + viewport.height - 1);
            }
        }
    }

    // In play Escape is for the player with the keyboard: it leaves their map or security camera first.
    int32_t const keyboardPlayer = G_GetKeyboardMouseInputPlayer();
    bool const inPlay = (g_player[myconnectindex].ps->gm & (MODE_GAME | MODE_MENU)) == MODE_GAME;
    int32_t const escapePlayer = inPlay && keyboardPlayer >= 0 ? keyboardPlayer : myconnectindex;

    if (I_EscapeTrigger() && G_GetAutomapMode(escapePlayer) == 0
        && ud.show_help == 0
        && g_player[escapePlayer].ps->newowner == -1)
    {
        if ((g_player[myconnectindex].ps->gm&MODE_MENU) == MODE_MENU && g_currentMenu <= MENU_MAIN_INGAME)
        {
            I_EscapeTriggerClear();
            S_PlaySound(EXITMENUSOUND);
            Menu_Change(MENU_CLOSE);
            S_PauseSounds(ud.pause_on || (ud.recstat == 2 && g_demo_paused));
        }
        else if ((g_player[myconnectindex].ps->gm&MODE_MENU) != MODE_MENU &&
            (g_player[myconnectindex].ps->gm&MODE_TYPE) != MODE_TYPE)
        {
            I_EscapeTriggerClear();
            ud.pause_on = 0;
            S_PauseSounds(true);

            Menu_Open(myconnectindex);

            if ((!g_netServer && ud.multimode < 2) && ud.recstat != 2) ready2send = 0;

            if (g_player[myconnectindex].ps->gm&MODE_GAME) Menu_Change(MENU_MAIN_INGAME);
            else Menu_Change(MENU_MAIN);
            screenpeek = myconnectindex;

            S_MenuSound();
        }
    }

#ifdef GEKKO
    // like the mouse cursor, the pointer doesn't use the crosshair enabled / scale options
    if (g_player[myconnectindex].ps->newowner == -1 && ud.overhead_on == 0 && ud.camerasprite == -1 &&
        (g_player[myconnectindex].ps->gm&MODE_MENU) == 0 && mouseReadAbs((vec2_t *)&ud.returnvar[0], &g_mouseAbs))
    {
        int32_t a = VM_OnEventWithReturn(EVENT_DISPLAYPOINTER, g_player[screenpeek].ps->i, screenpeek, CROSSHAIR);
        if ((unsigned) a < MAXTILES)
        {
            vec2_t pointerpos = { tabledivide32(ud.returnvar[0], upscalefactor), tabledivide32(ud.returnvar[1], upscalefactor) };
            uint8_t pointer_pal = CROSSHAIR_PAL;
            uint32_t pointer_o = 1|2;
            uint32_t pointer_scale = 65536;

            auto const oyxaspect = yxaspect;
            if (FURY)
            {
                pointerpos.x = scale(pointerpos.x - (320<<15), ydim << 2, xdim * 3) + (320<<15);
                pointerpos.y = scale(pointerpos.y - (200<<15), (ydim << 2) * 6, (xdim * 3) * 5) + (200<<15);
                pointer_scale = scale(pointer_scale, ydim << 2, xdim * 3) >> 1;
                pointer_pal = 0;
                pointer_o |= 1024;
                renderSetAspect(viewingrange, 65536);
            }

            rotatesprite_win(pointerpos.x, pointerpos.y, pointer_scale, 0, a, 0, pointer_pal, pointer_o);

            if (FURY)
                renderSetAspect(viewingrange, oyxaspect);
        }
    }
#endif
#if 0
    if (g_gametypeFlags[ud.coop] & GAMETYPE_TDM)
    {
        for (i=0; i<ud.multimode; i++)
        {
            if (g_player[i].ps->team == g_player[myconnectindex].ps->team)
            {
                j = min(max((G_GetAngleDelta(getangle(g_player[i].ps->pos.x-g_player[myconnectindex].ps->pos.x,
                    g_player[i].ps->pos.y-g_player[myconnectindex].ps->pos.y), g_player[myconnectindex].ps->ang))>>1, -160), 160);
                rotatesprite_win((160-j)<<16, 100L<<16, 65536L, 0, DUKEICON, 0, 0, 2+1);
            }
        }
    }
#endif

    if (VM_HaveEvent(EVENT_DISPLAYREST))
    {
        int32_t vr=viewingrange, asp=yxaspect;
        VM_ExecuteEvent(EVENT_DISPLAYREST, g_player[screenpeek].ps->i, screenpeek);
        renderSetAspect(vr, asp);
    }

    if (ud.pause_on==1 && (g_player[myconnectindex].ps->gm&MODE_MENU) == 0)
        menutext_center(100, "Game Paused");

    if (ud.coords)
        G_PrintCoords(screenpeek);

#ifdef YAX_DEBUG
    M32_drawdebug();
#endif

#ifdef USE_OPENGL
    mdpause = (ud.pause_on || (ud.recstat==2 && (g_demo_paused && g_demo_goalCnt==0)) || (g_player[myconnectindex].ps->gm&MODE_MENU && numplayers < 2));
#endif

    G_PrintFPS();

    // JBF 20040124: display level stats in screen corner
    if (G_GetAutomapMode(screenpeek) != 2 && ud.levelstats && VM_OnEvent(EVENT_DISPLAYLEVELSTATS, g_player[screenpeek].ps->i, screenpeek) == 0)
    {
        auto const myps = g_player[myconnectindex].ps;

        i = 198<<16;

        if (ud.screen_size == 4)
        {
            if (ud.althud == 0 || ud.hudontop == 0)
                i -= sbarsc(ud.althud ? (tilesiz[BIGALPHANUM].y+8)<<16 : tilesiz[INVENTORYBOX].y<<16);
        }
        else if (ud.screen_size > 2)
            i -= sbarsc(tilesiz[sbartile()].y<<16);

        int32_t const xbetween = (tilesiz[MF_Bluefont.tilenum + 'A' - '!'].x<<16) + MF_Bluefont.between.x;

        Bsprintf(tempbuf, "T:^15%d:%02d.%02d",
            (myps->player_par/(REALGAMETICSPERSEC*60)),
            (myps->player_par/REALGAMETICSPERSEC)%60,
            ((myps->player_par%REALGAMETICSPERSEC)*33)/10
            );
        G_ScreenText(MF_Bluefont.tilenum, 2<<16, i-gtextsc(21<<16), gtextsc(MF_Bluefont.zoom), 0, 0, tempbuf, 0, 10, g_textstat|256, 0, MF_Bluefont.emptychar.x, MF_Bluefont.emptychar.y, xbetween, MF_Bluefont.between.y, MF_Bluefont.textflags|TEXT_XOFFSETZERO|TEXT_CONSTWIDTHNUMS, 0, 0, xdim-1, ydim-1);

        if (ud.player_skill > 3 || ((g_netServer || ud.multimode > 1) && !GTFLAGS(GAMETYPE_PLAYERSFRIENDLY)))
            Bsprintf(tempbuf, "K:^15%d", (ud.multimode>1 &&!GTFLAGS(GAMETYPE_PLAYERSFRIENDLY)) ?
                myps->frag-myps->fraggedself : myps->actors_killed);
        else
        {
            if (myps->actors_killed >= myps->max_actors_killed)
                Bsprintf(tempbuf, "K:%d/%d", myps->actors_killed, myps->actors_killed);
            else
                Bsprintf(tempbuf, "K:^15%d/%d", myps->actors_killed, myps->max_actors_killed);
        }
        G_ScreenText(MF_Bluefont.tilenum, 2<<16, i-gtextsc(14<<16), gtextsc(MF_Bluefont.zoom), 0, 0, tempbuf, 0, 10, g_textstat|256, 0, MF_Bluefont.emptychar.x, MF_Bluefont.emptychar.y, xbetween, MF_Bluefont.between.y, MF_Bluefont.textflags|TEXT_XOFFSETZERO|TEXT_CONSTWIDTHNUMS, 0, 0, xdim-1, ydim-1);

        if (myps->secret_rooms == myps->max_secret_rooms)
            Bsprintf(tempbuf, "S:%d/%d", myps->secret_rooms, myps->max_secret_rooms);
        else Bsprintf(tempbuf, "S:^15%d/%d", myps->secret_rooms, myps->max_secret_rooms);
        G_ScreenText(MF_Bluefont.tilenum, 2<<16, i-gtextsc(7<<16), gtextsc(MF_Bluefont.zoom), 0, 0, tempbuf, 0, 10, g_textstat|256, 0, MF_Bluefont.emptychar.x, MF_Bluefont.emptychar.y, xbetween, MF_Bluefont.between.y, MF_Bluefont.textflags|TEXT_XOFFSETZERO|TEXT_CONSTWIDTHNUMS, 0, 0, xdim-1, ydim-1);
    }

    if (g_player[myconnectindex].gotvote == 0 && voting != -1 && voting != myconnectindex)
    {
        Bsprintf(tempbuf, "%s^00 has called a vote for map", g_player[voting].user_name);
        gametext_center(40, tempbuf);
        Bsprintf(tempbuf, "%s (E%dL%d)", g_mapInfo[vote_episode*MAXLEVELS + vote_map].name, vote_episode+1, vote_map+1);
        gametext_center(48, tempbuf);
        gametext_center(70, "Press F1 to Accept, F2 to Decline");
    }

    if (g_dukeMatchMode)
        DukeMatch_DrawScoreboard();
    else if (BUTTON(gamefunc_Show_Scoreboard))
        G_ShowScores();

    if (g_Debug)
        G_ShowCacheLocks();

#ifndef EDUKE32_TOUCH_DEVICES
    if (VOLUMEONE)
    {
        if (ud.show_help == 0 && g_showShareware > 0 && (g_player[myconnectindex].ps->gm&MODE_MENU) == 0)
            rotatesprite_fs((320-50)<<16, 9<<16, 65536L, 0, BETAVERSION, 0, 0, 2+8+16+128);
    }
#endif

    if (!Demo_IsProfiling())
    {
        if (g_player[myconnectindex].ps->gm&MODE_TYPE)
            Net_SendMessage();
        else
            M_DisplayMenus();
    }

    {
        static int32_t applied = 0;

        if (haveSplitScreen)
        {
            if (applied)
            {
                videoFadePalette(0, 0, 0, 0);
                applied = 0;
            }
        }
        else if (tint.maxf)
        {
            G_FadePalaccum(&tint);
            applied = 1;
        }
        else if (applied)
        {
            // be sure to always un-apply a tint.
            videoFadePalette(0, 0, 0, 0);
            applied = 0;
        }
    }

    VM_OnEvent(EVENT_DISPLAYEND, g_player[screenpeek].ps->i, screenpeek);
}

void G_FadePalette(int32_t r, int32_t g, int32_t b, int32_t e)
{
    if (ud.screenfade == 0)
      return;
    videoFadePalette(r, g, b, e);
    videoNextPage();

    int32_t tc = (int32_t) totalclock;
    while (totalclock < tc + 4)
        gameHandleEvents();
}

// START and END limits are always inclusive!
// STEP must evenly divide END-START, i.e. abs(end-start)%step == 0
void fadepal(int32_t r, int32_t g, int32_t b, int32_t start, int32_t end, int32_t step)
{
    if (ud.screenfade == 0)
      return;

    if (videoGetRenderMode() >= REND_POLYMOST)
    {
        G_FadePalette(r, g, b, end);
        return;
    }

    // (end-start)/step + 1 iterations
    do
    {
        if (I_GeneralTrigger())
        {
            I_ClearAllInput();
            videoFadePalette(r, g, b, end);  // have to set to end fade value if we break!
            return;
        }

        G_FadePalette(r, g, b, start);
        start += step;
    } while (start != end+step);
}

// START and END limits are always inclusive!
static void fadepaltile(int32_t r, int32_t g, int32_t b, int32_t start, int32_t end, int32_t step, int32_t tile)
{
    if (ud.screenfade == 0)
      return;

    // STEP must evenly divide END-START
    Bassert(klabs(end-start)%step == 0);

    videoClearScreen(0);

    // (end-start)/step + 1 iterations
    do
    {
        if (I_GeneralTrigger())
        {
            I_ClearAllInput();
            videoFadePalette(r, g, b, end);  // have to set to end fade value if we break!
            return;
        }

        rotatesprite_fs(160<<16, 100<<16, 65536L, 0, tile, 0, 0, 2+8+64+BGSTRETCH);
        if (tile == BETASCREEN)
            G_DrawStartupVersionText();
        G_FadePalette(r, g, b, start);
        start += step;
    } while (start != end+step);
}

#ifdef __ANDROID__
int inExtraScreens = 0;
#endif

void gameDisplayTENScreen()
{
#ifdef __ANDROID__
    inExtraScreens = 1;
#endif
    videoSetViewableArea(0, 0, xdim - 1, ydim - 1);
    renderFlushPerms();
    // g_player[myconnectindex].ps->palette = palette;
    P_SetGamePalette(g_player[myconnectindex].ps, BASEPAL, 1);  // JBF 20040308
    fadepal(0, 0, 0, 0, 252, 28);
    I_ClearAllInput();
    totalclock = 0;
    rotatesprite_fs(160 << 16, 100 << 16, 65536L, 0, TENSCREEN, 0, 0, 2 + 8 + 64 + BGSTRETCH);
    fadepaltile(0, 0, 0, 252, 0, -28, TENSCREEN);
    while (!I_GeneralTrigger() && totalclock < 2400)
        gameHandleEvents();

    fadepaltile(0, 0, 0, 0, 252, 28, TENSCREEN);
    I_ClearAllInput();
#ifdef __ANDROID__
    inExtraScreens = 0;
#endif
}

void gameDisplaySharewareScreens()
{
#ifdef __ANDROID__
    inExtraScreens = 1;
#endif
    videoSetViewableArea(0, 0, xdim - 1, ydim - 1);
    renderFlushPerms();
    // g_player[myconnectindex].ps->palette = palette;
    P_SetGamePalette(g_player[myconnectindex].ps, BASEPAL, 1);  // JBF 20040308
    fadepal(0, 0, 0, 0, 252, 28);
    I_ClearAllInput();
    rotatesprite_fs(160 << 16, 100 << 16, 65536L, 0, 3291, 0, 0, 2 + 8 + 64 + BGSTRETCH);
    fadepaltile(0, 0, 0, 252, 0, -28, 3291);
    while (!I_GeneralTrigger())
        gameHandleEvents();

    fadepaltile(0, 0, 0, 0, 252, 28, 3291);
    I_ClearAllInput();
    rotatesprite_fs(160 << 16, 100 << 16, 65536L, 0, 3290, 0, 0, 2 + 8 + 64 + BGSTRETCH);
    fadepaltile(0, 0, 0, 252, 0, -28, 3290);
    while (!I_GeneralTrigger())
        gameHandleEvents();

#ifdef __ANDROID__
    inExtraScreens = 0;
#endif
}

void G_DisplayExtraScreens(void)
{
    S_StopMusic();
    FX_StopAllSounds();

    if (!DUKEBETA && (!VOLUMEALL || G_GetLogoFlags() & LOGO_SHAREWARESCREENS))
        gameDisplaySharewareScreens();

    if (G_GetLogoFlags() & LOGO_TENSCREEN)
        gameDisplayTENScreen();
}

void gameDisplay3DRScreen()
{
    if (!I_GeneralTrigger() && g_noLogoAnim == 0)
    {
        buildvfs_kfd i;
        Net_GetPackets();

        i = kopen4loadfrommod("3dr.ivf", 0);

        if (i == buildvfs_kfd_invalid)
            i = kopen4loadfrommod("3dr.anm", 0);

        if (i != buildvfs_kfd_invalid)
        {
            kclose(i);
            Anim_Play("3dr.anm");
            G_QuitIfStartupEscapePressed();
            G_FadePalette(0, 0, 0, 252);
            I_ClearAllInput();
        }
        else
        {
            videoClearScreen(0);

            P_SetGamePalette(g_player[myconnectindex].ps, DREALMSPAL, 8 + 2 + 1);  // JBF 20040308
            fadepal(0, 0, 0, 0, 252, 28);
            renderFlushPerms();
            rotatesprite_fs(160 << 16, 100 << 16, 65536L, 0, DREALMS, 0, 0, 2 + 8 + 64 + BGSTRETCH);
            videoNextPage();
            fadepaltile(0, 0, 0, 252, 0, -28, DREALMS);
            totalclock = 0;

            while (totalclock < (120 * 7) && !I_GeneralTrigger())
            {
                gameHandleEvents();

                if (engineFPSLimit(true))
                {
                    videoClearScreen(0);
                    rotatesprite_fs(160 << 16, 100 << 16, 65536L, 0, DREALMS, 0, 0, 2 + 8 + 64 + BGSTRETCH);

                    if (g_restorePalette)
                    {
                        P_SetGamePalette(g_player[myconnectindex].ps, g_player[myconnectindex].ps->palette, 0);
                        g_restorePalette = 0;
                    }
                    videoNextPage();
                }
            }

            G_QuitIfStartupEscapePressed();
            fadepaltile(0, 0, 0, 0, 252, 28, DREALMS);
        }
    }
}

void gameDisplayTitleScreen(void)
{
    int titlesound  = 0;
    int32_t const logoflags = G_GetLogoFlags();

    videoClearScreen(0);

    // g_player[myconnectindex].ps->palette = titlepal;
    P_SetGamePalette(g_player[myconnectindex].ps, TITLEPAL, 8 + 2 + 1);  // JBF 20040308
    renderFlushPerms();
    rotatesprite_fs(160 << 16, 100 << 16, 65536L, 0, BETASCREEN, 0, 0, 2 + 8 + 64 + BGSTRETCH);
    KB_FlushKeyboardQueue();
    fadepaltile(0, 0, 0, 252, 0, -28, BETASCREEN);
    totalclock = 0;

    while (
#ifndef EDUKE32_RETAIL_MENU
    totalclock < (860 + 120) &&
#endif
    !I_GeneralTrigger())
    {
        if (engineFPSLimit(true))
        {
            videoClearScreen(0);
            rotatesprite_fs(160 << 16, 100 << 16, 65536L, 0, BETASCREEN, 0, 0, 2 + 8 + 64 + BGSTRETCH);
            rotatespritesmoothratio = calc_smoothratio(totalclock, ototalclock, REALGAMETICSPERSEC);

            if (logoflags & LOGO_DUKENUKEM)
            {
                if (totalclock > 120 && totalclock < (120 + 60))
                {
                    if (titlesound == 0)
                    {
                        titlesound++;
                        S_PlaySound(PIPEBOMB_EXPLODE);
                    }
                    rotatesprite_fs_id(160 << 16, 104 << 16, ((int32_t) totalclock - 120) << 10, 0, DUKENUKEM, 0, 0, 2 + 8, W_DUKENUKEM);
                }
                else if (totalclock >= (120 + 60))
                    rotatesprite_fs_id(160 << 16, (104) << 16, 60 << 10, 0, DUKENUKEM, 0, 0, 2 + 8, W_DUKENUKEM);
            }
            else
                titlesound++;

            if (logoflags & LOGO_THREEDEE)
            {
                if (totalclock > 220 && totalclock < (220 + 30))
                {
                    if (titlesound == 1)
                    {
                        titlesound++;
                        S_PlaySound(PIPEBOMB_EXPLODE);
                    }

                    if (logoflags & LOGO_DUKENUKEM)
                        rotatesprite_fs_id(160 << 16, (104) << 16, 60 << 10, 0, DUKENUKEM, 0, 0, 2 + 8, W_DUKENUKEM);
                    rotatesprite_fs_id(160 << 16, (129) << 16, ((int32_t) totalclock - 220) << 11, 0, THREEDEE, 0, 0, 2 + 8, W_THREEDEE);
                }
                else if (totalclock >= (220 + 30))
                    rotatesprite_fs_id(160 << 16, (129) << 16, 30 << 11, 0, THREEDEE, 0, 0, 2 + 8, W_THREEDEE);
            }
            else
                titlesound++;

            if (PLUTOPAK && (logoflags & LOGO_PLUTOPAKSPRITE))
            {
                // JBF 20030804
                if (totalclock >= 280 && totalclock < 395)
                {
                    rotatesprite_fs_id(160 << 16, (151) << 16, (410 - (int32_t) totalclock) << 12, 0, PLUTOPAKSPRITE + 1,
                                    (sintable[((int32_t) totalclock << 4) & 2047] >> 11), 0, 2 + 8, W_PLUTOPAK);
                    if (titlesound == 2)
                    {
                        titlesound++;
                        S_PlaySound(FLY_BY);
                    }
                }
                else if (totalclock >= 395)
                {
                    if (titlesound == 3)
                    {
                        titlesound++;
                        S_PlaySound(PIPEBOMB_EXPLODE);
                    }
                    rotatesprite_fs_id(160 << 16, (151) << 16, 30 << 11, 0, PLUTOPAKSPRITE + 1, (sintable[((int32_t) totalclock << 4) & 2047] >> 11), 0,
                                    2 + 8, W_PLUTOPAK);
                }

            }

            G_DrawStartupVersionText();

            VM_OnEvent(EVENT_LOGO, -1, screenpeek);

            if (g_restorePalette)
            {
                P_SetGamePalette(g_player[myconnectindex].ps, g_player[myconnectindex].ps->palette, 0);
                g_restorePalette = 0;
            }

            videoNextPage();
        }

        gameHandleEvents();
    }

    G_QuitIfStartupEscapePressed();
}

void G_DisplayLogo(void)
{
    int32_t const logoflags = G_GetLogoFlags();

    ready2send = 0;
    g_startupEscapeExitsGame = 1;

    I_ClearAllInput();
    m_mouselastactivity = -M_MOUSETIMEOUT;

    videoSetViewableArea(0, 0, xdim-1, ydim-1);
    videoClearScreen(0L);
    G_FadePalette(0, 0, 0, 252);

    renderFlushPerms();
    videoNextPage();

    G_UpdateAppTitle();

    S_StopMusic();
    FX_StopAllSounds(); // JBF 20031228
    S_ClearSoundLocks();  // JBF 20031228

    if (!g_noLogo /* && (!g_netServer && ud.multimode < 2) */ &&
        VM_OnEventWithReturn(EVENT_MAINMENUSCREEN, g_player[myconnectindex].ps->i, myconnectindex, 0) == 0 &&
        (logoflags & LOGO_ENABLED))
    {
        if (
#ifndef EDUKE32_TOUCH_DEVICES
            VOLUMEALL &&
#endif
            (logoflags & LOGO_PLAYANIM))
        {
            if (!I_GeneralTrigger() && g_noLogoAnim == 0)
            {
                Net_GetPackets();
                Anim_Play("logo.anm");
                G_QuitIfStartupEscapePressed();
                G_FadePalette(0, 0, 0, 252);
                I_ClearAllInput();
            }

            videoClearScreen(0L);
            videoNextPage();

            if (logoflags & LOGO_STOPANIMSOUNDS)
            {
                FX_StopAllSounds();
                S_ClearSoundLocks();
            }
        }

        if (logoflags & LOGO_PLAYMUSIC)
            S_PlaySpecialMusicOrNothing(MUS_INTRO);

        if (!NAM)
        {
            //g_player[myconnectindex].ps->palette = drealms;
            //G_FadePalette(0,0,0,252);

            if (logoflags & LOGO_3DRSCREEN)
            {
                gameDisplay3DRScreen();

                videoClearScreen(0L);
                videoNextPage();
            }

            I_ClearAllInput();
        }

        videoClearScreen(0L);
        videoNextPage();

        if (logoflags & LOGO_TITLESCREEN)
            gameDisplayTitleScreen();

        I_ClearAllInput();
    }

    renderFlushPerms();
    videoClearScreen(0L);
    videoNextPage();

    P_SetGamePalette(g_player[myconnectindex].ps, BASEPAL, 0);

    if ((G_GetLogoFlags() & LOGO_STOPMISCSOUNDS) == 0)
        S_PlaySound(NITEVISION_ONOFF);

    //G_FadePalette(0,0,0,0);
    videoClearScreen(0L);
    g_startupEscapeExitsGame = 0;
}

#ifndef EDUKE32_STANDALONE
void G_DoOrderScreen(void)
{
    videoSetViewableArea(0, 0, xdim-1, ydim-1);
    P_SetGamePalette(g_player[myconnectindex].ps, BASEPAL, 1);    // JBF 20040308

    for (int i=0; i<4; i++)
    {
        fadepal(0, 0, 0, 0, 252, 28);
        I_ClearAllInput();
        rotatesprite_fs(160<<16, 100<<16, 65536L, 0, ORDERING+i, 0, 0, 2+8+64+BGSTRETCH);
        fadepal(0, 0, 0, 252, 0, -28);
        while (!I_CheckAllInput())
            gameHandleEvents();
    }

    I_ClearAllInput();
}


static void G_BonusCutscenes(void)
{
    if (!(numplayers < 2 && ud.eog && ud.from_bonus == 0))
        return;

    switch (ud.volume_number)
    {
    case 0:
        if ((G_GetLogoFlags() & LOGO_NOE1BONUSSCENE) && (G_GetLogoFlags() & LOGO_NOE1ENDSCREEN))
            return;

        if (ud.lockout == 0 && !(G_GetLogoFlags() & LOGO_NOE1BONUSSCENE))
        {
            int bonuscnt=0;
            int const bossmove [] =
            {
                0, 120, VICTORY1+3, 86, 59,
                220, 260, VICTORY1+4, 86, 59,
                260, 290, VICTORY1+5, 86, 59,
                290, 320, VICTORY1+6, 86, 59,
                320, 350, VICTORY1+7, 86, 59,
                350, 380, VICTORY1+8, 86, 59,
                350, 380, VICTORY1+8, 86, 59 // duplicate row to alleviate overflow in the for loop below "boss"
            };

            P_SetGamePalette(g_player[myconnectindex].ps, ENDINGPAL, 8+2+1); // JBF 20040308
            videoClearScreen(0L);
            rotatesprite_fs(0, 50<<16, 65536L, 0, VICTORY1, 0, 0, 2+8+16+64+128+BGSTRETCH);
            videoNextPage();
            fadepal(0, 0, 0, 252, 0, -4);

            I_ClearAllInput();
            totalclock = 0;

            do
            {
                if (engineFPSLimit(true))
                {
                    videoClearScreen(0L);
                    rotatesprite_fs(0, 50<<16, 65536L, 0, VICTORY1, 0, 0, 2+8+16+64+128+BGSTRETCH);

                    // boss
                    if (totalclock > 390 && totalclock < 780)
                        for (bssize_t t=0; t<35; t+=5) if (bossmove[t+2] && (totalclock%390) > bossmove[t] && (totalclock%390) <= bossmove[t+1])
                        {
                            if (t==10 && bonuscnt == 1)
                            {
                                S_PlaySound(SHOTGUN_FIRE);
                                S_PlaySound(SQUISHED);
                                bonuscnt++;
                            }
                            rotatesprite_fs(bossmove[t+3]<<16, bossmove[t+4]<<16, 65536L, 0, bossmove[t+2], 0, 0, 2+8+16+64+128+BGSTRETCH);
                        }

                    // Breathe
                    if (totalclock < 450 || totalclock >= 750)
                    {
                        int32_t const breathe [] =
                        {
                            0,  30, VICTORY1+1, 176, 59,
                            30,  60, VICTORY1+2, 176, 59,
                            60,  90, VICTORY1+1, 176, 59,
                            90, 120,          0, 176, 59
                        };

                        if (totalclock >= 750)
                        {
                            rotatesprite_fs(86<<16, 59<<16, 65536L, 0, VICTORY1+8, 0, 0, 2+8+16+64+128+BGSTRETCH);
                            if (totalclock >= 750 && bonuscnt == 2)
                            {
                                S_PlaySound(DUKETALKTOBOSS);
                                bonuscnt++;
                            }

                        }
                        for (bssize_t t=0; t<20; t+=5)
                            if (breathe[t+2] && (totalclock%120) > breathe[t] && (totalclock%120) <= breathe[t+1])
                            {
                                if (t==5 && bonuscnt == 0)
                                {
                                    S_PlaySound(BOSSTALKTODUKE);
                                    bonuscnt++;
                                }
                                rotatesprite_fs(breathe[t+3]<<16, breathe[t+4]<<16, 65536L, 0, breathe[t+2], 0, 0, 2+8+16+64+128+BGSTRETCH);
                            }
                    }
                    videoNextPage();
                }

                gameHandleEvents();

                if (I_GeneralTrigger()) break;
            } while (1);

            fadepal(0, 0, 0, 0, 252, 4);
        }

        if (G_GetLogoFlags() & LOGO_NOE1ENDSCREEN)
            goto VOL1_END;

        I_ClearAllInput();
        P_SetGamePalette(g_player[myconnectindex].ps, BASEPAL, 8+2+1);   // JBF 20040308

        rotatesprite_fs(160<<16, 100<<16, 65536L, 0, 3292, 0, 0, 2+8+64+BGSTRETCH);
        fadepal(0, 0, 0, 252, 0, -4);
        G_HandleEventsWhileNoInput();
        fadepal(0, 0, 0, 0, 252, 4);

    VOL1_END:
        S_StopMusic();
        FX_StopAllSounds();
        S_ClearSoundLocks();
        break;

    case 1:
        if ((G_GetLogoFlags() & LOGO_NOE2BONUSSCENE) && (G_GetLogoFlags() & LOGO_NOE2ENDSCREEN))
            return;

        videoSetViewableArea(0, 0, xdim-1, ydim-1);

        S_StopMusic();
        videoClearScreen(0L);
        videoNextPage();

        if (ud.lockout == 0 && !(G_GetLogoFlags() & LOGO_NOE2BONUSSCENE))
        {
            fadepal(0, 0, 0, 252, 0, -4);
            Anim_Play("cineov2.anm");
            I_ClearAllInput();
            videoClearScreen(0L);
            videoNextPage();

            S_PlaySound(PIPEBOMB_EXPLODE);
            fadepal(0, 0, 0, 0, 252, 4);
        }

        if (G_GetLogoFlags() & LOGO_NOE2ENDSCREEN)
            return;

        I_ClearAllInput();
        P_SetGamePalette(g_player[myconnectindex].ps, BASEPAL, 8+2+1);   // JBF 20040308
        rotatesprite_fs(160<<16, 100<<16, 65536L, 0, 3293, 0, 0, 2+8+64+BGSTRETCH);
        fadepal(0, 0, 0, 252, 0, -4);
        G_HandleEventsWhileNoInput();
        fadepal(0, 0, 0, 0, 252, 4);

        break;

    case 3:
        if ((G_GetLogoFlags() & LOGO_NOE4BONUSSCENE) && (G_GetLogoFlags() & LOGO_NODUKETEAMTEXT) && (G_GetLogoFlags() & LOGO_NODUKETEAMPIC))
            return;

        videoSetViewableArea(0, 0, xdim-1, ydim-1);

        S_StopMusic();
        videoClearScreen(0L);
        videoNextPage();

        if (ud.lockout == 0 && !(G_GetLogoFlags() & LOGO_NOE4BONUSSCENE))
        {
            fadepal(0, 0, 0, 252, 0, -4);

            I_ClearAllInput();
            int t = Anim_Play("vol4e1.anm");
            videoClearScreen(0L);
            videoNextPage();
            if (t)
                goto end_vol4e;

            t = Anim_Play("vol4e2.anm");
            videoClearScreen(0L);
            videoNextPage();
            if (t)
                goto end_vol4e;

            Anim_Play("vol4e3.anm");
            videoClearScreen(0L);
            videoNextPage();
        }

    end_vol4e:
        if ((G_GetLogoFlags() & LOGO_NODUKETEAMTEXT) && (G_GetLogoFlags() & LOGO_NODUKETEAMPIC))
            goto VOL4_END;

        FX_StopAllSounds();
        S_ClearSoundLocks();
        S_PlaySound(ENDSEQVOL3SND4);
        I_ClearAllInput();

        if (G_GetLogoFlags() & LOGO_NODUKETEAMTEXT)
            goto VOL4_DUKETEAM;

        G_FadePalette(0, 0, 0, 0);
        P_SetGamePalette(g_player[myconnectindex].ps, BASEPAL, 8+2+1);   // JBF 20040308
                                                                         //        G_FadePalette(0,0,0,252);
        videoClearScreen(0L);
        menutext_center(60, "Thanks to all our");
        menutext_center(60+16, "fans for giving");
        menutext_center(60+16+16, "us big heads.");
        menutext_center(70+16+16+16, "Look for a Duke Nukem 3D");
        menutext_center(70+16+16+16+16, "sequel soon.");
        videoNextPage();

        fadepal(0, 0, 0, 252, 0, -12);
        videoNextPage();
        I_ClearAllInput();
        G_HandleEventsWhileNoInput();
        fadepal(0, 0, 0, 0, 252, 12);

        if (G_GetLogoFlags() & LOGO_NODUKETEAMPIC)
            goto VOL4_END;

    VOL4_DUKETEAM:
        videoClearScreen(0L);
        videoNextPage();

        Anim_Play("DUKETEAM.ANM");

        I_ClearAllInput();
        G_HandleEventsWhileNoInput();

        videoClearScreen(0L);
        videoNextPage();
        G_FadePalette(0, 0, 0, 252);

    VOL4_END:
        FX_StopAllSounds();
        S_ClearSoundLocks();
        I_ClearAllInput();

        break;

    case 2:
        if ((G_GetLogoFlags() & LOGO_NOE3BONUSSCENE) && (G_GetLogoFlags() & LOGO_NOE3RADLOGO) && (PLUTOPAK || (G_GetLogoFlags() & LOGO_NODUKETEAMPIC)))
            return;

        S_StopMusic();
        videoClearScreen(0L);
        videoNextPage();
        if (ud.lockout == 0 && !(G_GetLogoFlags() & LOGO_NOE3BONUSSCENE))
        {
            fadepal(0, 0, 0, 252, 0, -4);
            Anim_Play("cineov3.anm");
            I_ClearAllInput();
            ototalclock = totalclock+200;
            while (totalclock < ototalclock)
                gameHandleEvents();
            videoClearScreen(0L);
            videoNextPage();

            FX_StopAllSounds();
            S_ClearSoundLocks();
        }

        if (G_GetLogoFlags() & LOGO_NOE3RADLOGO)
            goto ENDANM;

        Anim_Play("RADLOGO.ANM");

        if (ud.lockout == 0 && !I_GeneralTrigger())
        {
            if (G_PlaySoundWhileNoInput(ENDSEQVOL3SND5)) goto ENDANM;
            if (G_PlaySoundWhileNoInput(ENDSEQVOL3SND6)) goto ENDANM;
            if (G_PlaySoundWhileNoInput(ENDSEQVOL3SND7)) goto ENDANM;
            if (G_PlaySoundWhileNoInput(ENDSEQVOL3SND8)) goto ENDANM;
            if (G_PlaySoundWhileNoInput(ENDSEQVOL3SND9)) goto ENDANM;
        }

        I_ClearAllInput();

        totalclock = 0;
        if (PLUTOPAK || (G_GetLogoFlags() & LOGO_NODUKETEAMPIC))
        {
            while (totalclock < 120 && !I_GeneralTrigger())
                gameHandleEvents();

            I_ClearAllInput();
        }
        else
        {
            G_HandleEventsWhileNoInput();
        }

    ENDANM:
        if (!PLUTOPAK && !(G_GetLogoFlags() & LOGO_NODUKETEAMPIC))
        {
            FX_StopAllSounds();
            S_ClearSoundLocks();
            S_PlaySound(ENDSEQVOL3SND4);

            videoClearScreen(0L);
            videoNextPage();

            Anim_Play("DUKETEAM.ANM");

            I_ClearAllInput();
            G_HandleEventsWhileNoInput();

            videoClearScreen(0L);
            videoNextPage();
            G_FadePalette(0, 0, 0, 252);
        }

        I_ClearAllInput();
        FX_StopAllSounds();
        S_ClearSoundLocks();

        videoClearScreen(0L);

        break;

    case 4:
        if (!WORLDTOUR)
            return;

        if (ud.lockout == 0)
        {
            S_StopMusic();
            totalclocklock = totalclock = 0;

            videoClearScreen(0L);
            rotatesprite_fs(160<<16, 100<<16, 65536L, 0, FIREFLYGROWEFFECT, 0, 0, 2+8+64+BGSTRETCH);
            videoNextPage();

            fadepal(0, 0, 0, 252, 0, -4);

            I_ClearAllInput();

            S_PlaySound(E5L7_DUKE_QUIT_YOU);

            do
            {
                if (engineFPSLimit(true))
                {
                    totalclocklock = totalclock;

                    videoClearScreen(0L);
                    rotatesprite_fs(160<<16, 100<<16, 65536L, 0, FIREFLYGROWEFFECT, 0, 0, 2+8+64+BGSTRETCH);
                    videoNextPage();
                }

                gameHandleEvents();

                if (I_GeneralTrigger()) break;
            } while (1);

            fadepal(0, 0, 0, 0, 252, 4);
        }

        S_StopMusic();
        FX_StopAllSounds();
        S_ClearSoundLocks();
        break;
    }
}
#endif

static void G_DisplayMPResultsScreen(void)
{
    int32_t i, y, t = 0;

    rotatesprite_fs(160<<16, 100<<16, 65536L, 0, MENUSCREEN, 16, 0, 2+8+64+BGSTRETCH);
    rotatesprite_fs(160<<16, 34<<16, 65536L, 0, INGAMEDUKETHREEDEE, 0, 0, 10);
    if (PLUTOPAK)   // JBF 20030804
    {
        int32_t const logoTile = PLUTOPAKSPRITE + 2;
        int32_t const logoZoom = tilesiz[logoTile].x > 0 ? divscale16(95, tilesiz[logoTile].x) : 65536L;
        rotatesprite_fs(260<<16, 36<<16, logoZoom, 0, logoTile, 0, 0, 2+8);
    }
    gametext_center(58+2, "Multiplayer Totals");
    gametext_center(58+10, g_mapInfo[G_LastMapInfoIndex()].name);

    gametext_center_shade(165, "Press any key or button to continue", quotepulseshade);

    minitext(38, 80, "Name", 8, 2+8+16+128);
    minitext(269, 80, "Kills", 8, 2+8+16+128);
    for (i=0; i<g_mostConcurrentPlayers; i++)
    {
        Bsprintf(tempbuf, "%-4d", i+1);
        minitext(92+(i*23), 80, tempbuf, 3, 2+8+16+128);
    }

    for (i=0; i<g_mostConcurrentPlayers; i++)
    {
        int32_t xfragtotal = 0;
        Bsprintf(tempbuf, "%d", i+1);

        minitext(30, 90+t, tempbuf, 0, 2+8+16+128);
        minitext(38, 90+t, P_GetPlayerDisplayName(i, tempbuf, sizeof(tempbuf)), g_player[i].ps->palookup, 2+8+16+128);

        for (y=0; y<g_mostConcurrentPlayers; y++)
        {
            if (i == y)
            {
                Bsprintf(tempbuf, "%-4d", g_player[y].ps->fraggedself);
                minitext(92+(y*23), 90+t, tempbuf, 2, 2+8+16+128);
                xfragtotal -= g_player[y].ps->fraggedself;
            }
            else
            {
                Bsprintf(tempbuf, "%-4d", g_player[i].frags[y]);
                minitext(92+(y*23), 90+t, tempbuf, 0, 2+8+16+128);
                xfragtotal += g_player[i].frags[y];
            }
        }

        Bsprintf(tempbuf, "%-4d", xfragtotal);
        minitext(101+(8*23), 90+t, tempbuf, 2, 2+8+16+128);

        t += 7;
    }

    for (y=0; y<g_mostConcurrentPlayers; y++)
    {
        int32_t yfragtotal = 0;
        for (i=0; i<g_mostConcurrentPlayers; i++)
        {
            if (i == y)
                yfragtotal += g_player[i].ps->fraggedself;
            else
                yfragtotal += g_player[i].frags[y];
        }
        Bsprintf(tempbuf, "%-4d", yfragtotal);
        minitext(92+(y*23), 96+(8*7), tempbuf, 2, 2+8+16+128);
    }

    minitext(45, 96+(8*7), "Deaths", 8, 2+8+16+128);
}

// Any player may go on. A pad's button counts once, when it goes down.
static bool G_CheckResultsInput(void)
{
    I_PollInputDevices();

    uint32_t newButtons = 0;
    for (int gamepadIndex = 0; gamepadIndex < MAXSPLITSCREENGAMEPADS; ++gamepadIndex)
        newButtons |= I_GetNewGamepadButtons(gamepadIndex);

    return KB_KeyWaiting() || MOUSE_GetButtons() || newButtons != 0;
}

static int32_t G_PrintTime_ClockPad(void)
{
    int32_t clockpad = 2;
    int32_t ii, ij;

    for (ii=g_player[myconnectindex].ps->player_par/(REALGAMETICSPERSEC*60), ij=1; ii>9; ii/=10, ij++) { }
    clockpad = max(clockpad, ij);
    if (!(ud.volume_number == 0 && ud.last_level-1 == 7 && boardfilename[0]))
    {
        for (ii=g_mapInfo[G_LastMapInfoIndex()].partime/(REALGAMETICSPERSEC*60), ij=1; ii>9; ii/=10, ij++) { }
        clockpad = max(clockpad, ij);
        if (!NAM_WW2GI && g_mapInfo[G_LastMapInfoIndex()].designertime)
        {
            for (ii=g_mapInfo[G_LastMapInfoIndex()].designertime/(REALGAMETICSPERSEC*60), ij=1; ii>9; ii/=10, ij++) { }
            clockpad = max(clockpad, ij);
        }
    }
    if (ud.playerbest > 0) for (ii=ud.playerbest/(REALGAMETICSPERSEC*60), ij=1; ii>9; ii/=10, ij++) { }
    clockpad = max(clockpad, ij);

    return clockpad;
}

static const char* G_PrintTime2(int32_t time)
{
    Bsprintf(tempbuf, "%0*d:%02d", G_PrintTime_ClockPad(), time/(REALGAMETICSPERSEC*60), (time/REALGAMETICSPERSEC)%60);
    return tempbuf;
}
static const char* G_PrintTime3(int32_t time)
{
    Bsprintf(tempbuf, "%0*d:%02d.%02d", G_PrintTime_ClockPad(), time/(REALGAMETICSPERSEC*60), (time/REALGAMETICSPERSEC)%60, ((time%REALGAMETICSPERSEC)*33)/10);
    return tempbuf;
}

const char* G_PrintYourTime(void)
{
    return G_PrintTime3(g_player[myconnectindex].ps->player_par);
}
const char* G_PrintParTime(void)
{
    if (ud.last_level < 1)
        return "<invalid>";
    return G_PrintTime2(g_mapInfo[G_LastMapInfoIndex()].partime);
}
const char* G_PrintDesignerTime(void)
{
    if (ud.last_level < 1)
        return "<invalid>";
    return G_PrintTime2(g_mapInfo[G_LastMapInfoIndex()].designertime);
}
const char* G_PrintBestTime(void)
{
    return G_PrintTime3(ud.playerbest);
}

static int32_t G_GetBonusPlayerCount(void)
{
    return G_HaveSplitScreen() ? max<int32_t>(G_GetSplitScreenPlayerCount(), 1) : 1;
}

static int32_t G_GetBonusPlayer(int32_t const playerIndex)
{
    if (!G_HaveSplitScreen())
        return myconnectindex;

    int32_t const playerNum = G_GetSplitScreenPlayer(playerIndex);
    return ((unsigned)playerNum < MAXPLAYERS && g_player[playerNum].ps != nullptr) ? playerNum : myconnectindex;
}

static int32_t G_GetBonusActorsKilled(void)
{
    if (!G_HaveSplitScreen())
        return g_player[myconnectindex].ps->actors_killed;

    int32_t actorsKilled = 0;

    for (int32_t playerIndex = 0, playerCount = G_GetBonusPlayerCount(); playerIndex < playerCount; ++playerIndex)
    {
        DukePlayer_t const * const pPlayer = g_player[G_GetBonusPlayer(playerIndex)].ps;

        if (pPlayer != nullptr)
            actorsKilled += pPlayer->actors_killed;
    }

    return actorsKilled;
}

static int32_t G_GetBonusMaxActorsKilled(void)
{
    int32_t maxActorsKilled = g_player[myconnectindex].ps->max_actors_killed;

    if (!G_HaveSplitScreen())
        return maxActorsKilled;

    for (int32_t playerIndex = 0, playerCount = G_GetBonusPlayerCount(); playerIndex < playerCount; ++playerIndex)
    {
        DukePlayer_t const * const pPlayer = g_player[G_GetBonusPlayer(playerIndex)].ps;

        if (pPlayer != nullptr)
            maxActorsKilled = max<int32_t>(maxActorsKilled, pPlayer->max_actors_killed);
    }

    return maxActorsKilled;
}

static int32_t G_GetBonusSecretRooms(void)
{
    if (!G_HaveSplitScreen())
        return g_player[myconnectindex].ps->secret_rooms;

    int32_t secretRooms = 0;
    int32_t maxSecretRooms = 0;

    for (int32_t playerIndex = 0, playerCount = G_GetBonusPlayerCount(); playerIndex < playerCount; ++playerIndex)
    {
        DukePlayer_t const * const pPlayer = g_player[G_GetBonusPlayer(playerIndex)].ps;

        if (pPlayer != nullptr)
        {
            secretRooms += pPlayer->secret_rooms;
            maxSecretRooms = max<int32_t>(maxSecretRooms, pPlayer->max_secret_rooms);
        }
    }

    if (maxSecretRooms > 0)
        secretRooms = min<int32_t>(secretRooms, maxSecretRooms);

    return secretRooms;
}

static int32_t G_GetBonusMaxSecretRooms(void)
{
    int32_t maxSecretRooms = g_player[myconnectindex].ps->max_secret_rooms;

    if (!G_HaveSplitScreen())
        return maxSecretRooms;

    for (int32_t playerIndex = 0, playerCount = G_GetBonusPlayerCount(); playerIndex < playerCount; ++playerIndex)
    {
        DukePlayer_t const * const pPlayer = g_player[G_GetBonusPlayer(playerIndex)].ps;

        if (pPlayer != nullptr)
            maxSecretRooms = max<int32_t>(maxSecretRooms, pPlayer->max_secret_rooms);
    }

    return maxSecretRooms;
}

static void G_DrawBonusTableNumberRight(int32_t const x, int32_t const y, char const * const text, int32_t const pal)
{
    gametext_((x)<<16, (y)<<16, text, 0, pal, 0, 0, TEXT_XRIGHT|TEXT_CONSTWIDTHNUMS);
}

void G_BonusScreen(int32_t bonusonly)
{
    int32_t bonusscreen_tiles[5];
    int32_t k, bonuscnt;
    int32_t clockpad = 2;
    char *lastmapname;

    if (g_networkMode == NET_DEDICATED_SERVER)
        return;

    G_UpdateAppTitle();

    if (ud.volume_number == 0 && ud.last_level == 8 && boardfilename[0])
    {
        lastmapname = Bstrrchr(boardfilename, '\\');
        if (!lastmapname) lastmapname = Bstrrchr(boardfilename, '/');
        if (!lastmapname) lastmapname = boardfilename;
    }
    else
    {
        lastmapname = g_mapInfo[G_LastMapInfoIndex()].name;
        if (!lastmapname) // this isn't right but it's better than no name at all
            lastmapname = g_mapInfo[G_LastMapInfoIndex()].name;
    }


    fadepal(0, 0, 0, 0, 252, 28);
    videoSetViewableArea(0, 0, xdim-1, ydim-1);
    videoClearScreen(0L);
    videoNextPage();
    renderFlushPerms();

    FX_StopAllSounds();
    S_ClearSoundLocks();
    FX_SetReverb(0L);
    CONTROL_BindsEnabled = 1; // so you can use your screenshot bind on the score screens

#ifndef EDUKE32_STANDALONE
    if (!bonusonly)
        G_BonusCutscenes();
#endif

    P_SetGamePalette(g_player[myconnectindex].ps, BASEPAL, 8+2+1);   // JBF 20040308
    G_FadePalette(0, 0, 0, 252);   // JBF 20031228
    KB_FlushKeyboardQueue();
    totalclock = 0;
    bonuscnt = 0;

    S_StopMusic();
    FX_StopAllSounds();
    S_ClearSoundLocks();

    if (g_mostConcurrentPlayers > 1 && (g_gametypeFlags[ud.coop]&GAMETYPE_SCORESHEET))
    {
        videoClearScreen(0);
        G_DisplayMPResultsScreen();

        if (ud.config.MusicToggle)
            S_PlaySound(BONUSMUSIC);

        videoNextPage();
        I_ClearAllInput();
        fadepal(0, 0, 0, 252, 0, -28);
        totalclock = 0;

        while (totalclock < TICRATE*10)
        {
            gameHandleEvents();
            MUSIC_Update();

            if (engineFPSLimit(true))
            {
                videoClearScreen(0);
                G_DisplayMPResultsScreen();
                videoNextPage();
            }

            if (G_CheckResultsInput())
            {
                I_ClearAllInput();
                if (totalclock >= TICRATE)  // somebody may still have been shooting
                    break;
            }
        }

        fadepal(0, 0, 0, 0, 252, 28);
    }

    if (bonusonly || g_netServer || (ud.multimode > 1 && (!G_HaveSplitScreen() || !(g_gametypeFlags[ud.coop] & GAMETYPE_COOP)))) return;

    bonusscreen_tiles[0] = BONUSSCREEN + ((ud.volume_number==1) ? 5 : 0);
    for (k = 1; k < 5; ++k)
        ud.returnvar[k-1] = bonusscreen_tiles[0] + k;

    bonusscreen_tiles[0] = VM_OnEventWithReturn(EVENT_GETBONUSTILE, g_player[screenpeek].ps->i, screenpeek, bonusscreen_tiles[0]);
    for (k = 1; k < 5; ++k)
        bonusscreen_tiles[k] = ud.returnvar[k-1];

    rotatesprite_fs(160<<16, 100<<16, 65536L, 0, bonusscreen_tiles[0], 0, 0, 2+8+64+128+BGSTRETCH);

    if (lastmapname)
        menutext_center(20-6, lastmapname);
    menutext_center(36-6, "Completed");

    gametext_center_shade(192, "Press any key or button to continue", quotepulseshade);

    if (ud.config.MusicToggle)
        S_PlaySound(BONUSMUSIC);

    videoNextPage();
    I_ClearAllInput();
    fadepal(0, 0, 0, 252, 0, -4);
    bonuscnt = 0;
    totalclock = 0;

    do
    {
        int32_t yy = 0, zz;

        gameHandleEvents();
        MUSIC_Update();

        if (engineFPSLimit(true))
        {
            if (g_player[myconnectindex].ps->gm&MODE_EOL)
            {
                videoClearScreen(0);
                rotatesprite_fs(160<<16, 100<<16, 65536L, 0, bonusscreen_tiles[0], 0, 0, 2+8+64+128+BGSTRETCH);

                if (totalclock >= 1000000000 && totalclock < 1000000320)
                {
                    switch (((int32_t) totalclock>>4)%15)
                    {
                    case 0:
                        if (bonuscnt == 6)
                        {
                            bonuscnt++;
                            S_PlaySound(SHOTGUN_COCK);
                            switch (wrand()&3)
                            {
                            case 0:
                                S_PlaySound(BONUS_SPEECH1);
                                break;
                            case 1:
                                S_PlaySound(BONUS_SPEECH2);
                                break;
                            case 2:
                                S_PlaySound(BONUS_SPEECH3);
                                break;
                            case 3:
                                S_PlaySound(BONUS_SPEECH4);
                                break;
                            }
                        }
                        fallthrough__;
                    case 1:
                    case 4:
                    case 5:
                        rotatesprite_fs(199<<16, 31<<16, 65536L, 0, bonusscreen_tiles[3], 0, 0, 2+8+16+64+128+BGSTRETCH);
                        break;
                    case 2:
                    case 3:
                        rotatesprite_fs(199<<16, 31<<16, 65536L, 0, bonusscreen_tiles[4], 0, 0, 2+8+16+64+128+BGSTRETCH);
                        break;
                    }
                }
                else if (totalclock > (10240+120L)) break;
                else
                {
                    switch (((int32_t) totalclock>>5)&3)
                    {
                    case 1:
                    case 3:
                        rotatesprite_fs(199<<16, 31<<16, 65536L, 0, bonusscreen_tiles[1], 0, 0, 2+8+16+64+128+BGSTRETCH);
                        break;
                    case 2:
                        rotatesprite_fs(199<<16, 31<<16, 65536L, 0, bonusscreen_tiles[2], 0, 0, 2+8+16+64+128+BGSTRETCH);
                        break;
                    }
                }

                if (lastmapname)
                    menutext_center(20-6, lastmapname);
                menutext_center(36-6, "Completed");

                gametext_center_shade(192, "Press any key or button to continue", quotepulseshade);

                if (totalclock > (60*3))
                {
                    yy = zz = 59;

                    gametext(10, yy+9, "Your Time:");

                    yy+=10;
                    if (!(ud.volume_number == 0 && ud.last_level-1 == 7 && boardfilename[0]))
                    {
                        if (g_mapInfo[G_LastMapInfoIndex()].partime)
                        {
                            gametext(10, yy+9, "Par Time:");
                            yy+=10;
                        }
                        if (!NAM_WW2GI && !DUKEBETA && g_mapInfo[G_LastMapInfoIndex()].designertime)
                        {
                            // EDuke 2.0 / NAM source suggests "Green Beret's Time:"
                            gametext(10, yy+9, "3D Realms' Time:");
                            yy+=10;
                        }

                    }
                    if (ud.playerbest > 0)
                    {
                        gametext(10, yy+9, (g_player[myconnectindex].ps->player_par > 0 && g_player[myconnectindex].ps->player_par < ud.playerbest) ? "Prev Best Time:" : "Your Best Time:");
                        yy += 10;
                    }

                    if (bonuscnt == 0)
                        bonuscnt++;

                    yy = zz;
                    if (totalclock >(60*4))
                    {
                        if (bonuscnt == 1)
                        {
                            bonuscnt++;
                            S_PlaySound(PIPEBOMB_EXPLODE);
                        }

                        if (g_player[myconnectindex].ps->player_par > 0)
                        {
                            G_PrintYourTime();
                            gametext_number((320>>2)+71, yy+9, tempbuf);
                            if (g_player[myconnectindex].ps->player_par < ud.playerbest)
                                gametext((320>>2)+89+(clockpad*24), yy+9, "New record!");
                        }
                        else
                            gametext_pal((320>>2)+71, yy+9, "Cheated!", 2);
                        yy+=10;

                        if (!(ud.volume_number == 0 && ud.last_level-1 == 7 && boardfilename[0]))
                        {
                            if (g_mapInfo[G_LastMapInfoIndex()].partime)
                            {
                                G_PrintParTime();
                                gametext_number((320>>2)+71, yy+9, tempbuf);
                                yy+=10;
                            }
                            if (!NAM_WW2GI && !DUKEBETA && g_mapInfo[G_LastMapInfoIndex()].designertime)
                            {
                                G_PrintDesignerTime();
                                gametext_number((320>>2)+71, yy+9, tempbuf);
                                yy+=10;
                            }
                        }

                        if (ud.playerbest > 0)
                        {
                            G_PrintBestTime();
                            gametext_number((320>>2)+71, yy+9, tempbuf);
                            yy+=10;
                        }
                    }
                }

                zz = yy += 5;
                if (totalclock > (60*6))
                {
                    int32_t const bonusPlayerCount = G_GetBonusPlayerCount();
                    int32_t const showSplitPlayerStats = G_HaveSplitScreen() && bonusPlayerCount > 1;
                    int32_t enemyY = yy;
                    int32_t secretY = yy;

                    if (bonuscnt == 2)
                    {
                        bonuscnt++;
                        S_PlaySound(FLY_BY);
                    }

                    if (showSplitPlayerStats)
                    {
                        int32_t const labelX = 12;
                        int32_t const colStep = bonusPlayerCount >= 4 ? 38 : 48;
                        int32_t const colStart = bonusPlayerCount >= 4 ? 152 : 160;
                        int32_t const rowHeaderY = zz + 9;
                        int32_t const rowKillsY = rowHeaderY + 14;
                        int32_t const rowDeathsY = rowKillsY + 10;
                        int32_t const rowSecretsY = rowDeathsY + 10;
                        int32_t const rowEnemiesLeftY = rowSecretsY + 15;
                        int32_t const rowSecretsLeftY = rowEnemiesLeftY + 10;
                        int32_t kills[MAXPLAYERS] = {};
                        int32_t deaths[MAXPLAYERS] = {};
                        int32_t secrets[MAXPLAYERS] = {};
                        int32_t bestKills = 0;
                        int32_t mostDeaths = 0;
                        int32_t bestSecrets = 0;

                        if (showSplitPlayerStats)
                        {
                            for (int32_t playerIndex = 0; playerIndex < bonusPlayerCount; ++playerIndex)
                            {
                                int32_t const playerNum = G_GetBonusPlayer(playerIndex);
                                DukePlayer_t const * const pPlayer = g_player[playerNum].ps;

                                kills[playerIndex] = pPlayer != nullptr ? pPlayer->actors_killed : 0;
                                deaths[playerIndex] = pPlayer != nullptr ? pPlayer->fraggedself : 0;
                                secrets[playerIndex] = pPlayer != nullptr ? pPlayer->secret_rooms : 0;
                                bestKills = max<int32_t>(bestKills, kills[playerIndex]);
                                mostDeaths = max<int32_t>(mostDeaths, deaths[playerIndex]);
                                bestSecrets = max<int32_t>(bestSecrets, secrets[playerIndex]);

                                Bsprintf(tempbuf, "P%d", G_GetBonusPlayer(playerIndex) + 1);
                                gametext(colStart + playerIndex*colStep + 1, rowHeaderY, tempbuf);
                            }
                        }

                        gametext(labelX, rowKillsY, "Enemies Killed");
                        gametext(labelX, rowDeathsY, "Deaths");
                        gametext(labelX, rowSecretsY, "Secrets Found");

                        if (totalclock > (60*7))
                        {
                            if (bonuscnt == 3)
                            {
                                bonuscnt++;
                                S_PlaySound(PIPEBOMB_EXPLODE);
                            }

                            for (int32_t playerIndex = 0; playerIndex < bonusPlayerCount; ++playerIndex)
                            {
                                int32_t const valueX = colStart + playerIndex*colStep + 15;

                                Bsprintf(tempbuf, "%d", kills[playerIndex]);
                                if (bestKills > 0 && kills[playerIndex] == bestKills)
                                    G_DrawBonusTableNumberRight(valueX, rowKillsY, tempbuf, 11);
                                else
                                    G_DrawBonusTableNumberRight(valueX, rowKillsY, tempbuf, MF_Bluefont.pal);

                                Bsprintf(tempbuf, "%d", deaths[playerIndex]);
                                if (mostDeaths > 0 && deaths[playerIndex] == mostDeaths)
                                    G_DrawBonusTableNumberRight(valueX, rowDeathsY, tempbuf, 2);
                                else
                                    G_DrawBonusTableNumberRight(valueX, rowDeathsY, tempbuf, MF_Bluefont.pal);
                            }
                        }

                        if (totalclock > (60*10))
                        {
                            if (bonuscnt == 5)
                            {
                                bonuscnt++;
                                S_PlaySound(PIPEBOMB_EXPLODE);
                            }

                            for (int32_t playerIndex = 0; playerIndex < bonusPlayerCount; ++playerIndex)
                            {
                                int32_t const valueX = colStart + playerIndex*colStep + 15;

                                Bsprintf(tempbuf, "%d", secrets[playerIndex]);
                                if (bestSecrets > 0 && secrets[playerIndex] == bestSecrets)
                                    G_DrawBonusTableNumberRight(valueX, rowSecretsY, tempbuf, 11);
                                else
                                    G_DrawBonusTableNumberRight(valueX, rowSecretsY, tempbuf, MF_Bluefont.pal);
                            }

                            if (bonuscnt == 4)
                                bonuscnt++;
                        }

                        gametext(labelX, rowEnemiesLeftY, "Enemies Left:");
                        if (ud.player_skill > 3)
                            gametext(142, rowEnemiesLeftY, "N/A");
                        else
                        {
                            Bsprintf(tempbuf, "%d", max<int32_t>(G_GetBonusMaxActorsKilled() - G_GetBonusActorsKilled(), 0));
                            G_DrawBonusTableNumberRight(154, rowEnemiesLeftY, tempbuf, MF_Bluefont.pal);
                        }

                        gametext(labelX, rowSecretsLeftY, "Secrets Left:");
                        Bsprintf(tempbuf, "%d", max<int32_t>(G_GetBonusMaxSecretRooms() - G_GetBonusSecretRooms(), 0));
                        G_DrawBonusTableNumberRight(154, rowSecretsLeftY, tempbuf, MF_Bluefont.pal);

                        yy = rowSecretsLeftY + 10;
                    }
                    else
                    {
                        int32_t const leftLabelX = 10;
                        int32_t const leftValueX = 142;
                        int32_t const rightLabelX = 170;
                        int32_t const rightValueX = 300;

                        gametext(leftLabelX, enemyY+9, "Enemies Killed:");
                        enemyY += 10;
                        gametext(leftLabelX, enemyY+9, "Enemies Left:");
                        enemyY += 10;

                        if (totalclock > (60*9))
                        {
                            gametext(rightLabelX, secretY+9, "Secrets Found:");
                            secretY += 10;
                            gametext(rightLabelX, secretY+9, "Secrets Missed:");
                            secretY += 10;

                            if (bonuscnt == 4)
                                bonuscnt++;
                        }

                        if (totalclock > (60*7))
                        {
                            if (bonuscnt == 3)
                            {
                                bonuscnt++;
                                S_PlaySound(PIPEBOMB_EXPLODE);
                            }

                            enemyY = zz;
                            Bsprintf(tempbuf, "%-3d", g_player[myconnectindex].ps->actors_killed);
                            gametext_number(leftValueX, enemyY+9, tempbuf);
                            enemyY += 10;

                            if (ud.player_skill > 3)
                            {
                                gametext(leftValueX, enemyY+9, "N/A");
                                enemyY += 10;
                            }
                            else
                            {
                                Bsprintf(tempbuf, "%-3d", max<int32_t>(G_GetBonusMaxActorsKilled() - G_GetBonusActorsKilled(), 0));
                                gametext_number(leftValueX, enemyY+9, tempbuf);
                                enemyY += 10;
                            }
                        }

                        if (totalclock > (60*10))
                        {
                            if (bonuscnt == 5)
                            {
                                bonuscnt++;
                                S_PlaySound(PIPEBOMB_EXPLODE);
                            }

                            secretY = zz;
                            Bsprintf(tempbuf, "%-3d", G_GetBonusSecretRooms());
                            gametext_number(rightValueX, secretY+9, tempbuf);
                            secretY += 10;

                            Bsprintf(tempbuf, "%-3d", max<int32_t>(G_GetBonusMaxSecretRooms() - G_GetBonusSecretRooms(), 0));
                            gametext_number(rightValueX, secretY+9, tempbuf);
                            secretY += 10;
                        }

                        yy = max<int32_t>(enemyY, secretY);
                    }
                }

                if (totalclock > 10240 && totalclock < 10240+10240)
                    totalclock = 1024;

                if (G_CheckResultsInput() && totalclock >(60*2)) // JBF 20030809
                {
                    I_ClearAllInput();
                    if (totalclock < (60*13))
                    {
                        KB_FlushKeyboardQueue();
                        totalclock = (60*13);
                    }
                    else if (totalclock < 1000000000)
                        totalclock = 1000000000;
                }
            }
            else
                break;

            VM_OnEvent(EVENT_DISPLAYBONUSSCREEN, g_player[screenpeek].ps->i, screenpeek);
            videoNextPage();
        }
    } while (1);
}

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

// What Survival draws: over each player's view, the wave, enemies and lives, its messages, the kill
// streak and the marks on enemies, team mates and the extra life; and the results at the end. All in
// screen pixels, from the view's own rectangle. The marks on team mates also in the co-op campaign.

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

static SvView_t Hud_View(int32_t const x, int32_t const y, int32_t const w, int32_t const h)
{
    return { x, y, w, h, min(min<float>(h, w * 0.75f), ydim * 0.65f) / 100.f };
}

// How wide a text line is, its letters `height` pixels tall.
static float Hud_TextWidth(char const *const text, float const height)
{
    MenuFont_t const &f = MF_Bluefont;
    return G_ScreenTextSize(f.tilenum, 0, 0, (int32_t)(height * 65536.f / 8.f), 0, text, RS_TOPLEFT | ROTATESPRITE_FULL16, f.emptychar.x,
                            f.emptychar.y, f.between.x, f.between.y, f.textflags | TEXT_NOLOCALE, 0, 0, xdim - 1, ydim - 1).x / 65536.f;
}

// A text line, its letters `height` pixels tall, its top at y.
static void Hud_Text(SvView_t const &v, float const x, float const y, float const height, char const *const text, int32_t const align,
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
    G_ScreenText(f.tilenum, px, py, zoom, 0, 0, text, shade, pal, o, alpha, f.emptychar.x, f.emptychar.y, f.between.x, f.between.y, flags,
                 x1, y1, x2, y2);
}

// Plain colours over the picture (r, g, b, opacity: 0 to 1).
static int32_t Hud_ColorBegin(void)
{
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
        return 1;
    }
#endif
    return 0;
}

static void Hud_ColorEnd(void)
{
#ifdef USE_OPENGL
    glColor4ub(255, 255, 255, 255);
    polymost_useColorOnly(false);
    renderEnableFog();
#endif
}

static palette_t Hud_Color(float const r, float const g, float const b)
{
    int32_t const ir = (int32_t)(r * 255.f), ig = (int32_t)(g * 255.f), ib = (int32_t)(b * 255.f);
    return { (uint8_t)ir, (uint8_t)ig, (uint8_t)ib, (uint8_t)paletteGetClosestColor(ir, ig, ib) };
}

// Black over a part of the screen.
static void Hud_Rect(int32_t const x, int32_t const y, int32_t const w, int32_t const h, int32_t const percent)
{
    if (w <= 0 || h <= 0 || percent <= 0)
        return;
#ifdef USE_OPENGL
    if (Hud_ColorBegin())
    {
        glColor4ub(0, 0, 0, (uint8_t)(percent * 255 / 100));
        glRecti(x, y, x + w, y + h);
        Hud_ColorEnd();
        return;
    }
#endif
    // Software renderer: every line, or every other one (every third for a light shade).
    palette_t const black = Hud_Color(0.f, 0.f, 0.f);
    for (int32_t i = 0; i < h; i += percent >= 75 ? 1 : percent >= 50 ? 2 : 3)
        drawlinergb(x << 12, (y + i) << 12, (x + w - 1) << 12, (y + i) << 12, black);
}

static void Hud_Triangle(float const x1, float const y1, float const x2, float const y2, float const x3, float const y3, float const *const c)
{
#ifdef USE_OPENGL
    if (videoGetRenderMode() >= REND_POLYMOST)
    {
        glColor4f(c[0], c[1], c[2], c[3]);
        glBegin(GL_TRIANGLES);
        glVertex2f(x1, y1);
        glVertex2f(x2, y2);
        glVertex2f(x3, y3);
        glEnd();
        return;
    }
#endif
    // Software renderer: line by line.
    palette_t const color = Hud_Color(c[0], c[1], c[2]);
    float const px[3] = { x1, x2, x3 }, py[3] = { y1, y2, y3 };
    int32_t const top = (int32_t)ceilf(min(y1, min(y2, y3))), bottom = (int32_t)floorf(max(y1, max(y2, y3)));
    for (int32_t y = top; y <= bottom; ++y)
    {
        float left = 1e9f, right = -1e9f;
        for (int32_t i = 0; i < 3; ++i)
        {
            int32_t const k = (i + 1) % 3;
            if (py[i] == py[k] || y < min(py[i], py[k]) || y > max(py[i], py[k]))
                continue;
            float const x = px[i] + (px[k] - px[i]) * (y - py[i]) / (py[k] - py[i]);
            left = min(left, x), right = max(right, x);
        }
        if (left <= right)
            drawlinergb((int32_t)(left * 4096.f), y << 12, (int32_t)(right * 4096.f), y << 12, color);
    }
}

//////////////////////////////////////////////////////////////////////////////
// Marks
//////////////////////////////////////////////////////////////////////////////

#define HUD_MAX_MARKS   8    // the extra life, 3 enemies and 3 team mates
#define HUD_METRE       358  // build units in a metre
#define HUD_FEET        (40 << 8)  // a player's feet below their eyes

// Each player's marks as last drawn: what keeps them steady from frame to frame.
struct SvMarkState_t
{
    int32_t sprite;    // the enemy + 1 (0: free)
    int32_t side;      // straight behind the player: the edge its chevron keeps to (-1 left, 1 right, 0 none yet)
    int32_t onScreen;  // 1: the mark is on the enemy, 0: a chevron at the edge
};
static SvMarkState_t s_markState[MAXPLAYERS][HUD_MAX_MARKS];

// Where a player stands in another's view: checked 4 times a second. A team mate gets a mark after
// 0.75 s out of plain view and loses it once in plain view at two checks in a row.
struct SvAllySight_t
{
    int32_t checkClock;
    uint8_t valid, marked, plainRun, hiddenRun;
};
static SvAllySight_t s_allySight[MAXPLAYERS][MAXPLAYERS];

// Plain view: within 40 m, on the view and not hidden (their head or chest in sight; anywhere within 2 m).
static int32_t Hud_AllyInPlainView(SvView_t const &v, int32_t const viewer, int32_t const ally, vec3_t const &shift)
{
    auto const vps = g_player[viewer].ps, aps = g_player[ally].ps;
    int32_t const dist = FindDistance2D(aps->pos.x + shift.x - vps->pos.x, aps->pos.y + shift.y - vps->pos.y);
    if (dist >= 40 * HUD_METRE || (unsigned)vps->cursectnum >= (unsigned)numsectors || (unsigned)aps->cursectnum >= (unsigned)numsectors)
        return 0;
    auto inView = [&](int32_t const z) {
        float c[3];
        if (dist > 2 * HUD_METRE
            && Survival_ViewPoint(viewer, (float)(aps->pos.x + shift.x), (float)(aps->pos.y + shift.y), (float)(z + shift.z), c)
            && (c[2] <= 1.f || c[0] < v.x * c[2] || c[0] > (v.x + v.w) * c[2] || c[1] < v.y * c[2] || c[1] > (v.y + v.h) * c[2]))
            return 0;
        return cansee(vps->pos.x, vps->pos.y, vps->pos.z, vps->cursectnum, aps->pos.x, aps->pos.y, z, aps->cursectnum);
    };
    return inView(aps->pos.z) || inView(aps->pos.z + (16 << 8));  // (close by in a low view, their chest is under it)
}

// The co-op campaign: both alive and on the same side of a water surface (no mark rather than a wrong one).
static int32_t Hud_CoopAllyMarked(int32_t const viewer, int32_t const ally)
{
    int32_t under[2];
    for (int32_t i = 0; i < 2; ++i)
    {
        auto const ps = g_player[i ? ally : viewer].ps;
        auto const &s = sprite[ps->i];
        if (s.extra <= 0 || ps->dead_flag || s.statnum == MAXSTATUS || (s.cstat & CSTAT_SPRITE_INVISIBLE)
            || (unsigned)s.sectnum >= (unsigned)numsectors)
            return 0;
        under[i] = sector[s.sectnum].lotag == ST_2_UNDERWATER;
    }
    return under[0] == under[1];
}

static int32_t Hud_AllyMarkers(SvView_t const &v, int32_t const viewer, SurvivalMarker_t *const markers, int32_t const maxMarkers)
{
    int32_t const clock = (int32_t)totalclock;
    auto const vps = g_player[viewer].ps;
    int32_t n = 0;
    for (int32_t TRAVERSE_CONNECT(q))
    {
        if (q == viewer)
            continue;
        auto &st = s_allySight[viewer][q];
        auto const aps = g_player[q].ps;
        vec3_t shift = { 0, 0, 0 };
        if (aps == nullptr || vps->newowner >= 0
            || !(g_survivalMode ? Survival_AllyMarkSpot(viewer, q, &shift) : Hud_CoopAllyMarked(viewer, q)))
        {
            st = {};
            continue;
        }
        if (!st.valid || (uint32_t)(clock - st.checkClock) >= 30u)  // (a new level sets the clock back)
        {
            st.valid = 1;
            st.checkClock = clock;
            if (Hud_AllyInPlainView(v, viewer, q, shift))
                st.plainRun = (uint8_t)min<int32_t>(st.plainRun + 1, 255), st.hiddenRun = 0;
            else
                st.hiddenRun = (uint8_t)min<int32_t>(st.hiddenRun + 1, 255), st.plainRun = 0;
            if (st.marked && st.plainRun >= 2)
                st.marked = 0;
            else if (!st.marked && st.hiddenRun >= 3)
                st.marked = 1;
        }
        if (!st.marked || n >= maxMarkers)
            continue;

        SurvivalMarker_t &m = markers[n++];
        m = {};
        m.x = aps->pos.x, m.y = aps->pos.y, m.z = aps->pos.z + HUD_FEET;
        m.kind = SURVIVAL_MARKER_ALLY;
        m.sprite = aps->i;
        m.halfH = (HUD_FEET + 768) / 2;  // up to the top of their head
        m.gapZ = 1536;
        m.shiftX = shift.x, m.shiftY = shift.y, m.shiftZ = shift.z;
    }
    return n;
}

struct SvBox_t
{
    float x, y, hw, hh;  // its middle, half its width and height
};

// The marks on the enemies and the extra life (Survival_HudMarkers) and on team mates out of plain
// view. On the view (walls or not): a pulsing pointer over it, down at it, with the way there in
// metres over the pointer. Off the view: a double chevron at the view's edge pointing at it, the
// metres beside it. Enemies yellow-orange; the extra life green, only on the view, never a chevron.
// Team mates come last and give way to the rest: a smaller, steady, soft blue pointer or single
// chevron with "P2", left out where it would cover another mark.
// avoid: the corner block and the centre message, kept clear of the labels (the co-op campaign: neither).
static void Hud_Marks(SvView_t const &v, int32_t const playerNum, SvBox_t const *const avoid, int32_t const avoidCount)
{
    int32_t const smoothRatio = Survival_ViewSmoothRatio(playerNum);
    if (smoothRatio < 0)
        return;  // (no 3D picture under them this frame: the full map, a black view)

    SurvivalMarker_t markers[HUD_MAX_MARKS];
    int32_t count = Survival_HudMarkers(playerNum, markers, 4);
    count += Hud_AllyMarkers(v, playerNum, markers + count, HUD_MAX_MARKS - count);
    if (count <= 0)
        return;

    float const unit = v.unit * 100.f;
    float const x1 = (float)v.x, y1 = (float)v.y, x2 = (float)(v.x + v.w), y2 = (float)(v.y + v.h);
    float const cx = (x1 + x2) * 0.5f, cy = (y1 + y2) * 0.5f;
    // Chevrons keep to a band inside the view's edge, above the health and ammo.
    float const edgeL = x1 + unit * 0.08f, edgeR = x2 - unit * 0.08f, edgeT = y1 + unit * 0.1f, edgeB = y2 - unit * 0.22f;
    // ... and below the corner block (avoid[0]).
    float const blockX = avoidCount ? avoid[0].x - avoid[0].hw - unit * 0.06f : x2;
    float const blockY = avoidCount ? avoid[0].y + avoid[0].hh + unit * 0.06f : y1;

    // A pulse about 1.6 times a second: the colour swings from yellow to orange-red, the pointer bobs
    // and the chevrons nudge outward.
    float const pulse = 0.5f + 0.5f * sinf((float)((int32_t)totalclock % 75) * (2.f * fPI / 75.f));
    float const enemyColor[4] = { 1.f, 0.86f - 0.5f * pulse, 0.12f - 0.08f * pulse, 0.95f };
    float const lifeColor[4] = { 0.2f + 0.5f * pulse, 1.f, 0.2f + 0.45f * pulse, 0.95f };  // green to pale green
    float const allyColor[4] = { 0.42f, 0.7f, 1.f, 0.75f };  // soft blue, steady
    float const darkColor[4] = { 0.05f, 0.02f, 0.f, 0.8f }, allyDark[4] = { 0.f, 0.02f, 0.08f, 0.5f };
    float const edge = max(unit * 0.005f, 1.5f);
    float const textH = v.unit * 3.6f, halfTextH = textH * 0.5f;

    struct
    {
        float x, y;
        char  text[24];
    } labels[HUD_MAX_MARKS];
    int32_t labelCount = 0;
    SvMarkState_t next[HUD_MAX_MARKS] = {};

    // The extra life first, then the enemies nearest first, then team mates: where two marks would
    // land on top of each other, the first one's is drawn.
    int32_t order[HUD_MAX_MARKS];
    for (int32_t i = 0; i < count; ++i)
    {
        auto rank = [&](int32_t const k) { return markers[k].kind * 100000 + (markers[k].kind == SURVIVAL_MARKER_ENEMY ? markers[k].dist : 0); };
        int32_t j = i;
        for (; j > 0 && rank(order[j - 1]) > rank(i); --j)
            order[j] = order[j - 1];
        order[j] = i;
    }

    SvBox_t drawn[HUD_MAX_MARKS], boxes[4 + HUD_MAX_MARKS];
    int32_t drawnCount = 0, boxCount = 0;
    for (int32_t i = 0; i < avoidCount && i < 4; ++i)
        boxes[boxCount++] = avoid[i];

    // A label goes where it clears the view's edges, the corner block, the message, and the marks and
    // labels already placed.
    auto clear = [&](float const x, float const y, float const hw) {
        if (x - hw < x1 + 1.f || x + hw > x2 - 1.f || y - halfTextH < y1 + 1.f || y + halfTextH > y2 - 1.f)
            return false;
        for (int32_t b = 0; b < boxCount; ++b)
            if (fabsf(x - boxes[b].x) < hw + boxes[b].hw + 2.f && fabsf(y - boxes[b].y) < halfTextH + boxes[b].hh + 2.f)
                return false;
        for (int32_t d = 0; d + 1 < drawnCount; ++d)  // (the last one drawn is the label's own)
            if (fabsf(x - drawn[d].x) < hw + drawn[d].hw && fabsf(y - drawn[d].y) < halfTextH + drawn[d].hh)
                return false;
        return true;
    };
    // (A team mate's mark also keeps off the message and the labels placed so far.)
    auto overlaps = [&](float const x, float const y, float const r, int32_t const ally) {
        for (int32_t d = 0; d < drawnCount; ++d)
            if (fabsf(x - drawn[d].x) < max(r, drawn[d].hw) && fabsf(y - drawn[d].y) < max(r, drawn[d].hh))
                return true;
        for (int32_t b = 0; ally && b < boxCount; ++b)
            if (fabsf(x - boxes[b].x) < r + boxes[b].hw && fabsf(y - boxes[b].y) < r + boxes[b].hh)
                return true;
        return false;
    };

    Hud_ColorBegin();
    for (int32_t o = 0; o < count; ++o)
    {
        SurvivalMarker_t const &m = markers[order[o]];
        int32_t const life = m.kind == SURVIVAL_MARKER_LIFE, ally = m.kind == SURVIVAL_MARKER_ALLY;
        float const *const color = ally ? allyColor : life ? lifeColor : enemyColor;
        float const *const dark = ally ? allyDark : darkColor;
        float const beat = ally ? 0.f : pulse;  // (a team mate's mark stays still)

        SvMarkState_t &st = next[o];
        st = { m.sprite + 1, 0, 0 };
        for (auto const &old : s_markState[playerNum])
            if (old.sprite == m.sprite + 1)
                st = old;

        // Where it is between game tics, as the game draws it.
        vec3_t pos = { m.x, m.y, m.z };
        vec3_t old = pos;
        if (ally)
        {
            auto const aps = g_player[P_Get(m.sprite)].ps;
            old = { aps->opos.x, aps->opos.y, aps->opos.z + HUD_FEET };
        }
        else if ((unsigned)m.sprite < MAXSPRITES)
            old = actor[m.sprite].bpos;
        pos.x = old.x + mulscale16(pos.x - old.x, smoothRatio) + m.shiftX;
        pos.y = old.y + mulscale16(pos.y - old.y, smoothRatio) + m.shiftY;
        pos.z = old.z + mulscale16(pos.z - old.z, smoothRatio) + m.shiftZ;

        // On the view? Near its edge it gets a chevron. (Some give either way, so it does not flip
        // between the two there.)
        float c[3];
        Survival_ViewPoint(playerNum, (float)pos.x, (float)pos.y, (float)(pos.z - m.halfH), c);
        float sx = cx, sy = cy;
        int32_t onScreen = 0;
        if (c[2] > 1.f)
        {
            sx = c[0] / c[2], sy = c[1] / c[2];
            float const in = st.onScreen ? unit * 0.05f : unit * 0.1f;
            onScreen = sx > x1 + in && sx < x2 - in && sy > y1 + in && sy < y2 - in;
        }
        st.onScreen = onScreen;
        if (life && !onScreen)
            continue;

        char text[24];
        if (ally)
            Bsnprintf(text, sizeof(text), "P%d", P_Get(m.sprite) + 1);
        else if (life && m.here)
            Bstrncpyz(text, "LIFE HERE", sizeof(text));
        else
            Bsnprintf(text, sizeof(text), "%s%d M", life ? "LIFE " : "", m.dist);
        float const halfTextW = Hud_TextWidth(text, textH) * 0.5f;
        float lx, ly;
        float slideX = 1.f, slideY = 0.f;  // the way the label slides to clear the rest
        float besideY = 0.f, besideOff = 0.f;  // a pointer's: beside it, if not over it

        if (onScreen)
        {
            // Its head and feet on the view, and the pointer's tip over the head. Never off the view's top.
            auto atHeight = [&](int32_t const up, float const other) {
                float p[3];
                Survival_ViewPoint(playerNum, (float)pos.x, (float)pos.y, (float)(pos.z - up), p);
                return p[2] > 1.f ? p[1] / p[2] : other;
            };
            float const topY = atHeight(2 * m.halfH, sy - unit * 0.05f), footY = atHeight(0, sy + unit * 0.05f);
            float const tri = unit * (ally ? 0.016f : 0.022f);
            float tipY = min(topY - unit * 0.012f, atHeight(2 * m.halfH + m.gapZ, topY));
            tipY = max(tipY - unit * 0.008f * beat, y1 + 2.f + tri * 1.3f + edge * 2.f);
            float const pointerTop = tipY - tri * 1.3f - edge;
            // (What a team mate's mark must not cover is its pointer; an enemy's, the enemy too.)
            float const r = ally ? tri * 1.6f : max((footY - topY) * 0.5f, unit * 0.04f);
            float const markY = ally ? tipY - tri * 0.65f : sy;
            if (overlaps(sx, markY, r, ally))
                continue;
            drawn[drawnCount++] = { sx, markY, r, r };
            for (int32_t pass = 0; pass < 2; ++pass)
            {
                float const e = pass ? 0.f : edge;
                Hud_Triangle(sx - tri - e * 1.6f, tipY - tri * 1.3f - e, sx + tri + e * 1.6f, tipY - tri * 1.3f - e, sx, tipY + e * 1.8f,
                             pass ? color : dark);
            }
            // The metres over the pointer; at the view's top, beside it.
            besideY = (pointerTop + tipY) * 0.5f, besideOff = tri + halfTextW + unit * 0.015f;
            lx = sx;
            ly = pointerTop - v.unit * 1.5f - halfTextH;
        }
        else
        {
            // The way to turn: right or left, up or down (behind the player, its side counts most).
            float dx = c[0] - cx * c[2], dy = c[1] - cy * c[2];
            if (c[2] <= 1.f)
            {
                float const back = fabsf(c[2] - 1.f) * v.w * 0.5f;
                if (st.side == 0 || fabsf(dx) > back * 0.3f)
                    st.side = dx >= 0.f ? 1 : -1;
                dx = st.side * (fabsf(dx) + back);
            }
            else
                st.side = dx >= 0.f ? 1 : -1;
            float const len = sqrtf(dx * dx + dy * dy);
            float const nx = len > 0.f ? dx / len : 0.f, ny = len > 0.f ? dy / len : -1.f;

            // Out from the middle to the band's edge (below the corner block there).
            auto reach = [&](float const top) {
                float t = 1e9f;
                if (fabsf(nx) > 1e-4f)
                    t = min(t, ((nx > 0.f ? edgeR : edgeL) - cx) / nx);
                if (fabsf(ny) > 1e-4f)
                    t = min(t, ((ny > 0.f ? edgeB : top) - cy) / ny);
                return max(t, 0.f);
            };
            float t = reach(edgeT);
            if (cx + nx * t > blockX && cy + ny * t < blockY)
                t = reach(max(edgeT, blockY));
            float const size = unit * (ally ? 0.045f : 0.06f);
            float const px = cx + nx * (t - size * 0.5f + size * 0.25f * beat), py = cy + ny * (t - size * 0.5f + size * 0.25f * beat);
            slideX = -ny, slideY = nx;
            if (overlaps(px, py, size * 1.4f, ally))
                continue;
            drawn[drawnCount++] = { px, py, size * 1.4f, size * 1.4f };

            // Two chevrons, the outer one first in line (a team mate: one).
            for (int32_t pass = 0; pass < 2; ++pass)
                for (int32_t k = ally ? 0 : 1; k >= 0; --k)
                {
                    float const s = size * (k ? 0.8f : 1.f);
                    float const ox = px - nx * size * 0.75f * k, oy = py - ny * size * 0.75f * k;
                    float const grow = pass ? 1.f : 1.f + 3.f * edge / s;
                    float const gx = ox - nx * s * 0.15f, gy = oy - ny * s * 0.15f;  // what it grows around
                    vec2f_t p[4];
                    static float const shape[4][2] = { { 0.5f, 0.f }, { -0.5f, 0.62f }, { -0.05f, 0.f }, { -0.5f, -0.62f } };  // tip, wing, notch, wing
                    for (int32_t i = 0; i < 4; ++i)
                    {
                        p[i].x = gx + (ox + nx * s * shape[i][0] - ny * s * shape[i][1] - gx) * grow;
                        p[i].y = gy + (oy + ny * s * shape[i][0] + nx * s * shape[i][1] - gy) * grow;
                    }
                    float const dim[4] = { color[0], color[1], color[2], k ? 0.7f : color[3] };
                    float const *const col = pass ? dim : dark;
                    Hud_Triangle(p[0].x, p[0].y, p[1].x, p[1].y, p[2].x, p[2].y, col);
                    Hud_Triangle(p[0].x, p[0].y, p[2].x, p[2].y, p[3].x, p[3].y, col);
                }

            // The metres inside the chevrons.
            float const out = size * 1.45f + halfTextW * fabsf(nx) + halfTextH * fabsf(ny);
            lx = px - nx * out;
            ly = py - ny * out;
        }

        // Inside the view and clear of the rest: slid along the view's edge (a chevron) or sideways (a
        // pointer), as little as it takes; else beside the pointer; else where it was (a team mate's: none).
        lx = clamp(lx, x1 + halfTextW + 2.f, x2 - halfTextW - 2.f);
        ly = clamp(ly, y1 + halfTextH + 2.f, y2 - halfTextH - 2.f);
        auto place = [&]() {
            float const step = (fabsf(slideX) * halfTextW + fabsf(slideY) * halfTextH) * 0.5f;
            for (int32_t k = 0; k <= 12; ++k)
                for (int32_t sgn = 1; sgn >= -1; sgn -= 2)
                {
                    float const x = lx + slideX * step * k * sgn, y = ly + slideY * step * k * sgn;
                    if (clear(x, y, halfTextW))
                        return lx = x, ly = y, true;
                }
            return false;
        };
        float const wantX = lx, wantY = ly;
        int32_t placed = place();
        for (int32_t sgn = 1; besideOff > 0.f && sgn >= -1 && !placed; sgn -= 2)
        {
            lx = sx + sgn * besideOff, ly = besideY;
            placed = clear(lx, ly, halfTextW);
        }
        if (!placed)
        {
            if (ally)
                continue;
            lx = wantX, ly = wantY;
        }
        boxes[boxCount++] = { lx, ly, halfTextW, halfTextH };
        labels[labelCount].x = lx, labels[labelCount].y = ly;
        Bstrncpyz(labels[labelCount++].text, text, sizeof(labels[0].text));
    }
    if (videoGetRenderMode() >= REND_POLYMOST)
        Hud_ColorEnd();
    Bmemcpy(s_markState[playerNum], next, sizeof(next));

    for (int32_t i = 0; i < labelCount; ++i)
        Hud_Text(v, labels[i].x, labels[i].y - halfTextH, textH, labels[i].text, TEXT_XCENTER);
}

//////////////////////////////////////////////////////////////////////////////
// Over a player's view
//////////////////////////////////////////////////////////////////////////////

// The kill streak at the top left: white, then yellow, orange, and red at 12 and over. When it goes up it pops: 70% bigger, back in a third of a second.
static void Hud_Streak(SvView_t const &v, int32_t const playerNum)
{
    int32_t alpha = 0, popTics = 0;
    int32_t const number = Survival_HudStreak(playerNum, &alpha, &popTics);
    if (number <= 0)
        return;
    float big = 1.f;
    if (popTics >= 0)
    {
        float const t = min((popTics + calc_smoothratio(totalclock, ototalclock) / 65536.f) / (REALGAMETICSPERSEC / 3.f), 1.f);
        big = 1.f - t * t * t;
    }
    char text[12];
    Bsnprintf(text, sizeof(text), "%d", number);
    float const height = 9.f * v.unit * (1.f + 0.7f * big);
    int32_t const pal = number >= 12 ? 10 : number >= 8 ? 21 : number >= 5 ? 23 : 12;
    Hud_Text(v, v.x + 4.f * v.unit, v.y + v.h * 0.065f + 4.5f * v.unit - height * 0.5f, height, text, 0, pal, 0, 255 - alpha);
}

void Survival_DrawHud(int32_t const playerNum, int32_t const x, int32_t const y, int32_t const width, int32_t const height)
{
    if (!g_survivalMode || (unsigned)playerNum >= MAXPLAYERS || g_player[playerNum].ps == nullptr || width <= 0 || height <= 0)
        return;

    SvView_t const v = Hud_View(x, y, width, height);
    int32_t const underMenu = (g_player[myconnectindex].ps->gm & MODE_MENU) != 0;
    int32_t const downCam = Survival_DownCamera(playerNum);

    // The centre message: in a split view under the crosshair, full screen well above it. Over a down
    // player's camera: off the Duke it shows.
    char line1[40], line2[40];
    int32_t const banner = !underMenu && !G_SplitScreenPlayerNeedsInput(playerNum)  // (the controller message is there)
                           && Survival_HudBanner(playerNum, line1, line2, (int32_t)sizeof(line1));
    float line1H = v.unit * 5.5f, line2H = v.unit * 4.4f;
    float bannerY = y + height * (downCam == 2 ? 0.8f : downCam ? 0.48f : height > ydim * 3 / 4 && width > xdim * 3 / 4 ? 0.17f : 0.58f);
    if (G_HaveSplitScreen() && g_levelTextTime > 1)  // the level's name comes first there
        bannerY = max(bannerY, y + height * 0.5f + v.unit * 11.5f);
    float bannerW = 0.f;
    if (banner)
    {
        // (A long line in a narrow view: smaller letters.)
        float const w1 = Hud_TextWidth(line1, line1H), w2 = line2[0] ? Hud_TextWidth(line2, line2H) : 0.f;
        line1H *= min(1.f, width * 0.96f / max(w1, 1.f));
        line2H *= min(1.f, width * 0.96f / max(w2, 1.f));
        bannerW = min(max(w1, w2), width * 0.96f);
    }
    float const line2Y = bannerY + line1H + v.unit * 2.f;

    // The wave, what is left of it and the lives: top right, under the pickup messages' line.
    char lines[5][32];
    int32_t const lineCount = Survival_HudLines(playerNum, lines, 5);
    // (That line starts 14 pixels down at any size, G_PrintGameQuotesInViewport.)
    float const cornerH = v.unit * 4.f, cornerStep = cornerH * 1.45f, cornerX = x + width - v.unit * 3.f;
    float const cornerY = y + max(height * 0.065f, 14.f + height * 0.05f);

    if (Survival_PlayerParked(playerNum))
        Hud_Rect(x, y, width, height, 100);
    else if (Survival_WatchedPlayer(playerNum) >= 0 || downCam)
        Hud_Rect(x, y, width, height, downCam == 2 ? 0 : downCam ? 30 : 55);
    else if (!underMenu)
    {
        SvBox_t avoid[2];
        float cornerW = 0.f;
        for (int32_t i = 0; i < lineCount; ++i)
            cornerW = max(cornerW, Hud_TextWidth(lines[i], cornerH));
        avoid[0] = { cornerX - cornerW * 0.5f, cornerY + lineCount * cornerStep * 0.5f, cornerW * 0.5f, lineCount * cornerStep * 0.5f };
        avoid[1] = { x + width * 0.5f, (bannerY + line2Y + line2H) * 0.5f, bannerW * 0.5f, (line2Y + line2H - bannerY) * 0.5f };
        Hud_Marks(v, playerNum, avoid, banner ? 2 : 1);
    }
    Survival_ViewDone(playerNum);

    // The cinematic camera: black bars across the top and the bottom.
    if (downCam == 2)
    {
        Hud_Rect(x, y, width, height / 10, 100);
        Hud_Rect(x, y + height - height / 10, width, height / 10, 100);
    }

    for (int32_t i = 0; i < lineCount; ++i)
        Hud_Text(v, cornerX, cornerY + i * cornerStep, cornerH, lines[i], TEXT_XRIGHT);
    if (!underMenu)
        Hud_Streak(v, playerNum);
    if (banner)
    {
        Hud_Text(v, x + width * 0.5f, bannerY, line1H, line1, TEXT_XCENTER);
        if (line2[0])
            Hud_Text(v, x + width * 0.5f, line2Y, line2H, line2, TEXT_XCENTER);
    }
}

int32_t Survival_CoopMarks(void)
{
    return ud.coop == 1 && !g_survivalMode && G_HaveSplitScreen();
}

void Survival_DrawCoopMarks(int32_t const playerNum, int32_t const x, int32_t const y, int32_t const width, int32_t const height)
{
    if (!(g_player[myconnectindex].ps->gm & MODE_MENU))
        Hud_Marks(Hud_View(x, y, width, height), playerNum, nullptr, 0);
    Survival_ViewDone(playerNum);
}

//////////////////////////////////////////////////////////////////////////////
// Results: the campaign's screen between levels, with Survival's numbers
//////////////////////////////////////////////////////////////////////////////

#define RESULT_GREEN 11
#define RESULT_RED   2
#define RESULT_STEPS 6  // its rows come in one after the other

static void Hud_ResultRow(int32_t const labelX, int32_t const valueX, int32_t const y, char const *const label, char const *const value,
                          int32_t const pal = 0)
{
    gametext(labelX, y, label);
    if (value)
        gametext_(valueX << 16, y << 16, value, 0, pal, 0, 0, TEXT_XRIGHT | TEXT_CONSTWIDTHNUMS);
}

static void Hud_ResultNumber(int32_t const labelX, int32_t const valueX, int32_t const y, char const *const label, int32_t const number)
{
    char text[16];
    Bsnprintf(text, sizeof(text), "%d", number);
    Hud_ResultRow(labelX, valueX, y, label, text);
}

static void Hud_DrawResults(int32_t const step)
{
    int32_t const tile = BONUSSCREEN + (ud.volume_number == 1 ? 5 : 0);
    rotatesprite_fs(160 << 16, 100 << 16, 65536, 0, tile, 0, 0, 2 + 8 + 64 + BGSTRETCH);
    int32_t const pose = ((int32_t)totalclock >> 5) & 3;
    if (pose)
        rotatesprite_fs(199 << 16, 31 << 16, 65536, 0, tile + (pose == 2 ? 2 : 1), 0, 0, 2 + 8 + 16 + 64 + BGSTRETCH);

    if (g_mapInfo[ud.volume_number * MAXLEVELS + ud.level_number].name)
        menutext_center(14, g_mapInfo[ud.volume_number * MAXLEVELS + ud.level_number].name);
    menutext_center(30, Survival_ResultTitle());

    char timeText[16];
    int32_t const seconds = Survival_ResultSeconds();
    Bsnprintf(timeText, sizeof(timeText), "%d:%02d", seconds / 60, seconds % 60);

    int32_t players[MAXPLAYERS], playerCount = 0;
    for (int32_t TRAVERSE_CONNECT(p))
        players[playerCount++] = p;

    if (playerCount < 2)
    {
        int32_t const x = 10, valueX = 170;
        if (step >= 1)
            Hud_ResultNumber(x, valueX, 68, "Waves Cleared:", Survival_ResultWaves());
        if (step >= 2)
            Hud_ResultNumber(x, valueX, 80, "Enemies Killed:", Survival_ResultKills());
        if (step >= 3)
            Hud_ResultNumber(x, valueX, 92, "Max Combo:", Survival_ResultPlayerBestStreak(players[0]));
        if (step >= 4)
        {
            if (Survival_ResultVictory())
                Hud_ResultNumber(x, valueX, 108, "Lives Left:", Survival_ResultLives());
            else
                Hud_ResultNumber(x, valueX, 108, "Lives Found:", Survival_ResultExtraLives());
        }
        if (step >= 5)
            Hud_ResultRow(x, valueX, 120, "Your Time:", timeText);
        if (step >= 6)
            gametext(x, 136, Survival_ResultDifficulty());
    }
    else
    {
        // A column for each player (the best green, the most deaths red), then the team's rows.
        static struct
        {
            char const *label;
            int32_t (*value)(int32_t);
            int32_t pal;
        } const rows[] = {
            { "Enemies Killed", Survival_ResultPlayerKills, RESULT_GREEN },
            { "Deaths", Survival_ResultPlayerDeaths, RESULT_RED },
            { "Lives Found", Survival_ResultPlayerLivesFound, RESULT_GREEN },
            { "Max Combo", Survival_ResultPlayerBestStreak, RESULT_GREEN },
        };
        int32_t const x = 12, valueX = 156, columnStep = 32;
        char text[16];
        for (int32_t i = 0; i < playerCount; ++i)
        {
            Bsnprintf(text, sizeof(text), "P%d", players[i] + 1);
            gametext_((valueX + i * columnStep) << 16, 56 << 16, text, 0, 0, 0, 0, TEXT_XRIGHT);
        }
        for (int32_t r = 0; r < ARRAY_SSIZE(rows) && step > r; ++r)
        {
            int32_t const y = 69 + r * 10;
            int32_t most = 0;
            for (int32_t i = 0; i < playerCount; ++i)
                most = max(most, rows[r].value(players[i]));
            gametext(x, y, rows[r].label);
            for (int32_t i = 0; i < playerCount; ++i)
            {
                int32_t const value = rows[r].value(players[i]);
                Bsnprintf(text, sizeof(text), "%d", value);
                gametext_((valueX + i * columnStep) << 16, y << 16, text, 0, value > 0 && value == most ? rows[r].pal : 0, 0, 0,
                          TEXT_XRIGHT | TEXT_CONSTWIDTHNUMS);
            }
        }
        if (step >= 5)
        {
            Hud_ResultNumber(x, valueX, 114, "Waves Cleared:", Survival_ResultWaves());
            Hud_ResultNumber(x, valueX, 124, "Total Kills:", Survival_ResultKills());
            // (Killed by another enemy's shot or blast: in the total, in nobody's column.)
            Hud_ResultNumber(x, valueX, 134, "By Enemies:", Survival_ResultOtherKills());
        }
        if (step >= 6)
        {
            Hud_ResultNumber(x, valueX, 144, "Lives Left:", Survival_ResultLives());
            Hud_ResultRow(x, valueX, 154, "Your Time:", timeText);
            gametext(x, 167, Survival_ResultDifficulty());
        }
    }

    char again[32], menu[32];
    Survival_ResultPrompts(again, menu, (int32_t)sizeof(again));
    int32_t const pulse = sintable[((int32_t)totalclock << 5) & 2047] >> 11;
    gametext_center_shade(182, again, pulse);
    gametext_center_shade(192, menu, pulse);
}

void Survival_ResultsScreen(void)
{
    fadepal(0, 0, 0, 0, 252, 28);
    videoSetViewableArea(0, 0, xdim - 1, ydim - 1);
    videoClearScreen(0);
    videoNextPage();
    renderFlushPerms();
    S_StopMusic();
    FX_StopAllSounds();
    S_ClearSoundLocks();
    FX_SetReverb(0);
    P_SetGamePalette(g_player[myconnectindex].ps, BASEPAL, 8 + 2 + 1);
    G_FadePalette(0, 0, 0, 252);
    if (ud.config.MusicToggle)
        S_PlaySound(BONUSMUSIC);
    I_ClearAllInput();
    totalclock = 0;
    Hud_DrawResults(0);
    videoNextPage();
    fadepal(0, 0, 0, 252, 0, -12);
    totalclock = 0;

    int32_t step = 0, all = 0, choice = 0;
    while (!choice)
    {
        if (gameHandleEvents() && quitevent)
            break;
        MUSIC_Update();
        if (engineFPSLimit(true))
        {
            int32_t const now = all ? RESULT_STEPS : min<int32_t>((int32_t)totalclock / (TICRATE / 2), RESULT_STEPS);
            if (now > step)
            {
                step = now;
                S_PlaySound(PIPEBOMB_EXPLODE);
            }
            videoClearScreen(0);
            Hud_DrawResults(step);
            videoNextPage();
        }
        // (Not at once: a button held from the game. The first press brings in the rest of the rows.)
        if (totalclock < TICRATE / 2)
            I_ClearAllInput();
        else if ((choice = Survival_ResultChoice()) != 0 && step < RESULT_STEPS)
        {
            choice = 0, all = 1;
            I_ClearAllInput();
        }
    }
    I_ClearAllInput();
    FX_StopAllSounds();
    fadepal(0, 0, 0, 0, 252, 28);
}

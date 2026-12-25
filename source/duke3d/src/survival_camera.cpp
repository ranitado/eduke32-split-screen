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

// Survival: a down player's camera (Survival_DownCamera) on the Duke they watch, a team mate or their
// own body. 1, behind: farther back and higher than F7's (Duke whole at the bottom, under the prompt
// in the middle), turned round him and up or down with the player's right stick
// (Survival_DownCameraTurn), with each view's own pull-back: from the Duke's eyes again for a new Duke
// to watch. It goes along one line from his eyes, so that where a wall or a ceiling is in the way it
// is only nearer, Duke where he was on the screen. Sprites do not stop it: enemies round the body
// filled the view, and a decoration on a wall (a vine) left it black. 2, cinematic (Cam_Cinematic).

#include "duke3d.h"
#ifdef USE_OPENGL
# include "glbuild.h"
# include "polymost.h"
#endif
#include "splitscreen.h"
#include "survival.h"

int32_t g_survivalViewer = -1;  // whose view G_DrawRooms draws (-1: the only one's)

#define CAM_DISTANCE     1662   // from his eyes along the line (22.5 degrees up: 1536 back; F7: 1024 back)
#define CAM_LOOKOVER     0.327f // the view looks over his eyes by this (the tangent of 18 degrees): him at the bottom

// The cinematic camera: shots of a few seconds from places round the Duke, cut from one to the next
// in a shuffled order, never the same kind twice in a row, and never from behind and above him (the
// camera behind's place): low on the floor past an enemy near him, low on the floor behind him or in
// front of him (both following him), high above him (going slowly round), or still, a few metres off
// and up, turning after him like a security camera. Every place sees him, with open space between: a
// wall, a floor or a ceiling stops it short (Cam_Reach), and no enemy stands across the line. A
// still shot that loses him for a moment, or that he leaves far behind, cuts to the next, so does any
// shot once an enemy (or one dying, or a body) has hidden him for as long, and one with an enemy, a
// fire or anything else as tall right at the lens (a blur filling the view) once it has been on for a
// second.
#define CAM_METRE        358              // (build units; z: 16 times more)
#define CAM_ZMETRE       (CAM_METRE << 4)
#define CAM_MARGIN       100              // short of a wall, floor or ceiling in the way
#define CAM_CLEAR        1024             // under a ceiling, over a floor
#define CAM_LOW          (CAM_ZMETRE / 2)  // a low shot over the floor (over most bodies lying there)
#define CAM_CHEST        2048             // where it looks: this far under his eyes
#define CAM_LIFT         26               // split views: looking this much under him (horiz), him above the prompt
#define CAM_NEAR         (CAM_METRE * 11 / 10)  // a sprite this near the lens...
#define CAM_TALL         (CAM_ZMETRE * 2 / 5)   // ...and this tall is in the way
#define CAM_BODY         (CAM_METRE / 4)  // the Duke's half width (Cam_Hidden)
#define CAM_FAR          (20 * CAM_METRE)  // a still shot ends when he is farther
enum { SHOT_ENEMY = 1, SHOT_BEHIND, SHOT_FRONT, SHOT_HIGH, SHOT_STILL, SHOTS };
static struct
{
    int32_t target, mode, dist, clock;              // the Duke watched, the camera, the camera behind's pull-back
    int32_t shot, last, bag, begin, end, lastClock, lost;  // the shot (from begin until end), the one before, the kinds left this round
    int32_t hidden;                                 // since when an enemy hides him (Cam_Hidden)
    int32_t straight;                               // the camera behind turned, drawn from straight behind (its line short)
    vec3_t pos;                                     // a still shot's place (one that follows him: the last it had)
    int16_t sect, enemy, enemyPic;                  // (enemy: the sprite a shot by an enemy is by, and its tile then)
    float side, follow, ang, horiz;                 // which side of him, his angle followed slowly, where it looks
} s_view[MAXPLAYERS];
static uint32_t s_random = 0x2545F491;      // (its own numbers: the game's stay as they are)

static int32_t s_drawing = -1;      // the Duke the view being drawn has its camera on (-1: none)
static int32_t s_drawingNear;       // it is near him (2: at his head)

static int32_t Cam_Random(int32_t const n)
{
    s_random = s_random * 1664525u + 1013904223u;
    return n > 0 ? (int32_t)((s_random >> 8) % (uint32_t)n) : 0;
}

static float Cam_AngleTo(float const from, float const to)  // (-1024 to 1024)
{
    float d = fmodf(to - from, 2048.f);
    return d >= 1024.f ? d - 2048.f : d < -1024.f ? d + 2048.f : d;
}

// From 'from' (in 'sect') toward 'to': the farthest place on the way short of the walls, floors and
// ceilings in it (sprites do not count), inside a sector and clear of its floor and ceiling. 0: none.
static int32_t Cam_Reach(vec3_t const &from, int16_t const sect, vec3_t const &to, vec3_t *const out, int16_t *const outSect)
{
    vec3_t const d = { to.x - from.x, to.y - from.y, to.z - from.z };
    float const len = sqrtf((float)d.x * d.x + (float)d.y * d.y + (d.z / 16.f) * (d.z / 16.f));
    if (len < 16.f)
        return 0;
    hitdata_t hit;
    hitscan(&from, sect, d.x, d.y, d.z, &hit, CLIPMASK1 & 0xffff);
    float space = len;
    if (hit.sect >= 0)
    {
        float const hx = (float)(hit.x - from.x), hy = (float)(hit.y - from.y), hz = (hit.z - from.z) / 16.f;
        space = sqrtf(hx * hx + hy * hy + hz * hz) - CAM_MARGIN;
    }
    for (float f = min(1.f, space / len); f > 0.1f; f *= 0.7f)
    {
        vec3_t p = { from.x + (int32_t)(d.x * f), from.y + (int32_t)(d.y * f), from.z + (int32_t)(d.z * f) };
        int16_t s = sect;
        updatesectorz(p.x, p.y, p.z, &s);
        if (s < 0)
            continue;
        int32_t cz, fz;
        getzsofslope(s, p.x, p.y, &cz, &fz);
        if (fz - cz < 3 * CAM_CLEAR)
            continue;
        p.z = clamp(p.z, cz + CAM_CLEAR, fz - CAM_CLEAR);
        *out = p, *outSect = s;
        return 1;
    }
    return 0;
}

static int32_t Cam_Sees(vec3_t const &cam, int16_t const camSect, vec3_t const &aim, int16_t const aimSect)
{
    return cansee(cam.x, cam.y, cam.z, camSect, aim.x, aim.y, aim.z, aimSect);
}

// A low shot: on the floor there (a little higher when he can't be seen from the floor).
static int32_t Cam_Low(vec3_t *const cam, int16_t const camSect, vec3_t const &aim, int16_t const aimSect)
{
    int32_t cz, fz;
    getzsofslope(camSect, cam->x, cam->y, &cz, &fz);
    for (int32_t const h : { CAM_LOW, CAM_LOW * 7 / 4, CAM_LOW * 5 / 2 })
    {
        cam->z = max(fz - h, cz + CAM_CLEAR);
        if (Cam_Sees(*cam, camSect, aim, aimSect))
            return 1;
    }
    return 0;
}

// (In a split view he is a little above the middle, clear of the prompt under it; less so from near,
// or his head would be off the view.)
static void Cam_Look(vec3_t const &cam, vec3_t const &aim, float *const ang, float *const horiz)
{
    float const dx = (float)(aim.x - cam.x), dy = (float)(aim.y - cam.y);
    *ang = atan2f(dy, dx) * (1024.f / fPI);
    if (*ang < 0.f)
        *ang += 2048.f;
    float const d = max(sqrtf(dx * dx + dy * dy), 32.f);
    float const lift = G_HaveSplitScreen() ? CAM_LIFT * min(1.f, d / (4.f * CAM_METRE)) : 0.f;
    *horiz = clamp(100.f + 128.f * ((cam.z - aim.z) / 16.f) / d - lift, HORIZ_MIN + 8.f, HORIZ_MAX - 8.f);
}

// An enemy, a fire or anything else as tall at the lens (not a player: the Duke it is on; not a
// sprite flat on a floor; not one facing the lens from behind it, out of the view). The enemy a
// shot is by ('framed') only right at the lens: its own size left out, as it is meant to be near.
static int32_t Cam_Crowded(vec3_t const &cam, vec3_t const &aim, int32_t const framed)
{
    for (int32_t stat = 0; stat < MAXSTATUS; ++stat)
        for (int32_t i = headspritestat[stat]; i >= 0; i = nextspritestat[i])
        {
            spritetype const &s = sprite[i];
            int32_t const dx = s.x - cam.x, dy = s.y - cam.y;
            if ((s.cstat & 32768) || (s.cstat & 48) == 32 || s.picnum == APLAYER
                || FindDistance2D(dx, dy) >= CAM_NEAR + (i == framed ? 0 : tilesiz[s.picnum].x * s.xrepeat >> 3)
                || ((s.cstat & 48) == 0 && (int64_t)dx * (aim.x - cam.x) + (int64_t)dy * (aim.y - cam.y) <= 0))
                continue;
            int32_t const height = tilesiz[s.picnum].y * s.yrepeat << 2;
            if (height >= CAM_TALL && cam.z > s.z - height - CAM_ZMETRE / 2 && cam.z < s.z + CAM_ZMETRE / 2)
                return 1;
        }
    return 0;
}

// An enemy between the lens and his chest, standing across the line (cansee does not see sprites),
// wide enough there to hide all of him: him hidden behind it. So does one dying (still standing) and
// a body (an actor too: a low shot's lens is right over the ones on the floor), never a player.
static int32_t Cam_Hidden(vec3_t const &cam, vec3_t const &aim)
{
    float const lx = (float)(aim.x - cam.x), ly = (float)(aim.y - cam.y), lz = (float)(aim.z - cam.z);
    float const len2 = lx * lx + ly * ly;
    if (len2 < 1.f)
        return 0;
    for (int32_t i = headspritestat[STAT_ACTOR]; i >= 0; i = nextspritestat[i])
    {
        spritetype const &s = sprite[i];
        if ((s.cstat & (32768 | 48)) || s.picnum == APLAYER)  // (not one flat on a floor or a wall)
            continue;
        float const t = ((float)(s.x - cam.x) * lx + (float)(s.y - cam.y) * ly) / len2;  // (0 at the lens, 1 at him)
        if (t <= 0.f || t >= 1.f)
            continue;
        float const ox = cam.x + lx * t - s.x, oy = cam.y + ly * t - s.y, z = cam.z + lz * t;
        float const wide = (float)(tilesiz[s.picnum].x * s.xrepeat) / 8.f - CAM_BODY * t;  // (its half width, less his there)
        if (wide > 0.f && ox * ox + oy * oy < wide * wide && z < s.z && z > s.z - (tilesiz[s.picnum].y * s.yrepeat << 2))
            return 1;
    }
    return 0;
}

// This frame's place for the shot, round his chest at 'aim': 0 when it has none (a cut to the next).
static int32_t Cam_Place(int32_t const viewer, vec3_t const &aim, int16_t const aimSect, int32_t const starting,
                              vec3_t *const cam, int16_t *const camSect)
{
    auto &v = s_view[viewer];
    int32_t const clock = (int32_t)totalclock;
    int32_t placed = 0;
    switch (v.shot)
    {
    case SHOT_ENEMY:
    case SHOT_STILL:
        *cam = v.pos, *camSect = v.sect;
        updatesectorz(cam->x, cam->y, cam->z, camSect);  // (a door that shuts on it, a sector that moves)
        if (*camSect < 0 || FindDistance2D(cam->x - aim.x, cam->y - aim.y) > CAM_FAR)
            return 0;
        if (Cam_Sees(*cam, *camSect, aim, aimSect))
            v.lost = 0;
        else if (!v.lost)
            v.lost = clock;
        else if (clock - v.lost > TICRATE * 6 / 10)
            return 0;
        placed = 1;
        break;
    case SHOT_BEHIND:
    case SHOT_FRONT:
    {
        float const a = (v.follow + (v.shot == SHOT_BEHIND ? 1024.f : 0.f) + v.side) * (fPI / 1024.f);
        float const reach = (v.shot == SHOT_BEHIND ? 3.f : 3.3f) * CAM_METRE;
        vec3_t const to = { aim.x + (int32_t)(cosf(a) * reach), aim.y + (int32_t)(sinf(a) * reach), aim.z };
        placed = Cam_Reach(aim, aimSect, to, cam, camSect) && FindDistance2D(cam->x - aim.x, cam->y - aim.y) >= CAM_METRE
                 && Cam_Low(cam, *camSect, aim, aimSect);
        break;
    }
    case SHOT_HIGH:
    {
        float const a = v.side * (fPI / 1024.f);
        vec3_t const to = { aim.x + (int32_t)(cosf(a) * 2.5f * CAM_METRE), aim.y + (int32_t)(sinf(a) * 2.5f * CAM_METRE),
                            aim.z - 6 * CAM_ZMETRE };
        placed = Cam_Reach(aim, aimSect, to, cam, camSect) && aim.z - cam->z >= (starting ? 2 : 1) * CAM_ZMETRE
                 && Cam_Sees(*cam, *camSect, aim, aimSect);
        break;
    }
    }
    if (v.shot != SHOT_ENEMY && v.shot != SHOT_STILL && !starting)
    {
        // One that follows him and loses its place for a moment (a corner, a doorway) stays where it was.
        if (placed)
            v.lost = 0, v.pos = *cam, v.sect = *camSect;
        else
        {
            if (!v.lost)
                v.lost = clock;
            *cam = v.pos, *camSect = v.sect;
            updatesectorz(cam->x, cam->y, cam->z, camSect);  // (a sector that moves: not left outside it)
            placed = *camSect >= 0 && clock - v.lost <= TICRATE / 2 && Cam_Sees(*cam, *camSect, aim, aimSect);
        }
    }
    // An enemy in front of him: no start there, and a cut once it has hidden him as long as a wall may.
    if (placed && Cam_Hidden(*cam, aim))
    {
        if (!v.hidden)
            v.hidden = clock;
        placed = !starting && clock - v.hidden <= TICRATE * 6 / 10;
    }
    else
        v.hidden = 0;
    // (The enemy the shot is by while it is still that one, alive: its sprite may be another's by now.)
    spritetype const *const framed = v.shot == SHOT_ENEMY && v.enemy >= 0 ? &sprite[v.enemy] : nullptr;
    int32_t const framedLive = framed && framed->statnum == STAT_ACTOR && framed->extra > 0 && framed->picnum == v.enemyPic;
    return placed && !((starting || clock - v.begin >= TICRATE) && Cam_Crowded(*cam, aim, framedLive ? v.enemy : -1));
}

// A new shot of this kind, if it finds a place (in *cam).
static int32_t Cam_Start(int32_t const viewer, int32_t const shot, vec3_t const &aim, int16_t const aimSect, float const dukeAng,
                              vec3_t *const cam, int16_t *const camSect)
{
    auto &v = s_view[viewer];
    static int32_t const seconds[SHOTS][2] = { { 0, 0 }, { 4, 6 }, { 4, 6 }, { 3, 5 }, { 4, 6 }, { 5, 8 } };
    v.shot = shot, v.lost = v.hidden = 0, v.enemy = -1, v.follow = dukeAng, v.begin = (int32_t)totalclock;
    v.end = v.begin + seconds[shot][0] * TICRATE + Cam_Random((seconds[shot][1] - seconds[shot][0]) * TICRATE + 1);
    v.side = shot == SHOT_HIGH ? (float)Cam_Random(2048) : (float)(Cam_Random(321) - 160);  // (low: up to 28 degrees off his line)
    int32_t found = 0;
    if (shot == SHOT_ENEMY)
    {
        // 1.5 m past one of the 4 nearest enemies 1.5 to 6 m from him (him not tiny, in the reach of a
        // still shot), to its side (him clear of it), where nothing stops it before it is past the
        // enemy (it in the view).
        int32_t nearest[4], nearDist[4], count = 0;
        for (int32_t i = headspritestat[STAT_ACTOR]; i >= 0; i = nextspritestat[i])
        {
            spritetype const &s = sprite[i];
            if (s.extra <= 0 || !A_CheckEnemySprite(&s))
                continue;
            int32_t const dist = FindDistance2D(s.x - aim.x, s.y - aim.y);
            if (dist < CAM_METRE * 3 / 2 || dist > CAM_METRE * 6 || (count == 4 && dist >= nearDist[3]))
                continue;
            int32_t k = count < 4 ? count++ : 3;
            for (; k > 0 && nearDist[k - 1] > dist; --k)
                nearest[k] = nearest[k - 1], nearDist[k] = nearDist[k - 1];
            nearest[k] = i, nearDist[k] = dist;
        }
        int32_t const first = Cam_Random(count);
        for (int32_t k = 0; k < count && !found; ++k)
        {
            int32_t const n = (first + k) % count;
            spritetype const &s = sprite[nearest[n]];
            float const dx = (s.x - aim.x) / (float)nearDist[n], dy = (s.y - aim.y) / (float)nearDist[n];
            float const across = (Cam_Random(2) ? 1.2f : -1.2f) * CAM_METRE;
            float const past = 1.5f * CAM_METRE;
            vec3_t const to = { s.x + (int32_t)(dx * past - dy * across), s.y + (int32_t)(dy * past + dx * across), aim.z };
            v.enemy = nearest[n], v.enemyPic = s.picnum;
            found = Cam_Reach(aim, aimSect, to, cam, camSect) && FindDistance2D(cam->x - aim.x, cam->y - aim.y) >= nearDist[n] + CAM_METRE
                    && Cam_Low(cam, *camSect, aim, aimSect) && !Cam_Hidden(*cam, aim) && !Cam_Crowded(*cam, aim, v.enemy);
        }
    }
    else if (shot == SHOT_STILL)
    {
        // 3.5 to 7 m off in any direction, 2.5 m up on the way, no nearer than 2.5 m.
        for (int32_t tries = 0; tries < 12 && !found; ++tries)
        {
            float const a = Cam_Random(2048) * (fPI / 1024.f), reach = (float)((7 + Cam_Random(8)) * CAM_METRE / 2);
            vec3_t const to = { aim.x + (int32_t)(cosf(a) * reach), aim.y + (int32_t)(sinf(a) * reach), aim.z - CAM_ZMETRE * 5 / 2 };
            found = Cam_Reach(aim, aimSect, to, cam, camSect) && FindDistance2D(cam->x - aim.x, cam->y - aim.y) >= CAM_METRE * 5 / 2
                    && Cam_Sees(*cam, *camSect, aim, aimSect) && !Cam_Hidden(*cam, aim) && !Cam_Crowded(*cam, aim, -1);
        }
    }
    else
        found = Cam_Place(viewer, aim, aimSect, 1, cam, camSect);
    if (!found)
    {
        v.shot = 0;
        return 0;
    }
    v.pos = *cam, v.sect = *camSect;
    Cam_Look(*cam, aim, &v.ang, &v.horiz);  // (a cut: straight at him)
    return 1;
}

// The next shot: a kind not shown yet this round (all of them once each), never the one just shown.
static int32_t Cam_Next(int32_t const viewer, vec3_t const &aim, int16_t const aimSect, float const dukeAng, vec3_t *const cam,
                             int16_t *const camSect)
{
    auto &v = s_view[viewer];
    int32_t const only = Survival_DownCameraTestShot(viewer);
    if (only > 0 && only < SHOTS)
        return Cam_Start(viewer, only, aim, aimSect, dukeAng, cam, camSect);
    for (int32_t round = 0; round < 2; ++round)
    {
        if (round)
            v.bag = ((1 << SHOTS) - 1) & ~1;
        for (int32_t kinds; (kinds = v.bag & ~(1 << v.last)) != 0;)
        {
            int32_t list[SHOTS], n = 0;
            for (int32_t k = 1; k < SHOTS; ++k)
                if (kinds & (1 << k))
                    list[n++] = k;
            int32_t const shot = list[Cam_Random(n)];
            v.bag &= ~(1 << shot);
            if (Cam_Start(viewer, shot, aim, aimSect, dukeAng, cam, camSect))
            {
                v.last = shot;
                return 1;
            }
        }
    }
    return v.last && Cam_Start(viewer, v.last, aim, aimSect, dukeAng, cam, camSect);
}

// The cinematic camera on the Duke whose eyes are at *pos (in *sect, facing *ang): where it is and
// where it looks, in their place. 0 when no shot finds a place (the camera behind instead).
static int32_t Cam_Cinematic(int32_t const viewer, vec3_t *const pos, int16_t *const sect, fix16_t *const ang, fix16_t *const horiz)
{
    auto &v = s_view[viewer];
    int32_t const clock = (int32_t)totalclock;
    float const dt = (float)clamp(clock - v.lastClock, 0, TICRATE) / TICRATE;  // (seconds)
    v.lastClock = clock;

    // Where it looks: his chest (a body on the floor: just over it).
    vec3_t aim = *pos;
    int16_t aimSect = *sect;
    updatesector(aim.x, aim.y, &aimSect);  // (his eyes can be under the floor: shrunk)
    if (aimSect < 0)
        return 0;
    int32_t cz, fz;
    getzsofslope(aimSect, aim.x, aim.y, &cz, &fz);
    aim.z = max(min(aim.z + CAM_CHEST, fz - CAM_CLEAR), cz + CAM_CLEAR);
    float const dukeAng = fix16_to_float(*ang & 0x7FFFFFF);
    v.follow += Cam_AngleTo(v.follow, dukeAng) * min(1.f, dt * 1.5f);
    if (v.shot == SHOT_HIGH)
        v.side += dt * (2048.f / 40.f);  // (once round him in 40 seconds)

    vec3_t cam;
    int16_t camSect;
    if (v.shot && clock < v.end && Cam_Place(viewer, aim, aimSect, 0, &cam, &camSect))
    {
        // A still camera turns after him, the others look straight at him.
        float lookAng, lookHoriz;
        Cam_Look(cam, aim, &lookAng, &lookHoriz);
        float const ease = v.shot == SHOT_ENEMY || v.shot == SHOT_STILL ? min(1.f, dt * 3.f) : 1.f;
        v.ang = fmodf(v.ang + Cam_AngleTo(v.ang, lookAng) * ease + 2048.f, 2048.f);
        v.horiz += (lookHoriz - v.horiz) * ease;
    }
    else if (!v.shot && clock < v.end)
        return 0;  // (none had a place a moment ago: the camera behind for now)
    else
    {
        int32_t const found = Cam_Next(viewer, aim, aimSect, dukeAng, &cam, &camSect);
        if (g_survivalLog >= 1)
        {
            static char const *const names[SHOTS] = { "none (the camera behind)", "by an enemy", "low behind", "low in front", "high", "still" };
            OSD_Printf("SV: player %d cinematic shot: %s\n", viewer + 1, names[found ? v.shot : 0]);
        }
        if (!found)
        {
            v.shot = 0, v.end = clock + TICRATE / 2;
            return 0;
        }
    }
    *pos = cam, *sect = camSect;
    *ang = fix16_from_float(v.ang), *horiz = fix16_from_float(v.horiz);
    return 1;
}

// The camera behind, turned by yaw and tilt (Survival_DownCameraTurn): where it looks (from his angle
// in *ang) and its line from his eyes for G_DoThirdPerson.
static void Cam_Behind(int32_t const yaw, int32_t const tilt, fix16_t *const ang, fix16_t *const horiz, int32_t *const line,
                            int32_t *const reach)
{
    float const up = tilt / (128.f * 65536.f);  // (the tangent of its height over his eyes)
    *ang = (*ang + yaw) & 0x7FFFFFF;
    *horiz = fix16_from_float(100.f - 128.f * (up - CAM_LOOKOVER) / (1.f + up * CAM_LOOKOVER));
    *line = 100 - Blrintf(up * 128.f);
    *reach = Blrintf(CAM_DISTANCE / sqrtf(1.f + up * up));
}

// The view back from a Duke's eyes along the line (F7's G_DoThirdPerson, with this line, reach and
// pull-back, and stopped by walls, floors and ceilings only).
static void Cam_PullBack(vec3_t *const pos, int16_t *const sect, int32_t const ang, int32_t const line, int32_t const reach, int32_t *const dist,
                         int32_t *const clock)
{
    vec3_t n = { mulscale14(sintable[(ang + 1536) & 2047], reach), mulscale14(sintable[(ang + 1024) & 2047], reach), 0 };
    n.z = (line - 100) * (reach >> 3);
    updatesectorz(pos->x, pos->y, pos->z, sect);
    if (*sect < 0)
        return;

    hitdata_t hit;
    hitscan(pos, *sect, n.x, n.y, n.z, &hit, CLIPMASK1 & 0xffff);
    int32_t hx = hit.x - pos->x, hy = hit.y - pos->y;
    if (hit.sect >= 0 && klabs(n.x) + klabs(n.y) > klabs(hx) + klabs(hy))
    {
        *sect = hit.sect;
        int32_t const alongX = klabs(n.x) > klabs(n.y);
        if (hit.wall >= 0)
        {
            int32_t const wallAng = getangle(wall[wall[hit.wall].point2].x - wall[hit.wall].x, wall[wall[hit.wall].point2].y - wall[hit.wall].y);
            int32_t const i = n.x * sintable[wallAng] + n.y * sintable[(wallAng + 1536) & 2047];
            if (alongX)
                hx -= mulscale28(n.x, i);
            else
                hy -= mulscale28(n.y, i);
        }
        else if (alongX)
            hx -= n.x >> 5;
        else
            hy -= n.y >> 5;
        *dist = min<int32_t>(*dist, alongX ? divscale16(hx, n.x) : divscale16(hy, n.y));
    }

    pos->x += mulscale16(n.x, *dist);
    pos->y += mulscale16(n.y, *dist);
    pos->z += mulscale16(n.z, *dist);
    *dist = min<int32_t>(*dist + (((int32_t)totalclock - *clock) << 10), 65536);
    *clock = (int32_t)totalclock;
    updatesectorz(pos->x, pos->y, pos->z, sect);
}

static int32_t Cam_Viewer(void)
{
    return g_survivalViewer >= 0 ? g_survivalViewer : screenpeek;
}

// G_DrawRooms: the camera's place and where it looks, in place of the eyes of the Duke it draws.
// 0: this view has none.
int32_t Survival_CameraPlace(int32_t const target, int32_t const smoothRatio, vec3_t *const pos, int16_t *const sect, fix16_t *const ang,
                             fix16_t *const horiz)
{
    int32_t const viewer = Cam_Viewer();
    s_drawing = -1;
    if ((unsigned)viewer >= MAXPLAYERS)
        return 0;
    auto &v = s_view[viewer];
    int32_t const mode = Survival_DownCamera(viewer);
    if (!mode)
    {
        v.target = -1;
        return 0;
    }
    if (v.target != target)
        v.target = target, v.mode = 0, v.dist = 0, v.clock = (int32_t)totalclock, v.straight = 0;
    if (mode == 2 && v.mode != 2)
        v.shot = v.last = v.bag = v.end = 0, v.lastClock = (int32_t)totalclock;
    v.mode = mode;
    s_drawing = target;
    s_drawingNear = 0;
    if (mode == 2 && Cam_Cinematic(viewer, pos, sect, ang, horiz))
        return 1;

    // Behind him, as the right stick turned it.
    vec3_t const eyes = *pos;
    int16_t const eyesSect = *sect;
    fix16_t const dukeAng = *ang;
    int32_t yaw0, tilt0, yaw, tilt, line, reach;
    Survival_DownCameraTurn(-1, 0, &yaw0, &tilt0);  // (-1: not turned)
    Survival_DownCameraTurn(viewer, smoothRatio, &yaw, &tilt);
    Cam_Behind(yaw, tilt, ang, horiz, &line, &reach);
    Cam_PullBack(pos, sect, fix16_to_int(*ang), line, reach, &v.dist, &v.clock);

    // A turned line that a wall or a slope stops within a metre of his eyes (him out of the view, the
    // camera at his eyes looking away): straight behind him for now, the turn kept, until the line has
    // half a metre more (not one and the other in turn).
    auto from = [&eyes, pos]() {
        float const x = (float)(pos->x - eyes.x), y = (float)(pos->y - eyes.y), z = (pos->z - eyes.z) / 16.f;
        return x * x + y * y + z * z;
    };
    float const shortLine = (v.straight ? 1.5f : 1.f) * CAM_METRE;
    v.straight = (yaw != yaw0 || tilt != tilt0) && from() < shortLine * shortLine;
    if (v.straight)
    {
        *pos = eyes, *sect = eyesSect, *ang = dukeAng;
        Cam_Behind(yaw0, tilt0, ang, horiz, &line, &reach);
        int32_t dist = 65536, clock = (int32_t)totalclock;
        Cam_PullBack(pos, sect, fix16_to_int(*ang), line, reach, &dist, &clock);
    }
    float const back = from() / ((float)CAM_METRE * CAM_METRE);
    s_drawingNear = back < 0.3f ? 2 : back < 1.f;
    return 1;
}

// G_DoSpriteAnimations: the camera of the view being drawn is on this Duke. 1: he is drawn solid.
// 2: half see-through, the camera within a metre of his eyes (his back to a wall; a moment after a
// change of Duke, as it pulls back): solid, he would fill the view. 0 too at his head: not drawn.
int32_t Survival_CameraDuke(int32_t const playerNum)
{
    return s_drawing != playerNum || playerNum < 0 || s_drawingNear == 2 ? 0 : s_drawingNear ? 2 : 1;
}

// Each view as last drawn: where its camera is and how it puts the world on the screen.
static struct
{
    int32_t drawn, smoothRatio;
    vec3_t  pos;
    float   cosAng, sinAng;      // where it faces
    float   cosPitch, sinPitch;  // (up and down: turned, or with the old renderer shifted)
    float   halfX, scaleX, scaleY, depth, shiftY;
    float   midX, midY;          // the view's middle on the screen
} s_drawnView[MAXPLAYERS];

// G_DrawRooms has drawn the view: its camera (survival_hud.cpp puts marks over enemies in it).
void Survival_ViewDrawn(vec3_t const &pos, fix16_t const ang, fix16_t const horiz, int32_t const smoothRatio)
{
    int32_t const viewer = Cam_Viewer();
    s_drawing = -1;
    if ((unsigned)viewer >= MAXPLAYERS)
        return;
    auto &v = s_drawnView[viewer];
    float const a = fix16_to_float(ang) * (fPI / 1024.f);
    float const range = viewingrange / 65536.f;
    float const width = (float)(windowxy2.x - windowxy1.x + 1);
    float const zoom = width * yxaspect / (320.f * 65536.f);  // (the engine's xdimenscale)
    v.pos = pos;
    v.smoothRatio = smoothRatio;
    v.cosAng = cosf(a), v.sinAng = sinf(a);
    v.halfX = width * 0.5f;
    v.midX = (windowxy1.x + windowxy2.x + 1) * 0.5f, v.midY = (windowxy1.y + windowxy2.y + 1) * 0.5f;
    v.scaleX = v.halfX / range;
    v.scaleY = 8.f * zoom / range;
    v.cosPitch = 1.f, v.sinPitch = 0.f, v.depth = v.scaleX;
    v.shiftY = (fix16_to_float(horiz) - 100.f) * zoom / range;
#ifdef USE_OPENGL
    if (videoGetRenderMode() >= REND_POLYMOST)
    {
        v.cosPitch = gchang, v.sinPitch = gshang;
        v.depth = v.halfX / gvrcorrection;
        if (gshang != 0.f)
            v.shiftY = 0.f;
    }
#endif
    v.drawn = 1;
}

// Where a point is in this player's view: its place on the screen in pixels times out[2], the depth
// (out[2] <= 0: behind it). 0: the view was not drawn since the last Survival_ViewDone.
int32_t Survival_ViewPoint(int32_t const playerNum, float const x, float const y, float const z, float *const out)
{
    if ((unsigned)playerNum >= MAXPLAYERS || !s_drawnView[playerNum].drawn)
        return 0;
    auto const &v = s_drawnView[playerNum];
    float const dx = x - v.pos.x, dy = y - v.pos.y, dz = z - v.pos.z;
    float const ahead = dx * v.cosAng + dy * v.sinAng, right = dy * v.cosAng - dx * v.sinAng;
    float const down = dz * v.scaleY + ahead * v.shiftY;
    // (Turned up or down about the view's middle.)
    out[0] = right * v.scaleX;
    out[1] = down * v.cosPitch - ahead * v.depth * v.sinPitch;
    out[2] = down * v.sinPitch / v.depth + ahead * v.cosPitch;
    out[0] += v.midX * out[2], out[1] += v.midY * out[2];
    return 1;
}

// How far between two game tics that view was drawn (-1: it was not).
int32_t Survival_ViewSmoothRatio(int32_t const playerNum)
{
    return (unsigned)playerNum < MAXPLAYERS && s_drawnView[playerNum].drawn ? s_drawnView[playerNum].smoothRatio : -1;
}

void Survival_ViewDone(int32_t const playerNum)
{
    if ((unsigned)playerNum < MAXPLAYERS)
        s_drawnView[playerNum].drawn = 0;
}

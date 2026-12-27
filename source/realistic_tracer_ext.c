/*
 * realistic_tracer_ext.c
 *
 * Standalone Door Kickers 2 native mod (dk2ml API v3): "Tracer Customization"
 *
 * Designed to pair with No Bullet Trails (NBT): keeps all smoke trails and
 * vanilla bullet trails disabled while rendering ground-parallel 3D glowing
 * tracer units once every N shots within a magazine.
 *
 * Features (v1.2.0):
 *   - Supports all small arms & heavy firearms (LMG/HMG, Rifles, DMR/Sniper,
 *     SMGs, Pistols, Shotguns), excluding recoilless rifles / RPGs / launchers.
 *   - All weapon categories default to OFF (opt-in via ModLoader checkboxes or
 *     per-weapon Enable checkbox in the in-game Editor Window).
 *   - Movable floating Editor Window (Esc-menu "TRACER" button / F8 hotkey):
 *       * Top-right [X] close, bottom-left [Save] & [Save & Close].
 *       * Global + Per-Weapon overrides (Global applies only to weapons without
 *         individual settings).
 *       * Per-weapon Enable checkbox, 3D Offset (L/R, Fwd/Back, Up/Down),
 *         Angle (Yaw), Interval (Every N Shots), Size, Length, Animation Speed
 *         multiplier, and embedded RGB/HSL Color Picker with presets.
 *       * Animated live 3D sample preview at the selected weapon's muzzle.
 *   - Ground-parallel 3D tapered tracer quad rendering matching DK2's native
 *     <Tracer/> geometry in the horizontal XZ plane.
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ctype.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "dk2ml/dk2ml.h"
#include "default_weapons.h"

#define MOD_NAME "Tracer Customization"
#define MOD_VERSION "1.0"
#define MOD_AUTHOR "Local"
#define MOD_GAME_VERSION 116u

DK2ML_PLUGIN_MANIFEST(DK2ML_API_VERSION, MOD_NAME, MOD_VERSION, MOD_AUTHOR, "", MOD_GAME_VERSION);

#define PI_F 3.14159265358979323846f
#define MAX_TRACKED_WEAPONS 256
#define MAX_ACTIVE_TRACERS 64
#define MAX_WEAPON_CFGS 2048
#define MAX_UI_WEAPONS 2048
#define RAY_BUF_MAX 256

typedef struct Vec2 { float x, y; } Vec2;
typedef struct Vec3 { float x, y, z; } Vec3;
typedef struct Vec4 { float x, y, z, w; } Vec4;

typedef enum WeaponCat {
    WCAT_NONE    = 0,
    WCAT_MG      = 1, /* LMG / HMG / GPMG */
    WCAT_RIFLE   = 2, /* Assault Rifles / Carbines */
    WCAT_DMR     = 3, /* DMR / Sniper Rifles */
    WCAT_SMG     = 4, /* SMGs */
    WCAT_PISTOL  = 5, /* Pistols */
    WCAT_SHOTGUN = 6  /* Shotguns */
} WeaponCat;

typedef bool  (*FnRaycastClosest)(const void* colWorld, const void* params, void* result);
typedef void* (*FnGetSelectedHuman)(const void* gameInput);
typedef Vec3* (*FnGetFirearmMuzzlePoint)(const void* humanClient, Vec3* outPos);
typedef void* (*FnGetParticleTemplate)(void* objLib, const char* name);
typedef void* (*FnGetFgDrawList)(void);
typedef void  (*FnAddLine)(void* dl, const Vec2* p1, const Vec2* p2, uint32_t col, float thickness);
typedef void  (*FnAddConvexPolyFilled)(void* dl, const Vec2* points, int num_points, uint32_t col);
typedef void  (*FnAddRectFilled)(void* dl, const Vec2* p_min, const Vec2* p_max, uint32_t col, float rounding, int flags);
typedef void  (*FnAddRectFilledMulti)(void* dl, const Vec2* p_min, const Vec2* p_max, uint32_t col_ul, uint32_t col_ur, uint32_t col_br, uint32_t col_bl);
typedef void  (*FnAddRect)(void* dl, const Vec2* p_min, const Vec2* p_max, uint32_t col, float rounding, int flags, float thickness);
typedef void  (*FnAddText4)(void* dl, const Vec2* pos, uint32_t col, const char* text_begin, const char* text_end);

/* --- Per-Weapon & Global Config --- */
typedef struct TracerConfig {
    bool  enabled;        /* Per-weapon TC 3D tracer opt-in */
    bool  nativeWave;     /* Per-weapon Distort Wave / native trail opt-in (NBT coexistence) */
    int   everyN;         /* 1..15 */
    float size;           /* 0.15..3.00 */
    float length;         /* 0.20..3.00 */
    float animSpeed;      /* 0.20..3.00 */
    float waveWidth;      /* 0.20..8.00 (per-weapon Distort Wave girth multiplier) */
    float offsetSideCm;   /* -30..+30 cm (L/R) */
    float offsetFwdCm;    /* -60..+60 cm (Back/Fwd) */
    float offsetUpCm;     /* -40..+40 cm (Down/Up in 3D Y) */
    float offsetAngleDeg; /* -20..+20 deg (Yaw) */
    int   colorR;         /* 0..255 */
    int   colorG;         /* 0..255 */
    int   colorB;         /* 0..255 */
} TracerConfig;

typedef struct WeaponConfigEntry {
    char         weaponName[128];
    TracerConfig cfg;
    bool         userModified; /* true = explicitly saved by user in settings.ini; false = built-in default preset */
} WeaponConfigEntry;

/* --- Loader API & Settings --- */
static const DK2ML_API* g_api = NULL;
static wchar_t g_iniPath[4096] = {0};

static bool g_optEnabled             = true;  /* Master switch */
static bool g_optSampleAnim          = true;  /* In-game preview: ON = animated flight, OFF = fixed at origin */
static bool g_optSniperSupportTracer = true;  /* Render customizable 3D tracer on Sniper Support shots */
static bool g_optKeepSniperWaveOnly  = true;  /* NBT + Distort Wave mode: per-weapon native trail filter */
static bool g_optWallPenTrack        = true;  /* Sync tracer length through penetrated walls/cover */
static bool g_optRicochetTracers     = true;  /* Render 3D ricochet tracers when ballistics mods bounce a tracer round */
static int  g_optToggleKey           = VK_F8;

/* Weapon category opt-in flags (ALL default OFF as requested) */
static bool g_optCatMg      = false;
static bool g_optCatRifle   = false;
static bool g_optCatDmr     = false;
static bool g_optCatSmg     = false;
static bool g_optCatPistol  = false;
static bool g_optCatShotgun = false;

static TracerConfig g_globalCfg = {
    .enabled = false,
    .nativeWave = false,
    .everyN = 5,
    .size = 0.28f,
    .length = 0.55f,
    .animSpeed = 1.08f,
    .waveWidth = 0.85f,
    .offsetSideCm = 0.0f,
    .offsetFwdCm = 0.0f,
    .offsetUpCm = 0.0f,
    .offsetAngleDeg = 0.0f,
    .colorR = 255,
    .colorG = 210,
    .colorB = 75
};

static WeaponConfigEntry g_weaponCfgs[MAX_WEAPON_CFGS];
static int g_weaponCfgCount = 0;

/* --- Resolved Game Bindings --- */
static void** g_ppGameServer = NULL;
static void** g_ppGameInput  = NULL;
static void** g_ppObjectLib  = NULL;
static void** g_ppRenderer   = NULL;
static void*  g_humanListPtr = NULL;
static void*  g_clientHumanListPtr = NULL;
static void*  g_sniperPosListPtr = NULL;
static void*  g_fnFirearmFire   = NULL;
static void*  g_fnFirearmReload = NULL;
static void*  g_fnRaycastMulti  = NULL;
static void*  g_fnSetTracersTr  = NULL;
static void*  g_fnCreateParts   = NULL;
static void*  g_fnCalcPartMats  = NULL;
static FnRaycastClosest        g_fnRaycastClosest = NULL;
static FnGetSelectedHuman      g_fnGetSelectedHuman = NULL;
static FnGetFirearmMuzzlePoint g_fnGetMuzzlePoint = NULL;
static FnGetParticleTemplate   g_fnGetParticleTmpl = NULL;

static int32_t g_offGameCommonColWorld = -1;
static int32_t g_offGameCommonMap      = -1;
static int32_t g_offMapWidthMeters     = -1;
static int32_t g_offMapHeightMeters    = -1;
static int32_t g_offGameClientCamera   = -1;
static int32_t g_offGameClientViewport = -1;
static int32_t g_offRendererCamera     = -1;
static int32_t g_offCameraMatView      = -1;
static int32_t g_offCameraMatProj      = -1;
static int32_t g_offListHead           = -1;
static int32_t g_offListNext           = -1;
static int32_t g_offListOwner          = -1;
static int32_t g_offClientListHead     = -1;
static int32_t g_offClientListNext     = -1;
static int32_t g_offClientListOwner    = -1;
static int32_t g_offSniperListHead     = -1;
static int32_t g_offSniperListNext     = -1;
static int32_t g_offSniperListOwner    = -1;
static int32_t g_offSniperFiringPos    = -1;
static int32_t g_offSniperShotPos      = -1;
static int32_t g_offSniperTargetPos    = -1;
static int32_t g_offSniperOverwatchPos = -1;
static int32_t g_offSniperCurTarget    = -1;
static int32_t g_offSniperOnOverwatch  = -1;
static int32_t g_offSniperManualAim    = -1;
static int32_t g_offEntityId           = -1;
static int32_t g_offEntityHealth       = -1;
static int32_t g_offEntityOrigin       = -1;
static int32_t g_offEntityForward      = -1;
static int32_t g_offHumanMoveFlags     = -1;
static int32_t g_offHumanType          = -1;
static int32_t g_offHumanAimDir        = -1;
static int32_t g_offHumanInventory     = -1;
static int32_t g_offInvEquipment       = -1;
static int32_t g_offHumanEquipped      = -1;
static int32_t g_offDirInterpCurrent   = -1;
static int32_t g_offEqpTemplate        = -1;
static int32_t g_offEqpOwnerId         = -1;
static int32_t g_offEqpQuantity        = -1;
static int32_t g_offEqpTmplType        = -1;
static int32_t g_offEqpTmplName        = -1;
static int32_t g_offEqpTmplCategory    = -1;
static int32_t g_offFirearmMagBullets  = -1;
static int32_t g_offFirearmMuzzleDist  = -1;
static int32_t g_offHashedStrPtr       = -1;
static int32_t g_offRayParamsOrigin    = -1;
static int32_t g_offRayParamsDir       = -1;
static int32_t g_offRayParamsDist      = -1;
static int32_t g_offRayParamsFlags     = -1;
static int32_t g_offRayParamsIgnore    = -1;
static int32_t g_offRayResultDist      = -1;
static int32_t g_offRayResultBlocking  = -1;
static int32_t g_rayResultSize         = 0;
static int32_t g_offRendererPartsPool  = -1;
static int32_t g_offPsTemplate         = -1;
static int32_t g_offPsGeneration       = -1;
static int32_t g_offPsTmplName         = -1;
static int32_t g_offEmitterTpl         = -1;
static int32_t g_offEmitterSystem      = -1;
static int32_t g_offEmitterTplSizeMin  = -1;
static int64_t g_eqpTypeFirearm        = -1;
static int64_t g_humanTypeBadGuy       = -1;
static int64_t g_moveFlagCrouched      = 0;
static int64_t g_stateRunning          = -1;

/* ImGui draw functions */
static FnGetFgDrawList       g_fnGetFgList          = NULL;
static FnAddLine             g_fnAddLine            = NULL;
static FnAddConvexPolyFilled g_fnAddConvexPoly      = NULL;
static FnAddRectFilled       g_fnAddRectFilled      = NULL;
static FnAddRectFilledMulti  g_fnAddRectFilledMulti = NULL;
static FnAddRect             g_fnAddRect            = NULL;
static FnAddText4            g_fnAddText4           = NULL;
static void**                g_ppImGuiContext       = NULL;
static int32_t               g_offImGuiIo           = -1;
static int32_t               g_offImGuiDisplaySize  = -1;
static int32_t               g_offImGuiViewports    = -1;
static int32_t               g_offVpDrawLists       = -1;

/* --- Runtime Tracking --- */
typedef struct FirearmShotState {
    void*       firearm;
    const void* tmpl;
    uint32_t    ownerId;
    int32_t     lastQty;
    uint32_t    shotsInMag;
} FirearmShotState;

static FirearmShotState g_shotStates[MAX_TRACKED_WEAPONS];
static int g_shotStateCount = 0;
static int g_shotStateNext  = 0;

/* Per-thread active Firearm::Fire tracking for penetration raycast sync */
static _Thread_local bool  g_tlsFireActive    = false;
static _Thread_local int   g_tlsFireTracerIdx = -1;
static _Thread_local Vec3  g_tlsFireStart     = { 0.0f, 0.0f, 0.0f };
static _Thread_local Vec3  g_tlsFireDir       = { 0.0f, 0.0f, 0.0f };
static _Thread_local float g_tlsFireBestDist  = 0.0f;
static _Thread_local int   g_tlsRicochetCount = 0;

typedef struct TracerStreak {
    bool     active;
    bool     isSniper;
    bool     waveSynced;
    uint8_t  framesDrawn;
    Vec3     start;
    Vec3     dir;
    float    totalDist;
    float    size;
    float    length;
    float    animSpeed;
    int      r, g, b;
    uint64_t spawnMs;
} TracerStreak;

static TracerStreak g_tracers[MAX_ACTIVE_TRACERS];
static int g_tracerNext = 0;
static CRITICAL_SECTION g_tracerLock;
static bool g_lockInit = false;

/* Per-frame main-thread cache of exact 3D .khm barrel muzzle positions (only active while Editor Window is open) */
typedef struct CachedMuzzle {
    uint32_t entityId;
    Vec3     muzzlePos;
} CachedMuzzle;
static CachedMuzzle g_muzzleCache[256];
static int g_muzzleCacheCount = 0;

/* Learned per-weapon local barrel muzzle offset (Firearm::Fire origin -> exact 3D .khm muzzle).
 * Measured ONCE per newly detected weapon and reused for zero per-frame tracking overhead in gameplay. */
#define MAX_WEAPON_MUZZLE_CACHE 256
typedef struct WeaponMuzzleOffset {
    char  weaponName[64];
    float fwdM;
    float sideM;
    float upM;
} WeaponMuzzleOffset;
static WeaponMuzzleOffset g_weaponMuzzleCache[MAX_WEAPON_MUZZLE_CACHE];
static int g_weaponMuzzleCacheCount = 0;

typedef struct PendingMuzzleMeasure {
    volatile LONG active;
    uint32_t      ownerId;
    char          weaponName[64];
    Vec3          origin;
    Vec3          dir;
} PendingMuzzleMeasure;
static PendingMuzzleMeasure g_pendingMuzzleMeasure;

/* Ring cache of recent Firearm::Fire shots for per-weapon Distort Wave / native trail filtering */
#define MAX_RECENT_SHOTS 32
typedef struct RecentShot {
    bool     active;
    char     weaponName[64];
    Vec3     origin;
    Vec3     dir;
    uint64_t spawnMs;
    bool     allowNativeWave;
    float    waveWidth;
    float    offsetSideCm;
    float    offsetFwdCm;
    float    offsetUpCm;
    float    offsetAngleDeg;
    int      tracerIdx;
    uint64_t tracerSpawnMs;
} RecentShot;
static RecentShot g_recentShots[MAX_RECENT_SHOTS];
static int g_recentShotNext = 0;

/* Per-ParticleSystem Distort Wave girth (sizeMin.x) multiplier cache, keyed by (ps, generation) */
#define MAX_PS_WAVE_CACHE 64
typedef struct PsWaveWidthEntry {
    void*    ps;
    uint16_t generation;
    float    waveWidth;
} PsWaveWidthEntry;
static PsWaveWidthEntry g_psWaveWidthCache[MAX_PS_WAVE_CACHE];
static int g_psWaveWidthNext = 0;

/* Last observed off-map Sniper Support straight-line trajectory (for on-map sample preview) */
static bool  g_hasLastSniper    = false;
static Vec3  g_lastSniperStart  = { 0.0f, 0.0f, 0.0f };
static Vec3  g_lastSniperDir    = { 1.0f, 0.0f, 0.0f };
static float g_lastSniperDist   = 0.0f;

/* Ring cache mapping ParticleSystem* -> ParticleSystem_Template* (fallback if ParticleSystem::m_pTemplate unavailable) */
#define MAX_PS_TMPL_CACHE 128
typedef struct PsTmplEntry {
    void*       ps;
    const void* tmpl;
} PsTmplEntry;
static PsTmplEntry g_psTmplCache[MAX_PS_TMPL_CACHE];
static int g_psTmplNext = 0;

/* --- Movable Floating Editor Window State --- */
static bool  g_winOpen      = false;
static float g_winX         = 60.0f;
static float g_winY         = 60.0f;
static bool  g_winPosInit   = false;
static bool  g_prevLmb      = false;
static bool  g_prevEsc      = false;
static bool  g_prevHotkey   = false;
static bool  g_capturingKey = false;
static int   g_activeDrag   = 0; /* 0=none, 1=titlebar, 10..17=sliders, 20=spectrum, 21=lum */
static float g_dragOffX     = 0.0f;
static float g_dragOffY     = 0.0f;

static char      g_uiWeapons[MAX_UI_WEAPONS][128]; /* index 0 is "[ Global ]" */
static WeaponCat g_uiWeaponCats[MAX_UI_WEAPONS];
static int       g_uiWeaponCount = 1;
static int       g_uiSelectedIdx = 0;
static bool      g_lastInGame      = false;
static int       g_menuCatFilter   = 0; /* 0=All, 1=Rifles, 2=DMR/Snipers, 3=MGs, 4=SMGs, 5=Pistols, 6=Shotguns, 7=Customized */
static int       g_menuFactionFilter = 0; /* 0=All, 1=Friendly, 2=Enemies */
static TracerConfig g_editCfg;
static bool  g_editIsCustom  = false;
static bool  g_editDirty     = false;
static float g_editHue       = 0.12f;
static float g_editSat       = 1.0f;
static float g_editLum       = 0.65f;
static char  g_statusMsg[96] = {0};
static uint64_t g_statusUntilMs = 0;

/* --- Helpers --- */

static int clamp_i(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static float clamp_f(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static uint32_t rgba_u32(int r, int g, int b, int a) {
    r = clamp_i(r, 0, 255);
    g = clamp_i(g, 0, 255);
    b = clamp_i(b, 0, 255);
    a = clamp_i(a, 0, 255);
    return ((uint32_t)a << 24) | ((uint32_t)b << 16) | ((uint32_t)g << 8) | (uint32_t)r;
}

static bool str_contains_ci(const char* hay, const char* needle) {
    if (!hay || !needle || !*needle) return false;
    size_t nlen = strlen(needle);
    for (const char* p = hay; *p; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            ++i;
        }
        if (i == nlen) return true;
    }
    return false;
}

static const char* read_hashed_str(const void* addr) {
    if (!addr || g_offHashedStrPtr < 0) return "";
    const char* s = *(const char* const*)((const uint8_t*)addr + g_offHashedStrPtr);
    return s ? s : "";
}

static TracerConfig make_default_cfg(void) {
    TracerConfig c;
    c.enabled = false;
    c.nativeWave = false;
    c.everyN = 5;
    c.size = 0.28f;
    c.length = 0.55f;
    c.animSpeed = 1.08f;
    c.waveWidth = 0.85f;
    c.offsetSideCm = 0.0f;
    c.offsetFwdCm = 0.0f;
    c.offsetUpCm = 0.0f;
    c.offsetAngleDeg = 0.0f;
    c.colorR = 255;
    c.colorG = 210;
    c.colorB = 75;
    return c;
}

static TracerConfig make_sniper_support_default_cfg(void) {
    TracerConfig c = make_default_cfg();
    c.enabled    = g_optSniperSupportTracer;
    c.nativeWave = true;
    c.everyN     = 1;
    c.size       = 0.46f;
    c.length     = 0.88f;
    c.animSpeed  = 1.50f;
    c.waveWidth  = 1.50f;
    c.colorR     = 255;
    c.colorG     = 235;
    c.colorB     = 140;
    return c;
}

static void clamp_cfg(TracerConfig* c) {
    c->everyN         = clamp_i(c->everyN, 1, 15);
    c->size           = clamp_f(c->size, 0.15f, 3.00f);
    c->length         = clamp_f(c->length, 0.20f, 3.00f);
    c->animSpeed      = clamp_f(c->animSpeed, 0.20f, 3.00f);
    c->waveWidth      = clamp_f(c->waveWidth, 0.20f, 8.00f);
    c->offsetSideCm   = clamp_f(c->offsetSideCm, -30.0f, 30.0f);
    c->offsetFwdCm    = clamp_f(c->offsetFwdCm, -60.0f, 60.0f);
    c->offsetUpCm     = clamp_f(c->offsetUpCm, -40.0f, 40.0f);
    c->offsetAngleDeg = clamp_f(c->offsetAngleDeg, -20.0f, 20.0f);
    c->colorR         = clamp_i(c->colorR, 0, 255);
    c->colorG         = clamp_i(c->colorG, 0, 255);
    c->colorB         = clamp_i(c->colorB, 0, 255);
}

/* --- HSL <-> RGB --- */

static float hue2rgb(float p, float q, float t) {
    if (t < 0.0f) t += 1.0f;
    if (t > 1.0f) t -= 1.0f;
    if (t < 1.0f / 6.f) return p + (q - p) * 6.0f * t;
    if (t < 0.5f) return q;
    if (t < 2.0f / 3.f) return p + (q - p) * (2.0f / 3.f - t) * 6.0f;
    return p;
}

static void hsl_to_rgb(float h, float s, float l, int* outR, int* outG, int* outB) {
    h = clamp_f(h, 0.0f, 1.0f);
    s = clamp_f(s, 0.0f, 1.0f);
    l = clamp_f(l, 0.0f, 1.0f);
    float r, g, b;
    if (s <= 0.0001f) {
        r = g = b = l;
    } else {
        float q = (l < 0.5f) ? (l * (1.0f + s)) : (l + s - l * s);
        float p = 2.0f * l - q;
        r = hue2rgb(p, q, h + 1.0f / 3.f);
        g = hue2rgb(p, q, h);
        b = hue2rgb(p, q, h - 1.0f / 3.f);
    }
    *outR = clamp_i((int)lroundf(r * 255.0f), 0, 255);
    *outG = clamp_i((int)lroundf(g * 255.0f), 0, 255);
    *outB = clamp_i((int)lroundf(b * 255.0f), 0, 255);
}

static void rgb_to_hsl(int rI, int gI, int bI, float* outH, float* outS, float* outL) {
    float r = clamp_i(rI, 0, 255) / 255.0f;
    float g = clamp_i(gI, 0, 255) / 255.0f;
    float b = clamp_i(bI, 0, 255) / 255.0f;
    float hi = (r > g) ? ((r > b) ? r : b) : ((g > b) ? g : b);
    float lo = (r < g) ? ((r < b) ? r : b) : ((g < b) ? g : b);
    float d = hi - lo;
    *outL = (hi + lo) * 0.5f;
    if (d <= 0.0001f) {
        *outH = 0.0f; *outS = 0.0f;
    } else {
        *outS = (*outL > 0.5f) ? (d / (2.0f - hi - lo)) : (d / (hi + lo));
        if (hi == r) *outH = (g - b) / d + ((g < b) ? 6.0f : 0.0f);
        else if (hi == g) *outH = (b - r) / d + 2.0f;
        else *outH = (r - g) / d + 4.0f;
        *outH /= 6.0f;
    }
}

/* --- Firearm Classification (Small Arms & MGs; Excludes Launchers/RPG/Recoilless) --- */

static const char* get_firearm_name(const void* firearm) {
    if (!firearm || g_offEqpTemplate < 0 || g_offEqpTmplName < 0) return "";
    const void* tmpl = *(const void* const*)((const uint8_t*)firearm + g_offEqpTemplate);
    if (!tmpl) return "";
    return read_hashed_str((const uint8_t*)tmpl + g_offEqpTmplName);
}

static bool is_category_enabled(WeaponCat cat) {
    switch (cat) {
        case WCAT_MG:      return g_optCatMg;
        case WCAT_RIFLE:   return g_optCatRifle;
        case WCAT_DMR:     return g_optCatDmr;
        case WCAT_SMG:     return g_optCatSmg;
        case WCAT_PISTOL:  return g_optCatPistol;
        case WCAT_SHOTGUN: return g_optCatShotgun;
        default:           return false;
    }
}

static WeaponCat classify_firearm(const void* firearm) {
    if (!firearm || g_offEqpTemplate < 0) return WCAT_NONE;
    const void* tmpl = *(const void* const*)((const uint8_t*)firearm + g_offEqpTemplate);
    if (!tmpl) return WCAT_NONE;

    if (g_offEqpTmplType >= 0 && g_eqpTypeFirearm >= 0) {
        int32_t t = *(const int32_t*)((const uint8_t*)tmpl + g_offEqpTmplType);
        if (t != (int32_t)g_eqpTypeFirearm) return WCAT_NONE;
    }

    /* Check m_magSizeBullets only as a fallback for unrecognized templates so ammo mods
     * that temporarily zero or override m_magSizeBullets never suppress real firearms. */
    uint16_t magB = 1;
    if (g_offFirearmMagBullets >= 0) {
        magB = *(const uint16_t*)((const uint8_t*)firearm + g_offFirearmMagBullets);
    }

    const char* cat  = (g_offEqpTmplCategory >= 0) ? read_hashed_str((const uint8_t*)tmpl + g_offEqpTmplCategory) : "";
    const char* name = (g_offEqpTmplName >= 0)     ? read_hashed_str((const uint8_t*)tmpl + g_offEqpTmplName) : "";

    /* Hard exclusions: RPGs, launchers, melee, drones, rangefinders, lesslethal, breachers, eyewear/NVG, utilities */
    if (cat && *cat) {
        if (str_contains_ci(cat, "rpg") || str_contains_ci(cat, "launcher") ||
            str_contains_ci(cat, "melee") || str_contains_ci(cat, "knife") ||
            str_contains_ci(cat, "rangefinder") || str_contains_ci(cat, "lesslethal") ||
            str_contains_ci(cat, "breach") || str_contains_ci(cat, "utility") ||
            str_contains_ci(cat, "handheld") || str_contains_ci(cat, "tool") ||
            str_contains_ci(cat, "nvg") || str_contains_ci(cat, "goggle") ||
            str_contains_ci(cat, "glasses") || str_contains_ci(cat, "eyewear") ||
            str_contains_ci(cat, "armor") || str_contains_ci(cat, "helmet") ||
            str_contains_ci(cat, "shield") || str_contains_ci(cat, "explosive") ||
            str_contains_ci(cat, "grenade") || str_contains_ci(cat, "taser") ||
            str_contains_ci(cat, "stun") || str_contains_ci(cat, "rocket") ||
            str_contains_ci(cat, "flare") || str_contains_ci(cat, "spy") ||
            str_contains_ci(cat, "camera")) {
            return WCAT_NONE;
        }
    }
    if (name && *name) {
        if (str_contains_ci(name, "AT4") || str_contains_ci(name, "RPG") ||
            str_contains_ci(name, "CarlGustav") || str_contains_ci(name, "M320") ||
            str_contains_ci(name, "M79") || str_contains_ci(name, "M72") ||
            str_contains_ci(name, "MAAWS") || str_contains_ci(name, "Drone") ||
            str_contains_ci(name, "Breacher") || str_contains_ci(name, "Breaching") ||
            str_contains_ci(name, "Masterkey") || str_contains_ci(name, "NVG") ||
            str_contains_ci(name, "Goggle") || str_contains_ci(name, "PVS") ||
            str_contains_ci(name, "GPNVG") || str_contains_ci(name, "Glasses") ||
            str_contains_ci(name, "Eyewear") || str_contains_ci(name, "Helmet") ||
            str_contains_ci(name, "Armor") || str_contains_ci(name, "Shield") ||
            str_contains_ci(name, "Taser") || str_contains_ci(name, "Flare") ||
            str_contains_ci(name, "SpyCam") || str_contains_ci(name, "Lockpick") ||
            str_contains_ci(name, "Cutter") || str_contains_ci(name, "Hammer") ||
            str_contains_ci(name, "Torch")) {
            return WCAT_NONE;
        }
    }

    /* Check MG tokens first (some modded MGs use category="rifle") */
    if (cat && *cat) {
        if (!str_contains_ci(cat, "smg") &&
            (str_contains_ci(cat, "lmg") || str_contains_ci(cat, "gpmg") ||
             str_contains_ci(cat, "hmg") || str_contains_ci(cat, "mmg") ||
             str_contains_ci(cat, "machinegun") || _stricmp(cat, "mg") == 0)) {
            return WCAT_MG;
        }
    }
    if (name && *name) {
        static const char* const kMgTokens[] = {
            "M249", "Mk48", "Mk46", "M240", "PKM", "PKP", "Pecheneg",
            "RPK", "RPD", "RP46", "HK21", "MG338", "MG3", "MG4", "MG5",
            "MG42", "M60", "DShK", "Kord", "M2HB", "Minimi", "Negev",
            "Stoner", "Ultimax", "XM250", "M250", "Browning", "SAW", "LAMG", "LSW"
        };
        for (size_t i = 0; i < sizeof(kMgTokens) / sizeof(kMgTokens[0]); ++i) {
            if (str_contains_ci(name, kMgTokens[i])) return WCAT_MG;
        }
    }

    if (cat && *cat) {
        if (str_contains_ci(cat, "smg"))     return WCAT_SMG;
        if (str_contains_ci(cat, "pistol"))  return WCAT_PISTOL;
        if (str_contains_ci(cat, "shotgun")) return WCAT_SHOTGUN;
        if (str_contains_ci(cat, "dmr") || str_contains_ci(cat, "sniper")) return WCAT_DMR;
        if (str_contains_ci(cat, "rifle"))   return WCAT_RIFLE;
    }

    /* Unknown category with 0 bullet mag size -> likely a pure projectile launcher */
    if (magB == 0) return WCAT_NONE;

    return WCAT_RIFLE; /* Fallback for any other bullet-firing small arm */
}

/* --- Per-Weapon Config Lookup & Persistence --- */

static int find_weapon_cfg_idx(const char* weaponName) {
    if (!weaponName || !*weaponName) return -1;
    for (int i = 0; i < g_weaponCfgCount; ++i) {
        if (_stricmp(g_weaponCfgs[i].weaponName, weaponName) == 0) return i;
    }
    return -1;
}

static bool is_firearm_owned_by_enemy(const void* firearm) {
    if (!firearm || g_offEqpOwnerId < 0 || !g_humanListPtr || g_offListHead < 0 ||
        g_offEntityId < 0 || g_offHumanType < 0 || g_humanTypeBadGuy < 0) {
        return false;
    }
    uint32_t ownerId = *(const uint32_t*)((const uint8_t*)firearm + g_offEqpOwnerId);
    if (!ownerId) return false;
    void* node = *(void* const*)((const uint8_t*)g_humanListPtr + g_offListHead);
    int guard = 0;
    while (node && guard++ < 512) {
        void* h = *(void* const*)((const uint8_t*)node + g_offListOwner);
        node = *(void* const*)((const uint8_t*)node + g_offListNext);
        if (!h) continue;
        if (*(const uint32_t*)((const uint8_t*)h + g_offEntityId) == ownerId) {
            int32_t ht = *(const int32_t*)((const uint8_t*)h + g_offHumanType);
            return ht == (int32_t)g_humanTypeBadGuy;
        }
    }
    return false;
}

static bool is_heavy_mg_name(const char* name) {
    if (!name || !*name) return false;
    static const char* const kHeavy[] = {
        "PKM", "PKP", "Pecheneg", "RP46", "M240", "Mk48", "MG338",
        "HK21", "M60", "MG3", "MG42", "MG5", "DShK", "Kord", "M2HB"
    };
    for (size_t i = 0; i < sizeof(kHeavy) / sizeof(kHeavy[0]); ++i) {
        if (str_contains_ci(name, kHeavy[i])) return true;
    }
    return false;
}

static bool is_western_weapon_name(const char* name) {
    if (!name || !*name) return false;
    static const char* const kWest[] = {
        "M249", "M240", "Mk48", "Mk46", "MG338", "HK21", "M60", "M2HB",
        "Minimi", "M4", "M16", "HK416", "SCAR", "MP5", "MP7", "G3", "FAL", "Glock", "M9"
    };
    for (size_t i = 0; i < sizeof(kWest) / sizeof(kWest[0]); ++i) {
        if (str_contains_ci(name, kWest[i])) return true;
    }
    return false;
}

static float default_wave_width_for_cat(WeaponCat cat, const char* weaponName) {
    switch (cat) {
        case WCAT_PISTOL:  return 0.55f;
        case WCAT_SMG:     return 0.65f;
        case WCAT_RIFLE:   return 0.85f;
        case WCAT_SHOTGUN: return 0.90f;
        case WCAT_DMR:     return 1.15f;
        case WCAT_MG:      return is_heavy_mg_name(weaponName) ? 1.25f : 1.00f;
        default:           return 0.85f;
    }
}

/* Calibrated realistic enemy tracer preset (applied automatically to enemy weapons
 * that do not have a manual per-weapon override in the Editor Window). */
static TracerConfig make_enemy_tuned_cfg(const char* weaponName, WeaponCat cat) {
    TracerConfig c = g_globalCfg;
    c.waveWidth      = default_wave_width_for_cat(cat, weaponName);
    c.offsetSideCm   = 0.0f;
    c.offsetFwdCm    = 6.0f;   /* clean muzzle alignment */
    c.offsetUpCm     = -2.0f;  /* aligned with enemy firing height */
    c.offsetAngleDeg = 0.0f;   /* true trajectory */

    if (is_western_weapon_name(weaponName)) {
        /* Hostile NATO/PMC weapons: vivid crimson-red M856/M62 tracer */
        c.colorR = 255; c.colorG = 65; c.colorB = 45;
    } else {
        /* Eastern Bloc / Opfor (PKM/PKP/RPK/RPD/AK/SVD): Russian 7T2/T-45 emerald green */
        c.colorR = 85; c.colorG = 255; c.colorB = 95;
    }

    if (cat == WCAT_MG) {
        if (is_heavy_mg_name(weaponName)) {
            c.everyN    = 4;
            c.size      = 1.25f;
            c.length    = 1.25f;
            c.animSpeed = 0.95f;
        } else {
            c.everyN    = 5;
            c.size      = 1.05f;
            c.length    = 1.10f;
            c.animSpeed = 1.00f;
        }
    } else {
        c.size      = 0.85f;
        c.length    = 0.90f;
        c.animSpeed = 1.05f;
    }
    clamp_cfg(&c);
    return c;
}

static bool is_sniper_support_weapon_name(const char* name) {
    if (!name || !*name) return false;
    return (_stricmp(name, "Sniper Support") == 0 || _stricmp(name, "SniperRifle") == 0);
}

static bool resolve_weapon_effective(const char* weaponName, WeaponCat cat, bool isEnemy, TracerConfig* outCfg) {
    /* Map DK2's off-map Sniper Position firearm ("SniperRifle") to "Sniper Support" config */
    const char* lookupName = is_sniper_support_weapon_name(weaponName) ? "Sniper Support" : weaponName;

    /* Live preview override while editor window is open */
    if (g_winOpen) {
        if (g_uiSelectedIdx > 0 && lookupName && _stricmp(g_uiWeapons[g_uiSelectedIdx], lookupName) == 0) {
            *outCfg = g_editCfg;
            return g_editIsCustom ? g_editCfg.enabled : (g_editCfg.enabled || is_category_enabled(cat));
        }
        if (g_uiSelectedIdx == 0 && find_weapon_cfg_idx(lookupName) < 0) {
            *outCfg = isEnemy ? make_enemy_tuned_cfg(lookupName, cat) : g_editCfg;
            return is_category_enabled(cat);
        }
    }

    int idx = find_weapon_cfg_idx(lookupName);
    if (idx >= 0) {
        *outCfg = g_weaponCfgs[idx].cfg;
        if (g_weaponCfgs[idx].userModified) {
            return g_weaponCfgs[idx].cfg.enabled;
        }
        /* Built-in default preset: enabled if preset is ON (e.g. MGs) OR its category is opted-in */
        return g_weaponCfgs[idx].cfg.enabled || is_category_enabled(cat);
    }
    if (is_sniper_support_weapon_name(weaponName)) {
        *outCfg = make_sniper_support_default_cfg();
        return outCfg->enabled;
    }
    if (isEnemy) {
        *outCfg = make_enemy_tuned_cfg(weaponName, cat);
    } else {
        *outCfg = g_globalCfg;
        outCfg->waveWidth = default_wave_width_for_cat(cat, weaponName);
    }
    return is_category_enabled(cat);
}

static void set_weapon_cfg_ex(const char* weaponName, const TracerConfig* cfg, bool userModified) {
    if (!weaponName || !*weaponName || !cfg) return;
    int idx = find_weapon_cfg_idx(weaponName);
    if (idx < 0) {
        if (g_weaponCfgCount >= MAX_WEAPON_CFGS) return;
        idx = g_weaponCfgCount++;
        strncpy(g_weaponCfgs[idx].weaponName, weaponName, sizeof(g_weaponCfgs[idx].weaponName) - 1);
        g_weaponCfgs[idx].weaponName[sizeof(g_weaponCfgs[idx].weaponName) - 1] = '\0';
    }
    g_weaponCfgs[idx].cfg = *cfg;
    clamp_cfg(&g_weaponCfgs[idx].cfg);
    g_weaponCfgs[idx].userModified = userModified;
}

static void set_weapon_cfg(const char* weaponName, const TracerConfig* cfg) {
    set_weapon_cfg_ex(weaponName, cfg, true);
}

static bool find_builtin_weapon_default(const char* weaponName, TracerConfig* outCfg) {
    if (!weaponName || !*weaponName || !outCfg) return false;
    for (int i = 0; i < DEFAULT_WEAPON_PRESET_COUNT; ++i) {
        const DefaultWeaponPreset* p = &kDefaultWeaponPresets[i];
        if (_stricmp(p->name, weaponName) == 0) {
            TracerConfig c = make_default_cfg();
            c.enabled        = (p->enabled != 0);
            c.nativeWave     = false;
            c.everyN         = (int)p->everyN;
            c.size           = (float)p->sizePct / 100.0f;
            c.length         = (float)p->lengthPct / 100.0f;
            c.animSpeed      = (float)p->animSpeedPct / 100.0f;
            c.waveWidth      = (float)p->waveWidthPct / 100.0f;
            c.offsetSideCm   = 0.0f;
            c.offsetFwdCm    = 0.0f;
            c.offsetUpCm     = 0.0f;
            c.offsetAngleDeg = 0.0f;
            c.colorR         = (int)p->r;
            c.colorG         = (int)p->g;
            c.colorB         = (int)p->b;
            clamp_cfg(&c);
            *outCfg = c;
            return true;
        }
    }
    return false;
}

static void load_builtin_default_weapons(void) {
    g_weaponCfgCount = 0;
    for (int i = 0; i < DEFAULT_WEAPON_PRESET_COUNT && i < MAX_WEAPON_CFGS; ++i) {
        const DefaultWeaponPreset* p = &kDefaultWeaponPresets[i];
        TracerConfig c = make_default_cfg();
        c.enabled        = (p->enabled != 0);
        c.everyN         = (int)p->everyN;
        c.size           = (float)p->sizePct / 100.0f;
        c.length         = (float)p->lengthPct / 100.0f;
        c.animSpeed      = (float)p->animSpeedPct / 100.0f;
        c.waveWidth      = (float)p->waveWidthPct / 100.0f;
        c.offsetSideCm   = 0.0f;
        c.offsetFwdCm    = 0.0f;
        c.offsetUpCm     = 0.0f;
        c.offsetAngleDeg = 0.0f;
        c.colorR         = (int)p->r;
        c.colorG         = (int)p->g;
        c.colorB         = (int)p->b;
        set_weapon_cfg_ex(p->name, &c, false);
    }
}

static void remove_weapon_cfg(const char* weaponName) {
    int idx = find_weapon_cfg_idx(weaponName);
    if (idx < 0) return;
    for (int i = idx; i + 1 < g_weaponCfgCount; ++i) {
        g_weaponCfgs[i] = g_weaponCfgs[i + 1];
    }
    g_weaponCfgCount--;
}

static void write_ini_int_sec(const wchar_t* sec, const wchar_t* key, int val) {
    wchar_t buf[32];
    _snwprintf(buf, 31, L"%d", val);
    buf[31] = L'\0';
    WritePrivateProfileStringW(sec, key, buf, g_iniPath);
}

static void read_cfg_from_ini(const wchar_t* sec, TracerConfig* out, const TracerConfig* def) {
    out->enabled        = GetPrivateProfileIntW(sec, L"enabled", def->enabled ? 1 : 0, g_iniPath) != 0;
    out->nativeWave     = GetPrivateProfileIntW(sec, L"native_wave", def->nativeWave ? 1 : 0, g_iniPath) != 0;
    out->everyN         = (int)GetPrivateProfileIntW(sec, L"every_n", def->everyN, g_iniPath);
    out->size           = (float)(int)GetPrivateProfileIntW(sec, L"size_pct", (int)lroundf(def->size * 100.0f), g_iniPath) / 100.0f;
    out->length         = (float)(int)GetPrivateProfileIntW(sec, L"length_pct", (int)lroundf(def->length * 100.0f), g_iniPath) / 100.0f;
    out->animSpeed      = (float)(int)GetPrivateProfileIntW(sec, L"anim_speed_pct", (int)lroundf(def->animSpeed * 100.0f), g_iniPath) / 100.0f;
    out->waveWidth      = (float)(int)GetPrivateProfileIntW(sec, L"wave_width_pct", (int)lroundf(def->waveWidth * 100.0f), g_iniPath) / 100.0f;
    out->offsetSideCm   = (float)(int)GetPrivateProfileIntW(sec, L"offset_side_mm", (int)lroundf(def->offsetSideCm * 10.0f), g_iniPath) / 10.0f;
    out->offsetFwdCm    = (float)(int)GetPrivateProfileIntW(sec, L"offset_fwd_mm", (int)lroundf(def->offsetFwdCm * 10.0f), g_iniPath) / 10.0f;
    out->offsetUpCm     = (float)(int)GetPrivateProfileIntW(sec, L"offset_up_mm", (int)lroundf(def->offsetUpCm * 10.0f), g_iniPath) / 10.0f;
    out->offsetAngleDeg = (float)(int)GetPrivateProfileIntW(sec, L"offset_angle_d10", (int)lroundf(def->offsetAngleDeg * 10.0f), g_iniPath) / 10.0f;
    out->colorR         = (int)GetPrivateProfileIntW(sec, L"color_r", def->colorR, g_iniPath);
    out->colorG         = (int)GetPrivateProfileIntW(sec, L"color_g", def->colorG, g_iniPath);
    out->colorB         = (int)GetPrivateProfileIntW(sec, L"color_b", def->colorB, g_iniPath);
    clamp_cfg(out);
}

static void write_cfg_to_ini(const wchar_t* sec, const TracerConfig* c) {
    write_ini_int_sec(sec, L"enabled",          c->enabled ? 1 : 0);
    write_ini_int_sec(sec, L"native_wave",      c->nativeWave ? 1 : 0);
    write_ini_int_sec(sec, L"every_n",          c->everyN);
    write_ini_int_sec(sec, L"size_pct",         (int)lroundf(c->size * 100.0f));
    write_ini_int_sec(sec, L"length_pct",       (int)lroundf(c->length * 100.0f));
    write_ini_int_sec(sec, L"anim_speed_pct",   (int)lroundf(c->animSpeed * 100.0f));
    write_ini_int_sec(sec, L"wave_width_pct",   (int)lroundf(c->waveWidth * 100.0f));
    write_ini_int_sec(sec, L"offset_side_mm",   (int)lroundf(c->offsetSideCm * 10.0f));
    write_ini_int_sec(sec, L"offset_fwd_mm",    (int)lroundf(c->offsetFwdCm * 10.0f));
    write_ini_int_sec(sec, L"offset_up_mm",     (int)lroundf(c->offsetUpCm * 10.0f));
    write_ini_int_sec(sec, L"offset_angle_d10", (int)lroundf(c->offsetAngleDeg * 10.0f));
    write_ini_int_sec(sec, L"color_r",          c->colorR);
    write_ini_int_sec(sec, L"color_g",          c->colorG);
    write_ini_int_sec(sec, L"color_b",          c->colorB);
}

static void load_settings(void) {
    /* Always seed all 1,222 built-in calibrated weapon defaults first so any new user
     * gets full vanilla + modded weapon presets immediately out of the box. */
    load_builtin_default_weapons();
    if (!g_iniPath[0]) return;

    TracerConfig def = make_default_cfg();
    g_optEnabled             = GetPrivateProfileIntW(L"General", L"enabled", 1, g_iniPath) != 0;
    g_optSampleAnim          = GetPrivateProfileIntW(L"General", L"sample_anim", 1, g_iniPath) != 0;
    g_optSniperSupportTracer = GetPrivateProfileIntW(L"General", L"sniper_support_tracer", 1, g_iniPath) != 0;
    g_optKeepSniperWaveOnly  = GetPrivateProfileIntW(L"General", L"keep_sniper_wave_only", 1, g_iniPath) != 0;
    g_optWallPenTrack        = GetPrivateProfileIntW(L"General", L"wall_pen_track", 1, g_iniPath) != 0;
    g_optRicochetTracers     = GetPrivateProfileIntW(L"General", L"ricochet_tracers", 1, g_iniPath) != 0;
    g_optToggleKey           = (int)GetPrivateProfileIntW(L"General", L"toggle_key", VK_F8, g_iniPath);

    g_optCatMg      = GetPrivateProfileIntW(L"Categories", L"mg", 0, g_iniPath) != 0;
    g_optCatRifle   = GetPrivateProfileIntW(L"Categories", L"rifle", 0, g_iniPath) != 0;
    g_optCatDmr     = GetPrivateProfileIntW(L"Categories", L"dmr", 0, g_iniPath) != 0;
    g_optCatSmg     = GetPrivateProfileIntW(L"Categories", L"smg", 0, g_iniPath) != 0;
    g_optCatPistol  = GetPrivateProfileIntW(L"Categories", L"pistol", 0, g_iniPath) != 0;
    g_optCatShotgun = GetPrivateProfileIntW(L"Categories", L"shotgun", 0, g_iniPath) != 0;

    read_cfg_from_ini(L"Global", &g_globalCfg, &def);

    /* Overlay any user-customized weapon overrides saved in settings.ini */
    int cnt = clamp_i((int)GetPrivateProfileIntW(L"Weapons", L"count", 0, g_iniPath), 0, MAX_WEAPON_CFGS);
    for (int i = 0; i < cnt; ++i) {
        wchar_t sec[32], wname[128];
        _snwprintf(sec, 31, L"Weapon.%d", i);
        sec[31] = L'\0';
        wname[0] = L'\0';
        GetPrivateProfileStringW(sec, L"name", L"", wname, 127, g_iniPath);
        if (!wname[0]) continue;
        char utf8[128] = {0};
        WideCharToMultiByte(CP_UTF8, 0, wname, -1, utf8, 127, NULL, NULL);
        if (!utf8[0]) continue;
        TracerConfig wc;
        read_cfg_from_ini(sec, &wc, &g_globalCfg);
        set_weapon_cfg_ex(utf8, &wc, true);
    }
}

static void save_settings(void) {
    if (!g_iniPath[0]) return;
    write_ini_int_sec(L"General", L"enabled", g_optEnabled ? 1 : 0);
    write_ini_int_sec(L"General", L"sample_anim", g_optSampleAnim ? 1 : 0);
    write_ini_int_sec(L"General", L"sniper_support_tracer", g_optSniperSupportTracer ? 1 : 0);
    write_ini_int_sec(L"General", L"keep_sniper_wave_only", g_optKeepSniperWaveOnly ? 1 : 0);
    write_ini_int_sec(L"General", L"wall_pen_track", g_optWallPenTrack ? 1 : 0);
    write_ini_int_sec(L"General", L"ricochet_tracers", g_optRicochetTracers ? 1 : 0);
    write_ini_int_sec(L"General", L"toggle_key", g_optToggleKey);

    write_ini_int_sec(L"Categories", L"mg",      g_optCatMg ? 1 : 0);
    write_ini_int_sec(L"Categories", L"rifle",   g_optCatRifle ? 1 : 0);
    write_ini_int_sec(L"Categories", L"dmr",     g_optCatDmr ? 1 : 0);
    write_ini_int_sec(L"Categories", L"smg",     g_optCatSmg ? 1 : 0);
    write_ini_int_sec(L"Categories", L"pistol",  g_optCatPistol ? 1 : 0);
    write_ini_int_sec(L"Categories", L"shotgun", g_optCatShotgun ? 1 : 0);

    write_cfg_to_ini(L"Global", &g_globalCfg);

    /* Persist only user-modified weapon overrides (built-in defaults are always embedded in the DLL) */
    int savedIdx = 0;
    for (int i = 0; i < g_weaponCfgCount; ++i) {
        if (!g_weaponCfgs[i].userModified) continue;
        wchar_t sec[32], wname[128];
        _snwprintf(sec, 31, L"Weapon.%d", savedIdx);
        sec[31] = L'\0';
        wname[0] = L'\0';
        MultiByteToWideChar(CP_UTF8, 0, g_weaponCfgs[i].weaponName, -1, wname, 127);
        WritePrivateProfileStringW(sec, L"name", wname, g_iniPath);
        write_cfg_to_ini(sec, &g_weaponCfgs[i].cfg);
        savedIdx++;
    }
    write_ini_int_sec(L"Weapons", L"count", savedIdx);
}

/* Must be called while holding g_tracerLock */
static FirearmShotState* get_shot_state_locked(void* firearm, const void* tmpl, uint32_t ownerId, bool create) {
    for (int i = 0; i < g_shotStateCount; ++i) {
        if (g_shotStates[i].firearm == firearm) {
            /* If memory was recycled for a different weapon template or owner, reset state */
            if ((tmpl && g_shotStates[i].tmpl && g_shotStates[i].tmpl != tmpl) ||
                (ownerId && g_shotStates[i].ownerId && g_shotStates[i].ownerId != ownerId)) {
                g_shotStates[i].tmpl       = tmpl;
                g_shotStates[i].ownerId    = ownerId;
                g_shotStates[i].lastQty    = -1;
                g_shotStates[i].shotsInMag = 0;
            }
            return &g_shotStates[i];
        }
    }
    if (!create) return NULL;
    int idx;
    if (g_shotStateCount < MAX_TRACKED_WEAPONS) {
        idx = g_shotStateCount++;
    } else {
        idx = g_shotStateNext;
        g_shotStateNext = (g_shotStateNext + 1) % MAX_TRACKED_WEAPONS;
    }
    FirearmShotState* st = &g_shotStates[idx];
    memset(st, 0, sizeof(*st));
    st->firearm = firearm;
    st->tmpl    = tmpl;
    st->ownerId = ownerId;
    st->lastQty = -1;
    return st;
}

/* --- 3D Offset & Angle Math (DK2 World: X/Z = Ground Plane, Y = Up) --- */

static void apply_tracer_offsets(const Vec3* baseOrigin, const Vec3* baseDir, const TracerConfig* cfg,
                                 Vec3* outOrigin, Vec3* outDir) {
    float hLen = hypotf(baseDir->x, baseDir->z);
    Vec3 hFwd = (hLen > 0.001f) ? (Vec3){ baseDir->x / hLen, 0.0f, baseDir->z / hLen } : (Vec3){ 1.0f, 0.0f, 0.0f };
    Vec3 hRight = { -hFwd.z, 0.0f, hFwd.x };

    float sideM = cfg->offsetSideCm * 0.01f;
    float fwdM  = cfg->offsetFwdCm * 0.01f;
    float upM   = cfg->offsetUpCm * 0.01f;

    outOrigin->x = baseOrigin->x + hRight.x * sideM + hFwd.x * fwdM;
    outOrigin->y = baseOrigin->y + upM;
    outOrigin->z = baseOrigin->z + hRight.z * sideM + hFwd.z * fwdM;

    float angRad = cfg->offsetAngleDeg * (PI_F / 180.0f);
    float c = cosf(angRad), s = sinf(angRad);
    Vec3 rot = {
        baseDir->x * c - baseDir->z * s,
        baseDir->y,
        baseDir->x * s + baseDir->z * c
    };
    float rLen = sqrtf(rot.x * rot.x + rot.y * rot.y + rot.z * rot.z);
    if (rLen > 0.001f) {
        outDir->x = rot.x / rLen;
        outDir->y = rot.y / rLen;
        outDir->z = rot.z / rLen;
    } else {
        *outDir = hFwd;
    }
}

/* --- Hooks: Firearm::Reload & Firearm::Fire --- */

static int hook_firearm_reload_pre(DK2ML_Regs* regs, void* user) {
    (void)user;
    void* firearm = (void*)DK2ML_Arg(regs, 0);
    if (!firearm) return DK2ML_CALL_ORIGINAL;
    if (g_lockInit) EnterCriticalSection(&g_tracerLock);
    FirearmShotState* st = get_shot_state_locked(firearm, NULL, 0, false);
    if (st) {
        st->shotsInMag = 0;
        st->lastQty = -1;
    }
    if (g_lockInit) LeaveCriticalSection(&g_tracerLock);
    return DK2ML_CALL_ORIGINAL;
}

static float trace_impact_distance(const Vec3* origin, const Vec3* dir, float fallbackDist) {
    float maxDist = (fallbackDist > 0.25f && fallbackDist <= 400.0f) ? fallbackDist : 45.0f;
    void* gs = g_ppGameServer ? *g_ppGameServer : NULL;
    if (!gs || g_offGameCommonColWorld < 0 || !g_fnRaycastClosest) return maxDist;
    void* colWorld = *(void* const*)((const uint8_t*)gs + g_offGameCommonColWorld);
    if (!colWorld) return maxDist;

    uint8_t params[RAY_BUF_MAX];
    uint8_t result[RAY_BUF_MAX];
    memset(params, 0, sizeof(params));
    memset(result, 0, sizeof(result));

    *(Vec3*)(params + g_offRayParamsOrigin) = *origin;
    *(Vec3*)(params + g_offRayParamsDir)    = *dir;
    *(float*)(params + g_offRayParamsDist)  = maxDist;
    *(uint32_t*)(params + g_offRayParamsFlags) = 8u;
    *(void**)(params + g_offRayParamsIgnore) = NULL;

    if (g_fnRaycastClosest(colWorld, params, result)) {
        uint8_t blocking = *(const uint8_t*)(result + g_offRayResultBlocking);
        float hitDist = *(const float*)(result + g_offRayResultDist);
        if (blocking && hitDist > 0.25f && hitDist < maxDist) {
            return hitDist;
        }
    }
    return maxDist;
}

static void refresh_client_muzzle_cache(void) {
    if (!g_clientHumanListPtr || !g_fnGetMuzzlePoint ||
        g_offClientListHead < 0 || g_offClientListNext < 0 || g_offClientListOwner < 0 || g_offEntityId < 0) {
        return;
    }
    CachedMuzzle tmp[256];
    int cnt = 0;
    void* node = *(void* const*)((const uint8_t*)g_clientHumanListPtr + g_offClientListHead);
    int guard = 0;
    while (node && guard++ < 512 && cnt < 256) {
        void* hc = *(void* const*)((const uint8_t*)node + g_offClientListOwner);
        node = *(void* const*)((const uint8_t*)node + g_offClientListNext);
        if (!hc) continue;
        uint32_t eid = *(const uint32_t*)((const uint8_t*)hc + g_offEntityId);
        if (!eid) continue;
        Vec3 mp = { 0.0f, 0.0f, 0.0f };
        g_fnGetMuzzlePoint(hc, &mp);
        if (!isfinite(mp.x) || !isfinite(mp.y) || !isfinite(mp.z)) continue;
        if (fabsf(mp.x) < 0.001f && fabsf(mp.y) < 0.001f && fabsf(mp.z) < 0.001f) continue;
        tmp[cnt].entityId = eid;
        tmp[cnt].muzzlePos = mp;
        cnt++;
    }
    if (g_lockInit) EnterCriticalSection(&g_tracerLock);
    memcpy(g_muzzleCache, tmp, (size_t)cnt * sizeof(CachedMuzzle));
    g_muzzleCacheCount = cnt;
    if (g_lockInit) LeaveCriticalSection(&g_tracerLock);
}

static bool lookup_cached_muzzle(uint32_t entityId, Vec3* outPos) {
    if (!entityId || !outPos) return false;
    bool found = false;
    if (g_lockInit) EnterCriticalSection(&g_tracerLock);
    for (int i = 0; i < g_muzzleCacheCount; ++i) {
        if (g_muzzleCache[i].entityId == entityId) {
            *outPos = g_muzzleCache[i].muzzlePos;
            found = true;
            break;
        }
    }
    if (g_lockInit) LeaveCriticalSection(&g_tracerLock);
    return found;
}

static bool lookup_weapon_muzzle_offset(const char* weaponName, float* outFwdM, float* outSideM, float* outUpM) {
    if (!weaponName || !*weaponName) return false;
    bool found = false;
    if (g_lockInit) EnterCriticalSection(&g_tracerLock);
    for (int i = 0; i < g_weaponMuzzleCacheCount; ++i) {
        if (_stricmp(g_weaponMuzzleCache[i].weaponName, weaponName) == 0) {
            if (outFwdM)  *outFwdM  = g_weaponMuzzleCache[i].fwdM;
            if (outSideM) *outSideM = g_weaponMuzzleCache[i].sideM;
            if (outUpM)   *outUpM   = g_weaponMuzzleCache[i].upM;
            found = true;
            break;
        }
    }
    if (g_lockInit) LeaveCriticalSection(&g_tracerLock);
    return found;
}

static void record_weapon_muzzle_offset_locked(const char* weaponName, const Vec3* origin,
                                               const Vec3* unitDir, const Vec3* exactMuzzle) {
    if (!weaponName || !*weaponName || !origin || !unitDir || !exactMuzzle) return;
    for (int i = 0; i < g_weaponMuzzleCacheCount; ++i) {
        if (_stricmp(g_weaponMuzzleCache[i].weaponName, weaponName) == 0) return;
    }
    if (g_weaponMuzzleCacheCount >= MAX_WEAPON_MUZZLE_CACHE) return;

    Vec3 d = { exactMuzzle->x - origin->x, exactMuzzle->y - origin->y, exactMuzzle->z - origin->z };
    float dSq = d.x * d.x + d.y * d.y + d.z * d.z;
    if (!isfinite(dSq) || dSq > 4.0f) return; /* sanity guard: muzzle within 2.0m of fire origin */

    float hLen = hypotf(unitDir->x, unitDir->z);
    Vec3 hFwd = (hLen > 0.001f) ? (Vec3){ unitDir->x / hLen, 0.0f, unitDir->z / hLen } : (Vec3){ 1.0f, 0.0f, 0.0f };
    Vec3 hRight = { -hFwd.z, 0.0f, hFwd.x };

    WeaponMuzzleOffset* e = &g_weaponMuzzleCache[g_weaponMuzzleCacheCount++];
    strncpy(e->weaponName, weaponName, sizeof(e->weaponName) - 1);
    e->weaponName[sizeof(e->weaponName) - 1] = '\0';
    e->fwdM  = clamp_f(d.x * hFwd.x + d.z * hFwd.z, -1.5f, 1.5f);
    e->sideM = clamp_f(d.x * hRight.x + d.z * hRight.z, -1.0f, 1.0f);
    e->upM   = clamp_f(d.y, -1.0f, 1.0f);

    if (g_pendingMuzzleMeasure.active && _stricmp(g_pendingMuzzleMeasure.weaponName, weaponName) == 0) {
        g_pendingMuzzleMeasure.active = 0;
    }
}

static void measure_pending_weapon_muzzle_once(void) {
    if (!g_pendingMuzzleMeasure.active) return;
    if (!g_clientHumanListPtr || !g_fnGetMuzzlePoint ||
        g_offClientListHead < 0 || g_offClientListNext < 0 || g_offClientListOwner < 0 || g_offEntityId < 0) {
        g_pendingMuzzleMeasure.active = 0;
        return;
    }

    PendingMuzzleMeasure req;
    if (g_lockInit) EnterCriticalSection(&g_tracerLock);
    req = g_pendingMuzzleMeasure;
    g_pendingMuzzleMeasure.active = 0;
    if (g_lockInit) LeaveCriticalSection(&g_tracerLock);
    if (!req.active || !req.ownerId || !req.weaponName[0]) return;

    void* node = *(void* const*)((const uint8_t*)g_clientHumanListPtr + g_offClientListHead);
    int guard = 0;
    while (node && guard++ < 512) {
        void* hc = *(void* const*)((const uint8_t*)node + g_offClientListOwner);
        node = *(void* const*)((const uint8_t*)node + g_offClientListNext);
        if (!hc) continue;
        uint32_t eid = *(const uint32_t*)((const uint8_t*)hc + g_offEntityId);
        if (eid != req.ownerId) continue;
        Vec3 mp = { 0.0f, 0.0f, 0.0f };
        g_fnGetMuzzlePoint(hc, &mp);
        if (isfinite(mp.x) && isfinite(mp.y) && isfinite(mp.z) &&
            (fabsf(mp.x) >= 0.001f || fabsf(mp.y) >= 0.001f || fabsf(mp.z) >= 0.001f)) {
            if (g_lockInit) EnterCriticalSection(&g_tracerLock);
            record_weapon_muzzle_offset_locked(req.weaponName, &req.origin, &req.dir, &mp);
            if (g_lockInit) LeaveCriticalSection(&g_tracerLock);
        }
        break;
    }
}

static int hook_firearm_fire_pre(DK2ML_Regs* regs, void* user) {
    (void)user;
    g_tlsFireActive    = false;
    g_tlsFireTracerIdx = -1;

    void* firearm = (void*)DK2ML_Arg(regs, 0);
    const Vec3* origin = (const Vec3*)DK2ML_Arg(regs, 1);
    const Vec3* dir    = (const Vec3*)DK2ML_Arg(regs, 2);
    if (!firearm || !origin || !dir) return DK2ML_CALL_ORIGINAL;

    WeaponCat cat = classify_firearm(firearm);
    if (cat == WCAT_NONE) return DK2ML_CALL_ORIGINAL;

    float len = sqrtf(dir->x * dir->x + dir->y * dir->y + dir->z * dir->z);
    if (len < 0.001f) return DK2ML_CALL_ORIGINAL;
    Vec3 unitDir = { dir->x / len, dir->y / len, dir->z / len };

    const char* wName = get_firearm_name(firearm);
    bool isEnemy = is_firearm_owned_by_enemy(firearm);
    TracerConfig cfg;
    bool activeForWeapon = resolve_weapon_effective(wName, cat, isEnemy, &cfg);

    /* Always record the fired weapon's per-weapon Distort Wave / native trail preference
     * so SetTracersTransform can allow or suppress Distort Wave per weapon independently of TC 3D tracers. */
    uint64_t shotNowMs = GetTickCount64();
    int recentShotIdx = -1;
    if (g_lockInit) EnterCriticalSection(&g_tracerLock);
    recentShotIdx = g_recentShotNext;
    RecentShot* rs = &g_recentShots[recentShotIdx];
    g_recentShotNext = (g_recentShotNext + 1) % MAX_RECENT_SHOTS;
    rs->active          = true;
    if (wName && *wName) {
        strncpy(rs->weaponName, wName, sizeof(rs->weaponName) - 1);
        rs->weaponName[sizeof(rs->weaponName) - 1] = '\0';
    } else {
        rs->weaponName[0] = '\0';
    }
    rs->origin          = *origin;
    rs->dir             = unitDir;
    rs->spawnMs         = shotNowMs;
    rs->allowNativeWave = cfg.nativeWave;
    rs->waveWidth       = cfg.waveWidth;
    rs->offsetSideCm    = cfg.offsetSideCm;
    rs->offsetFwdCm     = cfg.offsetFwdCm;
    rs->offsetUpCm      = cfg.offsetUpCm;
    rs->offsetAngleDeg  = cfg.offsetAngleDeg;
    rs->tracerIdx       = -1;
    rs->tracerSpawnMs   = 0ull;
    if (g_lockInit) LeaveCriticalSection(&g_tracerLock);

    if (!g_optEnabled || !activeForWeapon) return DK2ML_CALL_ORIGINAL;

    const void* tmpl = (g_offEqpTemplate >= 0) ? *(const void* const*)((const uint8_t*)firearm + g_offEqpTemplate) : NULL;
    uint32_t ownerId = (g_offEqpOwnerId >= 0) ? *(const uint32_t*)((const uint8_t*)firearm + g_offEqpOwnerId) : 0u;
    int32_t curQty   = (g_offEqpQuantity >= 0) ? *(const int32_t*)((const uint8_t*)firearm + g_offEqpQuantity) : -1;

    uint32_t shotNum = 0;
    if (g_lockInit) EnterCriticalSection(&g_tracerLock);
    FirearmShotState* st = get_shot_state_locked(firearm, tmpl, ownerId, true);
    if (st) {
        if (g_offEqpQuantity >= 0) {
            if (st->lastQty >= 0 && curQty > st->lastQty) {
                st->shotsInMag = 0;
            }
            st->lastQty = curQty;
        }
        st->shotsInMag++;
        shotNum = st->shotsInMag;
    }
    if (g_lockInit) LeaveCriticalSection(&g_tracerLock);

    if (shotNum == 0) return DK2ML_CALL_ORIGINAL;
    uint32_t n = (uint32_t)clamp_i(cfg.everyN, 1, 15);
    if ((shotNum % n) != 0u) {
        return DK2ML_CALL_ORIGINAL;
    }

    Vec3 baseOrigin = *origin;
    if (g_winOpen && ownerId) {
        Vec3 exactMuzzle;
        if (lookup_cached_muzzle(ownerId, &exactMuzzle)) {
            baseOrigin = exactMuzzle;
        }
    } else {
        float fwdM = 0.0f, sideM = 0.0f, upM = 0.0f;
        if (lookup_weapon_muzzle_offset(wName, &fwdM, &sideM, &upM)) {
            float hLen = hypotf(unitDir.x, unitDir.z);
            Vec3 hFwd = (hLen > 0.001f) ? (Vec3){ unitDir.x / hLen, 0.0f, unitDir.z / hLen } : (Vec3){ 1.0f, 0.0f, 0.0f };
            Vec3 hRight = { -hFwd.z, 0.0f, hFwd.x };
            baseOrigin.x += hFwd.x * fwdM + hRight.x * sideM;
            baseOrigin.y += upM;
            baseOrigin.z += hFwd.z * fwdM + hRight.z * sideM;
        } else if (ownerId && wName && *wName && !g_pendingMuzzleMeasure.active) {
            if (g_lockInit) EnterCriticalSection(&g_tracerLock);
            if (!g_pendingMuzzleMeasure.active) {
                g_pendingMuzzleMeasure.ownerId = ownerId;
                strncpy(g_pendingMuzzleMeasure.weaponName, wName, sizeof(g_pendingMuzzleMeasure.weaponName) - 1);
                g_pendingMuzzleMeasure.weaponName[sizeof(g_pendingMuzzleMeasure.weaponName) - 1] = '\0';
                g_pendingMuzzleMeasure.origin = *origin;
                g_pendingMuzzleMeasure.dir    = unitDir;
                g_pendingMuzzleMeasure.active = 1;
            }
            if (g_lockInit) LeaveCriticalSection(&g_tracerLock);
        }
    }

    bool isSniperWeapon = is_sniper_support_weapon_name(wName);
    Vec3 startW, dirW;
    apply_tracer_offsets(&baseOrigin, &unitDir, &cfg, &startW, &dirW);
    float travelDist = trace_impact_distance(&startW, &dirW, isSniperWeapon ? 400.0f : 45.0f);

    int spawnedIdx = -1;
    if (g_lockInit) EnterCriticalSection(&g_tracerLock);
    spawnedIdx = g_tracerNext;
    TracerStreak* tr = &g_tracers[spawnedIdx];
    g_tracerNext = (g_tracerNext + 1) % MAX_ACTIVE_TRACERS;
    tr->active      = true;
    tr->isSniper    = isSniperWeapon;
    tr->waveSynced  = false;
    tr->framesDrawn = 0;
    tr->start       = startW;
    tr->dir         = dirW;
    tr->totalDist = travelDist;
    tr->size      = cfg.size;
    tr->length    = cfg.length;
    tr->animSpeed = cfg.animSpeed;
    tr->r         = cfg.colorR;
    tr->g         = cfg.colorG;
    tr->b         = cfg.colorB;
    tr->spawnMs   = shotNowMs;
    if (recentShotIdx >= 0 && recentShotIdx < MAX_RECENT_SHOTS &&
        g_recentShots[recentShotIdx].spawnMs == shotNowMs) {
        g_recentShots[recentShotIdx].tracerIdx     = spawnedIdx;
        g_recentShots[recentShotIdx].tracerSpawnMs = shotNowMs;
    }
    if (g_lockInit) LeaveCriticalSection(&g_tracerLock);

    g_tlsFireActive    = true;
    g_tlsFireTracerIdx = spawnedIdx;
    g_tlsFireStart     = *origin;
    g_tlsFireDir       = unitDir;
    g_tlsFireBestDist  = travelDist;
    g_tlsRicochetCount = 0;

    return DK2ML_CALL_ORIGINAL;
}

static void hook_firearm_fire_post(DK2ML_Regs* regs, void* user) {
    (void)regs; (void)user;
    g_tlsFireActive    = false;
    g_tlsFireTracerIdx = -1;
    g_tlsRicochetCount = 0;
}

static int hook_create_particles_pre(DK2ML_Regs* regs, void* user) {
    (void)user;
    if (g_offRendererPartsPool < 0) {
        regs->scratch[0] = 0;
        return DK2ML_CALL_ORIGINAL;
    }
    regs->scratch[0] = DK2ML_Arg(regs, 0); /* renderer */
    regs->scratch[1] = DK2ML_Arg(regs, 1); /* RawParticleSystemId* idOut */
    regs->scratch[2] = DK2ML_Arg(regs, 2); /* const ParticleSystem_Template* templ */
    return DK2ML_CALL_ORIGINAL;
}

static void hook_create_particles_post(DK2ML_Regs* regs, void* user) {
    (void)user;
    void* renderer   = (void*)regs->scratch[0];
    const uint16_t* idOut = (const uint16_t*)regs->scratch[1];
    const void* tmpl = (const void*)regs->scratch[2];
    if (!renderer || !idOut || !tmpl || g_offRendererPartsPool < 0) return;

    void** pool = *(void***)((const uint8_t*)renderer + g_offRendererPartsPool + 8);
    if (!pool) return;
    void* ps = pool[idOut[0]];
    if (!ps) return;

    if (g_lockInit) EnterCriticalSection(&g_tracerLock);
    g_psTmplCache[g_psTmplNext].ps   = ps;
    g_psTmplCache[g_psTmplNext].tmpl = tmpl;
    g_psTmplNext = (g_psTmplNext + 1) % MAX_PS_TMPL_CACHE;
    if (g_lockInit) LeaveCriticalSection(&g_tracerLock);
}

static const void* get_ps_template_ptr(void* ps) {
    if (!ps) return NULL;
    const void* tmpl = NULL;
    if (g_offPsTemplate >= 0) {
        tmpl = *(const void* const*)((const uint8_t*)ps + g_offPsTemplate);
    }
    if (!tmpl) {
        if (g_lockInit) EnterCriticalSection(&g_tracerLock);
        for (int i = 0; i < MAX_PS_TMPL_CACHE; ++i) {
            if (g_psTmplCache[i].ps == ps) {
                tmpl = g_psTmplCache[i].tmpl;
                break;
            }
        }
        if (g_lockInit) LeaveCriticalSection(&g_tracerLock);
    }
    return tmpl;
}

static bool is_sniper_particle_system(void* ps) {
    const void* tmpl = get_ps_template_ptr(ps);
    if (!tmpl) return false;

    /* 1. Direct pointer match via ObjectLibrary::GetParticleTemplate (zero struct-offset dependency!) */
    if (g_ppObjectLib && *g_ppObjectLib && g_fnGetParticleTmpl) {
        static const char* const kSniperTmpls[] = {
            "Tracer_Sniper", "NOTracer_Sniper_HRT", "Tracer_Sniper_CNM", "Tracer_Sniper_CNL"
        };
        void* lib = *g_ppObjectLib;
        for (size_t i = 0; i < sizeof(kSniperTmpls) / sizeof(kSniperTmpls[0]); ++i) {
            void* st = g_fnGetParticleTmpl(lib, kSniperTmpls[i]);
            if (st && st == tmpl) return true;
        }
    }

    /* 2. Fallback: read template name string if offset resolved */
    if (g_offPsTmplName >= 0) {
        const char* name = read_hashed_str((const uint8_t*)tmpl + g_offPsTmplName);
        if (name && *name && str_contains_ci(name, "sniper")) return true;
    }
    return false;
}

/* Primary post-penetration trajectory sync + NBT/Distort Wave Sniper Support coexistence:
 * ParticleSystem::SetTracersTransform(ps, start, disp) is invoked AFTER CollisionWorld::Raycast
 * and AFTER any ballistics/penetration mod (e.g. FBI HRT Ballistics) has modified the hit list. */
static int hook_set_tracers_transform_pre(DK2ML_Regs* regs, void* user) {
    (void)user;
    void* ps          = (void*)DK2ML_Arg(regs, 0);
    const Vec3* start = (const Vec3*)DK2ML_Arg(regs, 1);
    const Vec3* disp  = (const Vec3*)DK2ML_Arg(regs, 2);
    if (!start || !disp) return DK2ML_CALL_ORIGINAL;

    bool isSniperTmpl = is_sniper_particle_system(ps);

    float actualDist = sqrtf(disp->x * disp->x + disp->y * disp->y + disp->z * disp->z);
    float maxAllowedDist = 400.0f;
    bool validDist = isfinite(actualDist) && actualDist >= 0.25f && actualDist <= maxAllowedDist;
    bool matchedExisting = false;
    bool matchedRecentShot = false;
    bool allowNativeWave = isSniperTmpl ? true : g_globalCfg.nativeWave;
    float waveWidth = g_globalCfg.waveWidth;
    Vec3 finalStart = *start;
    Vec3 finalDir   = { 1.0f, 0.0f, 0.0f };
    bool hasOffset  = false;
    int  syncedTracerIdx = -1;
    uint64_t syncedTracerMs = 0ull;

    if (validDist) {
        Vec3 uDir = { disp->x / actualDist, disp->y / actualDist, disp->z / actualDist };
        finalDir = uDir;
        uint64_t nowMs = GetTickCount64();

        TracerConfig offsetCfg;
        memset(&offsetCfg, 0, sizeof(offsetCfg));
        int matchedShotTracerIdx = -1;
        uint64_t matchedShotTracerMs = 0ull;

        if (g_lockInit) EnterCriticalSection(&g_tracerLock);
        /* 1. Match recent Firearm::Fire shot to get exact per-weapon Distort Wave opt-in/out, width, offsets, and tracer */
        uint64_t bestShotAge = 1501ull;
        bool bestShotUnsynced = false;
        int matchedShotIdx = -1;
        for (int i = 0; i < MAX_RECENT_SHOTS; ++i) {
            RecentShot* rs = &g_recentShots[i];
            if (!rs->active || nowMs < rs->spawnMs) continue;
            uint64_t age = nowMs - rs->spawnMs;
            if (age > 1500ull) continue;
            float dot = rs->dir.x * uDir.x + rs->dir.y * uDir.y + rs->dir.z * uDir.z;
            if (dot < 0.85f) continue;
            float dx = rs->origin.x - start->x;
            float dy = rs->origin.y - start->y;
            float dz = rs->origin.z - start->z;
            if (dx * dx + dy * dy + dz * dz > 6.25f) continue;

            bool unsynced = (rs->tracerIdx >= 0 && rs->tracerIdx < MAX_ACTIVE_TRACERS &&
                             g_tracers[rs->tracerIdx].active &&
                             g_tracers[rs->tracerIdx].spawnMs == rs->tracerSpawnMs &&
                             !g_tracers[rs->tracerIdx].waveSynced);
            if (!matchedRecentShot ||
                (unsynced && !bestShotUnsynced) ||
                (unsynced == bestShotUnsynced && age < bestShotAge)) {
                bestShotAge          = age;
                bestShotUnsynced     = unsynced;
                matchedRecentShot    = true;
                matchedShotIdx       = i;
                allowNativeWave      = rs->allowNativeWave;
                waveWidth            = rs->waveWidth;
                offsetCfg.offsetSideCm   = rs->offsetSideCm;
                offsetCfg.offsetFwdCm    = rs->offsetFwdCm;
                offsetCfg.offsetUpCm     = rs->offsetUpCm;
                offsetCfg.offsetAngleDeg = rs->offsetAngleDeg;
                matchedShotTracerIdx = rs->tracerIdx;
                matchedShotTracerMs  = rs->tracerSpawnMs;
            }
        }
        /* Auto-learn local 3D muzzle offset ONCE per newly detected weapon directly from SetTracersTransform */
        if (matchedShotIdx >= 0 && g_recentShots[matchedShotIdx].weaponName[0]) {
            record_weapon_muzzle_offset_locked(g_recentShots[matchedShotIdx].weaponName,
                                               &g_recentShots[matchedShotIdx].origin,
                                               &g_recentShots[matchedShotIdx].dir,
                                               start);
        }

        /* 2. Off-map Sniper Support config resolution before unified trajectory computation.
         * Also detect off-map Sniper Support by geometry (all DK2 SniperPosition_Client fire from y=16m)
         * so Replay / Cinematic Mode works even when the sniper uses a non-Tracer_Sniper template (e.g. Tracer_Rifle). */
        TracerConfig sniperCfg;
        bool isSniperGeom = (start->y > 8.0f && actualDist > 15.0f);
        bool isOffMapSniper = (!matchedRecentShot && (isSniperTmpl || isSniperGeom));
        if (isOffMapSniper) {
            g_hasLastSniper   = true;
            g_lastSniperStart = *start;
            g_lastSniperDir   = uDir;
            g_lastSniperDist  = actualDist;

            sniperCfg = make_sniper_support_default_cfg();
            if (g_winOpen && g_uiSelectedIdx > 0 && _stricmp(g_uiWeapons[g_uiSelectedIdx], "Sniper Support") == 0) {
                sniperCfg = g_editCfg;
            } else {
                int sIdx = find_weapon_cfg_idx("Sniper Support");
                if (sIdx >= 0) {
                    sniperCfg = g_weaponCfgs[sIdx].cfg;
                }
            }
            allowNativeWave          = sniperCfg.nativeWave;
            waveWidth                = sniperCfg.waveWidth;
            offsetCfg.offsetSideCm   = sniperCfg.offsetSideCm;
            offsetCfg.offsetFwdCm    = sniperCfg.offsetFwdCm;
            offsetCfg.offsetUpCm     = sniperCfg.offsetUpCm;
            offsetCfg.offsetAngleDeg = sniperCfg.offsetAngleDeg;
        }

        /* Compute unified world-space trajectory (exact bullet spread + optional user 3D offset)
         * shared by BOTH the TC 3D tracer and the Distort Wave particle system. */
        hasOffset = (fabsf(offsetCfg.offsetSideCm) > 0.01f ||
                     fabsf(offsetCfg.offsetFwdCm)  > 0.01f ||
                     fabsf(offsetCfg.offsetUpCm)   > 0.01f ||
                     fabsf(offsetCfg.offsetAngleDeg) > 0.01f);
        if (hasOffset) {
            apply_tracer_offsets(start, &uDir, &offsetCfg, &finalStart, &finalDir);
        } else {
            finalStart = *start;
            finalDir   = uDir;
        }

        /* 3. Match active TC 3D tracer and lock its exact start/dir/distance to the unified trajectory */
        if (g_optEnabled) {
            int bestIdx = -1;
            if (matchedShotTracerIdx >= 0 && matchedShotTracerIdx < MAX_ACTIVE_TRACERS &&
                g_tracers[matchedShotTracerIdx].active &&
                g_tracers[matchedShotTracerIdx].spawnMs == matchedShotTracerMs &&
                !g_tracers[matchedShotTracerIdx].waveSynced) {
                bestIdx = matchedShotTracerIdx;
            } else {
                uint64_t bestAge = 1501ull;
                bool bestUnsynced = false;
                for (int i = 0; i < MAX_ACTIVE_TRACERS; ++i) {
                    TracerStreak* tr = &g_tracers[i];
                    if (!tr->active) continue;
                    if (nowMs < tr->spawnMs) continue;
                    uint64_t age = nowMs - tr->spawnMs;
                    if (age > 1500ull) continue;

                    float dot = tr->dir.x * finalDir.x + tr->dir.y * finalDir.y + tr->dir.z * finalDir.z;
                    if (dot < 0.85f) continue;

                    float dx = tr->start.x - finalStart.x;
                    float dy = tr->start.y - finalStart.y;
                    float dz = tr->start.z - finalStart.z;
                    float distSq = dx * dx + dy * dy + dz * dz;
                    if (distSq > 6.25f) continue; /* within 2.5m (allows 3D muzzle offsets) */

                    bool unsynced = !tr->waveSynced;
                    if (bestIdx < 0 ||
                        (unsynced && !bestUnsynced) ||
                        (unsynced == bestUnsynced && age < bestAge)) {
                        bestAge      = age;
                        bestUnsynced = unsynced;
                        bestIdx      = i;
                    }
                }
            }
            if (bestIdx >= 0) {
                g_tracers[bestIdx].start      = finalStart;
                g_tracers[bestIdx].dir        = finalDir;
                g_tracers[bestIdx].waveSynced = true;
                if (g_optWallPenTrack) {
                    g_tracers[bestIdx].totalDist = actualDist;
                }
                syncedTracerIdx = bestIdx;
                syncedTracerMs  = g_tracers[bestIdx].spawnMs;
                matchedExisting = true;
            }
        }

        /* 4. Spawn Off-map Sniper Support TC 3D tracer on the exact same unified trajectory */
        if (isOffMapSniper && g_optEnabled && !matchedExisting && g_optSniperSupportTracer && sniperCfg.enabled) {
            TracerStreak* tr = &g_tracers[g_tracerNext];
            g_tracerNext = (g_tracerNext + 1) % MAX_ACTIVE_TRACERS;
            tr->active      = true;
            tr->isSniper    = true;
            tr->waveSynced  = true;
            tr->framesDrawn = 0;
            tr->start       = finalStart;
            tr->dir         = finalDir;
            tr->totalDist   = actualDist;
            tr->size        = sniperCfg.size;
            tr->length      = sniperCfg.length;
            tr->animSpeed   = sniperCfg.animSpeed;
            tr->r           = sniperCfg.colorR;
            tr->g           = sniperCfg.colorG;
            tr->b           = sniperCfg.colorB;
            tr->spawnMs     = nowMs;
        }
        if (g_lockInit) LeaveCriticalSection(&g_tracerLock);
    }

    /* Compute first-wall clip distance outside the lock along the unified trajectory */
    float firstWallDist = actualDist;
    bool clippedByWall = false;
    if (validDist && (allowNativeWave || (!g_optWallPenTrack && syncedTracerIdx >= 0))) {
        firstWallDist = trace_impact_distance(&finalStart, &finalDir, actualDist);
        if (firstWallDist > 0.25f && firstWallDist < actualDist - 0.15f) {
            clippedByWall = true;
        } else {
            firstWallDist = actualDist;
        }
    }

    if (!g_optWallPenTrack && syncedTracerIdx >= 0) {
        if (g_lockInit) EnterCriticalSection(&g_tracerLock);
        if (g_tracers[syncedTracerIdx].active && g_tracers[syncedTracerIdx].spawnMs == syncedTracerMs) {
            g_tracers[syncedTracerIdx].totalDist = firstWallDist;
        }
        if (g_lockInit) LeaveCriticalSection(&g_tracerLock);
    }

    /* Per-weapon Distort Wave / NBT coexistence filter:
     * ParticleSystem::SetTracersTransform is ONLY called for bullet tracers.
     * - If nativeWave=OFF: suppress native/Distort Wave trail completely.
     * - If nativeWave=ON: lock Distort Wave onto the exact unified (finalStart, finalDir) trajectory,
     *   and if the bullet penetrated a wall, clip Distort Wave cleanly at the first wall
     *   while TC's 3D tracer continues through the wall! */
    if (g_optKeepSniperWaveOnly && !allowNativeWave) {
        static const Vec3 kHiddenStart = { 0.0f, -9999.0f, 0.0f };
        static const Vec3 kZeroDisp    = { 0.0f, 0.0f, 0.0f };
        DK2ML_SetArg(regs, 1, (uint64_t)(uintptr_t)&kHiddenStart);
        DK2ML_SetArg(regs, 2, (uint64_t)(uintptr_t)&kZeroDisp);
    } else if (allowNativeWave && validDist && (hasOffset || clippedByWall)) {
        static Vec3 s_waveStarts[16];
        static Vec3 s_waveDisps[16];
        static volatile LONG s_waveIdx = 0;
        int ci = (int)(InterlockedIncrement(&s_waveIdx) & 15);
        float waveDist = clippedByWall ? firstWallDist : actualDist;
        s_waveStarts[ci]  = finalStart;
        s_waveDisps[ci].x = finalDir.x * waveDist;
        s_waveDisps[ci].y = finalDir.y * waveDist;
        s_waveDisps[ci].z = finalDir.z * waveDist;
        DK2ML_SetArg(regs, 1, (uint64_t)(uintptr_t)&s_waveStarts[ci]);
        DK2ML_SetArg(regs, 2, (uint64_t)(uintptr_t)&s_waveDisps[ci]);
    }

    /* Record per-ParticleSystem waveWidth in cache for ParticleEmitter::CalcParticleMatrices girth scaling */
    if (allowNativeWave && ps) {
        float ww = clamp_f(waveWidth, 0.20f, 8.00f);
        uint16_t gen = (g_offPsGeneration >= 0) ? *(const uint16_t*)((const uint8_t*)ps + g_offPsGeneration) : 0u;
        if (g_lockInit) EnterCriticalSection(&g_tracerLock);
        int slot = -1;
        for (int i = 0; i < MAX_PS_WAVE_CACHE; ++i) {
            if (g_psWaveWidthCache[i].ps == ps) { slot = i; break; }
        }
        if (slot < 0) {
            slot = g_psWaveWidthNext;
            g_psWaveWidthNext = (g_psWaveWidthNext + 1) % MAX_PS_WAVE_CACHE;
        }
        g_psWaveWidthCache[slot].ps         = ps;
        g_psWaveWidthCache[slot].generation = gen;
        g_psWaveWidthCache[slot].waveWidth  = ww;
        if (g_lockInit) LeaveCriticalSection(&g_tracerLock);
    }

    return DK2ML_CALL_ORIGINAL;
}

static int hook_calc_particle_matrices_pre(DK2ML_Regs* regs, void* user) {
    (void)user;
    regs->scratch[0] = 0ull;
    regs->scratch[1] = 0ull;
    if (g_offEmitterSystem < 0 || g_offEmitterTpl < 0 || g_offEmitterTplSizeMin < 0) {
        return DK2ML_CALL_ORIGINAL;
    }
    void* emitter = (void*)DK2ML_Arg(regs, 0);
    if (!emitter) return DK2ML_CALL_ORIGINAL;
    void* ps = *(void* const*)((const uint8_t*)emitter + g_offEmitterSystem);
    if (!ps) return DK2ML_CALL_ORIGINAL;

    float ww = 1.0f;
    bool found = false;
    uint16_t gen = (g_offPsGeneration >= 0) ? *(const uint16_t*)((const uint8_t*)ps + g_offPsGeneration) : 0u;
    if (g_lockInit) EnterCriticalSection(&g_tracerLock);
    for (int i = 0; i < MAX_PS_WAVE_CACHE; ++i) {
        if (g_psWaveWidthCache[i].ps == ps && g_psWaveWidthCache[i].generation == gen) {
            ww = g_psWaveWidthCache[i].waveWidth;
            found = true;
            break;
        }
    }
    if (g_lockInit) LeaveCriticalSection(&g_tracerLock);

    if (!found || fabsf(ww - 1.0f) < 0.01f) return DK2ML_CALL_ORIGINAL;

    uint8_t* tpl = *(uint8_t**)((const uint8_t*)emitter + g_offEmitterTpl);
    if (!tpl) return DK2ML_CALL_ORIGINAL;
    float* pSizeX = (float*)(tpl + g_offEmitterTplSizeMin);
    float origX = *pSizeX;
    if (!isfinite(origX) || origX <= 0.0f || origX > 50.0f) return DK2ML_CALL_ORIGINAL;

    uint32_t origBits = 0;
    memcpy(&origBits, &origX, sizeof(origBits));
    regs->scratch[0] = (uint64_t)(uintptr_t)pSizeX;
    regs->scratch[1] = (uint64_t)origBits;
    *pSizeX = origX * ww;
    return DK2ML_CALL_ORIGINAL;
}

static void hook_calc_particle_matrices_post(DK2ML_Regs* regs, void* user) {
    (void)user;
    float* pSizeX = (float*)(uintptr_t)regs->scratch[0];
    if (!pSizeX) return;
    uint32_t origBits = (uint32_t)regs->scratch[1];
    float origX = 0.0f;
    memcpy(&origX, &origBits, sizeof(origX));
    *pSizeX = origX;
}

/* Secondary penetration sync + Ricochet 3D tracer detection:
 * Captures continuation and reflected CollisionWorld::Raycast calls issued during Firearm::Fire
 * (works with FHB even when FHB's ricochet_tracer=0, without modifying FHB). */
static int hook_raycast_pre(DK2ML_Regs* regs, void* user) {
    (void)user;
    if ((!g_optWallPenTrack && !g_optRicochetTracers) ||
        !g_tlsFireActive || g_tlsFireTracerIdx < 0 || g_rayResultSize <= 0) {
        regs->scratch[0] = 0;
        return DK2ML_CALL_ORIGINAL;
    }
    regs->scratch[0] = 1;
    regs->scratch[1] = DK2ML_Arg(regs, 1); /* const sRaycastParams* params */
    regs->scratch[2] = DK2ML_Arg(regs, 2); /* sRaycastResult* out */
    return DK2ML_CALL_ORIGINAL;
}

static void hook_raycast_post(DK2ML_Regs* regs, void* user) {
    (void)user;
    if (!regs->scratch[0] || !g_tlsFireActive || g_tlsFireTracerIdx < 0 || g_rayResultSize <= 0) return;

    const uint8_t* params = (const uint8_t*)regs->scratch[1];
    const uint8_t* outArr = (const uint8_t*)regs->scratch[2];
    int hitCount = (int)regs->rax;
    if (!params || !outArr || hitCount < 0 || hitCount > 256) return;

    Vec3 rOrig = *(const Vec3*)(params + g_offRayParamsOrigin);
    Vec3 rDir  = *(const Vec3*)(params + g_offRayParamsDir);
    float rMax = *(const float*)(params + g_offRayParamsDist);
    float rLen = sqrtf(rDir.x * rDir.x + rDir.y * rDir.y + rDir.z * rDir.z);
    if (rLen < 0.001f) return;
    Vec3 unitRDir = { rDir.x / rLen, rDir.y / rLen, rDir.z / rLen };

    float dot = unitRDir.x * g_tlsFireDir.x + unitRDir.y * g_tlsFireDir.y + unitRDir.z * g_tlsFireDir.z;
    Vec3 delta = { rOrig.x - g_tlsFireStart.x, rOrig.y - g_tlsFireStart.y, rOrig.z - g_tlsFireStart.z };
    float baseProj = delta.x * g_tlsFireDir.x + delta.y * g_tlsFireDir.y + delta.z * g_tlsFireDir.z;

    float segDist = (rMax > 0.25f && rMax < 120.0f) ? rMax : 45.0f;
    for (int i = 0; i < hitCount; ++i) {
        const uint8_t* hit = outArr + (size_t)i * (size_t)g_rayResultSize;
        uint8_t blocking = *(const uint8_t*)(hit + g_offRayResultBlocking);
        float d = *(const float*)(hit + g_offRayResultDist);
        if (blocking && d > 0.05f && d < segDist) {
            segDist = d;
            break;
        }
    }

    if (dot >= 0.96f) {
        /* Straight-line wall penetration continuation */
        if (!g_optWallPenTrack) return;
        if (baseProj < -1.5f || baseProj > 120.0f) return;
        if (baseProj < 0.0f) baseProj = 0.0f;
        float totalDist = baseProj + segDist;
        if (totalDist > g_tlsFireBestDist && totalDist < 120.0f) {
            g_tlsFireBestDist = totalDist;
            if (g_lockInit) EnterCriticalSection(&g_tracerLock);
            if (g_tlsFireTracerIdx >= 0 && g_tlsFireTracerIdx < MAX_ACTIVE_TRACERS &&
                g_tracers[g_tlsFireTracerIdx].active) {
                g_tracers[g_tlsFireTracerIdx].totalDist = totalDist;
            }
            if (g_lockInit) LeaveCriticalSection(&g_tracerLock);
        }
    } else if (g_optRicochetTracers && g_tlsRicochetCount < 3 && rMax >= 15.0f &&
               baseProj > 0.25f && baseProj < 120.0f) {
        /* Reflected / ricochet raycast: verify origin lies near the incoming shot's trajectory */
        Vec3 perp = {
            delta.x - g_tlsFireDir.x * baseProj,
            delta.y - g_tlsFireDir.y * baseProj,
            delta.z - g_tlsFireDir.z * baseProj
        };
        float perpDistSq = perp.x * perp.x + perp.y * perp.y + perp.z * perp.z;
        if (perpDistSq > 2.25f) return; /* > 1.5m off the incoming ray */

        if (g_lockInit) EnterCriticalSection(&g_tracerLock);
        if (g_tlsFireTracerIdx >= 0 && g_tlsFireTracerIdx < MAX_ACTIVE_TRACERS &&
            g_tracers[g_tlsFireTracerIdx].active) {
            TracerStreak parent = g_tracers[g_tlsFireTracerIdx];
            float speedMps = 240.0f * clamp_f(parent.animSpeed, 0.20f, 3.00f);
            uint64_t delayMs = (uint64_t)((baseProj / speedMps) * 1000.0f);

            /* Avoid duplicate bounce tracers from back-to-back probe raycasts at the same point */
            bool dup = false;
            for (int i = 0; i < MAX_ACTIVE_TRACERS; ++i) {
                const TracerStreak* t = &g_tracers[i];
                if (!t->active) continue;
                float dDot = t->dir.x * unitRDir.x + t->dir.y * unitRDir.y + t->dir.z * unitRDir.z;
                if (dDot < 0.98f) continue;
                float ox = t->start.x - rOrig.x, oy = t->start.y - rOrig.y, oz = t->start.z - rOrig.z;
                if (ox * ox + oy * oy + oz * oz < 0.25f) { dup = true; break; }
            }
            if (!dup) {
                TracerStreak* rt = &g_tracers[g_tracerNext];
                g_tracerNext = (g_tracerNext + 1) % MAX_ACTIVE_TRACERS;
                rt->active      = true;
                rt->isSniper    = false;
                rt->waveSynced  = true;
                rt->framesDrawn = 0;
                rt->start       = rOrig;
                rt->dir       = unitRDir;
                rt->totalDist = segDist;
                rt->size      = clamp_f(parent.size * 0.85f, 0.30f, 3.00f);
                rt->length    = clamp_f(parent.length * 0.85f, 0.30f, 3.00f);
                rt->animSpeed = clamp_f(parent.animSpeed * 0.85f, 0.20f, 3.00f);
                rt->r         = parent.r;
                rt->g         = parent.g;
                rt->b         = parent.b;
                rt->spawnMs   = parent.spawnMs + delayMs;
                g_tlsRicochetCount++;
            }
        }
        if (g_lockInit) LeaveCriticalSection(&g_tracerLock);
    }
}

/* --- World-to-Screen Projection & Ground-Parallel 3D Tracer Unit --- */

static Vec4 mat4_mul_vec4(const float* m, Vec4 v) {
    Vec4 out;
    out.x = m[0] * v.x + m[1] * v.y + m[2] * v.z + m[3] * v.w;
    out.y = m[4] * v.x + m[5] * v.y + m[6] * v.z + m[7] * v.w;
    out.z = m[8] * v.x + m[9] * v.y + m[10] * v.z + m[11] * v.w;
    out.w = m[12] * v.x + m[13] * v.y + m[14] * v.z + m[15] * v.w;
    return out;
}

static bool project_world_to_screen(void* gameClient, Vec3 worldPos, Vec2 displaySize, Vec2* outScreen) {
    if (!gameClient || !outScreen || displaySize.x <= 1.0f || displaySize.y <= 1.0f) return false;
    /* Prefer GameRenderer::m_camera (the exact camera used to render the frame, including Replay Cinematic Mode
     * and camera director mods), falling back to GameClient::m_camera. */
    const uint8_t* cam = NULL;
    if (g_ppRenderer && *g_ppRenderer && g_offRendererCamera >= 0) {
        const uint8_t* rcam = (const uint8_t*)(*g_ppRenderer) + g_offRendererCamera;
        const float* rproj = (const float*)(rcam + g_offCameraMatProj);
        if (isfinite(rproj[0]) && fabsf(rproj[0]) > 1e-4f && isfinite(rproj[5]) && fabsf(rproj[5]) > 1e-4f) {
            cam = rcam;
        }
    }
    if (!cam) {
        cam = (const uint8_t*)gameClient + g_offGameClientCamera;
    }
    const float* matView = (const float*)(cam + g_offCameraMatView);
    const float* matProj = (const float*)(cam + g_offCameraMatProj);

    Vec4 wPos = { worldPos.x, worldPos.y, worldPos.z, 1.0f };
    Vec4 viewPos = mat4_mul_vec4(matView, wPos);
    Vec4 clipPos = mat4_mul_vec4(matProj, viewPos);
    if (clipPos.w <= 0.05f) return false;

    float invW = 1.0f / clipPos.w;
    float ndcX = clipPos.x * invW;
    float ndcY = clipPos.y * invW;
    if (ndcX < -1.4f || ndcX > 1.4f || ndcY < -1.4f || ndcY > 1.4f) return false;

    float vpX = 0.0f, vpY = 0.0f, vpW = displaySize.x, vpH = displaySize.y;
    if (g_offGameClientViewport >= 0) {
        const int32_t* vp = (const int32_t*)((const uint8_t*)gameClient + g_offGameClientViewport);
        if (vp[2] >= 200 && vp[2] <= (int32_t)displaySize.x + 2 &&
            vp[3] >= 100 && vp[3] <= (int32_t)displaySize.y + 2 &&
            vp[0] >= 0 && vp[1] >= 0 &&
            vp[0] + vp[2] <= (int32_t)displaySize.x + 2 &&
            vp[1] + vp[3] <= (int32_t)displaySize.y + 2) {
            vpX = (float)vp[0];
            vpY = (float)vp[1];
            vpW = (float)vp[2];
            vpH = (float)vp[3];
        }
    }

    outScreen->x = vpX + (ndcX + 1.0f) * 0.5f * vpW;
    outScreen->y = vpY + (1.0f - ndcY) * 0.5f * vpH;
    return true;
}

static Vec2 get_display_size(void) {
    Vec2 sz = { 1920.0f, 1080.0f };
    if (g_ppImGuiContext && *g_ppImGuiContext && g_offImGuiIo >= 0 && g_offImGuiDisplaySize >= 0) {
        const uint8_t* ctx = (const uint8_t*)(*g_ppImGuiContext);
        Vec2 d = *(const Vec2*)(ctx + g_offImGuiIo + g_offImGuiDisplaySize);
        if (d.x > 100.0f && d.y > 100.0f) return d;
    }
    return sz;
}

/* Resolve ImGui's BackgroundDrawList (behind all ImGui UI windows) from ImGuiContext::Viewports[0].
 * Self-verifies DrawLists[1] == fgList before returning DrawLists[0]; safely falls back to fgList. */
static void* get_background_draw_list(void* fgList) {
    if (!fgList || !g_ppImGuiContext || !*g_ppImGuiContext ||
        g_offImGuiViewports < 0 || g_offVpDrawLists < 0) {
        return fgList;
    }
    const uint8_t* ctx = (const uint8_t*)(*g_ppImGuiContext);
    const uint8_t* vpVec = ctx + g_offImGuiViewports;
    int vpSize = *(const int*)vpVec;
    void* const* vpData = *(void* const* const*)(vpVec + 8);
    if (vpSize <= 0 || !vpData || !vpData[0]) return fgList;

    void* const* drawLists = (void* const*)((const uint8_t*)vpData[0] + g_offVpDrawLists);
    void* bg = drawLists[0];
    void* fg = drawLists[1];
    if (bg && fg == fgList) {
        return bg;
    }
    return fgList;
}

static void vk_to_name(int vk, char* buf, size_t sz) {
    if (vk <= 0 || vk >= 255) { snprintf(buf, sz, "None"); return; }
    if (vk >= VK_F1 && vk <= VK_F12) { snprintf(buf, sz, "F%d", vk - VK_F1 + 1); return; }
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) { snprintf(buf, sz, "%c", (char)vk); return; }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) { snprintf(buf, sz, "NUM%d", vk - VK_NUMPAD0); return; }
    switch (vk) {
        case VK_INSERT:   snprintf(buf, sz, "INS");  return;
        case VK_HOME:     snprintf(buf, sz, "HOME"); return;
        case VK_END:      snprintf(buf, sz, "END");  return;
        case VK_PRIOR:    snprintf(buf, sz, "PGUP"); return;
        case VK_NEXT:     snprintf(buf, sz, "PGDN"); return;
        case VK_TAB:      snprintf(buf, sz, "TAB");  return;
        case VK_OEM_3:    snprintf(buf, sz, "`");    return;
        case VK_OEM_MINUS:snprintf(buf, sz, "-");    return;
        case VK_OEM_PLUS: snprintf(buf, sz, "=");    return;
        case VK_OEM_4:    snprintf(buf, sz, "[");    return;
        case VK_OEM_6:    snprintf(buf, sz, "]");    return;
        default:          snprintf(buf, sz, "0x%02X", vk); return;
    }
}

static void draw_ground_parallel_tracer_3d(void* dl, void* gameClient, Vec2 disp,
                                           Vec3 tailW, Vec3 headW, Vec3 dirW,
                                           float sizeScale, int r, int g, int b, float alpha) {
    float hLen = hypotf(dirW.x, dirW.z);
    Vec3 hSide = (hLen > 0.001f) ? (Vec3){ -dirW.z / hLen, 0.0f, dirW.x / hLen } : (Vec3){ 0.0f, 0.0f, 1.0f };

    Vec3 shoulderW = {
        tailW.x + (headW.x - tailW.x) * 0.78f,
        tailW.y + (headW.y - tailW.y) * 0.78f,
        tailW.z + (headW.z - tailW.z) * 0.78f
    };

    int coreR = r + (255 - r) * 72 / 100;
    int coreG = g + (255 - g) * 72 / 100;
    int coreB = b + (255 - b) * 72 / 100;

    if (g_fnAddConvexPoly) {
        const float widths[3]    = { 0.085f * sizeScale, 0.044f * sizeScale, 0.018f * sizeScale };
        const float minHalfPx[3] = { 2.4f, 1.3f, 0.7f };
        const uint32_t cols[3]   = {
            rgba_u32(r, g, b, (int)(68.0f * alpha)),
            rgba_u32(r, g, b, (int)(205.0f * alpha)),
            rgba_u32(coreR, coreG, coreB, (int)(255.0f * alpha))
        };

        Vec2 pTailS, pHeadS;
        if (!project_world_to_screen(gameClient, tailW, disp, &pTailS)) return;
        if (!project_world_to_screen(gameClient, headW, disp, &pHeadS)) return;

        float sdx = pHeadS.x - pTailS.x, sdy = pHeadS.y - pTailS.y;
        float sLen = hypotf(sdx, sdy);
        Vec2 sPerp = (sLen > 0.001f) ? (Vec2){ -sdy / sLen, sdx / sLen } : (Vec2){ 0.0f, 1.0f };

        for (int layer = 0; layer < 3; ++layer) {
            float hw = widths[layer];
            Vec3 leftW  = { shoulderW.x - hSide.x * hw, shoulderW.y, shoulderW.z - hSide.z * hw };
            Vec3 rightW = { shoulderW.x + hSide.x * hw, shoulderW.y, shoulderW.z + hSide.z * hw };
            Vec2 pLeftS, pRightS;
            if (!project_world_to_screen(gameClient, leftW, disp, &pLeftS)) continue;
            if (!project_world_to_screen(gameClient, rightW, disp, &pRightS)) continue;

            /* Prevent sub-pixel culling on zoomed-out cameras for slim pistol/rifle presets */
            float halfPx = 0.5f * hypotf(pRightS.x - pLeftS.x, pRightS.y - pLeftS.y);
            if (halfPx < minHalfPx[layer]) {
                Vec2 mid = { 0.5f * (pLeftS.x + pRightS.x), 0.5f * (pLeftS.y + pRightS.y) };
                float mh = minHalfPx[layer];
                pLeftS.x  = mid.x - sPerp.x * mh;
                pLeftS.y  = mid.y - sPerp.y * mh;
                pRightS.x = mid.x + sPerp.x * mh;
                pRightS.y = mid.y + sPerp.y * mh;
            }

            Vec2 quad[4] = { pTailS, pLeftS, pHeadS, pRightS };
            g_fnAddConvexPoly(dl, quad, 4, cols[layer]);
        }
    } else if (g_fnAddLine) {
        Vec2 pTailS, pHeadS;
        if (!project_world_to_screen(gameClient, tailW, disp, &pTailS)) return;
        if (!project_world_to_screen(gameClient, headW, disp, &pHeadS)) return;
        float t = 2.4f * sizeScale;
        g_fnAddLine(dl, &pTailS, &pHeadS, rgba_u32(r, g, b, (int)(72.0f * alpha)), t * 2.6f);
        g_fnAddLine(dl, &pTailS, &pHeadS, rgba_u32(r, g, b, (int)(205.0f * alpha)), t * 1.3f);
        g_fnAddLine(dl, &pTailS, &pHeadS, rgba_u32(coreR, coreG, coreB, (int)(255.0f * alpha)), t * 0.55f);
    }
}

/* Compute where an off-map sniper ray P(t) = start + dir * t enters the map's playable XZ rectangle. */
static bool compute_sniper_map_entry_dist(void* gameClient, Vec3 start, Vec3 dir, float totalDist, float* outEntryDist) {
    if (!gameClient || !outEntryDist || g_offGameCommonMap < 0 || g_offMapWidthMeters < 0 || g_offMapHeightMeters < 0) {
        return false;
    }
    void* mapPtr = *(void* const*)((const uint8_t*)gameClient + g_offGameCommonMap);
    if (!mapPtr) return false;
    int32_t mapWi = *(const int32_t*)((const uint8_t*)mapPtr + g_offMapWidthMeters);
    int32_t mapHi = *(const int32_t*)((const uint8_t*)mapPtr + g_offMapHeightMeters);
    float mapW = (float)mapWi;
    float mapH = (float)mapHi;
    if (mapW <= 2.0f || mapW >= 1000.0f || mapH <= 2.0f || mapH >= 1000.0f) return false;

    float halfW = mapW * 0.5f;
    float halfH = mapH * 0.5f;
    float tMin = 0.0f, tMax = totalDist;
    if (fabsf(dir.x) > 1e-5f) {
        float tx1 = (-halfW - start.x) / dir.x;
        float tx2 = ( halfW - start.x) / dir.x;
        if (tx1 > tx2) { float tmp = tx1; tx1 = tx2; tx2 = tmp; }
        if (tx1 > tMin) tMin = tx1;
        if (tx2 < tMax) tMax = tx2;
    } else if (start.x < -halfW || start.x > halfW) {
        return false;
    }
    if (fabsf(dir.z) > 1e-5f) {
        float tz1 = (-halfH - start.z) / dir.z;
        float tz2 = ( halfH - start.z) / dir.z;
        if (tz1 > tz2) { float tmp = tz1; tz1 = tz2; tz2 = tmp; }
        if (tz1 > tMin) tMin = tz1;
        if (tz2 < tMax) tMax = tz2;
    } else if (start.z < -halfH || start.z > halfH) {
        return false;
    }
    if (tMin <= tMax && tMin > 0.01f) {
        *outEntryDist = tMin;
        return true;
    }
    return false;
}

#define SNIPER_OFFMAP_SWEET_SPOT_M 14.0f

static void render_active_tracers(void* dl, void* gameClient) {
    if (!dl || !gameClient || g_offGameClientCamera < 0) return;
    Vec2 disp = get_display_size();
    uint64_t nowMs = GetTickCount64();

    if (g_lockInit) EnterCriticalSection(&g_tracerLock);
    for (int i = 0; i < MAX_ACTIVE_TRACERS; ++i) {
        TracerStreak* tr = &g_tracers[i];
        if (!tr->active) continue;
        if (nowMs < tr->spawnMs) continue; /* Wait until incoming tracer reaches ricochet impact point */

        /* For distant off-map Sniper Support shots (e.g. 120m+ away), skip the invisible far-void approach
         * and start flight at SNIPER_OFFMAP_SWEET_SPOT_M outside the map border so the tracer enters smoothly
         * across multiple visible frames instead of crossing the whole map in <1 frame. */
        float startSkip = 0.0f;
        if (tr->isSniper && tr->totalDist > 25.0f) {
            float tEntry = 0.0f;
            if (compute_sniper_map_entry_dist(gameClient, tr->start, tr->dir, tr->totalDist, &tEntry)) {
                float candSkip = tEntry - SNIPER_OFFMAP_SWEET_SPOT_M;
                if (candSkip > 0.0f && candSkip < tr->totalDist - 4.0f) {
                    startSkip = candSkip;
                }
            }
        }
        float effTotalDist = tr->totalDist - startSkip;
        Vec3 effStart = {
            tr->start.x + tr->dir.x * startSkip,
            tr->start.y + tr->dir.y * startSkip,
            tr->start.z + tr->dir.z * startSkip
        };

        float speedMps = 240.0f * clamp_f(tr->animSpeed, 0.20f, 3.00f);
        float baseLenM = 3.2f * clamp_f(tr->length, 0.20f, 3.00f);
        if (tr->isSniper && effTotalDist > 1.0f) {
            float minSniperSpeed = effTotalDist / 0.085f;
            if (minSniperSpeed > speedMps) {
                float boost = minSniperSpeed / speedMps;
                speedMps = minSniperSpeed;
                baseLenM *= clamp_f(sqrtf(boost), 1.0f, 2.2f);
            }
        }
        float elapsedSec = (float)(nowMs - tr->spawnMs) * 0.001f;
        float headDist = elapsedSec * speedMps;
        float tailDist = headDist - baseLenM;
        float alpha = 1.0f;

        if (tailDist >= effTotalDist || elapsedSec > 3.0f) {
            /* Guarantee at least 2 visible frames for short-range CQB shots (e.g. <6m at 50-60 FPS)
             * so fast tracers never expire before being drawn on screen. */
            if (tr->framesDrawn < 2 && effTotalDist >= 0.30f && elapsedSec <= 3.0f) {
                headDist = effTotalDist;
                float visLen = (tr->framesDrawn == 0) ? baseLenM : (baseLenM * 0.55f);
                tailDist = headDist - visLen;
                if (tailDist < 0.0f) tailDist = 0.0f;
                alpha = (tr->framesDrawn == 0) ? 1.0f : 0.60f;
            } else {
                tr->active = false;
                continue;
            }
        } else {
            if (headDist > effTotalDist) headDist = effTotalDist;
            if (tailDist < 0.0f) tailDist = 0.0f;
            float remainFrac = clamp_f((effTotalDist - tailDist) / baseLenM, 0.0f, 1.0f);
            alpha = clamp_f(remainFrac * 1.25f, 0.0f, 1.0f);
        }
        if (headDist - tailDist < 0.05f) {
            tr->active = false;
            continue;
        }

        Vec3 pTailW = {
            effStart.x + tr->dir.x * tailDist,
            effStart.y + tr->dir.y * tailDist,
            effStart.z + tr->dir.z * tailDist
        };
        Vec3 pHeadW = {
            effStart.x + tr->dir.x * headDist,
            effStart.y + tr->dir.y * headDist,
            effStart.z + tr->dir.z * headDist
        };

        draw_ground_parallel_tracer_3d(dl, gameClient, disp, pTailW, pHeadW, tr->dir,
                                       tr->size, tr->r, tr->g, tr->b, alpha);
        if (tr->framesDrawn < 255) tr->framesDrawn++;
    }
    if (g_lockInit) LeaveCriticalSection(&g_tracerLock);
}

/* --- Live Animated Sample Preview at Selected Weapon's 3D Muzzle Origin --- */

static uint32_t get_selected_human_id(void) {
    if (!g_ppGameInput || !*g_ppGameInput || !g_fnGetSelectedHuman || g_offEntityId < 0) return 0;
    void* selClient = g_fnGetSelectedHuman(*g_ppGameInput);
    if (!selClient) return 0;
    return *(const uint32_t*)((const uint8_t*)selClient + g_offEntityId);
}

static bool compute_human_muzzle(void* human, Vec3* outOrigin, Vec3* outDir,
                                 const char** outWeaponName, WeaponCat* outCat) {
    if (!human || g_offHumanEquipped < 0 || g_offEntityOrigin < 0) return false;
    void* eqp = *(void* const*)((const uint8_t*)human + g_offHumanEquipped);
    if (!eqp) return false;
    WeaponCat cat = classify_firearm(eqp);
    if (cat == WCAT_NONE) return false;

    if (outWeaponName) *outWeaponName = get_firearm_name(eqp);
    if (outCat) *outCat = cat;

    Vec3 pos = *(const Vec3*)((const uint8_t*)human + g_offEntityOrigin);
    Vec3 aim = { 1.0f, 0.0f, 0.0f };
    if (g_offHumanAimDir >= 0 && g_offDirInterpCurrent >= 0) {
        aim = *(const Vec3*)((const uint8_t*)human + g_offHumanAimDir + g_offDirInterpCurrent);
    } else if (g_offEntityForward >= 0) {
        aim = *(const Vec3*)((const uint8_t*)human + g_offEntityForward);
    }
    float aLen = hypotf(aim.x, aim.z);
    if (aLen > 0.001f) {
        aim.x /= aLen; aim.y = 0.0f; aim.z /= aLen;
    } else {
        aim.x = 1.0f; aim.y = 0.0f; aim.z = 0.0f;
    }

    bool crouched = false;
    if (g_offHumanMoveFlags >= 0 && g_moveFlagCrouched != 0) {
        uint32_t mf = *(const uint32_t*)((const uint8_t*)human + g_offHumanMoveFlags);
        crouched = (mf & (uint32_t)g_moveFlagCrouched) != 0;
    }
    float shoulderY = crouched ? 0.85f : 1.35f;

    float muzzleDist = 0.65f;
    if (g_offFirearmMuzzleDist >= 0) {
        float md = *(const float*)((const uint8_t*)eqp + g_offFirearmMuzzleDist);
        if (md > 0.05f && md < 2.0f) muzzleDist = md;
    }

    /* Prefer exact 3D .khm barrel muzzle position from Human_Client::GetFirearmMuzzlePoint */
    uint32_t hid = (g_offEntityId >= 0) ? *(const uint32_t*)((const uint8_t*)human + g_offEntityId) : 0;
    Vec3 exactMuzzle;
    if (lookup_cached_muzzle(hid, &exactMuzzle)) {
        *outOrigin = exactMuzzle;
        *outDir = aim;
        return true;
    }

    outOrigin->x = pos.x + aim.x * muzzleDist;
    outOrigin->y = pos.y + shoulderY;
    outOrigin->z = pos.z + aim.z * muzzleDist;
    *outDir = aim;
    return true;
}

static void render_live_sample_preview(void* dl, void* gameClient) {
    if (!g_winOpen || !dl || !gameClient || !g_humanListPtr || g_offListHead < 0) return;

    const char* targetWeapon = (g_uiSelectedIdx > 0) ? g_uiWeapons[g_uiSelectedIdx] : NULL;
    bool isSniperSupport = (targetWeapon && _stricmp(targetWeapon, "Sniper Support") == 0);
    uint32_t selId = get_selected_human_id();
    Vec2 disp = get_display_size();

    Vec3 baseOrigin = { 0.0f, 0.0f, 0.0f };
    Vec3 baseDir    = { 1.0f, 0.0f, 0.0f };
    float maxTravel = 12.0f;
    bool hasPreview = false;

    if (isSniperSupport) {
        /* Live-track the map's actual SniperPosition_Client laser line:
         * GameRenderer::RenderSniperTarget draws the live sniper laser directly in 3D from
         * SniperPosition_Client::m_firingPosition -> SniperPosition_Client::m_shotPosition.
         * Prioritize whichever sniper on the map is actively aiming (manual aim > locked target > overwatch > idle),
         * then anchor the preview crosshair at a clean sweet spot just outside the map border on that exact laser line. */
        bool lineOk = false;
        Vec3 sStart = { 0.0f, 0.0f, 0.0f }, sDir = { 1.0f, 0.0f, 0.0f };
        float sDist = 0.0f;

        int bestPrio = -1;
        if (g_sniperPosListPtr && g_offSniperListHead >= 0 && g_offSniperListOwner >= 0) {
            void* node = *(void* const*)((const uint8_t*)g_sniperPosListPtr + g_offSniperListHead);
            int guard = 0;
            while (node && guard++ < 32) {
                void* sp = *(void* const*)((const uint8_t*)node + g_offSniperListOwner);
                node = (g_offSniperListNext >= 0) ? *(void* const*)((const uint8_t*)node + g_offSniperListNext) : NULL;
                if (!sp) continue;

                Vec3 spOrig = { 0.0f, 0.0f, 0.0f };
                bool hasOrig = false;
                if (g_offSniperFiringPos >= 0) {
                    spOrig = *(const Vec3*)((const uint8_t*)sp + g_offSniperFiringPos);
                    if (isfinite(spOrig.x) && isfinite(spOrig.y) && isfinite(spOrig.z) &&
                        (fabsf(spOrig.x) > 0.001f || fabsf(spOrig.y) > 0.001f || fabsf(spOrig.z) > 0.001f)) {
                        hasOrig = true;
                    }
                }
                if (!hasOrig && g_offEntityOrigin >= 0) {
                    spOrig = *(const Vec3*)((const uint8_t*)sp + g_offEntityOrigin);
                    if (isfinite(spOrig.x) && isfinite(spOrig.y) && isfinite(spOrig.z)) hasOrig = true;
                }
                if (!hasOrig) continue;

                bool isManual    = (g_offSniperManualAim >= 0)   && (*(const uint8_t*)((const uint8_t*)sp + g_offSniperManualAim) != 0);
                uint32_t curTgt  = (g_offSniperCurTarget >= 0)   ? *(const uint32_t*)((const uint8_t*)sp + g_offSniperCurTarget) : 0u;
                bool isOverwatch = (g_offSniperOnOverwatch >= 0) && (*(const uint8_t*)((const uint8_t*)sp + g_offSniperOnOverwatch) != 0);

                int prio = 0;
                Vec3 candEnd = { 0.0f, 0.0f, 0.0f };
                bool hasEnd = false;

                if (isManual || curTgt != 0u) {
                    prio = isManual ? 4 : 3;
                    if (g_offSniperShotPos >= 0) {
                        Vec3 p = *(const Vec3*)((const uint8_t*)sp + g_offSniperShotPos);
                        if (isfinite(p.x) && isfinite(p.y) && isfinite(p.z) &&
                            (fabsf(p.x) > 0.001f || fabsf(p.y) > 0.001f || fabsf(p.z) > 0.001f)) {
                            candEnd = p; hasEnd = true;
                        }
                    }
                    if (!hasEnd && g_offSniperTargetPos >= 0) {
                        Vec3 p = *(const Vec3*)((const uint8_t*)sp + g_offSniperTargetPos);
                        if (isfinite(p.x) && isfinite(p.y) && isfinite(p.z) &&
                            (fabsf(p.x) > 0.001f || fabsf(p.y) > 0.001f || fabsf(p.z) > 0.001f)) {
                            candEnd = p; hasEnd = true;
                        }
                    }
                } else if (isOverwatch) {
                    prio = 2;
                    if (g_offSniperOverwatchPos >= 0) {
                        Vec3 p = *(const Vec3*)((const uint8_t*)sp + g_offSniperOverwatchPos);
                        if (isfinite(p.x) && isfinite(p.y) && isfinite(p.z) &&
                            (fabsf(p.x) > 0.001f || fabsf(p.y) > 0.001f || fabsf(p.z) > 0.001f)) {
                            candEnd = p; hasEnd = true;
                        }
                    }
                } else {
                    prio = 1;
                    if (g_offSniperShotPos >= 0) {
                        Vec3 p = *(const Vec3*)((const uint8_t*)sp + g_offSniperShotPos);
                        if (isfinite(p.x) && isfinite(p.y) && isfinite(p.z) &&
                            (fabsf(p.x) > 0.001f || fabsf(p.y) > 0.001f || fabsf(p.z) > 0.001f)) {
                            candEnd = p; hasEnd = true;
                        }
                    }
                    if (!hasEnd && g_offSniperTargetPos >= 0) {
                        Vec3 p = *(const Vec3*)((const uint8_t*)sp + g_offSniperTargetPos);
                        if (isfinite(p.x) && isfinite(p.y) && isfinite(p.z) &&
                            (fabsf(p.x) > 0.001f || fabsf(p.y) > 0.001f || fabsf(p.z) > 0.001f)) {
                            candEnd = p; hasEnd = true;
                        }
                    }
                    if (!hasEnd && g_offSniperOverwatchPos >= 0) {
                        Vec3 p = *(const Vec3*)((const uint8_t*)sp + g_offSniperOverwatchPos);
                        if (isfinite(p.x) && isfinite(p.y) && isfinite(p.z) &&
                            (fabsf(p.x) > 0.001f || fabsf(p.y) > 0.001f || fabsf(p.z) > 0.001f)) {
                            candEnd = p; hasEnd = true;
                        }
                    }
                }

                if (hasEnd) {
                    float dx = candEnd.x - spOrig.x, dy = candEnd.y - spOrig.y, dz = candEnd.z - spOrig.z;
                    float d  = sqrtf(dx * dx + dy * dy + dz * dz);
                    if (d > 1.0f && d < 2000.0f && prio > bestPrio) {
                        sStart   = spOrig;
                        sDir     = (Vec3){ dx / d, dy / d, dz / d };
                        sDist    = d;
                        lineOk   = true;
                        bestPrio = prio;
                    }
                } else if (bestPrio < 0 && g_offEntityForward >= 0) {
                    Vec3 fwd = *(const Vec3*)((const uint8_t*)sp + g_offEntityForward);
                    float fl = sqrtf(fwd.x * fwd.x + fwd.y * fwd.y + fwd.z * fwd.z);
                    if (fl > 0.001f) {
                        sStart   = spOrig;
                        sDir     = (Vec3){ fwd.x / fl, fwd.y / fl, fwd.z / fl };
                        sDist    = 80.0f;
                        lineOk   = true;
                        bestPrio = 0;
                    }
                }
            }
        }

        if (!lineOk) {
            if (g_lockInit) EnterCriticalSection(&g_tracerLock);
            if (g_hasLastSniper && g_lastSniperDist > 1.0f) {
                lineOk = true;
                sStart = g_lastSniperStart;
                sDir   = g_lastSniperDir;
                sDist  = g_lastSniperDist;
            }
            if (g_lockInit) LeaveCriticalSection(&g_tracerLock);
        }

        if (lineOk) {
            /* Walk along the live 3D sniper laser line to find its visible on-screen span */
            float firstVis = -1.0f, lastVis = -1.0f;
            float marginX = 48.0f, marginY = 48.0f;
            float step = (sDist > 120.0f) ? (sDist / 240.0f) : 0.5f;
            for (float t = 0.0f; t <= sDist; t += step) {
                Vec3 p = { sStart.x + sDir.x * t, sStart.y + sDir.y * t, sStart.z + sDir.z * t };
                Vec2 sc;
                if (project_world_to_screen(gameClient, p, disp, &sc) &&
                    sc.x >= marginX && sc.x <= disp.x - marginX &&
                    sc.y >= marginY && sc.y <= disp.y - marginY) {
                    if (firstVis < 0.0f) firstVis = t;
                    lastVis = t;
                }
            }
            /* Check exact endpoint too in case sDist is not a multiple of step */
            {
                Vec3 pEnd = { sStart.x + sDir.x * sDist, sStart.y + sDir.y * sDist, sStart.z + sDir.z * sDist };
                Vec2 scEnd;
                if (project_world_to_screen(gameClient, pEnd, disp, &scEnd) &&
                    scEnd.x >= marginX && scEnd.x <= disp.x - marginX &&
                    scEnd.y >= marginY && scEnd.y <= disp.y - marginY) {
                    if (firstVis < 0.0f) firstVis = sDist;
                    lastVis = sDist;
                }
            }

            if (firstVis >= 0.0f && (lastVis - firstVis) >= 1.5f) {
                /* Sweet spot: place crosshair SNIPER_OFFMAP_SWEET_SPOT_M (14m) outside the map border
                 * along the exact live laser line (clamped to visible screen span & firing origin),
                 * so tracers fly in naturally from far off-map rather than popping out right beside the map. */
                float tEnd = (sDist - lastVis <= step + 0.25f) ? sDist : lastVis;
                float tAnchor = -1.0f;
                float tEntry = 0.0f;
                if (compute_sniper_map_entry_dist(gameClient, sStart, sDir, sDist, &tEntry)) {
                    tAnchor = tEntry - SNIPER_OFFMAP_SWEET_SPOT_M;
                }

                if (tAnchor < 0.0f) {
                    /* Fallback when sniper starts inside map or map bounds unavailable */
                    tAnchor = tEnd - SNIPER_OFFMAP_SWEET_SPOT_M;
                }
                if (tAnchor < 0.0f) tAnchor = 0.0f;
                if (tAnchor < firstVis) tAnchor = firstVis;
                if (tAnchor > tEnd - 2.5f) {
                    tAnchor = tEnd - 2.5f;
                    if (tAnchor < firstVis) tAnchor = firstVis;
                }

                baseOrigin.x = sStart.x + sDir.x * tAnchor;
                baseOrigin.y = sStart.y + sDir.y * tAnchor;
                baseOrigin.z = sStart.z + sDir.z * tAnchor;
                baseDir      = sDir;
                maxTravel    = clamp_f(tEnd - tAnchor, 2.0f, 55.0f);
                hasPreview   = true;
            }
        }

        if (!hasPreview) {
            void* anchorHuman = NULL;
            void* node = *(void* const*)((const uint8_t*)g_humanListPtr + g_offListHead);
            int guard = 0;
            while (node && guard++ < 512) {
                void* h = *(void* const*)((const uint8_t*)node + g_offListOwner);
                node = *(void* const*)((const uint8_t*)node + g_offListNext);
                if (!h) continue;
                if (g_offEntityHealth >= 0 && *(const float*)((const uint8_t*)h + g_offEntityHealth) <= 0.0f) continue;
                if (!anchorHuman) anchorHuman = h;
                uint32_t hid = (g_offEntityId >= 0) ? *(const uint32_t*)((const uint8_t*)h + g_offEntityId) : 0;
                if (selId && hid == selId) { anchorHuman = h; break; }
            }
            if (anchorHuman && g_offEntityOrigin >= 0) {
                Vec3 pos = *(const Vec3*)((const uint8_t*)anchorHuman + g_offEntityOrigin);
                Vec3 aim = { 1.0f, 0.0f, 0.0f };
                if (g_offHumanAimDir >= 0 && g_offDirInterpCurrent >= 0) {
                    aim = *(const Vec3*)((const uint8_t*)anchorHuman + g_offHumanAimDir + g_offDirInterpCurrent);
                } else if (g_offEntityForward >= 0) {
                    aim = *(const Vec3*)((const uint8_t*)anchorHuman + g_offEntityForward);
                }
                float aLen = hypotf(aim.x, aim.z);
                if (aLen > 0.001f) { aim.x /= aLen; aim.y = 0.0f; aim.z /= aLen; }
                else { aim.x = 1.0f; aim.y = 0.0f; aim.z = 0.0f; }

                baseOrigin.x = pos.x + aim.x * 1.0f;
                baseOrigin.y = pos.y + 1.35f;
                baseOrigin.z = pos.z + aim.z * 1.0f;
                baseDir      = aim;
                maxTravel    = 12.0f;
                hasPreview   = true;
            }
        }
    } else {
        void* bestHuman = NULL;
        void* node = *(void* const*)((const uint8_t*)g_humanListPtr + g_offListHead);
        int guard = 0;
        while (node && guard++ < 512) {
            void* h = *(void* const*)((const uint8_t*)node + g_offListOwner);
            node = *(void* const*)((const uint8_t*)node + g_offListNext);
            if (!h) continue;
            if (g_offEntityHealth >= 0 && *(const float*)((const uint8_t*)h + g_offEntityHealth) <= 0.0f) continue;

            Vec3 tmpO, tmpD;
            const char* wName = NULL;
            if (!compute_human_muzzle(h, &tmpO, &tmpD, &wName, NULL)) continue;

            uint32_t hid = (g_offEntityId >= 0) ? *(const uint32_t*)((const uint8_t*)h + g_offEntityId) : 0;
            if (targetWeapon) {
                if (_stricmp(wName, targetWeapon) != 0) continue;
                bestHuman = h;
                if (selId && hid == selId) break;
            } else {
                if (!bestHuman) bestHuman = h;
                if (selId && hid == selId) { bestHuman = h; break; }
            }
        }
        if (bestHuman && compute_human_muzzle(bestHuman, &baseOrigin, &baseDir, NULL, NULL)) {
            hasPreview = true;
        }
    }

    if (!hasPreview) return;

    Vec3 startW, dirW;
    apply_tracer_offsets(&baseOrigin, &baseDir, &g_editCfg, &startW, &dirW);

    if (!isSniperSupport) {
        maxTravel = trace_impact_distance(&startW, &dirW, 12.0f);
    }
    if (maxTravel < 1.5f) maxTravel = 1.5f;
    float sampleLenM = 3.2f * clamp_f(g_editCfg.length, 0.20f, 3.00f);
    if (!g_optSampleAnim) {
        /* Fixed at muzzle origin for precise offset/angle/size/color tuning */
        float fixedLen = (sampleLenM < maxTravel) ? sampleLenM : maxTravel;
        Vec3 headW = {
            startW.x + dirW.x * fixedLen,
            startW.y + dirW.y * fixedLen,
            startW.z + dirW.z * fixedLen
        };
        draw_ground_parallel_tracer_3d(dl, gameClient, disp, startW, headW, dirW,
                                       g_editCfg.size, g_editCfg.colorR, g_editCfg.colorG, g_editCfg.colorB, 1.0f);
    } else {
        float sampleSpeed = 28.0f * clamp_f(g_editCfg.animSpeed, 0.20f, 3.00f);
        float cycleDist = maxTravel + sampleLenM + 2.0f;
        float cycleSec  = cycleDist / sampleSpeed;
        if (cycleSec < 0.25f) cycleSec = 0.25f;
        float tSec = fmodf((float)(GetTickCount64() % 600000ull) * 0.001f, cycleSec);
        float headDist = tSec * sampleSpeed;
        float tailDist = headDist - sampleLenM;

        if (headDist > maxTravel) headDist = maxTravel;
        if (tailDist < 0.0f) tailDist = 0.0f;

        if (headDist - tailDist > 0.05f && tailDist < maxTravel) {
            float remainFrac = clamp_f((maxTravel - tailDist) / sampleLenM, 0.0f, 1.0f);
            float alpha = clamp_f(remainFrac * 1.25f, 0.0f, 1.0f);
            Vec3 tailW = {
                startW.x + dirW.x * tailDist,
                startW.y + dirW.y * tailDist,
                startW.z + dirW.z * tailDist
            };
            Vec3 headW = {
                startW.x + dirW.x * headDist,
                startW.y + dirW.y * headDist,
                startW.z + dirW.z * headDist
            };
            draw_ground_parallel_tracer_3d(dl, gameClient, disp, tailW, headW, dirW,
                                           g_editCfg.size, g_editCfg.colorR, g_editCfg.colorG, g_editCfg.colorB, alpha);
        }
    }

    /* Subtle anchor crosshair at exact tracer origin */
    Vec2 originS;
    if (g_fnAddLine && project_world_to_screen(gameClient, startW, disp, &originS)) {
        uint32_t cAnchor = rgba_u32(255, 255, 255, 210);
        Vec2 h0 = { originS.x - 6.0f, originS.y }, h1 = { originS.x + 6.0f, originS.y };
        Vec2 v0 = { originS.x, originS.y - 6.0f }, v1 = { originS.x, originS.y + 6.0f };
        g_fnAddLine(dl, &h0, &h1, cAnchor, 1.4f);
        g_fnAddLine(dl, &v0, &v1, cAnchor, 1.4f);
    }
}

/* --- Editor Window Logic --- */

static void add_ui_weapon_unique(const char* name, WeaponCat cat) {
    if (!name || !*name || g_uiWeaponCount >= MAX_UI_WEAPONS) return;
    for (int i = 1; i < g_uiWeaponCount; ++i) {
        if (_stricmp(g_uiWeapons[i], name) == 0) {
            if (g_uiWeaponCats[i] == WCAT_NONE && cat != WCAT_NONE) g_uiWeaponCats[i] = cat;
            return;
        }
    }
    strncpy(g_uiWeapons[g_uiWeaponCount], name, 127);
    g_uiWeapons[g_uiWeaponCount][127] = '\0';
    g_uiWeaponCats[g_uiWeaponCount] = cat;
    g_uiWeaponCount++;
}

static void load_edit_target(int idx) {
    g_uiSelectedIdx = clamp_i(idx, 0, g_uiWeaponCount - 1);
    if (g_uiSelectedIdx == 0) {
        g_editCfg = g_globalCfg;
        g_editCfg.enabled = g_optEnabled;
        g_editIsCustom = false;
    } else {
        int found = find_weapon_cfg_idx(g_uiWeapons[g_uiSelectedIdx]);
        if (found >= 0) {
            g_editCfg = g_weaponCfgs[found].cfg;
            g_editIsCustom = g_weaponCfgs[found].userModified;
            if (!g_editIsCustom && is_category_enabled(g_uiWeaponCats[g_uiSelectedIdx])) {
                g_editCfg.enabled = true;
            }
        } else {
            if (_stricmp(g_uiWeapons[g_uiSelectedIdx], "Sniper Support") == 0) {
                g_editCfg = make_sniper_support_default_cfg();
            } else {
                g_editCfg = g_globalCfg;
                g_editCfg.enabled = is_category_enabled(g_uiWeaponCats[g_uiSelectedIdx]);
            }
            g_editIsCustom = false;
        }
    }
    rgb_to_hsl(g_editCfg.colorR, g_editCfg.colorG, g_editCfg.colorB, &g_editHue, &g_editSat, &g_editLum);
    g_editDirty = false;
}

static WeaponCat classify_preset_cat(const DefaultWeaponPreset* p) {
    if (!p) return WCAT_RIFLE;
    if (str_contains_ci(p->name, "BrowningHP") || p->sizePct == 22) return WCAT_PISTOL;
    if (p->sizePct == 24) return WCAT_SMG;
    if (p->sizePct == 32 && p->everyN == 1) return WCAT_SHOTGUN;
    if (p->sizePct == 42 ||
        (p->sizePct == 34 && p->animSpeedPct == 112) ||
        (p->sizePct == 50 && p->animSpeedPct == 135)) {
        return WCAT_MG;
    }
    if ((p->sizePct == 34 && p->animSpeedPct == 120) ||
        p->sizePct == 40 ||
        (p->sizePct == 50 && p->animSpeedPct == 158)) {
        return WCAT_DMR;
    }
    return WCAT_RIFLE;
}

static bool menu_filter_matches(int filterIdx, WeaponCat cat, bool isCustom) {
    switch (filterIdx) {
        case 0: return true;
        case 1: return cat == WCAT_RIFLE;
        case 2: return cat == WCAT_DMR;
        case 3: return cat == WCAT_MG;
        case 4: return cat == WCAT_SMG;
        case 5: return cat == WCAT_PISTOL;
        case 6: return cat == WCAT_SHOTGUN;
        case 7: return isCustom;
        default: return true;
    }
}

static const char* menu_filter_label(int filterIdx) {
    switch (filterIdx) {
        case 0: return "All Weapons";
        case 1: return "Rifles";
        case 2: return "DMR / Snipers";
        case 3: return "Machine Guns";
        case 4: return "SMGs";
        case 5: return "Pistols";
        case 6: return "Shotguns";
        case 7: return "Customized";
        default: return "All Weapons";
    }
}

static void refresh_ui_weapon_list(bool autoSelectCurrentTrooper) {
    strcpy(g_uiWeapons[0], "[ Global ]");
    g_uiWeaponCats[0] = WCAT_NONE;
    g_uiWeaponCount = 1;

    char selWeaponName[128] = {0};

    if (g_lastInGame) {
        /* In-Mission Mode: ONLY scan weapons currently deployed on the map (in-hand + inventory) + Sniper Support */
        add_ui_weapon_unique("Sniper Support", WCAT_DMR);
        uint32_t selId = get_selected_human_id();
        if (g_humanListPtr && g_offListHead >= 0) {
            void* node = *(void* const*)((const uint8_t*)g_humanListPtr + g_offListHead);
            int guard = 0;
            while (node && guard++ < 512) {
                void* h = *(void* const*)((const uint8_t*)node + g_offListOwner);
                node = *(void* const*)((const uint8_t*)node + g_offListNext);
                if (!h) continue;
                Vec3 tmpO, tmpD;
                const char* wName = NULL;
                WeaponCat wCat = WCAT_NONE;
                if (compute_human_muzzle(h, &tmpO, &tmpD, &wName, &wCat)) {
                    add_ui_weapon_unique(wName, wCat);
                    if (selId && g_offEntityId >= 0 && *(const uint32_t*)((const uint8_t*)h + g_offEntityId) == selId) {
                        strncpy(selWeaponName, wName, 127);
                        selWeaponName[127] = '\0';
                    }
                }
                /* Scan primary (slot 0) and secondary (slot 1) weapon slots only so utilities,
                 * eyewear/NVGs, and breaching tools are never picked up in the in-game list. */
                if (g_offHumanInventory >= 0 && g_offInvEquipment >= 0) {
                    void* const* eqpSlots = (void* const*)((const uint8_t*)h + g_offHumanInventory + g_offInvEquipment);
                    for (int sl = 0; sl < 2; ++sl) {
                        void* eqp = eqpSlots[sl];
                        if (!eqp) continue;
                        WeaponCat invCat = classify_firearm(eqp);
                        if (invCat == WCAT_NONE) continue;
                        const char* invName = get_firearm_name(eqp);
                        if (invName && *invName) {
                            add_ui_weapon_unique(invName, invCat);
                        }
                    }
                }
            }
        }
    } else {
        /* Out-of-Game Menu Mode: browse ALL 1,222 built-in weapons & custom entries by category + faction */
        int sniperIdx = find_weapon_cfg_idx("Sniper Support");
        bool sniperCustom = (sniperIdx >= 0 && g_weaponCfgs[sniperIdx].userModified);
        if (g_menuFactionFilter != 2 && menu_filter_matches(g_menuCatFilter, WCAT_DMR, sniperCustom)) {
            add_ui_weapon_unique("Sniper Support", WCAT_DMR);
        }
        for (int i = 0; i < DEFAULT_WEAPON_PRESET_COUNT; ++i) {
            const DefaultWeaponPreset* p = &kDefaultWeaponPresets[i];
            if (g_menuFactionFilter == 1 && p->isEnemy) continue;
            if (g_menuFactionFilter == 2 && !p->isEnemy) continue;
            WeaponCat cat = classify_preset_cat(p);
            int idx = find_weapon_cfg_idx(p->name);
            bool isCustom = (idx >= 0 && g_weaponCfgs[idx].userModified);
            if (menu_filter_matches(g_menuCatFilter, cat, isCustom)) {
                add_ui_weapon_unique(p->name, cat);
            }
        }
        /* Include any extra user-customized modded weapons not in kDefaultWeaponPresets */
        for (int i = 0; i < g_weaponCfgCount; ++i) {
            if (g_weaponCfgs[i].userModified &&
                (g_menuCatFilter == 0 || g_menuCatFilter == 7) &&
                g_menuFactionFilter == 0) {
                add_ui_weapon_unique(g_weaponCfgs[i].weaponName, WCAT_NONE);
            }
        }
    }

    int targetIdx = 0;
    if (autoSelectCurrentTrooper && selWeaponName[0]) {
        for (int i = 1; i < g_uiWeaponCount; ++i) {
            if (_stricmp(g_uiWeapons[i], selWeaponName) == 0) { targetIdx = i; break; }
        }
    } else if (!g_lastInGame && g_uiWeaponCount > 1) {
        targetIdx = 1;
    }
    load_edit_target(targetIdx);
}

static void open_editor_window(void) {
    if (!g_fnGetFgList || !g_fnAddRectFilled || !g_fnAddRectFilledMulti) return;
    refresh_ui_weapon_list(true);
    g_activeDrag = 0;
    g_prevLmb = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    g_prevEsc = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
    g_winOpen = true;
}

static void commit_edit_and_save(bool closeAfter) {
    clamp_cfg(&g_editCfg);
    if (g_uiSelectedIdx == 0) {
        g_optEnabled = g_editCfg.enabled;
        g_globalCfg = g_editCfg;
        snprintf(g_statusMsg, sizeof(g_statusMsg), "Saved [Global] settings");
    } else {
        set_weapon_cfg(g_uiWeapons[g_uiSelectedIdx], &g_editCfg);
        g_editIsCustom = true;
        snprintf(g_statusMsg, sizeof(g_statusMsg), "Saved: %s", g_uiWeapons[g_uiSelectedIdx]);
    }
    save_settings();
    g_editDirty = false;
    g_statusUntilMs = GetTickCount64() + 2500ull;
    if (closeAfter) {
        g_winOpen = false;
        g_activeDrag = 0;
    }
}

/* --- Drawing Primitives for Movable Editor Window --- */

static void draw_rect_filled_r(void* dl, float x0, float y0, float x1, float y1, uint32_t col, float rounding) {
    Vec2 p0 = { x0, y0 }, p1 = { x1, y1 };
    g_fnAddRectFilled(dl, &p0, &p1, col, rounding, 0);
}

static void draw_rect_r(void* dl, float x0, float y0, float x1, float y1, uint32_t col, float rounding, float thick) {
    if (!g_fnAddRect) return;
    Vec2 p0 = { x0, y0 }, p1 = { x1, y1 };
    g_fnAddRect(dl, &p0, &p1, col, rounding, 0, thick);
}

static void draw_rect_filled(void* dl, float x0, float y0, float x1, float y1, uint32_t col) {
    draw_rect_filled_r(dl, x0, y0, x1, y1, col, 3.0f);
}

static void draw_rect(void* dl, float x0, float y0, float x1, float y1, uint32_t col, float thick) {
    draw_rect_r(dl, x0, y0, x1, y1, col, 3.0f, thick);
}

static void draw_text(void* dl, float x, float y, uint32_t col, const char* txt) {
    if (!g_fnAddText4 || !txt) return;
    Vec2 p = { x, y };
    g_fnAddText4(dl, &p, col, txt, NULL);
}

static bool hit_rect(float mx, float my, float x0, float y0, float x1, float y1) {
    return mx >= x0 && mx <= x1 && my >= y0 && my <= y1;
}

static bool draw_checkbox(void* dl, float x, float y, float hitW, const char* label, bool* val,
                          bool markCustomOnToggle, float mx, float my, bool lmbPressed) {
    float box = 15.0f;
    bool hov = hit_rect(mx, my, x, y - 2.0f, x + hitW, y + box + 2.0f);
    draw_rect_filled_r(dl, x, y, x + box, y + box,
                       *val ? rgba_u32(65, 195, 125, 255) : rgba_u32(42, 48, 56, 255), 3.0f);
    draw_rect_r(dl, x, y, x + box, y + box,
                hov ? rgba_u32(220, 245, 230, 255) : rgba_u32(120, 132, 145, 220), 3.0f, 1.0f);
    if (*val) {
        draw_rect_filled_r(dl, x + 3.5f, y + 3.5f, x + box - 3.5f, y + box - 3.5f,
                           rgba_u32(240, 255, 245, 255), 1.5f);
    }
    draw_text(dl, x + box + 8.0f, y,
              hov ? rgba_u32(255, 255, 255, 255) : rgba_u32(220, 228, 236, 255), label);

    if (lmbPressed && hov) {
        *val = !(*val);
        if (markCustomOnToggle) {
            g_editDirty = true;
            if (g_uiSelectedIdx > 0) g_editIsCustom = true;
        }
        return true;
    }
    return false;
}

static bool draw_slider_float(void* dl, int dragId, float x, float y, float w,
                              const char* label, const char* valTxt,
                              float* val, float minV, float maxV,
                              float mx, float my, bool lmbPressed) {
    float barX = x + 150.0f, barW = w - 150.0f - 68.0f, barH = 12.0f;
    float sy = y + 3.0f;
    bool hov = hit_rect(mx, my, barX - 4.0f, sy - 4.0f, barX + barW + 4.0f, sy + barH + 4.0f);
    draw_text(dl, x, y + 1.0f, rgba_u32(215, 224, 232, 255), label);

    float t = clamp_f((*val - minV) / (maxV - minV), 0.0f, 1.0f);
    draw_rect_filled_r(dl, barX, sy + 2.0f, barX + barW, sy + barH - 2.0f, rgba_u32(36, 42, 50, 255), 3.0f);
    draw_rect_filled_r(dl, barX, sy + 2.0f, barX + barW * t, sy + barH - 2.0f, rgba_u32(72, 198, 132, 255), 3.0f);
    float knobX = barX + barW * t;
    draw_rect_filled_r(dl, knobX - 4.5f, sy, knobX + 4.5f, sy + barH,
                       (g_activeDrag == dragId || hov) ? rgba_u32(245, 255, 248, 255) : rgba_u32(195, 215, 225, 255), 2.0f);

    draw_text(dl, barX + barW + 8.0f, y + 1.0f, rgba_u32(160, 240, 195, 255), valTxt);

    if (lmbPressed && hov) {
        g_activeDrag = dragId;
    }
    if (g_activeDrag == dragId) {
        float nt = clamp_f((mx - barX) / barW, 0.0f, 1.0f);
        float nv = minV + nt * (maxV - minV);
        if (fabsf(nv - *val) > 0.0001f) {
            *val = nv;
            g_editDirty = true;
            if (g_uiSelectedIdx > 0) g_editIsCustom = true;
            return true;
        }
    }
    return false;
}

static void render_editor_window(void* dl) {
    if (!g_winOpen || !dl || !g_fnAddRectFilled || !g_fnAddRectFilledMulti) return;

    Vec2 disp = get_display_size();
    const float winW = 430.0f;
    const float winH = g_lastInGame ? 618.0f : 680.0f;
    if (!g_winPosInit) {
        g_winX = 60.0f;
        g_winY = (disp.y - winH) * 0.5f;
        if (g_winY < 30.0f) g_winY = 30.0f;
        g_winPosInit = true;
    }

    POINT pt;
    GetCursorPos(&pt);
    HWND hwnd = GetForegroundWindow();
    if (hwnd) ScreenToClient(hwnd, &pt);
    float mx = (float)pt.x, my = (float)pt.y;

    bool lmb = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    bool lmbPressed = lmb && !g_prevLmb;
    bool esc = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
    bool escPressed = esc && !g_prevEsc;
    g_prevLmb = lmb;
    g_prevEsc = esc;
    if (!lmb) g_activeDrag = 0;

    if (g_capturingKey) {
        if (escPressed) {
            g_capturingKey = false;
            snprintf(g_statusMsg, sizeof(g_statusMsg), "Hotkey capture cancelled");
            g_statusUntilMs = GetTickCount64() + 1800ull;
        } else {
            for (int vk = 0x08; vk <= 0xDF; ++vk) {
                if (vk == VK_LBUTTON || vk == VK_RBUTTON || vk == VK_MBUTTON ||
                    vk == VK_XBUTTON1 || vk == VK_XBUTTON2 || vk == VK_ESCAPE ||
                    vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT ||
                    vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL ||
                    vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU ||
                    vk == VK_LWIN || vk == VK_RWIN) {
                    continue;
                }
                if ((GetAsyncKeyState(vk) & 0x8000) != 0) {
                    if (vk == VK_BACK || vk == VK_DELETE) {
                        g_optToggleKey = 0;
                        snprintf(g_statusMsg, sizeof(g_statusMsg), "Toggle hotkey cleared (None)");
                    } else {
                        g_optToggleKey = vk;
                        char kn[16];
                        vk_to_name(vk, kn, sizeof(kn));
                        snprintf(g_statusMsg, sizeof(g_statusMsg), "Toggle hotkey set to %s", kn);
                    }
                    g_capturingKey = false;
                    g_prevHotkey = true;
                    g_statusUntilMs = GetTickCount64() + 2200ull;
                    save_settings();
                    break;
                }
            }
        }
    } else if (escPressed) {
        g_winOpen = false;
        g_activeDrag = 0;
        return;
    }

    /* Title bar drag, [Key: F8] hotkey button & top-right [X] close button */
    float titleH = 30.0f;
    float closeX0 = g_winX + winW - 28.0f, closeY0 = g_winY + 4.0f;
    float closeX1 = g_winX + winW - 6.0f,  closeY1 = g_winY + 26.0f;
    float keyW    = 88.0f;
    float keyX0   = closeX0 - keyW - 6.0f, keyY0 = g_winY + 4.0f;
    float keyX1   = closeX0 - 6.0f,        keyY1 = g_winY + 26.0f;

    if (lmbPressed) {
        if (hit_rect(mx, my, closeX0, closeY0, closeX1, closeY1)) {
            g_winOpen = false;
            g_activeDrag = 0;
            g_capturingKey = false;
            return;
        } else if (hit_rect(mx, my, keyX0, keyY0, keyX1, keyY1)) {
            g_capturingKey = !g_capturingKey;
        } else if (hit_rect(mx, my, g_winX, g_winY, keyX0 - 4.0f, g_winY + titleH)) {
            g_activeDrag = 1;
            g_dragOffX = mx - g_winX;
            g_dragOffY = my - g_winY;
        }
    }
    if (g_activeDrag == 1) {
        g_winX = clamp_f(mx - g_dragOffX, 4.0f, disp.x - winW - 4.0f);
        g_winY = clamp_f(my - g_dragOffY, 4.0f, disp.y - winH - 4.0f);
    }

    float x = g_winX, y = g_winY;

    /* Window frame + title bar (Helmet IR tactical emerald-slate theme) */
    draw_rect_filled_r(dl, x, y, x + winW, y + winH, rgba_u32(16, 20, 26, 238), 6.0f);
    draw_rect_filled_r(dl, x, y, x + winW, y + titleH, rgba_u32(28, 38, 46, 250), 6.0f);
    draw_rect_r(dl, x, y, x + winW, y + winH, rgba_u32(82, 185, 130, 210), 6.0f, 1.5f);
    draw_text(dl, x + 12.0f, y + 7.0f, rgba_u32(190, 255, 215, 255), "TRACER CUSTOMIZATION  EDITOR");

    /* Title-bar customizable hotkey button */
    bool hoverKey = hit_rect(mx, my, keyX0, keyY0, keyX1, keyY1);
    uint32_t keyBg = g_capturingKey ? rgba_u32(55, 140, 95, 255)
                                    : (hoverKey ? rgba_u32(58, 72, 86, 255) : rgba_u32(38, 46, 56, 245));
    draw_rect_filled_r(dl, keyX0, keyY0, keyX1, keyY1, keyBg, 3.0f);
    draw_rect_r(dl, keyX0, keyY0, keyX1, keyY1, g_capturingKey ? rgba_u32(190, 255, 215, 255) : rgba_u32(115, 130, 145, 180), 3.0f, 1.0f);
    char keyLbl[32];
    if (g_capturingKey) {
        snprintf(keyLbl, sizeof(keyLbl), "Press Key...");
    } else {
        char kn[16];
        vk_to_name(g_optToggleKey, kn, sizeof(kn));
        snprintf(keyLbl, sizeof(keyLbl), "Key: %s", kn);
    }
    draw_text(dl, keyX0 + 7.0f, keyY0 + 3.0f, rgba_u32(238, 244, 248, 255), keyLbl);

    /* Top-right X button */
    bool hoverX = hit_rect(mx, my, closeX0, closeY0, closeX1, closeY1);
    draw_rect_filled_r(dl, closeX0, closeY0, closeX1, closeY1, hoverX ? rgba_u32(185, 55, 55, 255) : rgba_u32(120, 42, 42, 230), 3.0f);
    draw_rect_r(dl, closeX0, closeY0, closeX1, closeY1, rgba_u32(115, 130, 145, 180), 3.0f, 1.0f);
    draw_text(dl, closeX0 + 7.0f, closeY0 + 3.0f, rgba_u32(238, 244, 248, 255), "X");

    float pad = 14.0f;
    float innerW = winW - pad * 2.0f;
    float cy = y + titleH + 10.0f;

    /* Out-of-Game Menu Mode: Category filter bar for browsing all 1,222 weapons */
    if (!g_lastInGame) {
        float cPrevX = x + pad, cNextX = x + winW - pad - 24.0f;
        bool hCPrev = hit_rect(mx, my, cPrevX, cy, cPrevX + 24.0f, cy + 24.0f);
        bool hCNext = hit_rect(mx, my, cNextX, cy, cNextX + 24.0f, cy + 24.0f);
        draw_rect_filled(dl, cPrevX, cy, cPrevX + 24.0f, cy + 24.0f, hCPrev ? rgba_u32(58, 72, 86, 255) : rgba_u32(38, 46, 56, 255));
        draw_rect(dl, cPrevX, cy, cPrevX + 24.0f, cy + 24.0f, rgba_u32(115, 130, 145, 180), 1.0f);
        draw_text(dl, cPrevX + 8.0f, cy + 4.0f, rgba_u32(238, 244, 248, 255), "<");

        draw_rect_filled(dl, cPrevX + 28.0f, cy, cNextX - 4.0f, cy + 24.0f, rgba_u32(24, 30, 38, 245));
        draw_rect(dl, cPrevX + 28.0f, cy, cNextX - 4.0f, cy + 24.0f, rgba_u32(75, 130, 105, 180), 1.0f);
        char catLbl[96];
        int catWeaponTotal = (g_uiWeaponCount > 1) ? (g_uiWeaponCount - 1) : 0;
        snprintf(catLbl, sizeof(catLbl), "Category: %s (%d)  [Shift+Click: +/-10]",
                 menu_filter_label(g_menuCatFilter), catWeaponTotal);
        draw_text(dl, cPrevX + 36.0f, cy + 4.0f, rgba_u32(150, 220, 185, 255), catLbl);

        draw_rect_filled(dl, cNextX, cy, cNextX + 24.0f, cy + 24.0f, hCNext ? rgba_u32(58, 72, 86, 255) : rgba_u32(38, 46, 56, 255));
        draw_rect(dl, cNextX, cy, cNextX + 24.0f, cy + 24.0f, rgba_u32(115, 130, 145, 180), 1.0f);
        draw_text(dl, cNextX + 8.0f, cy + 4.0f, rgba_u32(238, 244, 248, 255), ">");

        if (lmbPressed) {
            if (hCPrev) {
                g_menuCatFilter = (g_menuCatFilter + 7) % 8;
                refresh_ui_weapon_list(false);
            } else if (hCNext) {
                g_menuCatFilter = (g_menuCatFilter + 1) % 8;
                refresh_ui_weapon_list(false);
            }
        }
        cy += 30.0f;

        /* Sub-filter bar under Category: [ All ]  [ Friendly ]  [ Enemies ] */
        static const char* const kFactionLabels[3] = { "All", "Friendly", "Enemies" };
        float fGap = 8.0f;
        float fBtnW = (innerW - fGap * 2.0f) / 3.0f;
        for (int fi = 0; fi < 3; ++fi) {
            float fx = x + pad + (float)fi * (fBtnW + fGap);
            bool active = (g_menuFactionFilter == fi);
            bool hov = hit_rect(mx, my, fx, cy, fx + fBtnW, cy + 22.0f);
            uint32_t bg = active
                ? ((fi == 2) ? rgba_u32(125, 48, 48, 255) : rgba_u32(55, 140, 95, 255))
                : (hov ? rgba_u32(58, 72, 86, 255) : rgba_u32(34, 40, 48, 235));
            uint32_t bd = active ? rgba_u32(160, 240, 195, 220) : rgba_u32(115, 130, 145, 180);
            uint32_t tc = active ? rgba_u32(245, 255, 248, 255) : rgba_u32(215, 224, 232, 255);
            draw_rect_filled(dl, fx, cy, fx + fBtnW, cy + 22.0f, bg);
            draw_rect(dl, fx, cy, fx + fBtnW, cy + 22.0f, bd, 1.0f);
            float txOff = (fi == 0) ? 48.0f : 32.0f;
            draw_text(dl, fx + txOff, cy + 3.0f, tc, kFactionLabels[fi]);
            if (lmbPressed && hov) {
                if (g_menuFactionFilter != fi) {
                    g_menuFactionFilter = fi;
                    refresh_ui_weapon_list(false);
                }
            }
        }
        cy += 30.0f;
    }

    /* Weapon selector bar: [<] Weapon Name [>]  +  [Use Global] */
    float btnPrevX = x + pad, btnNextX = x + pad + 240.0f;
    bool hWPrev = hit_rect(mx, my, btnPrevX, cy, btnPrevX + 24.0f, cy + 24.0f);
    bool hWNext = hit_rect(mx, my, btnNextX, cy, btnNextX + 24.0f, cy + 24.0f);
    draw_rect_filled(dl, btnPrevX, cy, btnPrevX + 24.0f, cy + 24.0f, hWPrev ? rgba_u32(58, 72, 86, 255) : rgba_u32(38, 46, 56, 255));
    draw_rect(dl, btnPrevX, cy, btnPrevX + 24.0f, cy + 24.0f, rgba_u32(115, 130, 145, 180), 1.0f);
    draw_text(dl, btnPrevX + 8.0f, cy + 4.0f, rgba_u32(238, 244, 248, 255), "<");

    draw_rect_filled(dl, btnPrevX + 28.0f, cy, btnNextX - 4.0f, cy + 24.0f, rgba_u32(24, 30, 38, 245));
    draw_rect(dl, btnPrevX + 28.0f, cy, btnNextX - 4.0f, cy + 24.0f, rgba_u32(75, 130, 105, 180), 1.0f);
    char wLabelBuf[160];
    if (g_uiSelectedIdx == 0) {
        snprintf(wLabelBuf, sizeof(wLabelBuf), "[ Global ]");
    } else if (!g_lastInGame) {
        snprintf(wLabelBuf, sizeof(wLabelBuf), "%s (%d/%d)",
                 g_uiWeapons[g_uiSelectedIdx], g_uiSelectedIdx, g_uiWeaponCount - 1);
    } else {
        snprintf(wLabelBuf, sizeof(wLabelBuf), "%s", g_uiWeapons[g_uiSelectedIdx]);
    }
    draw_text(dl, btnPrevX + 34.0f, cy + 4.0f, rgba_u32(190, 255, 215, 255), wLabelBuf);

    draw_rect_filled(dl, btnNextX, cy, btnNextX + 24.0f, cy + 24.0f, hWNext ? rgba_u32(58, 72, 86, 255) : rgba_u32(38, 46, 56, 255));
    draw_rect(dl, btnNextX, cy, btnNextX + 24.0f, cy + 24.0f, rgba_u32(115, 130, 145, 180), 1.0f);
    draw_text(dl, btnNextX + 8.0f, cy + 4.0f, rgba_u32(238, 244, 248, 255), ">");

    float clrX = btnNextX + 32.0f, clrW = (x + winW - pad) - clrX;
    bool canClear = (g_uiSelectedIdx > 0 && (g_editIsCustom || find_weapon_cfg_idx(g_uiWeapons[g_uiSelectedIdx]) >= 0));
    bool hClr = hit_rect(mx, my, clrX, cy, clrX + clrW, cy + 24.0f);
    draw_rect_filled(dl, clrX, cy, clrX + clrW, cy + 24.0f,
                     canClear ? (hClr ? rgba_u32(150, 62, 62, 255) : rgba_u32(115, 48, 48, 255)) : rgba_u32(32, 37, 45, 200));
    draw_rect(dl, clrX, cy, clrX + clrW, cy + 24.0f, rgba_u32(115, 130, 145, 180), 1.0f);
    draw_text(dl, clrX + 14.0f, cy + 4.0f, canClear ? rgba_u32(245, 232, 232, 255) : rgba_u32(130, 142, 155, 255), "Use Global");

    if (lmbPressed) {
        int step = ((GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0) ? 10 : 1;
        if (hit_rect(mx, my, btnPrevX, cy, btnPrevX + 24.0f, cy + 24.0f) && g_uiWeaponCount > 1) {
            int nextIdx = (g_uiSelectedIdx - (step % g_uiWeaponCount) + g_uiWeaponCount) % g_uiWeaponCount;
            load_edit_target(nextIdx);
        } else if (hit_rect(mx, my, btnNextX, cy, btnNextX + 24.0f, cy + 24.0f) && g_uiWeaponCount > 1) {
            int nextIdx = (g_uiSelectedIdx + step) % g_uiWeaponCount;
            load_edit_target(nextIdx);
        } else if (canClear && hit_rect(mx, my, clrX, cy, clrX + clrW, cy + 24.0f)) {
            remove_weapon_cfg(g_uiWeapons[g_uiSelectedIdx]);
            save_settings();
            load_edit_target(g_uiSelectedIdx);
            snprintf(g_statusMsg, sizeof(g_statusMsg), "Reverted to Global");
            g_statusUntilMs = GetTickCount64() + 2000ull;
        }
    }

    /* Per-weapon / Global Enable checkbox + Sample Animation toggle on Row 1 */
    cy += 32.0f;
    const char* enableLabel = (g_uiSelectedIdx == 0) ? "Master Enable" : "Enable This Weapon";
    draw_checkbox(dl, x + pad, cy, 210.0f, enableLabel, &g_editCfg.enabled, true, mx, my, lmbPressed);
    if (draw_checkbox(dl, x + pad + 225.0f, cy, 170.0f, "Sample Anim", &g_optSampleAnim, false, mx, my, lmbPressed)) {
        write_ini_int_sec(L"General", L"sample_anim", g_optSampleAnim ? 1 : 0);
    }

    /* Row 2: Per-weapon / Global Distort Wave (native trail) opt-in/out */
    cy += 24.0f;
    const char* waveLabel = (g_uiSelectedIdx == 0) ? "Global Distort Wave Default" : "Distort Wave / Native Trail";
    draw_checkbox(dl, x + pad, cy, 260.0f, waveLabel, &g_editCfg.nativeWave, true, mx, my, lmbPressed);

    /* 8 Sliders: 3D Offset (L/R, Fwd/Back, Up/Down), Angle, Interval, Size, Length, Anim Speed */
    cy += 26.0f;
    char vbuf[32];

    snprintf(vbuf, sizeof(vbuf), "%+.1f cm", g_editCfg.offsetSideCm);
    draw_slider_float(dl, 10, x + pad, cy, innerW, "Offset L / R", vbuf, &g_editCfg.offsetSideCm, -30.0f, 30.0f, mx, my, lmbPressed);
    cy += 24.0f;

    snprintf(vbuf, sizeof(vbuf), "%+.1f cm", g_editCfg.offsetFwdCm);
    draw_slider_float(dl, 11, x + pad, cy, innerW, "Offset Fwd / Back", vbuf, &g_editCfg.offsetFwdCm, -60.0f, 60.0f, mx, my, lmbPressed);
    cy += 24.0f;

    snprintf(vbuf, sizeof(vbuf), "%+.1f cm", g_editCfg.offsetUpCm);
    draw_slider_float(dl, 12, x + pad, cy, innerW, "Offset Up / Down", vbuf, &g_editCfg.offsetUpCm, -40.0f, 40.0f, mx, my, lmbPressed);
    cy += 24.0f;

    snprintf(vbuf, sizeof(vbuf), "%+.1f deg", g_editCfg.offsetAngleDeg);
    draw_slider_float(dl, 13, x + pad, cy, innerW, "Angle (Yaw)", vbuf, &g_editCfg.offsetAngleDeg, -20.0f, 20.0f, mx, my, lmbPressed);
    cy += 24.0f;

    float everyNF = (float)g_editCfg.everyN;
    snprintf(vbuf, sizeof(vbuf), "Every %d", g_editCfg.everyN);
    if (draw_slider_float(dl, 14, x + pad, cy, innerW, "Interval (N Shots)", vbuf, &everyNF, 1.0f, 15.0f, mx, my, lmbPressed)) {
        g_editCfg.everyN = clamp_i((int)lroundf(everyNF), 1, 15);
    }
    cy += 24.0f;

    snprintf(vbuf, sizeof(vbuf), "%.2fx", g_editCfg.size);
    draw_slider_float(dl, 15, x + pad, cy, innerW, "Tracer Size", vbuf, &g_editCfg.size, 0.15f, 3.00f, mx, my, lmbPressed);
    cy += 24.0f;

    snprintf(vbuf, sizeof(vbuf), "%.2fx", g_editCfg.length);
    draw_slider_float(dl, 16, x + pad, cy, innerW, "Tracer Length", vbuf, &g_editCfg.length, 0.20f, 3.00f, mx, my, lmbPressed);
    cy += 24.0f;

    snprintf(vbuf, sizeof(vbuf), "%.2fx", g_editCfg.animSpeed);
    draw_slider_float(dl, 17, x + pad, cy, innerW, "Anim Speed", vbuf, &g_editCfg.animSpeed, 0.20f, 3.00f, mx, my, lmbPressed);
    cy += 24.0f;

    snprintf(vbuf, sizeof(vbuf), "%.2fx", g_editCfg.waveWidth);
    draw_slider_float(dl, 18, x + pad, cy, innerW, "Distort Wave Width", vbuf, &g_editCfg.waveWidth, 0.20f, 8.00f, mx, my, lmbPressed);
    cy += 28.0f;

    /* Embedded RGB Color Picker (Spectrum + Luminance Bar + Presets) */
    float sx = x + pad, sy = cy, sw = innerW - 40.0f, sh = 108.0f;
    const int segs = 12;
    for (int i = 0; i < segs; ++i) {
        float h0 = (float)i / (float)segs;
        float h1 = (float)(i + 1) / (float)segs;
        int r0, g0, b0, r1, g1, b1;
        hsl_to_rgb(h0, 1.0f, 0.5f, &r0, &g0, &b0);
        hsl_to_rgb(h1, 1.0f, 0.5f, &r1, &g1, &b1);
        Vec2 p0 = { sx + sw * h0, sy }, p1 = { sx + sw * h1, sy + sh };
        g_fnAddRectFilledMulti(dl, &p0, &p1,
                               rgba_u32(r0, g0, b0, 255), rgba_u32(r1, g1, b1, 255),
                               rgba_u32(128, 128, 128, 255), rgba_u32(128, 128, 128, 255));
    }
    draw_rect(dl, sx, sy, sx + sw, sy + sh, rgba_u32(160, 170, 185, 255), 1.0f);

    float lx = sx + sw + 12.0f, ly = sy, lw = 28.0f, lh = sh;
    int mr, mg, mb;
    hsl_to_rgb(g_editHue, g_editSat, 0.5f, &mr, &mg, &mb);
    Vec2 lp0 = { lx, ly }, lpMid = { lx + lw, ly + lh * 0.5f };
    Vec2 lpMid0 = { lx, ly + lh * 0.5f }, lp1 = { lx + lw, ly + lh };
    g_fnAddRectFilledMulti(dl, &lp0, &lpMid,
                           rgba_u32(255, 255, 255, 255), rgba_u32(255, 255, 255, 255),
                           rgba_u32(mr, mg, mb, 255), rgba_u32(mr, mg, mb, 255));
    g_fnAddRectFilledMulti(dl, &lpMid0, &lp1,
                           rgba_u32(mr, mg, mb, 255), rgba_u32(mr, mg, mb, 255),
                           rgba_u32(0, 0, 0, 255), rgba_u32(0, 0, 0, 255));
    draw_rect(dl, lx, ly, lx + lw, ly + lh, rgba_u32(160, 170, 185, 255), 1.0f);

    if (lmbPressed) {
        if (hit_rect(mx, my, sx, sy, sx + sw, sy + sh)) g_activeDrag = 20;
        else if (hit_rect(mx, my, lx, ly, lx + lw, ly + lh)) g_activeDrag = 21;
    }
    if (g_activeDrag == 20) {
        g_editHue = clamp_f((mx - sx) / sw, 0.0f, 1.0f);
        g_editSat = clamp_f(1.0f - (my - sy) / sh, 0.0f, 1.0f);
        hsl_to_rgb(g_editHue, g_editSat, g_editLum, &g_editCfg.colorR, &g_editCfg.colorG, &g_editCfg.colorB);
        g_editDirty = true;
        if (g_uiSelectedIdx > 0) g_editIsCustom = true;
    } else if (g_activeDrag == 21) {
        g_editLum = clamp_f(1.0f - (my - ly) / lh, 0.05f, 0.98f);
        hsl_to_rgb(g_editHue, g_editSat, g_editLum, &g_editCfg.colorR, &g_editCfg.colorG, &g_editCfg.colorB);
        g_editDirty = true;
        if (g_uiSelectedIdx > 0) g_editIsCustom = true;
    }

    float curX = sx + g_editHue * sw, curY = sy + (1.0f - g_editSat) * sh;
    draw_rect(dl, curX - 4.0f, curY - 4.0f, curX + 4.0f, curY + 4.0f, rgba_u32(255, 255, 255, 255), 1.5f);
    float lumY = ly + (1.0f - g_editLum) * lh;
    draw_rect(dl, lx - 2.0f, lumY - 2.0f, lx + lw + 2.0f, lumY + 2.0f, rgba_u32(255, 255, 255, 255), 1.5f);

    /* Presets + Swatch + RGB readout */
    float py = sy + sh + 10.0f;
    static const struct { int r, g, b; } kPresets[6] = {
        { 255, 210,  75 },
        { 255,  60,  45 },
        {  80, 255,  95 },
        { 255, 130,  35 },
        { 245, 248, 255 },
        {  70, 175, 255 },
    };
    for (int i = 0; i < 6; ++i) {
        float bx = sx + i * 36.0f;
        draw_rect_filled(dl, bx, py, bx + 30.0f, py + 22.0f, rgba_u32(kPresets[i].r, kPresets[i].g, kPresets[i].b, 255));
        draw_rect(dl, bx, py, bx + 30.0f, py + 22.0f, rgba_u32(30, 30, 35, 255), 1.0f);
        if (lmbPressed && hit_rect(mx, my, bx, py, bx + 30.0f, py + 22.0f)) {
            g_editCfg.colorR = kPresets[i].r;
            g_editCfg.colorG = kPresets[i].g;
            g_editCfg.colorB = kPresets[i].b;
            rgb_to_hsl(g_editCfg.colorR, g_editCfg.colorG, g_editCfg.colorB, &g_editHue, &g_editSat, &g_editLum);
            g_editDirty = true;
            if (g_uiSelectedIdx > 0) g_editIsCustom = true;
        }
    }
    float swX = sx + 224.0f;
    draw_rect_filled(dl, swX, py, swX + 34.0f, py + 22.0f, rgba_u32(g_editCfg.colorR, g_editCfg.colorG, g_editCfg.colorB, 255));
    draw_rect(dl, swX, py, swX + 34.0f, py + 22.0f, rgba_u32(220, 225, 235, 255), 1.0f);
    char rgbTxt[48];
    snprintf(rgbTxt, sizeof(rgbTxt), "#%02X%02X%02X (%d,%d,%d)",
             g_editCfg.colorR, g_editCfg.colorG, g_editCfg.colorB,
             g_editCfg.colorR, g_editCfg.colorG, g_editCfg.colorB);
    draw_text(dl, swX + 42.0f, py + 4.0f, rgba_u32(160, 240, 195, 255), rgbTxt);

    uint64_t nowMs = GetTickCount64();
    if (g_statusMsg[0] && nowMs < g_statusUntilMs) {
        draw_text(dl, x + pad, y + winH - 54.0f, rgba_u32(160, 240, 195, 255), g_statusMsg);
    }

    /* Bottom-left: [Save] and [Save & Close]  |  Bottom-right: [Reset] */
    float btnY = y + winH - 36.0f;
    float saveX = x + pad, saveW = 76.0f;
    float scX   = saveX + saveW + 8.0f, scW = 112.0f;
    float rstX  = x + winW - pad - 76.0f, rstW = 76.0f;

    bool hSave = hit_rect(mx, my, saveX, btnY, saveX + saveW, btnY + 26.0f);
    bool hSc   = hit_rect(mx, my, scX,   btnY, scX + scW,     btnY + 26.0f);
    bool hRst  = hit_rect(mx, my, rstX,  btnY, rstX + rstW,   btnY + 26.0f);

    draw_rect_filled(dl, saveX, btnY, saveX + saveW, btnY + 26.0f, hSave ? rgba_u32(62, 145, 102, 255) : rgba_u32(45, 110, 78, 255));
    draw_rect(dl, saveX, btnY, saveX + saveW, btnY + 26.0f, rgba_u32(115, 130, 145, 180), 1.0f);
    draw_text(dl, saveX + 22.0f, btnY + 5.0f, rgba_u32(238, 244, 248, 255), "Save");

    draw_rect_filled(dl, scX, btnY, scX + scW, btnY + 26.0f, hSc ? rgba_u32(72, 168, 118, 255) : rgba_u32(55, 140, 95, 255));
    draw_rect(dl, scX, btnY, scX + scW, btnY + 26.0f, rgba_u32(115, 130, 145, 180), 1.0f);
    draw_text(dl, scX + 14.0f, btnY + 5.0f, rgba_u32(238, 244, 248, 255), "Save & Close");

    draw_rect_filled(dl, rstX, btnY, rstX + rstW, btnY + 26.0f, hRst ? rgba_u32(160, 58, 58, 255) : rgba_u32(115, 45, 45, 255));
    draw_rect(dl, rstX, btnY, rstX + rstW, btnY + 26.0f, rgba_u32(115, 130, 145, 180), 1.0f);
    draw_text(dl, rstX + 19.0f, btnY + 5.0f, rgba_u32(238, 244, 248, 255), "Reset");

    if (lmbPressed) {
        if (hit_rect(mx, my, saveX, btnY, saveX + saveW, btnY + 26.0f)) {
            commit_edit_and_save(false);
        } else if (hit_rect(mx, my, scX, btnY, scX + scW, btnY + 26.0f)) {
            commit_edit_and_save(true);
        } else if (hit_rect(mx, my, rstX, btnY, rstX + rstW, btnY + 26.0f)) {
            if (g_uiSelectedIdx == 0) {
                g_editCfg = make_default_cfg();
                g_editCfg.enabled = true;
                g_editCfg.nativeWave = false;
                g_optEnabled = true;
                g_globalCfg = g_editCfg;
                g_globalCfg.enabled = false;
                g_editIsCustom = false;
                save_settings();
                snprintf(g_statusMsg, sizeof(g_statusMsg), "Reset [Global] to defaults");
            } else {
                const char* wn = g_uiWeapons[g_uiSelectedIdx];
                TracerConfig builtinDef;
                if (_stricmp(wn, "Sniper Support") == 0) {
                    remove_weapon_cfg(wn);
                    g_editCfg = make_sniper_support_default_cfg();
                    g_editIsCustom = false;
                    save_settings();
                    snprintf(g_statusMsg, sizeof(g_statusMsg), "Reset Sniper Support to default");
                } else if (find_builtin_weapon_default(wn, &builtinDef)) {
                    set_weapon_cfg_ex(wn, &builtinDef, false);
                    g_editCfg = builtinDef;
                    g_editIsCustom = false;
                    save_settings();
                    snprintf(g_statusMsg, sizeof(g_statusMsg), "Reset %s to built-in default", wn);
                } else {
                    remove_weapon_cfg(wn);
                    g_editCfg = g_globalCfg;
                    g_editCfg.enabled = is_category_enabled(g_uiWeaponCats[g_uiSelectedIdx]);
                    g_editCfg.waveWidth = default_wave_width_for_cat(g_uiWeaponCats[g_uiSelectedIdx], wn);
                    g_editIsCustom = false;
                    save_settings();
                    snprintf(g_statusMsg, sizeof(g_statusMsg), "Reset %s to Global default", wn);
                }
            }
            rgb_to_hsl(g_editCfg.colorR, g_editCfg.colorG, g_editCfg.colorB, &g_editHue, &g_editSat, &g_editLum);
            g_editDirty = false;
            g_statusUntilMs = GetTickCount64() + 2200ull;
        }
    }
}

/* --- Callbacks & Events --- */

static void on_opt_changed(const DK2ML_Option* opt, void* user) {
    (void)opt; (void)user;
    save_settings();
}

static void on_open_editor_opt(const DK2ML_Option* opt, void* user) {
    (void)opt; (void)user;
    open_editor_window();
}

static void on_esc_menu_button(void* item, float x, float y, void* user) {
    (void)item; (void)x; (void)y; (void)user;
    if (g_winOpen) {
        g_winOpen = false;
        g_activeDrag = 0;
    } else {
        open_editor_window();
    }
}

static void on_frame(const DK2ML_Event* ev, void* user) {
    (void)user;
    if (!g_fnGetFgList) return;

    if (!g_capturingKey && g_optToggleKey > 0 && g_optToggleKey < 255) {
        bool down = (GetAsyncKeyState(g_optToggleKey) & 0x8000) != 0;
        if (down && !g_prevHotkey) {
            if (g_winOpen) { g_winOpen = false; g_activeDrag = 0; g_capturingKey = false; }
            else open_editor_window();
        }
        g_prevHotkey = down;
    }

    void* fgDl = g_fnGetFgList();
    if (!fgDl) return;
    /* Draw world-space tracers on BackgroundDrawList (behind all ImGui UI windows) when available,
     * while keeping the floating Editor Window on ForegroundDrawList so UI never overlaps awkwardly. */
    void* worldDl = get_background_draw_list(fgDl);

    bool inGame = (ev && ev->gameClient && (g_stateRunning < 0 || ev->newState == (int)g_stateRunning));
    if (inGame != g_lastInGame) {
        g_lastInGame = inGame;
        if (g_winOpen) {
            refresh_ui_weapon_list(inGame);
        }
    }
    if (inGame) {
        if (g_winOpen) {
            /* Live barrel tracking only runs while the Editor Window is open for sample preview */
            refresh_client_muzzle_cache();
        } else if (g_pendingMuzzleMeasure.active) {
            /* One-shot fallback measurement for a newly detected weapon without SetTracersTransform */
            measure_pending_weapon_muzzle_once();
        }
    }
    if (g_optEnabled && inGame) {
        render_active_tracers(worldDl, ev->gameClient);
    }
    if (g_winOpen) {
        if (inGame) {
            render_live_sample_preview(worldDl, ev->gameClient);
        }
        render_editor_window(fgDl);
    }
}

static void on_map_loaded(const DK2ML_Event* ev, void* user) {
    (void)ev; (void)user;
    g_winOpen = false;
    g_activeDrag = 0;
    g_capturingKey = false;
    if (g_lockInit) EnterCriticalSection(&g_tracerLock);
    g_shotStateCount = 0;
    g_shotStateNext  = 0;
    memset(g_tracers, 0, sizeof(g_tracers));
    g_tracerNext = 0;
    memset(g_psTmplCache, 0, sizeof(g_psTmplCache));
    g_psTmplNext = 0;
    memset(g_psWaveWidthCache, 0, sizeof(g_psWaveWidthCache));
    g_psWaveWidthNext = 0;
    memset(g_recentShots, 0, sizeof(g_recentShots));
    g_pendingMuzzleMeasure.active = 0;
    g_recentShotNext = 0;
    g_hasLastSniper  = false;
    if (g_lockInit) LeaveCriticalSection(&g_tracerLock);
}

/* --- Init --- */

static bool install_hook(void* target, DK2ML_PreFn pre, DK2ML_PostFn post, const char* label) {
    if (g_api->CreateSafeHook(target, pre, post, NULL) != DK2ML_OK) {
        g_api->Log("CreateSafeHook failed for %s", label);
        return false;
    }
    if (g_api->EnableHook(target) != DK2ML_OK) {
        g_api->Log("EnableHook failed for %s", label);
        return false;
    }
    return true;
}

DK2ML_EXPORT int DK2ML_PluginInit(const DK2ML_API* api, const DK2ML_PluginInfo* info) {
    (void)info;
    if (!api || api->apiVersion < 2) return 1;
    g_api = api;

    InitializeCriticalSection(&g_tracerLock);
    g_lockInit = true;

    const wchar_t* cfgDir = api->GetConfigDir();
    if (cfgDir && cfgDir[0] != L'\0') {
        size_t len = wcslen(cfgDir);
        const wchar_t* sep = (len > 0 && (cfgDir[len - 1] == L'\\' || cfgDir[len - 1] == L'/')) ? L"" : L"\\";
        _snwprintf(g_iniPath, 4095, L"%ls%lssettings.ini", cfgDir, sep);
        g_iniPath[4095] = L'\0';
        load_settings();
    }

    g_ppGameServer       = (void**)api->ResolveSymbol("g_pGameServer");
    g_ppGameInput        = (void**)api->ResolveSymbol("g_pGameInput");
    g_ppObjectLib        = (void**)api->ResolveSymbol("g_pObjectLibrary");
    g_ppRenderer         = (void**)api->ResolveSymbol("g_pRenderer");
    g_humanListPtr       = api->ResolveSymbol("?typeList@Human_Server@@2V?$LinkedList@VHuman_Server@@@@A");
    g_clientHumanListPtr = api->ResolveSymbol("?typeList@Human_Client@@2V?$LinkedList@VHuman_Client@@@@A");
    g_sniperPosListPtr   = api->ResolveSymbol("?typeList@SniperPosition_Client@@2V?$LinkedList@VSniperPosition_Client@@@@A");
    g_fnFirearmFire      = api->ResolveSymbol("Firearm::Fire");
    g_fnFirearmReload    = api->ResolveSymbol("Firearm::Reload");
    g_fnRaycastMulti     = api->ResolveSymbol("CollisionWorld::RaycastMultipleHitsBounded");
    g_fnSetTracersTr     = api->ResolveSymbol("ParticleSystem::SetTracersTransform");
    g_fnCreateParts      = api->ResolveSymbol("GameRenderer::CreateParticles");
    g_fnCalcPartMats     = api->ResolveSymbol("ParticleEmitter::CalcParticleMatrices");
    g_fnRaycastClosest   = (FnRaycastClosest)api->ResolveSymbol("?RaycastClosestHit@CollisionWorld@@QEBA_NAEBUsRaycastParams@1@AEAUsRaycastResult@1@@Z");
    g_fnGetSelectedHuman = (FnGetSelectedHuman)api->ResolveSymbol("?GetSelectedHuman@GameInput@@QEBAPEBVHuman_Client@@XZ");
    g_fnGetMuzzlePoint   = (FnGetFirearmMuzzlePoint)api->ResolveSymbol("?GetFirearmMuzzlePoint@Human_Client@@QEBA?AVVector3@@XZ");
    g_fnGetParticleTmpl  = (FnGetParticleTemplate)api->ResolveSymbol("?GetParticleTemplate@ObjectLibrary@@QEAAPEAUParticleSystem_Template@@PEBD@Z");

    g_offGameCommonColWorld = api->GetFieldOffset("GameCommon", "m_pCollisionWorld");
    g_offGameCommonMap      = api->GetFieldOffset("GameCommon", "m_pMap");
    g_offMapWidthMeters     = api->GetFieldOffset("Map", "m_widthMeters");
    g_offMapHeightMeters    = api->GetFieldOffset("Map", "m_heightMeters");
    g_offGameClientCamera   = api->GetFieldOffset("GameClient", "m_camera");
    g_offGameClientViewport = api->GetFieldOffset("GameClient", "m_viewport");
    g_offRendererCamera     = api->GetFieldOffset("GameRenderer", "m_camera");
    g_offCameraMatView      = api->GetFieldOffset("Camera", "m_matView");
    g_offCameraMatProj      = api->GetFieldOffset("Camera", "m_matProjection");
    g_offListHead           = api->GetFieldOffset("LinkedList<Human_Server>", "head");
    g_offListNext           = api->GetFieldOffset("LinkedList<Human_Server>", "next");
    g_offListOwner          = api->GetFieldOffset("LinkedList<Human_Server>", "owner");
    g_offClientListHead     = api->GetFieldOffset("LinkedList<Human_Client>", "head");
    g_offClientListNext     = api->GetFieldOffset("LinkedList<Human_Client>", "next");
    g_offClientListOwner    = api->GetFieldOffset("LinkedList<Human_Client>", "owner");
    g_offSniperListHead     = api->GetFieldOffset("LinkedList<SniperPosition_Client>", "head");
    g_offSniperListNext     = api->GetFieldOffset("LinkedList<SniperPosition_Client>", "next");
    g_offSniperListOwner    = api->GetFieldOffset("LinkedList<SniperPosition_Client>", "owner");
    g_offSniperFiringPos    = api->GetFieldOffset("SniperPosition_Client", "m_firingPosition");
    g_offSniperShotPos      = api->GetFieldOffset("SniperPosition_Client", "m_shotPosition");
    g_offSniperTargetPos    = api->GetFieldOffset("SniperPosition_Client", "m_targetPosition");
    if (g_offSniperTargetPos < 0) g_offSniperTargetPos = api->GetFieldOffset("SniperPosition_Client", "m_targetOrigin");
    if (g_offSniperTargetPos < 0) g_offSniperTargetPos = api->GetFieldOffset("SniperPosition_Client", "m_target");
    g_offSniperOverwatchPos = api->GetFieldOffset("SniperPosition_Client", "m_overwatchPosition");
    g_offSniperCurTarget    = api->GetFieldOffset("SniperPosition_Client", "m_currentTarget");
    g_offSniperOnOverwatch  = api->GetFieldOffset("SniperPosition_Client", "m_isOnOverwatch");
    g_offSniperManualAim    = api->GetFieldOffset("SniperPosition_Client", "m_isAimingManually");
    g_offEntityId           = api->GetFieldOffset("Entity_Common", "m_id");
    g_offEntityHealth       = api->GetFieldOffset("Entity_Common", "m_health");
    g_offEntityOrigin       = api->GetFieldOffset("Entity_Common", "m_origin");
    g_offEntityForward      = api->GetFieldOffset("Entity_Common", "m_forward");
    g_offHumanMoveFlags     = api->GetFieldOffset("Human_Server", "m_moveFlags");
    g_offHumanType          = api->GetFieldOffset("Human_Server", "m_humanType");
    g_offHumanAimDir        = api->GetFieldOffset("Human_Server", "m_aimDirection");
    g_offHumanInventory     = api->GetFieldOffset("Human_Server", "m_inventory");
    g_offInvEquipment       = api->GetFieldOffset("Inventory_Server", "m_equipment");
    g_offHumanEquipped      = api->GetFieldOffset("Human_Server", "m_pEquippedItem");
    g_offDirInterpCurrent   = api->GetFieldOffset("DirectionInterpolator", "current");
    g_offEqpTemplate        = api->GetFieldOffset("Equipment", "m_pTemplate");
    g_offEqpOwnerId         = api->GetFieldOffset("Equipment", "m_ownerId");
    g_offEqpQuantity        = api->GetFieldOffset("Equipment", "m_quantity");
    g_offEqpTmplType        = api->GetFieldOffset("Equipment_Template", "type");
    g_offEqpTmplName        = api->GetFieldOffset("Equipment_Template", "name");
    g_offEqpTmplCategory    = api->GetFieldOffset("Equipment_Template", "category");
    g_offFirearmMagBullets  = api->GetFieldOffset("Firearm", "m_magSizeBullets");
    g_offFirearmMuzzleDist  = api->GetFieldOffset("Firearm", "m_muzzleDistance");
    g_offHashedStrPtr       = api->GetFieldOffset("HashedString", "m_pString");
    g_offRayParamsOrigin    = api->GetFieldOffset("CollisionWorld::sRaycastParams", "origin");
    g_offRayParamsDir       = api->GetFieldOffset("CollisionWorld::sRaycastParams", "unitDir");
    g_offRayParamsDist      = api->GetFieldOffset("CollisionWorld::sRaycastParams", "distance");
    g_offRayParamsFlags     = api->GetFieldOffset("CollisionWorld::sRaycastParams", "flags");
    g_offRayParamsIgnore    = api->GetFieldOffset("CollisionWorld::sRaycastParams", "ignoreEntity");
    g_offRayResultDist      = api->GetFieldOffset("CollisionWorld::sRaycastResult", "distance");
    g_offRayResultBlocking  = api->GetFieldOffset("CollisionWorld::sRaycastResult", "bBlocking");
    g_rayResultSize         = api->GetTypeSize("CollisionWorld::sRaycastResult");
    g_offRendererPartsPool  = api->GetFieldOffset("GameRenderer", "m_particlesPool");
    g_offPsTemplate         = api->GetFieldOffset("ParticleSystem", "tpl");
    g_offPsGeneration       = api->GetFieldOffset("ParticleSystem", "generation");
    g_offPsTmplName         = api->GetFieldOffset("ParticleSystem_Template", "name");
    if (g_offPsTmplName < 0) g_offPsTmplName = api->GetFieldOffset("ParticleSystem_Template", "m_name");
    if (g_offPsTmplName < 0) g_offPsTmplName = api->GetFieldOffset("ParticleSystem_Template", "m_strName");
    g_offEmitterTpl         = api->GetFieldOffset("ParticleEmitter", "tpl");
    g_offEmitterSystem      = api->GetFieldOffset("ParticleEmitter", "pSystem");
    g_offEmitterTplSizeMin  = api->GetFieldOffset("ParticleEmitter_Template", "sizeMin");

    api->GetEnumValue("eEquipmentType", "EQP_FIREARM", &g_eqpTypeFirearm);
    api->GetEnumValue("eHumanType", "HUMAN_BADGUY", &g_humanTypeBadGuy);
    api->GetEnumValue("Human_Server::eMoveFlags", "MOVE_CROUCHED", &g_moveFlagCrouched);
    api->GetEnumValue("GameClient::eCGameState", "CGAMESTATE_RUNNING", &g_stateRunning);

    g_fnGetFgList          = (FnGetFgDrawList)api->ResolveSymbol("?GetForegroundDrawList@ImGui@@YAPEAUImDrawList@@XZ");
    g_fnAddLine            = (FnAddLine)api->ResolveSymbol("?AddLine@ImDrawList@@QEAAXAEBUImVec2@@0IM@Z");
    g_fnAddConvexPoly      = (FnAddConvexPolyFilled)api->ResolveSymbol("?AddConvexPolyFilled@ImDrawList@@QEAAXPEBUImVec2@@HI@Z");
    g_fnAddRectFilled      = (FnAddRectFilled)api->ResolveSymbol("?AddRectFilled@ImDrawList@@QEAAXAEBUImVec2@@0IMH@Z");
    g_fnAddRectFilledMulti = (FnAddRectFilledMulti)api->ResolveSymbol("?AddRectFilledMultiColor@ImDrawList@@QEAAXAEBUImVec2@@0IIII@Z");
    g_fnAddRect            = (FnAddRect)api->ResolveSymbol("?AddRect@ImDrawList@@QEAAXAEBUImVec2@@0IMHM@Z");
    g_fnAddText4           = (FnAddText4)api->ResolveSymbol("?AddText@ImDrawList@@QEAAXAEBUImVec2@@IPEBD1@Z");
    g_ppImGuiContext       = (void**)api->ResolveSymbol("GImGui");
    g_offImGuiIo           = api->GetFieldOffset("ImGuiContext", "IO");
    g_offImGuiDisplaySize  = api->GetFieldOffset("ImGuiIO", "DisplaySize");
    g_offImGuiViewports    = api->GetFieldOffset("ImGuiContext", "Viewports");
    g_offVpDrawLists       = api->GetFieldOffset("ImGuiViewportP", "DrawLists");

    if (!g_fnFirearmFire || !g_fnGetFgList || (!g_fnAddConvexPoly && !g_fnAddLine) ||
        g_offGameClientCamera < 0 || g_offCameraMatView < 0 || g_offCameraMatProj < 0) {
        api->Log("initialization aborted: missing required Firearm/Camera/ImGui symbols");
        return 1;
    }

    if (!install_hook(g_fnFirearmFire, hook_firearm_fire_pre, hook_firearm_fire_post, "Firearm::Fire")) return 1;
    if (g_fnFirearmReload) {
        install_hook(g_fnFirearmReload, hook_firearm_reload_pre, NULL, "Firearm::Reload");
    }
    if (g_fnSetTracersTr) {
        install_hook(g_fnSetTracersTr, hook_set_tracers_transform_pre, NULL, "ParticleSystem::SetTracersTransform");
    }
    if (g_fnCalcPartMats && g_offEmitterSystem >= 0 && g_offEmitterTpl >= 0 && g_offEmitterTplSizeMin >= 0) {
        install_hook(g_fnCalcPartMats, hook_calc_particle_matrices_pre, hook_calc_particle_matrices_post, "ParticleEmitter::CalcParticleMatrices");
    }
    if (g_fnCreateParts && g_offRendererPartsPool >= 0) {
        install_hook(g_fnCreateParts, hook_create_particles_pre, hook_create_particles_post, "GameRenderer::CreateParticles");
    }
    if (g_fnRaycastMulti && g_rayResultSize > 0 && g_offRayParamsOrigin >= 0 && g_offRayParamsDir >= 0 &&
        g_offRayParamsDist >= 0 && g_offRayResultDist >= 0 && g_offRayResultBlocking >= 0) {
        install_hook(g_fnRaycastMulti, hook_raycast_pre, hook_raycast_post, "CollisionWorld::RaycastMultipleHitsBounded");
    }

    api->Subscribe(DK2ML_EVENT_FRAME, on_frame, NULL);
    api->Subscribe(DK2ML_EVENT_MAP_LOADED, on_map_loaded, NULL);

    if (api->structSize >= offsetof(DK2ML_API, AddMenuButton) + sizeof(api->AddMenuButton) && api->AddMenuButton) {
        DK2ML_MenuButton btn = {
            .structSize = sizeof(DK2ML_MenuButton),
            .tooltip = "Open Tracer Customization Editor",
            .icon = "data/textures/gui/tracer_custom_normal.dds",
            .iconHover = "data/textures/gui/tracer_custom_hover.dds",
            .label = NULL,
            .onClick = on_esc_menu_button,
            .user = NULL,
        };
        api->AddMenuButton(&btn);
    }

    DK2ML_Option opts[] = {
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_BOOL,
            .label = "Enable Tracer Customization",
            .tooltip = "Master switch for Tracer Customization.",
            .value = &g_optEnabled,
            .onChange = on_opt_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_BOOL,
            .label = "Sniper Support 3D Tracer",
            .tooltip = "Render Tracer Customization's 3D glowing tracer on Sniper Support shots (customizable under 'Sniper Support' in Editor).",
            .value = &g_optSniperSupportTracer,
            .onChange = on_opt_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_BOOL,
            .label = "Per-Weapon Distort Wave Filter (NBT Mode)",
            .tooltip = "When Distort Wave is loaded after NBT, controls Distort Wave per weapon via the Editor checkbox (default: Sniper Support ON, others OFF).",
            .value = &g_optKeepSniperWaveOnly,
            .onChange = on_opt_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_BOOL,
            .label = "Wall Penetration Tracer Tracking",
            .tooltip = "Extends tracer distance through penetrated walls/cover when used with ballistics mods (e.g. FBI HRT Ballistics).",
            .value = &g_optWallPenTrack,
            .onChange = on_opt_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_BOOL,
            .label = "Ricochet 3D Tracers",
            .tooltip = "Renders a matching 3D glowing bounce tracer when a tracer round ricochets (works with FHB even with ricochet_tracer=0).",
            .value = &g_optRicochetTracers,
            .onChange = on_opt_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_KEY,
            .label = "Editor Window Toggle Hotkey",
            .tooltip = "Hotkey to open/close the movable Tracer Editor window in-mission (default F8).",
            .value = &g_optToggleKey,
            .onChange = on_opt_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_BUTTON,
            .label = "Open Tracer Editor Window",
            .tooltip = "Opens the movable editor window for Global & per-weapon settings, live animated preview, and RGB color picker.",
            .onChange = on_open_editor_opt,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_HEADER,
            .label = "Weapon Category Opt-In (All Default OFF)",
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_BOOL,
            .label = "Enable LMG / HMG / GPMG",
            .tooltip = "Enable tracers by default for Light, Medium, and Heavy Machine Guns (default OFF).",
            .value = &g_optCatMg,
            .onChange = on_opt_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_BOOL,
            .label = "Enable Assault Rifles / Carbines",
            .tooltip = "Enable tracers by default for Assault Rifles and Carbines (default OFF).",
            .value = &g_optCatRifle,
            .onChange = on_opt_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_BOOL,
            .label = "Enable DMR / Sniper Rifles",
            .tooltip = "Enable tracers by default for Designated Marksman & Sniper Rifles (default OFF).",
            .value = &g_optCatDmr,
            .onChange = on_opt_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_BOOL,
            .label = "Enable SMGs",
            .tooltip = "Enable tracers by default for Submachine Guns (default OFF).",
            .value = &g_optCatSmg,
            .onChange = on_opt_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_BOOL,
            .label = "Enable Pistols",
            .tooltip = "Enable tracers by default for Pistols / Sidearms (default OFF).",
            .value = &g_optCatPistol,
            .onChange = on_opt_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_BOOL,
            .label = "Enable Shotguns",
            .tooltip = "Enable tracers by default for Shotguns (default OFF).",
            .value = &g_optCatShotgun,
            .onChange = on_opt_changed,
        },
    };
    for (size_t i = 0; i < sizeof(opts) / sizeof(opts[0]); ++i) {
        api->AddOption(&opts[i]);
    }

    api->Log("%s %s ready (enabled=%d, rayMulti=%d, raySz=%d, sniperList=%d, sniperTgtOff=%d, customWeapons=%d)",
             MOD_NAME, MOD_VERSION, g_optEnabled ? 1 : 0,
             g_fnRaycastMulti ? 1 : 0, g_rayResultSize,
             g_sniperPosListPtr ? 1 : 0, g_offSniperTargetPos,
             g_weaponCfgCount);
    return 0;
}

DK2ML_EXPORT void DK2ML_PluginShutdown(void) {
    if (g_lockInit) {
        DeleteCriticalSection(&g_tracerLock);
        g_lockInit = false;
    }
}

/*
 * direct_weapon_control.c
 *
 * Standalone Door Kickers 2 native mod (dk2ml API v3) providing direct manual
 * aim and trigger control while the mission clock is running:
 *
 *   1. Hold Right-Click Aim + Tap/Hold Left-Click Fire (all troopers):
 *      While holding Right-Click to steer a friendly unit's aim (vanilla
 *      GameInput::Captured_RClickDrag), tap Left-Click for a single shot or
 *      hold Left-Click for continuous fire at the weapon's real cyclic fire rate.
 *      LMB selection/path-drag/LookAt-cycling are cleanly suppressed while firing.
 *
 *   2. Direct-Aim Toggle Keybind (virtual Right-Click hold on selected unit):
 *      Press the configurable keybind (default F, customizable in Modloader menu)
 *      to lock manual mouse aiming onto the selected friendly trooper without
 *      holding Right-Click. Aim freely with the mouse and tap/hold Left-Click to
 *      shoot (works both standing still and moving along a path). Press the key
 *      again or Esc to exit; pausing yields LMB back to normal planning.
 *
 *   3. Mounted DShK Tilt-Slider Direct Fire (LMB drag + RMB tap/hold fire):
 *      While holding Left-Click on a mounted DShK's vanilla white tilt-arc arrow
 *      (#waypoint_camera_slider) to sweep the barrel left/right, tap or hold
 *      Right-Click to fire 12.7mm rounds straight down the barrel without
 *      opening the radial menu or interrupting the slider drag.
 *
 *   4. Selectable Aim Modes (Modloader settings):
 *      - "Aim at Cursor (Free Fire)": fires immediately toward the mouse cursor
 *        (works at walls/cover/blind corners) while swinging muzzle onto target.
 *      - "Wait for Muzzle Alignment": waits until the trooper finishes turning
 *        and fires strictly along their actual muzzle/aim vector.
 *
 * Fully compatible with Wall Penetrating, Stray Rounds, Euphoria Ragdolls,
 * Rake5000 QOL/Gameplay Tweaks, and era's UI Enhancements (uses native
 * Human_Server::CmdFirearmShoot -> Firearm::Fire).
 * Zero stock XML overrides; zero hardcoded addresses/offsets/sizes/enums (R1/R2).
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "dk2ml/dk2ml.h"

#define MOD_NAME "Direct Weapon Control"
#define MOD_VERSION "1.0.0"
#define MOD_AUTHOR "Local"
#define MOD_GAME_VERSION 115u

DK2ML_PLUGIN_MANIFEST(DK2ML_API_VERSION, MOD_NAME, MOD_VERSION, MOD_AUTHOR, "", MOD_GAME_VERSION);

#define ENTITY_POOL_CAP 12000u
#define FIREARM_SHOOT_BUF_MAX 64u
#define ARC_MARGIN_DEG 1.5f
#define PI_F 3.14159265358979323846f
#define MUZZLE_ALIGN_DOT_MIN 0.965f /* ~15 deg tolerance in Wait-for-Muzzle mode */
#define EMPTY_CLICK_COOLDOWN_MS 350u

#define AIM_MODE_FREE_CURSOR 0
#define AIM_MODE_WAIT_MUZZLE 1

typedef struct Vec2 {
    float x;
    float y;
} Vec2;

typedef struct Vec3 {
    float x;
    float y;
    float z;
} Vec3;

typedef struct Vec4 {
    float x;
    float y;
    float z;
    float w;
} Vec4;

#define IM_COL32(r, g, b, a) \
    (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(g) << 8) | ((uint32_t)(r)))

/* Function pointer types matching x64 Microsoft ABI */
typedef void* (*FnGetType)(const void* self);
typedef bool (*FnIsAnyMenuOpened)(void* gameGui);
typedef bool (*FnIsPaused)(void* gameClient, uint32_t ownerMask);
typedef bool (*FnServerIsGamePaused)(const void* gameServer);
typedef bool (*FnWillRenderPauseEffect)(void* renderer);
typedef void* (*FnGetSelectedHuman)(void* gameInput);
typedef void (*FnConvertScreenToMapCoords)(void* gameClient, Vec3* outMapPos, float screenX, float screenY);
typedef void (*FnCmdAimLookDir)(void* humanServer, const Vec3* dir);
typedef bool (*FnCmdFirearmShoot)(void* humanServer, const void* shootParams);
typedef void (*FnCmdFirearmReadyAim)(void* humanServer);
typedef void (*FnFirearmReadyAim)(void* firearm);
typedef bool (*FnFirearmFire)(void* firearm, const Vec3* shootOrigin, const Vec3* direction, float targetDist, float targetRadius, const void* shootParams);
typedef bool (*FnFirearmIsEmpty)(const void* firearm);
typedef bool (*FnFirearmIsMagazineFull)(const void* firearm);
typedef void (*FnFirearmReload)(void* firearm, void* pAnimSet);
typedef void (*FnCmdQueueCrouch)(void* humanServer, bool crouch);
typedef void (*FnDeleteActionWaypoint)(void* humanServer, void* actionWpServer);
typedef void* (*FnTryFindQueuedCommand)(void* humanServer, int cmdType);
typedef void* (*FnCreateQueueCommand)(void* humanServer, int cmdType, void* pCallback, void* pInterrupted);
typedef void (*FnNetSendChatMessage)(void* gameClient, const char* msg);
typedef bool (*FnCanLocalClientControl)(const void* humanClient);

/* ImGui / ImDrawList function pointer types (verified from DoorKickers2.exe x64 ABI) */
typedef bool (*FnImGuiBegin)(const char* name, bool* pOpen, int flags);
typedef void (*FnImGuiEnd)(void);
typedef void (*FnDrawPushClipRect)(void* dl, Vec2 clipMin, Vec2 clipMax, bool intersect);
typedef void (*FnDrawPopClipRect)(void* dl);
typedef void (*FnDrawAddConvexPolyFilled)(void* dl, const Vec2* points, int numPoints, uint32_t col);
typedef void (*FnDrawAddPolyline)(void* dl, const Vec2* points, int numPoints, uint32_t col, int flags, float thickness);
typedef void (*FnDrawAddCircle)(void* dl, const Vec2* center, float radius, uint32_t col, int numSegments, float thickness);
typedef void (*FnDrawAddCircleFilled)(void* dl, const Vec2* center, float radius, uint32_t col, int numSegments);
typedef void (*FnDrawAddLine)(void* dl, const Vec2* p1, const Vec2* p2, uint32_t col, float thickness);

/* Loader API and runtime options */
static const DK2ML_API* g_api = NULL;
static wchar_t g_iniPath[4096] = {0};

static bool g_optEnabled = true;
static int g_optToggleKey = 0x46; /* VK 'F' */
static int g_optToggleModifier = 0; /* 0=None, 1=Ctrl, 2=Shift, 3=Alt, 4=Ctrl+Shift, 5=Ctrl+Alt, 6=Shift+Alt, 7=Ctrl+Shift+Alt */
static int g_optAimMode = AIM_MODE_FREE_CURSOR;
static bool g_optDshkSliderFire = true;
static bool g_optDshkSuppressToggle = true;
static int g_optDshkDblClickMs = 350;      /* 150..800 ms double-click interval */
static int g_optDshkBurstRounds = 5;       /* 0=Continuous, 1..20 rounds per burst */
static int g_optDshkBurstPauseMs = 500;    /* 100..2000 ms pause between bursts */
static bool g_optAutoReload = true;
static bool g_optShowIndicator = true;
static bool g_optDisableAiAutoAim = true;

/* Tactical Reload on the Move options (default R, supports Ctrl/Shift/Alt combos) */
static bool g_optTacticalReload = true;
static int g_optReloadKey = 0x52; /* VK 'R' */
static int g_optReloadModifier = 0; /* 0..7 matching g_modifierChoices */

/* Crouch Key options (default C, supports Ctrl/Shift/Alt combos) */
static bool g_optCrouchKeyEnabled = true;
static int g_optCrouchKey = 0x43; /* VK 'C' */
static int g_optCrouchModifier = 0; /* 0..7 matching g_modifierChoices */

static const char* const g_aimModeChoices[] = {
    "Aim at Cursor (Free Fire)",
    "Wait for Muzzle Alignment"
};

static const char* const g_modifierChoices[] = {
    "None",
    "Ctrl",
    "Shift",
    "Alt",
    "Ctrl+Shift",
    "Ctrl+Alt",
    "Shift+Alt",
    "Ctrl+Shift+Alt"
};
#define MODIFIER_CHOICE_COUNT 8

/* Resolved game globals */
static void** g_ppGameClient = NULL;
static void** g_ppGameServer = NULL;
static void** g_ppGameInput = NULL;
static void** g_ppGameGUI = NULL;
static void** g_ppGameRenderer = NULL;
static void** g_ppSelectedHuman = NULL;
static void** g_ppHumanClientType = NULL;
static void** g_ppHumanServerType = NULL;
static void** g_ppActionWpClientType = NULL;
static void** g_ppMountedServerType = NULL;

static uint32_t* g_pButtonsDown = NULL;
static uint32_t* g_pButtonsJustDown = NULL;
static Vec2* g_pCursorPos = NULL;

/* Resolved hook targets & helpers */
static void* g_fnGameInputUpdate = NULL;
static void* g_fnCapturedRClickDrag = NULL;
static void* g_fnButton1Down = NULL;
static void* g_fnButton1Click = NULL;
static void* g_fnButton1Drag = NULL;
static void* g_fnButton2Down = NULL;
static void* g_fnButton2Click = NULL;
static void* g_fnButton2Drag = NULL;
static void* g_fnSliderOnCursorDown = NULL;
static void* g_fnSliderOnCursorUp = NULL;
static void* g_fnHumanServerUpdate = NULL;
static void* g_fnBrainPlayerThink = NULL;
static void* g_fnNetProcessCommand = NULL;

static FnNetSendChatMessage g_fnNetSendChatMessage = NULL;
static FnCanLocalClientControl g_fnCanLocalClientControl = NULL;

static FnIsAnyMenuOpened g_fnIsAnyMenuOpened = NULL;
static FnIsPaused g_fnIsPaused = NULL;
static FnServerIsGamePaused g_fnServerIsGamePaused = NULL;
static FnWillRenderPauseEffect g_fnWillRenderPauseEffect = NULL;
static FnGetSelectedHuman g_fnGetSelectedHuman = NULL;
static FnConvertScreenToMapCoords g_fnConvertScreenToMap = NULL;
static FnCmdAimLookDir g_fnCmdLookInDirection = NULL;
static FnCmdAimLookDir g_fnCmdAimInDirection = NULL;
static FnCmdFirearmShoot g_fnCmdFirearmShoot = NULL;
static FnCmdFirearmReadyAim g_fnCmdFirearmReadyAim = NULL;
static FnFirearmReadyAim g_fnFirearmReadyAim = NULL;
static FnFirearmFire g_fnFirearmFire = NULL;
static FnFirearmIsEmpty g_fnFirearmIsEmpty = NULL;
static FnFirearmIsMagazineFull g_fnFirearmIsMagazineFull = NULL;
static FnFirearmReload g_fnFirearmReload = NULL;
static FnCmdQueueCrouch g_fnCmdQueueCrouch = NULL;
static FnDeleteActionWaypoint g_fnDeleteActionWaypoint = NULL;
static FnTryFindQueuedCommand g_fnTryFindQueuedCommand = NULL;
static FnCreateQueueCommand g_fnCreateQueueCommand = NULL;
static void* g_fnProcessCmdFirearmReload = NULL;

/* Resolved ImGui / Camera HUD overlay bindings (graceful if absent) */
static bool g_hudAvailable = false;
static void** g_ppImGuiContext = NULL;
static FnImGuiBegin g_fnImGuiBegin = NULL;
static FnImGuiEnd g_fnImGuiEnd = NULL;
static FnDrawPushClipRect g_fnDrawPushClipRect = NULL;
static FnDrawPopClipRect g_fnDrawPopClipRect = NULL;
static FnDrawAddConvexPolyFilled g_fnDrawAddConvexPolyFilled = NULL;
static FnDrawAddPolyline g_fnDrawAddPolyline = NULL;
static FnDrawAddCircle g_fnDrawAddCircle = NULL;
static FnDrawAddCircleFilled g_fnDrawAddCircleFilled = NULL;
static FnDrawAddLine g_fnDrawAddLine = NULL;

static int32_t g_offGameClientCamera = -1;
static int32_t g_offCameraMatView = -1;
static int32_t g_offCameraMatProj = -1;
static int32_t g_offImGuiCtxIO = -1;
static int32_t g_offImGuiCtxCurrentWin = -1;
static int32_t g_offImGuiIODisplaySize = -1;
static int32_t g_offImGuiWinDrawList = -1;
static int32_t g_imguiOverlayFlags = 0;
static int32_t g_imguiDrawFlagsClosed = 1;

/* Resolved type sizes */
static uint32_t g_szFirearmShoot = 0;
static uint32_t g_szChatMsg = 0;
static uint32_t g_szServerClient = 0;

/* Resolved field offsets */
static int32_t g_offEntityPool = -1;
static int32_t g_offEntityId = -1;
static int32_t g_offEntityOrigin = -1;
static int32_t g_offEntityUp = -1;
static int32_t g_offEntityHealth = -1;

static int32_t g_offGameClientState = -1;
static int32_t g_offGameClientServer = -1;
static int32_t g_offGameClientChatMsgs = -1;
static int32_t g_offGameClientNumChatMsgs = -1;
static int32_t g_offGcServerState = -1;
static int32_t g_offGcServerClientIndex = -1;
static int32_t g_offChatMsgTxt = -1;
static int32_t g_offGameServerClients = -1;
static int32_t g_offServerClientState = -1;
static int32_t g_offGameServerFrameDT = -1;

static int32_t g_offGameInputState = -1;
static int32_t g_offGameInputSelectedId = -1;

static int32_t g_offHumanClientOwnerMask = -1;
static int32_t g_offHumanClientMountedId = -1;
static int32_t g_offHumanClientControlable = -1;

static int32_t g_offActionWpClientAction = -1;
static int32_t g_offActionWpClientSlider = -1;
static int32_t g_offActionType = -1;
static int32_t g_offActionOwnerId = -1;

static int32_t g_offGuiItemUserData = -1;
static int32_t g_offGuiUserDataId = -1;

static int32_t g_offHumanServerType = -1;
static int32_t g_offHumanServerMoveFlags = -1;
static int32_t g_offHumanServerLookLockOwner = -1;
static int32_t g_offHumanServerAimDir = -1;
static int32_t g_offHumanServerMountedId = -1;
static int32_t g_offHumanServerEquippedItem = -1;
static int32_t g_offHumanServerAnimSet = -1;
static int32_t g_offHumanServerActionWaypoints = -1;
static int32_t g_offActionWpServerAction = -1;
static int32_t g_offListPtr = -1;
static int32_t g_offListElements = -1;
static int32_t g_offBrainOwner = -1;
static int32_t g_offDirInterpCurrent = -1;
static int32_t g_offDirInterpNext = -1;

static int32_t g_offMountedServerCenterFwd = -1;
static int32_t g_offMountedServerHalfArcDeg = -1;

static int32_t g_offEqpTemplate = -1;
static int32_t g_offEqpState = -1;
static int32_t g_offFirearmMuzzleDist = -1;
static int32_t g_offEqpTmplType = -1;

static int32_t g_offShootDist = -1;
static int32_t g_offShootRadius = -1;
static int32_t g_offShootAccAdd = -1;
static int32_t g_offShootCritAdd = -1;
static int32_t g_offShootCritMul = -1;
static int32_t g_offShootRpsAdd = -1;
static int32_t g_offShootCustomRps = -1;
static int32_t g_offShootSuppScale = -1;
static int32_t g_offShootCoverRed = -1;
static int32_t g_offShootIgnoreArmor = -1;
static int32_t g_offShootNoAISound = -1;

/* Resolved enum values */
static int64_t g_gameStateRunning = -1;
static int64_t g_inputStateRClickDrag = -1;
static int64_t g_humanTypeGoodGuy = -1;
static int64_t g_eqpTypeFirearm = -1;
static int64_t g_actionMountWeapon = -1;
static int64_t g_actionLookAtDir = -1;
static int64_t g_actionLookAtDirLocked = -1;
static int64_t g_actionLookAtPoint = -1;
static int64_t g_stateGuarded = -1;
static int64_t g_stateReadied = -1;
static int64_t g_stateReadiedToGuarded = -1;
static int64_t g_stateReloading = -1;
static int64_t g_cmdFirearmReload = -1;
static int64_t g_moveFlagStand = -1;
static int64_t g_moveFlagLookInDir = -1;
static int64_t g_moveFlagAimInDir = -1;
static int64_t g_moveFlagLockViewDir = -1;
static int64_t g_moveFlagLockAimDir = -1;
static int64_t g_moveFlagCrouched = -1;

/* --- Runtime control state (main thread / local server) --- */
static bool g_inRunningMission = false;

/* Edge detection for mouse, Direct-Aim toggle, Tactical Reload, and Crouch keybinds */
static bool g_prevToggleKeyDown = false;
static bool g_prevReloadKeyDown = false;
static bool g_prevCrouchKeyDown = false;
static bool g_prevCtrlDown = false;
static bool g_prevShiftDown = false;
static bool g_prevAltDown = false;
static bool g_prevToggleComboDown = false;
static bool g_prevReloadComboDown = false;
static bool g_prevCrouchComboDown = false;
static bool g_prevLmbDown = false;
static bool g_prevRmbDown = false;

/* Pending non-blocking tactical reload queue (consumed in Human_Server::Update) */
#define MAX_PENDING_RELOADS 16
typedef struct PendingReload {
    uint32_t humanId;
    uint32_t queuedTick;
} PendingReload;

static PendingReload g_pendingReloads[MAX_PENDING_RELOADS] = {0};
static bool g_loggedTacticalReload = false;

/* Pending crouch toggle queue (consumed in Human_Server::Update) */
#define MAX_PENDING_CROUCHES 16
typedef struct PendingCrouch {
    uint32_t humanId;
    uint32_t queuedTick;
} PendingCrouch;

static PendingCrouch g_pendingCrouches[MAX_PENDING_CROUCHES] = {0};
static bool g_loggedCrouchToggle = false;

/* Direct-Aim Toggle mode (Mode B) */
static uint32_t g_toggleAimHumanId = 0;
static uint32_t g_pendingClearLookAtHumanId = 0;
static bool g_loggedClearLookAt = false;

/* Mounted DShK Tilt-Slider mode (Mode C) */
static void* g_activeDshkSlider = NULL;
static uint32_t g_dshkSliderHumanId = 0;

/* Independent Mounted DShK Double-Click Suppressive Fire (multi-unit, zero collision with DWC) */
#define MAX_DSHK_SUPPRESS 16
typedef struct DshkSuppressSlot {
    uint32_t humanId;
    uint32_t lastEmptyClickTick;
    int32_t burstShotsFired;
    int32_t burstPauseRemainMs;
    bool isRemote;
    int32_t burstRounds;
    int32_t burstPauseMs;
    bool autoReload;
    bool tacticalReload;
} DshkSuppressSlot;

static DshkSuppressSlot g_dshkSuppress[MAX_DSHK_SUPPRESS] = {0};
static void* g_dshkLastClickSlider = NULL;
static uint32_t g_dshkLastClickHumanId = 0;
static uint32_t g_dshkLastClickTick = 0;
static bool g_loggedDshkSuppress = false;

/* Active direct-fire command consumed by Human_Server::Update */
typedef struct DirectFireRequest {
    bool active;
    bool steerAim;         /* true for Mode A (while firing) & Mode B; false for Mode C (slider steers) */
    bool isDshkSlider;     /* true for Mode C */
    bool holdFire;         /* trigger held down */
    bool pendingSingleShot;/* tap queued so fast clicks always fire 1 round */
    uint32_t humanId;
    Vec3 targetWorldPos;
    uint32_t lastEmptyClickTick;
} DirectFireRequest;

static DirectFireRequest g_req = {0};

/* --- Two-Way Co-op Sync State (Silent "\x01D" prefix over DK2 reliable chat channel) --- */
#define MAX_REMOTE_REQS 8
#define MAX_PENDING_CLEAR_LOOKAT 8
#define MAX_REMOTE_BADGES 24
#define DWC_COOP_OUT_CAP 64
#define DWC_COOP_MSG_LEN 112
#define DWC_REMOTE_STALE_MS 1500u

typedef struct RemoteFireRequest {
    bool active;
    bool steerAim;
    bool isDshkSlider;
    bool holdFire;
    bool pendingSingleShot;
    uint32_t humanId;
    Vec3 targetWorldPos;
    uint32_t lastEmptyClickTick;
    uint32_t lastPacketTick;
    int32_t aimMode;
    bool autoReload;
    bool tacticalReload;
    bool disableAiAutoAim;
} RemoteFireRequest;

typedef struct RemoteBadgeSlot {
    uint32_t humanId;
    int32_t mode; /* 0=off, 1=direct-fire crosshair, 2=dshk suppress */
} RemoteBadgeSlot;

static RemoteFireRequest g_remoteReqs[MAX_REMOTE_REQS] = {0};
static uint32_t g_pendingClearLookAts[MAX_PENDING_CLEAR_LOOKAT] = {0};
static RemoteBadgeSlot g_remoteBadges[MAX_REMOTE_BADGES] = {0};
static RemoteBadgeSlot g_hostLastSentBadges[MAX_REMOTE_BADGES] = {0};

static char g_dwcCoopOut[DWC_COOP_OUT_CAP][DWC_COOP_MSG_LEN];
static int g_dwcCoopOutHead = 0;
static int g_dwcCoopOutTail = 0;
static uint32_t g_dwcCoopLastSendTick = 0;
static uint32_t g_dwcGuestLastFireSendTick = 0;
static bool g_dwcGuestPrevSentActive = false;
static uint32_t g_dwcGuestPrevSentHid = 0;
static uint32_t g_dwcGuestPrevSentFlags = 0;
static Vec3 g_dwcGuestPrevSentPos = {0.0f, 0.0f, 0.0f};
static uint32_t g_dwcHostLastBadgeSyncTick = 0;

/* Rate-limited log flags */
static bool g_loggedRmbFire = false;
static bool g_loggedToggleAim = false;
static bool g_loggedDshkSliderFire = false;
static bool g_loggedFirstShot = false;

/* --- Small helpers --- */

static void* entity_get_type(const void* entity) {
    if (!entity) return NULL;
    void* const* vtbl = *(void* const* const*)entity;
    if (!vtbl || !vtbl[1]) return NULL;
    FnGetType fn = (FnGetType)vtbl[1];
    return fn(entity);
}

static void* pool_lookup(void* gameCommon, uint32_t id, void* expectedType) {
    if (!gameCommon || id == 0 || id >= ENTITY_POOL_CAP) return NULL;
    void** pool = (void**)((uint8_t*)gameCommon + g_offEntityPool);
    void* ent = pool[id];
    if (!ent) return NULL;
    if (expectedType && entity_get_type(ent) != expectedType) return NULL;
    return ent;
}

static bool game_window_focused(void) {
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

static bool is_key_down_vk(int vk) {
    if (vk <= 0 || vk >= 255) return false;
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

static bool is_ctrl_vk(int vk) {
    return vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL;
}

static bool is_shift_vk(int vk) {
    return vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT;
}

static bool is_alt_vk(int vk) {
    return vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU;
}

static void format_keybind_ex(int vk, bool modCtrl, bool modShift, bool modAlt, char* out, size_t outCap) {
    if (!out || outCap == 0) return;
    out[0] = '\0';
    if (vk <= 0) {
        snprintf(out, outCap, "Unbound");
        return;
    }
    char keyName[32];
    if (vk == VK_MBUTTON) {
        snprintf(keyName, sizeof(keyName), "Mouse3");
    } else if (vk == VK_XBUTTON1) {
        snprintf(keyName, sizeof(keyName), "Mouse4");
    } else if (vk == VK_XBUTTON2) {
        snprintf(keyName, sizeof(keyName), "Mouse5");
    } else if (is_ctrl_vk(vk)) {
        snprintf(keyName, sizeof(keyName), "Ctrl");
    } else if (is_shift_vk(vk)) {
        snprintf(keyName, sizeof(keyName), "Shift");
    } else if (is_alt_vk(vk)) {
        snprintf(keyName, sizeof(keyName), "Alt");
    } else if ((vk >= '0' && vk <= '9') ||
               (vk >= 'A' && vk <= 'Z')) {
        snprintf(keyName, sizeof(keyName), "%c", (char)vk);
    } else if (vk >= VK_F1 && vk <= VK_F24) {
        snprintf(keyName, sizeof(keyName), "F%d", (vk - VK_F1) + 1);
    } else {
        snprintf(keyName, sizeof(keyName), "VK_0x%X", vk);
    }

    bool addCtrl = modCtrl && !is_ctrl_vk(vk);
    bool addShift = modShift && !is_shift_vk(vk);
    bool addAlt = modAlt && !is_alt_vk(vk);
    snprintf(out, outCap, "%s%s%s%s",
             addCtrl ? "Ctrl+" : "",
             addShift ? "Shift+" : "",
             addAlt ? "Alt+" : "",
             keyName);
}

static void decode_modifier_choice(int choice, bool* outCtrl, bool* outShift, bool* outAlt) {
    bool c = false, s = false, a = false;
    switch (choice) {
        case 1: c = true; break;
        case 2: s = true; break;
        case 3: a = true; break;
        case 4: c = true; s = true; break;
        case 5: c = true; a = true; break;
        case 6: s = true; a = true; break;
        case 7: c = true; s = true; a = true; break;
        default: break;
    }
    if (outCtrl) *outCtrl = c;
    if (outShift) *outShift = s;
    if (outAlt) *outAlt = a;
}

static int encode_modifier_choice(bool c, bool s, bool a) {
    if (c && s && a) return 7;
    if (!c && s && a) return 6;
    if (c && !s && a) return 5;
    if (c && s && !a) return 4;
    if (!c && !s && a) return 3;
    if (!c && s && !a) return 2;
    if (c && !s && !a) return 1;
    return 0;
}

static void format_keybind(char* out, size_t outCap) {
    bool c = false, s = false, a = false;
    decode_modifier_choice(g_optToggleModifier, &c, &s, &a);
    format_keybind_ex(g_optToggleKey, c, s, a, out, outCap);
}

static void format_reload_keybind(char* out, size_t outCap) {
    bool c = false, s = false, a = false;
    decode_modifier_choice(g_optReloadModifier, &c, &s, &a);
    format_keybind_ex(g_optReloadKey, c, s, a, out, outCap);
}

static void format_crouch_keybind(char* out, size_t outCap) {
    bool c = false, s = false, a = false;
    decode_modifier_choice(g_optCrouchModifier, &c, &s, &a);
    format_keybind_ex(g_optCrouchKey, c, s, a, out, outCap);
}

static void clear_pending_reloads(void) {
    memset(g_pendingReloads, 0, sizeof(g_pendingReloads));
}

static void clear_pending_crouches(void) {
    memset(g_pendingCrouches, 0, sizeof(g_pendingCrouches));
}

static void clear_all_dshk_suppress(void) {
    memset(g_dshkSuppress, 0, sizeof(g_dshkSuppress));
    g_dshkLastClickSlider = NULL;
    g_dshkLastClickHumanId = 0;
    g_dshkLastClickTick = 0;
}

static int find_dshk_suppress_slot(uint32_t humanId) {
    if (humanId == 0) return -1;
    for (int i = 0; i < MAX_DSHK_SUPPRESS; ++i) {
        if (g_dshkSuppress[i].humanId == humanId) {
            return i;
        }
    }
    return -1;
}

static bool is_dshk_suppress_active(uint32_t humanId) {
    return find_dshk_suppress_slot(humanId) >= 0;
}

static bool has_any_dshk_suppress(void) {
    for (int i = 0; i < MAX_DSHK_SUPPRESS; ++i) {
        if (g_dshkSuppress[i].humanId != 0) return true;
    }
    return false;
}

static bool toggle_dshk_suppress(uint32_t humanId) {
    if (humanId == 0) return false;
    int existing = find_dshk_suppress_slot(humanId);
    if (existing >= 0) {
        memset(&g_dshkSuppress[existing], 0, sizeof(g_dshkSuppress[existing]));
        return false; /* deactivated */
    }
    for (int i = 0; i < MAX_DSHK_SUPPRESS; ++i) {
        if (g_dshkSuppress[i].humanId == 0) {
            memset(&g_dshkSuppress[i], 0, sizeof(g_dshkSuppress[i]));
            g_dshkSuppress[i].humanId = humanId;
            return true; /* activated */
        }
    }
    return false;
}

static int clamp_dblclick_ms(int ms) {
    if (ms < 150) return 150;
    if (ms > 800) return 800;
    return ms;
}

static int clamp_dshk_burst_rounds(int rounds) {
    if (rounds < 0) return 0;
    if (rounds > 20) return 20;
    return rounds;
}

static int clamp_dshk_burst_pause_ms(int ms) {
    if (ms < 100) return 100;
    if (ms > 2000) return 2000;
    return ms;
}

static void queue_crouch_toggle(uint32_t humanId) {
    if (humanId == 0) return;
    uint32_t now = GetTickCount();
    int freeSlot = -1;
    for (int i = 0; i < MAX_PENDING_CROUCHES; ++i) {
        if (g_pendingCrouches[i].humanId == humanId) {
            g_pendingCrouches[i].queuedTick = now;
            return;
        }
        if (freeSlot < 0 && g_pendingCrouches[i].humanId == 0) {
            freeSlot = i;
        }
    }
    if (freeSlot >= 0) {
        g_pendingCrouches[freeSlot].humanId = humanId;
        g_pendingCrouches[freeSlot].queuedTick = now;
    }
}

static int find_pending_crouch_slot(uint32_t humanId) {
    if (humanId == 0) return -1;
    for (int i = 0; i < MAX_PENDING_CROUCHES; ++i) {
        if (g_pendingCrouches[i].humanId == humanId) {
            return i;
        }
    }
    return -1;
}

static bool has_any_pending_crouch(void) {
    for (int i = 0; i < MAX_PENDING_CROUCHES; ++i) {
        if (g_pendingCrouches[i].humanId != 0) return true;
    }
    return false;
}

static bool try_toggle_crouch_now(void* humanServer) {
    if (!humanServer || !g_fnCmdQueueCrouch) return false;
    uint32_t mountedId = *(const uint32_t*)((const uint8_t*)humanServer + g_offHumanServerMountedId);
    if (mountedId != 0) {
        return true; /* cannot crouch while mounted on a tripod weapon */
    }
    uint32_t flags = *(const uint32_t*)((const uint8_t*)humanServer + g_offHumanServerMoveFlags);
    bool wantCrouch = ((flags & (uint32_t)g_moveFlagCrouched) == 0u);
    g_fnCmdQueueCrouch(humanServer, wantCrouch);
    return true;
}

static void queue_tactical_reload(uint32_t humanId) {
    if (humanId == 0) return;
    uint32_t now = GetTickCount();
    int freeSlot = -1;
    for (int i = 0; i < MAX_PENDING_RELOADS; ++i) {
        if (g_pendingReloads[i].humanId == humanId) {
            g_pendingReloads[i].queuedTick = now;
            return;
        }
        if (freeSlot < 0 && g_pendingReloads[i].humanId == 0) {
            freeSlot = i;
        }
    }
    if (freeSlot >= 0) {
        g_pendingReloads[freeSlot].humanId = humanId;
        g_pendingReloads[freeSlot].queuedTick = now;
    }
}

static int find_pending_reload_slot(uint32_t humanId) {
    if (humanId == 0) return -1;
    for (int i = 0; i < MAX_PENDING_RELOADS; ++i) {
        if (g_pendingReloads[i].humanId == humanId) {
            return i;
        }
    }
    return -1;
}

static bool has_any_pending_reload(void) {
    for (int i = 0; i < MAX_PENDING_RELOADS; ++i) {
        if (g_pendingReloads[i].humanId != 0) return true;
    }
    return false;
}

static bool try_start_tactical_reload_now(void* humanServer) {
    if (!humanServer || !g_fnFirearmReload || !g_fnFirearmIsMagazineFull) return false;
    void* firearm = *(void**)((uint8_t*)humanServer + g_offHumanServerEquippedItem);
    if (!firearm) return false;

    const void* tmpl = *(const void* const*)((const uint8_t*)firearm + g_offEqpTemplate);
    if (!tmpl || *(const int32_t*)((const uint8_t*)tmpl + g_offEqpTmplType) != (int32_t)g_eqpTypeFirearm) {
        return false;
    }

    int32_t eqState = *(const int32_t*)((const uint8_t*)firearm + g_offEqpState);
    if (eqState == (int32_t)g_stateReloading) {
        return true; /* already reloading */
    }
    if (g_fnFirearmIsMagazineFull(firearm)) {
        return true; /* mag already full, clear pending request cleanly */
    }
    if (eqState != (int32_t)g_stateGuarded && eqState != (int32_t)g_stateReadied) {
        return false; /* mid-shot or mid-raise; retry next tick */
    }

    void* animSet = *(void**)((uint8_t*)humanServer + g_offHumanServerAnimSet);
    g_fnFirearmReload(firearm, animSet);
    return true;
}

static void clear_all_runtime_state(void) {
    g_toggleAimHumanId = 0;
    g_pendingClearLookAtHumanId = 0;
    g_activeDshkSlider = NULL;
    g_dshkSliderHumanId = 0;
    clear_pending_reloads();
    clear_pending_crouches();
    clear_all_dshk_suppress();
    memset(&g_req, 0, sizeof(g_req));
    memset(g_remoteReqs, 0, sizeof(g_remoteReqs));
    memset(g_pendingClearLookAts, 0, sizeof(g_pendingClearLookAts));
    memset(g_remoteBadges, 0, sizeof(g_remoteBadges));
    memset(g_hostLastSentBadges, 0, sizeof(g_hostLastSentBadges));
    g_dwcCoopOutHead = 0;
    g_dwcCoopOutTail = 0;
    g_dwcGuestPrevSentActive = false;
    g_dwcGuestPrevSentHid = 0;
    g_dwcGuestPrevSentFlags = 0;
}

static int clear_lookat_and_pie_commands(void* humanServer) {
    if (!humanServer) return 0;
    int removed = 0;

    /* 1. Delete all Look-At (DIR, DIR_LOCKED) and Slicing-the-Pie (POINT)
     *    action waypoints belonging to this trooper via DK2's native
     *    Human_Server::DeleteActionWaypoint (syncs cleanly to client HUD). */
    if (g_fnDeleteActionWaypoint && g_offHumanServerActionWaypoints >= 0 &&
        g_offListPtr >= 0 && g_offListElements >= 0 && g_offActionWpServerAction >= 0) {
        uint8_t* listBase = (uint8_t*)humanServer + g_offHumanServerActionWaypoints;
        int32_t count = *(const int32_t*)(listBase + g_offListElements);
        void** items = *(void***)(listBase + g_offListPtr);
        if (items && count > 0 && count < 4096) {
            for (int32_t i = count - 1; i >= 0; --i) {
                int32_t curCount = *(const int32_t*)(listBase + g_offListElements);
                void** curItems = *(void***)(listBase + g_offListPtr);
                if (!curItems || i >= curCount) continue;
                void* wp = curItems[i];
                if (!wp) continue;
                int32_t actType = *(const int32_t*)((const uint8_t*)wp + g_offActionWpServerAction + g_offActionType);
                if (actType == (int32_t)g_actionLookAtDir ||
                    actType == (int32_t)g_actionLookAtDirLocked ||
                    actType == (int32_t)g_actionLookAtPoint) {
                    g_fnDeleteActionWaypoint(humanServer, wp);
                    removed++;
                }
            }
        }
    }

    /* 2. Clear any active Look-At / Slicing-the-Pie view/aim lock state */
    if (g_offHumanServerLookLockOwner >= 0) {
        *(uint32_t*)((uint8_t*)humanServer + g_offHumanServerLookLockOwner) = 0u;
    }
    if (g_offHumanServerMoveFlags >= 0) {
        uint32_t* moveFlags = (uint32_t*)((uint8_t*)humanServer + g_offHumanServerMoveFlags);
        uint32_t lookMask = (uint32_t)(g_moveFlagLookInDir | g_moveFlagAimInDir |
                                       g_moveFlagLockViewDir | g_moveFlagLockAimDir);
        *moveFlags &= ~lookMask;
    }

    return removed;
}

static bool is_mission_running_unpaused(void* gameClient, uint32_t ownerMask) {
    if (!gameClient) return false;
    int32_t state = *(const int32_t*)((const uint8_t*)gameClient + g_offGameClientState);
    if (state != (int32_t)g_gameStateRunning) return false;

    void* gameGui = g_ppGameGUI ? *g_ppGameGUI : NULL;
    if (gameGui && g_fnIsAnyMenuOpened && g_fnIsAnyMenuOpened(gameGui)) {
        return false;
    }

    if (ownerMask != 0 && g_fnIsPaused && g_fnIsPaused(gameClient, ownerMask)) {
        return false;
    }

    void* gameServer = g_ppGameServer ? *g_ppGameServer : NULL;
    if (gameServer) {
        if (g_fnServerIsGamePaused && g_fnServerIsGamePaused(gameServer)) return false;
        int32_t dt = *(const int32_t*)((const uint8_t*)gameServer + g_offGameServerFrameDT);
        if (dt <= 0) return false;
    } else if (!g_fnIsPaused && g_ppGameRenderer && *g_ppGameRenderer && g_fnWillRenderPauseEffect) {
        if (g_fnWillRenderPauseEffect(*g_ppGameRenderer)) return false;
    }
    return true;
}

static void ready_human_firearm(void* human, void* firearm) {
    if (g_fnCmdFirearmReadyAim) {
        g_fnCmdFirearmReadyAim(human);
    } else if (g_fnFirearmReadyAim) {
        g_fnFirearmReadyAim(firearm);
    }
}

static bool fire_human_firearm(void* human, const void* shootBuf) {
    if (g_fnCmdFirearmShoot) {
        return g_fnCmdFirearmShoot(human, shootBuf);
    }
    void* firearm = *(void**)((uint8_t*)human + g_offHumanServerEquippedItem);
    if (!firearm || !g_fnFirearmFire) return false;

    Vec3 dir = *(const Vec3*)((const uint8_t*)human + g_offHumanServerAimDir + g_offDirInterpCurrent);
    float dLen = sqrtf(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
    if (dLen < 1e-4f) return false;
    dir.x /= dLen;
    dir.y /= dLen;
    dir.z /= dLen;

    Vec3 origin = *(const Vec3*)((const uint8_t*)human + g_offEntityOrigin);
    Vec3 up = *(const Vec3*)((const uint8_t*)human + g_offEntityUp);
    float upLen = sqrtf(up.x * up.x + up.y * up.y + up.z * up.z);
    if (upLen > 0.1f) {
        up.x /= upLen;
        up.y /= upLen;
        up.z /= upLen;
        float curH = origin.x * up.x + origin.y * up.y + origin.z * up.z;
        if (curH < 0.5f) {
            bool crouched = (*(const uint32_t*)((const uint8_t*)human + g_offHumanServerMoveFlags) & (uint32_t)g_moveFlagCrouched) != 0;
            float h = crouched ? 0.85f : 1.35f;
            origin.x += up.x * h;
            origin.y += up.y * h;
            origin.z += up.z * h;
        }
    }

    float muzzleDist = *(const float*)((const uint8_t*)firearm + g_offFirearmMuzzleDist);
    if (muzzleDist < 0.05f || muzzleDist > 1.8f) muzzleDist = 0.55f;
    origin.x += dir.x * muzzleDist;
    origin.y += dir.y * muzzleDist;
    origin.z += dir.z * muzzleDist;

    float targetDist = *(const float*)((const uint8_t*)shootBuf + g_offShootDist);
    float targetRadius = *(const float*)((const uint8_t*)shootBuf + g_offShootRadius);
    return g_fnFirearmFire(firearm, &origin, &dir, targetDist, targetRadius, shootBuf);
}

static bool dwc_coop_is_host(void) {
    void* gs = g_ppGameServer ? *g_ppGameServer : NULL;
    return gs != NULL;
}

static bool dwc_coop_is_multiplayer(void) {
    void* gc = g_ppGameClient ? *g_ppGameClient : NULL;
    if (!gc || g_offGameClientServer < 0 || g_offGcServerState < 0) return false;
    void* gs = g_ppGameServer ? *g_ppGameServer : NULL;
    if (gs) {
        if (g_offGameServerClients < 0 || g_offServerClientState < 0 || g_szServerClient == 0) return false;
        const uint8_t* clients = (const uint8_t*)gs + g_offGameServerClients;
        int connected = 0;
        for (int i = 0; i < 4; ++i) {
            int32_t st = *(const int32_t*)(clients + (size_t)i * g_szServerClient + g_offServerClientState);
            if (st >= 2) connected++;
        }
        return connected > 1;
    }
    int32_t gcSrvState = *(const int32_t*)((const uint8_t*)gc + g_offGameClientServer + g_offGcServerState);
    return gcSrvState >= 2;
}

static bool dwc_coop_is_guest(void) {
    return dwc_coop_is_multiplayer() && !dwc_coop_is_host();
}

static void dwc_coop_queue_msg(const char* msg) {
    if (!msg || !msg[0] || !dwc_coop_is_multiplayer()) return;
    int nextTail = (g_dwcCoopOutTail + 1) % DWC_COOP_OUT_CAP;
    if (nextTail == g_dwcCoopOutHead) {
        g_dwcCoopOutHead = (g_dwcCoopOutHead + 1) % DWC_COOP_OUT_CAP; /* drop oldest */
    }
    strncpy(g_dwcCoopOut[g_dwcCoopOutTail], msg, DWC_COOP_MSG_LEN - 1);
    g_dwcCoopOut[g_dwcCoopOutTail][DWC_COOP_MSG_LEN - 1] = '\0';
    g_dwcCoopOutTail = nextTail;
}

static void dwc_coop_tick_send(void) {
    if (!g_fnNetSendChatMessage || !dwc_coop_is_multiplayer()) {
        g_dwcCoopOutHead = g_dwcCoopOutTail = 0;
        return;
    }
    void* gc = g_ppGameClient ? *g_ppGameClient : NULL;
    if (!gc) return;
    uint32_t now = GetTickCount();
    int sent = 0;
    while (g_dwcCoopOutHead != g_dwcCoopOutTail && sent < 3) {
        if (sent > 0 && (now - g_dwcCoopLastSendTick) < 15u) break;
        g_fnNetSendChatMessage(gc, g_dwcCoopOut[g_dwcCoopOutHead]);
        g_dwcCoopOutHead = (g_dwcCoopOutHead + 1) % DWC_COOP_OUT_CAP;
        g_dwcCoopLastSendTick = now;
        sent++;
    }
}

static void queue_remote_clear_lookat(uint32_t humanId) {
    if (humanId == 0) return;
    for (int i = 0; i < MAX_PENDING_CLEAR_LOOKAT; ++i) {
        if (g_pendingClearLookAts[i] == humanId) return;
    }
    for (int i = 0; i < MAX_PENDING_CLEAR_LOOKAT; ++i) {
        if (g_pendingClearLookAts[i] == 0) {
            g_pendingClearLookAts[i] = humanId;
            return;
        }
    }
}

static bool has_any_pending_clear_lookat(void) {
    if (g_pendingClearLookAtHumanId != 0) return true;
    for (int i = 0; i < MAX_PENDING_CLEAR_LOOKAT; ++i) {
        if (g_pendingClearLookAts[i] != 0) return true;
    }
    return false;
}

static RemoteFireRequest* find_or_alloc_remote_req(uint32_t humanId, bool create) {
    if (humanId == 0) return NULL;
    int freeIdx = -1;
    for (int i = 0; i < MAX_REMOTE_REQS; ++i) {
        if (g_remoteReqs[i].humanId == humanId) return &g_remoteReqs[i];
        if (freeIdx < 0 && !g_remoteReqs[i].active) freeIdx = i;
    }
    if (!create || freeIdx < 0) return NULL;
    memset(&g_remoteReqs[freeIdx], 0, sizeof(g_remoteReqs[freeIdx]));
    g_remoteReqs[freeIdx].humanId = humanId;
    return &g_remoteReqs[freeIdx];
}

static bool has_any_active_remote_req(void) {
    for (int i = 0; i < MAX_REMOTE_REQS; ++i) {
        if (g_remoteReqs[i].active) return true;
    }
    return false;
}

static void set_remote_badge(uint32_t humanId, int32_t mode) {
    if (humanId == 0) return;
    int freeIdx = -1;
    for (int i = 0; i < MAX_REMOTE_BADGES; ++i) {
        if (g_remoteBadges[i].humanId == humanId) {
            if (mode <= 0) {
                g_remoteBadges[i].humanId = 0;
                g_remoteBadges[i].mode = 0;
            } else {
                g_remoteBadges[i].mode = mode;
            }
            return;
        }
        if (freeIdx < 0 && g_remoteBadges[i].humanId == 0) freeIdx = i;
    }
    if (mode > 0 && freeIdx >= 0) {
        g_remoteBadges[freeIdx].humanId = humanId;
        g_remoteBadges[freeIdx].mode = mode;
    }
}

static void dwc_coop_send_guest_fire_state(bool force) {
    if (!dwc_coop_is_guest()) return;
    uint32_t now = GetTickCount();
    uint32_t flags = 0;
    if (g_req.active) flags |= 1u;
    if (g_req.steerAim) flags |= 2u;
    if (g_req.isDshkSlider) flags |= 4u;
    if (g_req.holdFire) flags |= 8u;
    if (g_req.pendingSingleShot) flags |= 16u;

    uint32_t hid = g_req.active ? g_req.humanId : g_dwcGuestPrevSentHid;
    if (!g_req.active && !g_dwcGuestPrevSentActive) return;

    bool stateChanged = (g_req.active != g_dwcGuestPrevSentActive) ||
                        (hid != g_dwcGuestPrevSentHid) ||
                        (flags != g_dwcGuestPrevSentFlags);
    float dx = g_req.targetWorldPos.x - g_dwcGuestPrevSentPos.x;
    float dz = g_req.targetWorldPos.z - g_dwcGuestPrevSentPos.z;
    bool posMoved = (dx * dx + dz * dz) > 0.04f;

    if (!force && !stateChanged) {
        if (!g_req.active) return;
        uint32_t minInterval = posMoved ? 50u : 250u;
        if ((now - g_dwcGuestLastFireSendTick) < minInterval) return;
    }

    char msg[DWC_COOP_MSG_LEN];
    snprintf(msg, sizeof(msg), "\x01" "DF%u,%u,%.2f,%.2f,%d,%d,%d,%d",
             hid, flags, g_req.targetWorldPos.x, g_req.targetWorldPos.z,
             g_optAimMode, g_optAutoReload ? 1 : 0, g_optTacticalReload ? 1 : 0,
             g_optDisableAiAutoAim ? 1 : 0);
    dwc_coop_queue_msg(msg);

    /* Single-shot tap has been transmitted; clear locally so we don't re-send it */
    if (g_req.pendingSingleShot) g_req.pendingSingleShot = false;

    g_dwcGuestLastFireSendTick = now;
    g_dwcGuestPrevSentActive = g_req.active;
    g_dwcGuestPrevSentHid = g_req.active ? g_req.humanId : 0;
    g_dwcGuestPrevSentFlags = flags & ~16u;
    g_dwcGuestPrevSentPos = g_req.targetWorldPos;
}

static void dwc_coop_host_broadcast_badges(void) {
    if (!dwc_coop_is_multiplayer() || !dwc_coop_is_host()) return;
    uint32_t now = GetTickCount();
    if ((now - g_dwcHostLastBadgeSyncTick) < 120u) return;
    g_dwcHostLastBadgeSyncTick = now;

    RemoteBadgeSlot cur[MAX_REMOTE_BADGES];
    memset(cur, 0, sizeof(cur));
    int curCount = 0;

    /* Helper lambda-like macro to record a badge mode (2=suppress overrides 1=direct-fire) */
    #define ADD_CUR_BADGE(HID, MODE) do { \
        uint32_t _h = (HID); int32_t _m = (MODE); \
        if (_h != 0 && _m > 0) { \
            int _f = -1; \
            for (int _k = 0; _k < curCount; ++_k) { if (cur[_k].humanId == _h) { _f = _k; break; } } \
            if (_f >= 0) { if (_m > cur[_f].mode) cur[_f].mode = _m; } \
            else if (curCount < MAX_REMOTE_BADGES) { cur[curCount].humanId = _h; cur[curCount].mode = _m; curCount++; } \
        } \
    } while (0)

    if (g_req.active) ADD_CUR_BADGE(g_req.humanId, 1);
    if (g_toggleAimHumanId != 0) ADD_CUR_BADGE(g_toggleAimHumanId, 1);
    for (int i = 0; i < MAX_REMOTE_REQS; ++i) {
        if (g_remoteReqs[i].active) ADD_CUR_BADGE(g_remoteReqs[i].humanId, 1);
    }
    for (int i = 0; i < MAX_DSHK_SUPPRESS; ++i) {
        if (g_dshkSuppress[i].humanId != 0) ADD_CUR_BADGE(g_dshkSuppress[i].humanId, 2);
    }
    #undef ADD_CUR_BADGE

    /* Send diffs for cleared badges */
    for (int i = 0; i < MAX_REMOTE_BADGES; ++i) {
        uint32_t prevHid = g_hostLastSentBadges[i].humanId;
        if (prevHid == 0) continue;
        bool stillPresent = false;
        for (int j = 0; j < curCount; ++j) {
            if (cur[j].humanId == prevHid) { stillPresent = true; break; }
        }
        if (!stillPresent) {
            char msg[DWC_COOP_MSG_LEN];
            snprintf(msg, sizeof(msg), "\x01" "DB%u,0", prevHid);
            dwc_coop_queue_msg(msg);
        }
    }
    /* Send diffs for new or changed badges */
    for (int j = 0; j < curCount; ++j) {
        int32_t prevMode = 0;
        for (int i = 0; i < MAX_REMOTE_BADGES; ++i) {
            if (g_hostLastSentBadges[i].humanId == cur[j].humanId) {
                prevMode = g_hostLastSentBadges[i].mode;
                break;
            }
        }
        if (prevMode != cur[j].mode) {
            char msg[DWC_COOP_MSG_LEN];
            snprintf(msg, sizeof(msg), "\x01" "DB%u,%d", cur[j].humanId, cur[j].mode);
            dwc_coop_queue_msg(msg);
        }
    }
    memcpy(g_hostLastSentBadges, cur, sizeof(cur));
}

static void dwc_coop_handle_packet(const char* payload) {
    if (!payload || payload[0] != '\x01' || payload[1] != 'D') return;
    char tag = payload[2];
    const char* body = payload + 3;

    if (tag == 'B') {
        /* Host -> All: visual badge sync "\x01DB<hid>,<mode>" */
        unsigned int hid = 0;
        int mode = 0;
        if (sscanf(body, "%u,%d", &hid, &mode) == 2 && hid != 0) {
            set_remote_badge((uint32_t)hid, mode);
        }
        return;
    }

    /* Remaining packets are Guest -> Host server commands */
    if (!dwc_coop_is_host()) return;

    if (tag == 'F') {
        unsigned int hid = 0, flags = 0;
        float wx = 0.0f, wz = 0.0f;
        int aimMode = 0, autoRel = 1, tacRel = 1, noAi = 1;
        int parsed = sscanf(body, "%u,%u,%f,%f,%d,%d,%d,%d",
                            &hid, &flags, &wx, &wz, &aimMode, &autoRel, &tacRel, &noAi);
        if (parsed >= 4 && hid != 0) {
            bool active = (flags & 1u) != 0;
            RemoteFireRequest* rr = find_or_alloc_remote_req((uint32_t)hid, active);
            if (rr) {
                rr->active = active;
                rr->steerAim = (flags & 2u) != 0;
                rr->isDshkSlider = (flags & 4u) != 0;
                rr->holdFire = (flags & 8u) != 0;
                if ((flags & 16u) != 0) rr->pendingSingleShot = true;
                rr->targetWorldPos.x = wx;
                rr->targetWorldPos.y = 0.0f;
                rr->targetWorldPos.z = wz;
                rr->lastPacketTick = GetTickCount();
                if (parsed >= 8) {
                    rr->aimMode = (aimMode == AIM_MODE_WAIT_MUZZLE) ? AIM_MODE_WAIT_MUZZLE : AIM_MODE_FREE_CURSOR;
                    rr->autoReload = (autoRel != 0);
                    rr->tacticalReload = (tacRel != 0);
                    rr->disableAiAutoAim = (noAi != 0);
                }
                if (!active) {
                    rr->pendingSingleShot = false;
                }
            }
        }
    } else if (tag == 'R') {
        unsigned int hid = 0;
        if (sscanf(body, "%u", &hid) == 1 && hid != 0) {
            queue_tactical_reload((uint32_t)hid);
        }
    } else if (tag == 'C') {
        unsigned int hid = 0;
        if (sscanf(body, "%u", &hid) == 1 && hid != 0) {
            queue_crouch_toggle((uint32_t)hid);
        }
    } else if (tag == 'L') {
        unsigned int hid = 0;
        if (sscanf(body, "%u", &hid) == 1 && hid != 0) {
            queue_remote_clear_lookat((uint32_t)hid);
        }
    } else if (tag == 'S') {
        unsigned int hid = 0;
        int on = 0, bRounds = 5, bPause = 500, autoRel = 1, tacRel = 1;
        int parsed = sscanf(body, "%u,%d,%d,%d,%d,%d", &hid, &on, &bRounds, &bPause, &autoRel, &tacRel);
        if (parsed >= 2 && hid != 0) {
            int idx = find_dshk_suppress_slot((uint32_t)hid);
            if (!on) {
                if (idx >= 0) memset(&g_dshkSuppress[idx], 0, sizeof(g_dshkSuppress[idx]));
            } else {
                if (idx < 0) {
                    for (int i = 0; i < MAX_DSHK_SUPPRESS; ++i) {
                        if (g_dshkSuppress[i].humanId == 0) { idx = i; break; }
                    }
                }
                if (idx >= 0) {
                    memset(&g_dshkSuppress[idx], 0, sizeof(g_dshkSuppress[idx]));
                    g_dshkSuppress[idx].humanId = (uint32_t)hid;
                    g_dshkSuppress[idx].isRemote = true;
                    g_dshkSuppress[idx].burstRounds = clamp_dshk_burst_rounds(bRounds);
                    g_dshkSuppress[idx].burstPauseMs = clamp_dshk_burst_pause_ms(bPause);
                    g_dshkSuppress[idx].autoReload = (autoRel != 0);
                    g_dshkSuppress[idx].tacticalReload = (tacRel != 0);
                }
            }
        }
    }
}

static int hook_net_process_command_pre(DK2ML_Regs* regs, void* user) {
    (void)user;
    void* gc = (void*)DK2ML_Arg(regs, 0);
    regs->scratch[0] = (uintptr_t)gc;
    if (gc && g_offGameClientNumChatMsgs >= 0) {
        regs->scratch[1] = (uint64_t)(*(const int32_t*)((const uint8_t*)gc + g_offGameClientNumChatMsgs));
    } else {
        regs->scratch[1] = 0;
    }
    return DK2ML_CALL_ORIGINAL;
}

static void hook_net_process_command_post(DK2ML_Regs* regs, void* user) {
    (void)user;
    void* gc = (void*)(uintptr_t)regs->scratch[0];
    if (!gc || g_offGameClientChatMsgs < 0 || g_offGameClientNumChatMsgs < 0 ||
        g_offChatMsgTxt < 0 || g_szChatMsg == 0) return;

    int32_t prevNum = (int32_t)regs->scratch[1];
    int32_t* pNum = (int32_t*)((uint8_t*)gc + g_offGameClientNumChatMsgs);
    int32_t curNum = *pNum;
    if (curNum <= 0 || curNum > 32) return;
    if (curNum < prevNum) return;

    uint8_t* msgs = (uint8_t*)gc + g_offGameClientChatMsgs;
    int32_t idx = curNum - 1;
    const char* txt = (const char*)(msgs + (size_t)idx * g_szChatMsg + g_offChatMsgTxt);
    if (txt && txt[0]) {
        const char* p = strstr(txt, "\x01" "D");
        if (p) {
            dwc_coop_handle_packet(p);
            /* Swallow our silent protocol packet so it never appears in the chat HUD */
            *pNum = curNum - 1;
        }
    }
}

static bool is_friendly_live_client_human(const void* human) {
    if (!human) return false;
    float hp = *(const float*)((const uint8_t*)human + g_offEntityHealth);
    if (!(hp > 0.0f)) return false;
    uint32_t ownerMask = *(const uint32_t*)((const uint8_t*)human + g_offHumanClientOwnerMask);
    uint8_t controlable = *(const uint8_t*)((const uint8_t*)human + g_offHumanClientControlable);
    if (ownerMask == 0 || controlable == 0) return false;
    if (g_fnCanLocalClientControl && dwc_coop_is_multiplayer()) {
        if (!g_fnCanLocalClientControl(human)) return false;
    }
    return true;
}

static void* get_rclick_drag_human(void* gameClient, void* gameInput) {
    if (!gameClient || !gameInput) return NULL;
    int32_t inState = *(const int32_t*)((const uint8_t*)gameInput + g_offGameInputState);
    if (inState != (int32_t)g_inputStateRClickDrag) return NULL;

    uint32_t selId = *(const uint32_t*)((const uint8_t*)gameInput + g_offGameInputSelectedId);
    void* ent = pool_lookup(gameClient, selId, NULL);
    if (!ent) return NULL;

    void* entType = entity_get_type(ent);
    if (g_ppHumanClientType && entType == *g_ppHumanClientType) {
        return is_friendly_live_client_human(ent) ? ent : NULL;
    }
    if (g_ppActionWpClientType && entType == *g_ppActionWpClientType) {
        uint32_t ownerId = *(const uint32_t*)((const uint8_t*)ent + g_offActionWpClientAction + g_offActionOwnerId);
        void* h = pool_lookup(gameClient, ownerId, g_ppHumanClientType ? *g_ppHumanClientType : NULL);
        return is_friendly_live_client_human(h) ? h : NULL;
    }
    return NULL;
}

static void* get_selected_friendly_human(void* gameClient, void* gameInput) {
    void* h = NULL;
    if (gameInput && g_fnGetSelectedHuman) {
        h = g_fnGetSelectedHuman(gameInput);
    }
    if (!h && g_ppSelectedHuman) {
        h = *g_ppSelectedHuman;
    }
    if (!h || !gameClient) return NULL;
    if (g_ppHumanClientType && entity_get_type(h) != *g_ppHumanClientType) return NULL;
    return is_friendly_live_client_human(h) ? h : NULL;
}

static bool should_block_lmb_game_input(void) {
    if (!g_optEnabled || !g_inRunningMission) return false;
    void* gameClient = g_ppGameClient ? *g_ppGameClient : NULL;
    void* gameInput = g_ppGameInput ? *g_ppGameInput : NULL;
    if (!gameClient || !gameInput) return false;

    /* Block LMB while holding RMB in RClickDrag (Mode A) */
    void* rclickHuman = get_rclick_drag_human(gameClient, gameInput);
    if (rclickHuman) {
        uint32_t mask = *(const uint32_t*)((const uint8_t*)rclickHuman + g_offHumanClientOwnerMask);
        if (is_mission_running_unpaused(gameClient, mask)) {
            return true;
        }
    }

    /* Block LMB while Direct-Aim Toggle is ON and unpaused (Mode B) */
    if (g_toggleAimHumanId != 0) {
        void* h = pool_lookup(gameClient, g_toggleAimHumanId, g_ppHumanClientType ? *g_ppHumanClientType : NULL);
        if (is_friendly_live_client_human(h)) {
            uint32_t mask = *(const uint32_t*)((const uint8_t*)h + g_offHumanClientOwnerMask);
            if (is_mission_running_unpaused(gameClient, mask)) {
                return true;
            }
        }
    }

    return false;
}

static bool should_block_rmb_for_dshk_slider(void) {
    if (!g_optEnabled || !g_optDshkSliderFire || !g_inRunningMission) return false;
    if (!g_activeDshkSlider || g_dshkSliderHumanId == 0) return false;
    void* gameClient = g_ppGameClient ? *g_ppGameClient : NULL;
    if (!gameClient) return false;
    void* h = pool_lookup(gameClient, g_dshkSliderHumanId, g_ppHumanClientType ? *g_ppHumanClientType : NULL);
    if (!is_friendly_live_client_human(h)) return false;
    uint32_t mask = *(const uint32_t*)((const uint8_t*)h + g_offHumanClientOwnerMask);
    return is_mission_running_unpaused(gameClient, mask);
}

static Vec3 clamp_dir_to_arc(Vec3 dir, Vec2 centerFwd, float halfArcDeg) {
    float cLen = sqrtf(centerFwd.x * centerFwd.x + centerFwd.y * centerFwd.y);
    if (cLen < 1e-5f) return dir;
    float cx = centerFwd.x / cLen;
    float cz = centerFwd.y / cLen;

    float safeDeg = halfArcDeg - ARC_MARGIN_DEG;
    if (safeDeg < 2.0f) safeDeg = 2.0f;
    if (safeDeg >= 179.0f) return dir;

    float dLen = sqrtf(dir.x * dir.x + dir.z * dir.z);
    if (dLen < 1e-5f) {
        Vec3 out = {cx, 0.0f, cz};
        return out;
    }
    float dx = dir.x / dLen;
    float dz = dir.z / dLen;

    float dot = dx * cx + dz * cz;
    float maxRad = safeDeg * (PI_F / 180.0f);
    float cosLimit = cosf(maxRad);
    if (dot >= cosLimit) {
        Vec3 out = {dx, 0.0f, dz};
        return out;
    }

    float cross = cx * dz - cz * dx;
    float sinLimit = sinf(maxRad);
    float signedSin = (cross >= 0.0f) ? sinLimit : -sinLimit;

    Vec3 out;
    out.x = cx * cosLimit - cz * signedSin;
    out.y = 0.0f;
    out.z = cx * signedSin + cz * cosLimit;
    return out;
}

static void build_shoot_params(uint8_t* buf, float dist) {
    memset(buf, 0, g_szFirearmShoot);
    if (dist < 2.0f) dist = 2.0f;
    if (dist > 120.0f) dist = 120.0f;
    *(float*)(buf + g_offShootDist) = dist;
    *(float*)(buf + g_offShootRadius) = 0.25f;
    *(float*)(buf + g_offShootAccAdd) = 0.0f;
    *(float*)(buf + g_offShootCritAdd) = 0.0f;
    *(float*)(buf + g_offShootCritMul) = 1.0f;
    *(float*)(buf + g_offShootRpsAdd) = 0.0f;
    *(float*)(buf + g_offShootCustomRps) = 0.0f; /* 0 = use weapon's authentic RPS */
    *(float*)(buf + g_offShootSuppScale) = 1.0f;
    *(int32_t*)(buf + g_offShootCoverRed) = 0;
    *(uint8_t*)(buf + g_offShootIgnoreArmor) = 0;
    *(uint8_t*)(buf + g_offShootNoAISound) = 0;
}

/* --- Settings persistence (R16: under GetConfigDir()) --- */

static void load_settings(void) {
    if (!g_iniPath[0]) return;
    g_optEnabled = GetPrivateProfileIntW(L"General", L"enabled", 1, g_iniPath) != 0;
    g_optToggleKey = (int)GetPrivateProfileIntW(L"General", L"toggle_aim_key", 0x46, g_iniPath);
    int toggleMod = (int)GetPrivateProfileIntW(L"General", L"toggle_aim_modifier", -1, g_iniPath);
    if (toggleMod >= 0 && toggleMod < MODIFIER_CHOICE_COUNT) {
        g_optToggleModifier = toggleMod;
    } else {
        bool c = GetPrivateProfileIntW(L"General", L"toggle_aim_mod_ctrl", 0, g_iniPath) != 0;
        bool s = GetPrivateProfileIntW(L"General", L"toggle_aim_mod_shift", 0, g_iniPath) != 0;
        bool a = GetPrivateProfileIntW(L"General", L"toggle_aim_mod_alt", 0, g_iniPath) != 0;
        g_optToggleModifier = encode_modifier_choice(c, s, a);
    }
    g_optAimMode = (int)GetPrivateProfileIntW(L"General", L"aim_mode", AIM_MODE_FREE_CURSOR, g_iniPath);
    if (g_optAimMode < 0 || g_optAimMode > 1) g_optAimMode = AIM_MODE_FREE_CURSOR;
    g_optDshkSliderFire = GetPrivateProfileIntW(L"General", L"dshk_slider_fire", 1, g_iniPath) != 0;
    g_optDshkSuppressToggle = GetPrivateProfileIntW(L"General", L"dshk_suppress_toggle", 1, g_iniPath) != 0;
    g_optDshkDblClickMs = clamp_dblclick_ms((int)GetPrivateProfileIntW(L"General", L"dshk_dblclick_ms", 350, g_iniPath));
    g_optDshkBurstRounds = clamp_dshk_burst_rounds((int)GetPrivateProfileIntW(L"General", L"dshk_burst_rounds", 5, g_iniPath));
    g_optDshkBurstPauseMs = clamp_dshk_burst_pause_ms((int)GetPrivateProfileIntW(L"General", L"dshk_burst_pause_ms", 500, g_iniPath));
    g_optAutoReload = GetPrivateProfileIntW(L"General", L"auto_reload_on_empty", 1, g_iniPath) != 0;
    g_optShowIndicator = GetPrivateProfileIntW(L"General", L"show_indicator", 1, g_iniPath) != 0;
    g_optDisableAiAutoAim = GetPrivateProfileIntW(L"General", L"disable_ai_auto_aim", 1, g_iniPath) != 0;
    g_optTacticalReload = GetPrivateProfileIntW(L"General", L"tactical_reload", 1, g_iniPath) != 0;
    g_optReloadKey = (int)GetPrivateProfileIntW(L"General", L"reload_key", 0x52, g_iniPath);
    int reloadMod = (int)GetPrivateProfileIntW(L"General", L"reload_modifier", -1, g_iniPath);
    if (reloadMod >= 0 && reloadMod < MODIFIER_CHOICE_COUNT) {
        g_optReloadModifier = reloadMod;
    } else {
        bool c = GetPrivateProfileIntW(L"General", L"reload_mod_ctrl", 0, g_iniPath) != 0;
        bool s = GetPrivateProfileIntW(L"General", L"reload_mod_shift", 0, g_iniPath) != 0;
        bool a = GetPrivateProfileIntW(L"General", L"reload_mod_alt", 0, g_iniPath) != 0;
        g_optReloadModifier = encode_modifier_choice(c, s, a);
    }
    g_optCrouchKeyEnabled = GetPrivateProfileIntW(L"General", L"crouch_key_enabled", 1, g_iniPath) != 0;
    g_optCrouchKey = (int)GetPrivateProfileIntW(L"General", L"crouch_key", 0x43, g_iniPath);
    int crouchMod = (int)GetPrivateProfileIntW(L"General", L"crouch_modifier", 0, g_iniPath);
    g_optCrouchModifier = (crouchMod >= 0 && crouchMod < MODIFIER_CHOICE_COUNT) ? crouchMod : 0;
}

static void save_settings(void) {
    if (!g_iniPath[0]) return;
    wchar_t numBuf[32];
    if (g_optToggleModifier < 0 || g_optToggleModifier >= MODIFIER_CHOICE_COUNT) g_optToggleModifier = 0;
    if (g_optReloadModifier < 0 || g_optReloadModifier >= MODIFIER_CHOICE_COUNT) g_optReloadModifier = 0;
    if (g_optCrouchModifier < 0 || g_optCrouchModifier >= MODIFIER_CHOICE_COUNT) g_optCrouchModifier = 0;

    WritePrivateProfileStringW(L"General", L"enabled", g_optEnabled ? L"1" : L"0", g_iniPath);
    _snwprintf(numBuf, 31, L"%d", g_optToggleKey);
    numBuf[31] = L'\0';
    WritePrivateProfileStringW(L"General", L"toggle_aim_key", numBuf, g_iniPath);
    _snwprintf(numBuf, 31, L"%d", g_optToggleModifier);
    numBuf[31] = L'\0';
    WritePrivateProfileStringW(L"General", L"toggle_aim_modifier", numBuf, g_iniPath);
    _snwprintf(numBuf, 31, L"%d", g_optAimMode);
    numBuf[31] = L'\0';
    WritePrivateProfileStringW(L"General", L"aim_mode", numBuf, g_iniPath);
    WritePrivateProfileStringW(L"General", L"dshk_slider_fire", g_optDshkSliderFire ? L"1" : L"0", g_iniPath);
    WritePrivateProfileStringW(L"General", L"dshk_suppress_toggle", g_optDshkSuppressToggle ? L"1" : L"0", g_iniPath);
    g_optDshkDblClickMs = clamp_dblclick_ms(g_optDshkDblClickMs);
    _snwprintf(numBuf, 31, L"%d", g_optDshkDblClickMs);
    numBuf[31] = L'\0';
    WritePrivateProfileStringW(L"General", L"dshk_dblclick_ms", numBuf, g_iniPath);
    g_optDshkBurstRounds = clamp_dshk_burst_rounds(g_optDshkBurstRounds);
    _snwprintf(numBuf, 31, L"%d", g_optDshkBurstRounds);
    numBuf[31] = L'\0';
    WritePrivateProfileStringW(L"General", L"dshk_burst_rounds", numBuf, g_iniPath);
    g_optDshkBurstPauseMs = clamp_dshk_burst_pause_ms(g_optDshkBurstPauseMs);
    _snwprintf(numBuf, 31, L"%d", g_optDshkBurstPauseMs);
    numBuf[31] = L'\0';
    WritePrivateProfileStringW(L"General", L"dshk_burst_pause_ms", numBuf, g_iniPath);
    WritePrivateProfileStringW(L"General", L"auto_reload_on_empty", g_optAutoReload ? L"1" : L"0", g_iniPath);
    WritePrivateProfileStringW(L"General", L"show_indicator", g_optShowIndicator ? L"1" : L"0", g_iniPath);
    WritePrivateProfileStringW(L"General", L"disable_ai_auto_aim", g_optDisableAiAutoAim ? L"1" : L"0", g_iniPath);
    WritePrivateProfileStringW(L"General", L"tactical_reload", g_optTacticalReload ? L"1" : L"0", g_iniPath);
    _snwprintf(numBuf, 31, L"%d", g_optReloadKey);
    numBuf[31] = L'\0';
    WritePrivateProfileStringW(L"General", L"reload_key", numBuf, g_iniPath);
    _snwprintf(numBuf, 31, L"%d", g_optReloadModifier);
    numBuf[31] = L'\0';
    WritePrivateProfileStringW(L"General", L"reload_modifier", numBuf, g_iniPath);
    WritePrivateProfileStringW(L"General", L"crouch_key_enabled", g_optCrouchKeyEnabled ? L"1" : L"0", g_iniPath);
    _snwprintf(numBuf, 31, L"%d", g_optCrouchKey);
    numBuf[31] = L'\0';
    WritePrivateProfileStringW(L"General", L"crouch_key", numBuf, g_iniPath);
    _snwprintf(numBuf, 31, L"%d", g_optCrouchModifier);
    numBuf[31] = L'\0';
    WritePrivateProfileStringW(L"General", L"crouch_modifier", numBuf, g_iniPath);
}

static void on_option_changed(const DK2ML_Option* option, void* user) {
    (void)option;
    (void)user;
    if (!g_optEnabled) {
        clear_all_runtime_state();
    } else if (!g_optDshkSuppressToggle) {
        clear_all_dshk_suppress();
    }
    save_settings();
}

static void on_reset_keybind(const DK2ML_Option* option, void* user) {
    (void)option;
    (void)user;
    g_optToggleKey = 0x46; /* VK 'F' */
    g_optToggleModifier = 0;
    save_settings();
    if (g_api) {
        g_api->Log("Direct-Aim toggle keybind reset to default (F)");
    }
}

static void on_reset_reload_keybind(const DK2ML_Option* option, void* user) {
    (void)option;
    (void)user;
    g_optReloadKey = 0x52; /* VK 'R' */
    g_optReloadModifier = 0;
    save_settings();
    if (g_api) {
        g_api->Log("Tactical Reload keybind reset to default (R)");
    }
}

static void on_reset_crouch_keybind(const DK2ML_Option* option, void* user) {
    (void)option;
    (void)user;
    g_optCrouchKey = 0x43; /* VK 'C' */
    g_optCrouchModifier = 0;
    save_settings();
    if (g_api) {
        g_api->Log("Crouch keybind reset to default (C)");
    }
}

/* --- Loader lifecycle events --- */

static void on_state_changed(const DK2ML_Event* ev, void* user) {
    (void)user;
    if (!ev) return;
    g_inRunningMission = (ev->newState == g_gameStateRunning);
    if (!g_inRunningMission) {
        clear_all_runtime_state();
    }
}

static void on_map_loaded(const DK2ML_Event* ev, void* user) {
    (void)ev;
    (void)user;
    clear_all_runtime_state();
}

/* --- Floating Direct-Fire Diamond Indicator (DK2ML_EVENT_FRAME) --- */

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
    const uint8_t* cam = (const uint8_t*)gameClient + g_offGameClientCamera;
    const float* matView = (const float*)(cam + g_offCameraMatView);
    const float* matProj = (const float*)(cam + g_offCameraMatProj);

    Vec4 wPos = {worldPos.x, worldPos.y, worldPos.z, 1.0f};
    Vec4 viewPos = mat4_mul_vec4(matView, wPos);
    Vec4 clipPos = mat4_mul_vec4(matProj, viewPos);
    if (clipPos.w <= 0.05f) return false;

    float invW = 1.0f / clipPos.w;
    float ndcX = clipPos.x * invW;
    float ndcY = clipPos.y * invW;
    if (ndcX < -1.2f || ndcX > 1.2f || ndcY < -1.2f || ndcY > 1.2f) return false;

    outScreen->x = (ndcX + 1.0f) * 0.5f * displaySize.x;
    outScreen->y = (1.0f - ndcY) * 0.5f * displaySize.y;
    return true;
}

static uint32_t draw_tactical_diamond_base(void* dl, Vec2 center, float halfDiag, float scale) {
    /* 45-degree rotated diamond matching the exact vivid tactical yellow and
     * crisp dark silhouette of DK2's native status icons (calibrated for DK2's
     * OpenGL sRGB framebuffer so it stays saturated yellow without washing out). */
    float r = halfDiag;
    float innerR = r - (1.6f * scale);
    if (innerR < 4.0f) innerR = r * 0.85f;

    Vec2 outerPts[4] = {
        {center.x, center.y - r},
        {center.x + r, center.y},
        {center.x, center.y + r},
        {center.x - r, center.y},
    };
    Vec2 innerPts[4] = {
        {center.x, center.y - innerR},
        {center.x + innerR, center.y},
        {center.x, center.y + innerR},
        {center.x - innerR, center.y},
    };

    const uint32_t colBevel   = IM_COL32(255, 200, 4, 255); /* bright yellow bevel */
    const uint32_t colFill    = IM_COL32(255, 168, 0, 255); /* vivid native yellow core */
    const uint32_t colOutline = IM_COL32(2, 3, 4, 255);     /* crisp dark charcoal outline */
    const uint32_t colIcon    = IM_COL32(1, 2, 3, 255);     /* crisp dark charcoal glyph */

    /* Subtle drop shadow so marker separates cleanly from circle ring & terrain */
    Vec2 shadowPts[4];
    float shOff = 1.3f * scale;
    for (int i = 0; i < 4; ++i) {
        shadowPts[i].x = outerPts[i].x;
        shadowPts[i].y = outerPts[i].y + shOff;
    }
    g_fnDrawAddConvexPolyFilled(dl, shadowPts, 4, IM_COL32(0, 0, 0, 110));

    /* Outer bright yellow bevel + vivid yellow core + crisp dark outer contour */
    g_fnDrawAddConvexPolyFilled(dl, outerPts, 4, colBevel);
    g_fnDrawAddConvexPolyFilled(dl, innerPts, 4, colFill);
    g_fnDrawAddPolyline(dl, outerPts, 4, colOutline, g_imguiDrawFlagsClosed, 1.35f * scale);

    return colIcon;
}

static void draw_direct_fire_badge(void* dl, Vec2 center, float halfDiag, float scale) {
    float r = halfDiag;
    uint32_t colIcon = draw_tactical_diamond_base(dl, center, halfDiag, scale);

    /* Bold dark tactical crosshair reticle matching the weight of native icons */
    float ringR = r * 0.38f;
    float tickIn = r * 0.22f;
    float tickOut = r * 0.62f;
    float lineW = r * 0.145f;
    if (lineW < 1.5f) lineW = 1.5f;

    g_fnDrawAddCircle(dl, &center, ringR, colIcon, 24, lineW);
    g_fnDrawAddCircleFilled(dl, &center, r * 0.125f, colIcon, 12);

    Vec2 a, b;
    a.x = center.x; a.y = center.y - tickOut;
    b.x = center.x; b.y = center.y - tickIn;
    g_fnDrawAddLine(dl, &a, &b, colIcon, lineW);

    a.x = center.x; a.y = center.y + tickIn;
    b.x = center.x; b.y = center.y + tickOut;
    g_fnDrawAddLine(dl, &a, &b, colIcon, lineW);

    a.x = center.x - tickOut; a.y = center.y;
    b.x = center.x - tickIn;  b.y = center.y;
    g_fnDrawAddLine(dl, &a, &b, colIcon, lineW);

    a.x = center.x + tickIn;  a.y = center.y;
    b.x = center.x + tickOut; b.y = center.y;
    g_fnDrawAddLine(dl, &a, &b, colIcon, lineW);
}

static void draw_tapered_ray(void* dl, Vec2 origin, float angleDeg, float d0, float d1,
                             float w0, float w1, uint32_t col) {
    float rad = angleDeg * (PI_F / 180.0f);
    float ux = cosf(rad);
    float uy = sinf(rad);
    /* Clockwise +90 deg perpendicular in Y-down screen coordinates */
    float px = -uy;
    float py = ux;

    float sx = origin.x + ux * d0;
    float sy = origin.y + uy * d0;
    float ex = origin.x + ux * d1;
    float ey = origin.y + uy * d1;

    Vec2 quad[4] = {
        {sx - px * w0, sy - py * w0},
        {ex - px * w1, ey - py * w1},
        {ex + px * w1, ey + py * w1},
        {sx + px * w0, sy + py * w0},
    };
    g_fnDrawAddConvexPolyFilled(dl, quad, 4, col);
}

static void draw_dshk_suppress_badge(void* dl, Vec2 center, float halfDiag, float scale) {
    float r = halfDiag;
    uint32_t colIcon = draw_tactical_diamond_base(dl, center, halfDiag, scale);

    /* DK2 native suppressive-fire silhouette (bullet/muzzle origin at lower-left
     * + muzzle flash core + fanning cone of 5 tapered fire rays + lower spark)
     * rendered in matching dark charcoal inside the tactical yellow diamond. */
    Vec2 apex = {center.x - r * 0.15f, center.y + r * 0.05f};

    /* Bullet / muzzle body behind apex along cone axis (-26 deg up-right) */
    const float axisRad = -26.0f * (PI_F / 180.0f);
    float ax = cosf(axisRad);
    float ay = sinf(axisRad);
    float px = -ay;
    float py = ax;

    float sBack = -0.32f * r;
    float sShld = -0.15f * r;
    float sNose = -0.10f * r;
    float wBody = 0.080f * r;
    float wNose = 0.044f * r;
    if (wBody < 1.1f) wBody = 1.1f;
    if (wNose < 0.6f) wNose = 0.6f;

    Vec2 bulletPts[6] = {
        {apex.x + ax * sBack - px * wBody, apex.y + ay * sBack - py * wBody},
        {apex.x + ax * sShld - px * wBody, apex.y + ay * sShld - py * wBody},
        {apex.x + ax * sNose - px * wNose, apex.y + ay * sNose - py * wNose},
        {apex.x + ax * sNose + px * wNose, apex.y + ay * sNose + py * wNose},
        {apex.x + ax * sShld + px * wBody, apex.y + ay * sShld + py * wBody},
        {apex.x + ax * sBack + px * wBody, apex.y + ay * sBack + py * wBody},
    };
    g_fnDrawAddConvexPolyFilled(dl, bulletPts, 6, colIcon);

    /* Compact muzzle flash core just ahead of bullet tip (crisp yellow separation gap) */
    Vec2 rayOrigin = {center.x - r * 0.11f, center.y + r * 0.03f};
    float coreR = r * 0.070f;
    if (coreR < 1.0f) coreR = 1.0f;
    g_fnDrawAddCircleFilled(dl, &rayOrigin, coreR, colIcon, 12);

    /* 5 bold tapered suppressive-fire rays fanning toward upper-right */
    static const struct {
        float angleDeg;
        float d0;
        float d1;
        float w0;
        float w1;
    } kRays[6] = {
        {-68.0f, 0.04f, 0.56f, 0.022f, 0.052f},
        {-47.0f, 0.04f, 0.57f, 0.022f, 0.054f},
        {-26.0f, 0.04f, 0.59f, 0.024f, 0.056f},
        { -5.0f, 0.04f, 0.62f, 0.022f, 0.054f},
        {+16.0f, 0.04f, 0.52f, 0.022f, 0.050f},
        {+38.0f, 0.10f, 0.30f, 0.018f, 0.036f}, /* short bottom muzzle accent */
    };

    for (int i = 0; i < 6; ++i) {
        draw_tapered_ray(dl, rayOrigin, kRays[i].angleDeg,
                         kRays[i].d0 * r, kRays[i].d1 * r,
                         kRays[i].w0 * r, kRays[i].w1 * r, colIcon);
    }
}

static void draw_badge_for_human(void* gameClient, void* dl, Vec2 displaySize, float scale,
                                 const void* targetHuman, bool isDshkSuppress) {
    if (!targetHuman) return;

    /* Project the trooper's ground selection ring center & measure its exact
     * screen-space pixel radius so our diamond sits on the 10-o'clock rim
     * (mirror opposite of the upper-right native status diamond) at any zoom. */
    const Vec3* origin = (const Vec3*)((const uint8_t*)targetHuman + g_offEntityOrigin);
    Vec3 ringWorldCenter = {origin->x, origin->y + 0.05f, origin->z};
    Vec2 ringCenter = {0.0f, 0.0f};
    if (!project_world_to_screen(gameClient, ringWorldCenter, displaySize, &ringCenter)) return;

    const float ringWorldR = 0.56f;
    Vec2 pX = {0.0f, 0.0f};
    Vec2 pZ = {0.0f, 0.0f};
    float ringPx = 0.0f;
    int samples = 0;
    Vec3 worldPlusX = {origin->x + ringWorldR, origin->y + 0.05f, origin->z};
    Vec3 worldPlusZ = {origin->x, origin->y + 0.05f, origin->z + ringWorldR};
    if (project_world_to_screen(gameClient, worldPlusX, displaySize, &pX)) {
        float dx = pX.x - ringCenter.x;
        float dy = pX.y - ringCenter.y;
        ringPx += sqrtf(dx * dx + dy * dy);
        samples++;
    }
    if (project_world_to_screen(gameClient, worldPlusZ, displaySize, &pZ)) {
        float dx = pZ.x - ringCenter.x;
        float dy = pZ.y - ringCenter.y;
        ringPx += sqrtf(dx * dx + dy * dy);
        samples++;
    }

    if (samples > 0) {
        ringPx /= (float)samples;
    } else {
        ringPx = 38.0f * scale;
    }
    if (ringPx < 16.0f * scale) ringPx = 16.0f * scale;

    /* 10-o'clock rim position (exact mirror of the upper-right sprint/silent badge) */
    Vec2 badgePos;
    badgePos.x = ringCenter.x - ringPx * 0.82f;
    badgePos.y = ringCenter.y - ringPx * 0.57f;

    /* Match the exact size ratio of DK2's native ring diamonds across zoom levels */
    float halfDiag = ringPx * 0.275f;
    float minDiag = 9.0f * scale;
    float maxDiag = 20.0f * scale;
    if (halfDiag < minDiag) halfDiag = minDiag;
    if (halfDiag > maxDiag) halfDiag = maxDiag;

    if (isDshkSuppress) {
        draw_dshk_suppress_badge(dl, badgePos, halfDiag, scale);
    } else {
        draw_direct_fire_badge(dl, badgePos, halfDiag, scale);
    }
}

static void on_frame(const DK2ML_Event* ev, void* user) {
    (void)user;
    if (ev && ev->newState == g_gameStateRunning) {
        dwc_coop_tick_send();
        dwc_coop_host_broadcast_badges();
    }
    if (!g_optEnabled || !g_optShowIndicator || !g_hudAvailable) return;
    if (!ev || ev->newState != g_gameStateRunning) return;

    void* gameClient = ev->gameClient ? ev->gameClient : (g_ppGameClient ? *g_ppGameClient : NULL);
    void* gameInput = g_ppGameInput ? *g_ppGameInput : NULL;
    if (!gameClient || !gameInput) return;

    void* gameGui = g_ppGameGUI ? *g_ppGameGUI : NULL;
    if (gameGui && g_fnIsAnyMenuOpened && g_fnIsAnyMenuOpened(gameGui)) return;

    /* Collect all units that should display a yellow diamond badge:
     *   1. The unit currently under direct manual control (crosshair icon; or
     *      suppressive-fire icon if it is a mounted DShK with suppressive fire ON)
     *   2. Any mounted DShK gunner(s) with double-click suppressive fire active
     *      (native suppressive-fire icon)
     */
    const void* badgeHumans[MAX_DSHK_SUPPRESS + MAX_REMOTE_BADGES + 1];
    uint32_t badgeIds[MAX_DSHK_SUPPRESS + MAX_REMOTE_BADGES + 1];
    bool badgeIsSuppress[MAX_DSHK_SUPPRESS + MAX_REMOTE_BADGES + 1];
    int badgeCount = 0;

    void* targetHuman = NULL;

    if (g_optDshkSliderFire && g_activeDshkSlider && g_dshkSliderHumanId != 0 && is_key_down_vk(VK_LBUTTON)) {
        void* h = pool_lookup(gameClient, g_dshkSliderHumanId, g_ppHumanClientType ? *g_ppHumanClientType : NULL);
        if (is_friendly_live_client_human(h)) {
            uint32_t mountedId = *(const uint32_t*)((const uint8_t*)h + g_offHumanClientMountedId);
            if (mountedId != 0) {
                targetHuman = h;
            }
        }
    }

    if (!targetHuman && is_key_down_vk(VK_RBUTTON)) {
        void* h = get_rclick_drag_human(gameClient, gameInput);
        if (h) {
            uint32_t mask = *(const uint32_t*)((const uint8_t*)h + g_offHumanClientOwnerMask);
            if (is_mission_running_unpaused(gameClient, mask)) {
                targetHuman = h;
            }
        }
    }

    if (!targetHuman && g_toggleAimHumanId != 0) {
        void* h = pool_lookup(gameClient, g_toggleAimHumanId, g_ppHumanClientType ? *g_ppHumanClientType : NULL);
        if (is_friendly_live_client_human(h)) {
            targetHuman = h;
        }
    }

    if (targetHuman) {
        uint32_t tid = *(const uint32_t*)((const uint8_t*)targetHuman + g_offEntityId);
        uint32_t mountedId = *(const uint32_t*)((const uint8_t*)targetHuman + g_offHumanClientMountedId);
        badgeHumans[badgeCount] = targetHuman;
        badgeIds[badgeCount] = tid;
        badgeIsSuppress[badgeCount] = (g_optDshkSuppressToggle && mountedId != 0 && is_dshk_suppress_active(tid));
        badgeCount++;
    }

    if (g_optDshkSuppressToggle) {
        for (int i = 0; i < MAX_DSHK_SUPPRESS; ++i) {
            uint32_t sid = g_dshkSuppress[i].humanId;
            if (sid == 0) continue;
            bool dup = false;
            for (int j = 0; j < badgeCount; ++j) {
                if (badgeIds[j] == sid) { dup = true; break; }
            }
            if (dup) continue;
            void* h = pool_lookup(gameClient, sid, g_ppHumanClientType ? *g_ppHumanClientType : NULL);
            if (!is_friendly_live_client_human(h)) continue;
            uint32_t mountedId = *(const uint32_t*)((const uint8_t*)h + g_offHumanClientMountedId);
            if (mountedId == 0) continue;
            badgeHumans[badgeCount] = h;
            badgeIds[badgeCount] = sid;
            badgeIsSuppress[badgeCount] = true;
            badgeCount++;
        }
    }

    if (dwc_coop_is_multiplayer()) {
        for (int i = 0; i < MAX_REMOTE_BADGES; ++i) {
            uint32_t rid = g_remoteBadges[i].humanId;
            int32_t rmode = g_remoteBadges[i].mode;
            if (rid == 0 || rmode <= 0) continue;
            bool dup = false;
            for (int j = 0; j < badgeCount; ++j) {
                if (badgeIds[j] == rid) { dup = true; break; }
            }
            if (dup) continue;
            void* h = pool_lookup(gameClient, rid, g_ppHumanClientType ? *g_ppHumanClientType : NULL);
            if (!h) continue;
            float hp = *(const float*)((const uint8_t*)h + g_offEntityHealth);
            if (!(hp > 0.0f)) continue;
            badgeHumans[badgeCount] = h;
            badgeIds[badgeCount] = rid;
            badgeIsSuppress[badgeCount] = (rmode == 2);
            badgeCount++;
        }
    }

    if (badgeCount == 0) return;

    void* ctx = g_ppImGuiContext ? *g_ppImGuiContext : NULL;
    if (!ctx) return;

    const Vec2* displaySizePtr = (const Vec2*)((const uint8_t*)ctx + g_offImGuiCtxIO + g_offImGuiIODisplaySize);
    Vec2 displaySize = *displaySizePtr;
    if (displaySize.x <= 1.0f || displaySize.y <= 1.0f) return;

    float scale = displaySize.y / 1080.0f;
    if (scale < 0.75f) scale = 0.75f;
    if (scale > 1.75f) scale = 1.75f;

    if (g_fnImGuiBegin("##DirectWeaponControlHUD", NULL, g_imguiOverlayFlags)) {
        void* win = *(void**)((uint8_t*)ctx + g_offImGuiCtxCurrentWin);
        if (win) {
            void* dl = *(void**)((uint8_t*)win + g_offImGuiWinDrawList);
            if (dl) {
                Vec2 clipMin = {0.0f, 0.0f};
                g_fnDrawPushClipRect(dl, clipMin, displaySize, false);
                for (int i = 0; i < badgeCount; ++i) {
                    draw_badge_for_human(gameClient, dl, displaySize, scale,
                                         badgeHumans[i], badgeIsSuppress[i]);
                }
                g_fnDrawPopClipRect(dl);
            }
        }
    }
    g_fnImGuiEnd();
}

/* --- Hook 1: GameInput::Update (per-frame input coordinator) --- */
static int hook_game_input_update_pre(DK2ML_Regs* regs, void* user) {
    (void)user;
    void* gameInput = (void*)DK2ML_Arg(regs, 0);
    void* gameClient = g_ppGameClient ? *g_ppGameClient : NULL;
    if (!g_optEnabled || !gameClient || !gameInput) {
        clear_all_runtime_state();
        return DK2ML_CALL_ORIGINAL;
    }

    int32_t state = *(const int32_t*)((const uint8_t*)gameClient + g_offGameClientState);
    g_inRunningMission = (state == (int32_t)g_gameStateRunning);
    if (!g_inRunningMission || !game_window_focused()) {
        g_req.active = false;
        g_req.holdFire = false;
        g_req.pendingSingleShot = false;
        g_prevToggleKeyDown = false;
        g_prevReloadKeyDown = false;
        g_prevCrouchKeyDown = false;
        g_prevCtrlDown = false;
        g_prevShiftDown = false;
        g_prevAltDown = false;
        g_prevToggleComboDown = false;
        g_prevReloadComboDown = false;
        g_prevCrouchComboDown = false;
        g_prevLmbDown = false;
        g_prevRmbDown = false;
        g_dshkLastClickTick = 0;
        return DK2ML_CALL_ORIGINAL;
    }

    void* gameGui = g_ppGameGUI ? *g_ppGameGUI : NULL;
    bool menuOpen = (gameGui && g_fnIsAnyMenuOpened && g_fnIsAnyMenuOpened(gameGui));
    if (menuOpen) {
        g_req.active = false;
        g_req.holdFire = false;
        g_req.pendingSingleShot = false;
        g_activeDshkSlider = NULL;
        g_dshkSliderHumanId = 0;
        g_dshkLastClickTick = 0;
        g_prevToggleKeyDown = is_key_down_vk(g_optToggleKey);
        g_prevReloadKeyDown = is_key_down_vk(g_optReloadKey);
        g_prevCrouchKeyDown = is_key_down_vk(g_optCrouchKey);
        g_prevCtrlDown = is_key_down_vk(VK_CONTROL);
        g_prevShiftDown = is_key_down_vk(VK_SHIFT);
        g_prevAltDown = is_key_down_vk(VK_MENU);
        g_prevToggleComboDown = false;
        g_prevReloadComboDown = false;
        g_prevCrouchComboDown = false;
        g_prevLmbDown = is_key_down_vk(VK_LBUTTON);
        g_prevRmbDown = is_key_down_vk(VK_RBUTTON);
        return DK2ML_CALL_ORIGINAL;
    }

    bool lmbDown = is_key_down_vk(VK_LBUTTON);
    bool rmbDown = is_key_down_vk(VK_RBUTTON);
    bool toggleKeyDown = is_key_down_vk(g_optToggleKey);
    bool reloadKeyDown = is_key_down_vk(g_optReloadKey);
    bool crouchKeyDown = is_key_down_vk(g_optCrouchKey);
    bool ctrlDown = is_key_down_vk(VK_CONTROL);
    bool shiftDown = is_key_down_vk(VK_SHIFT);
    bool altDown = is_key_down_vk(VK_MENU);

    bool lmbJustDown = lmbDown && !g_prevLmbDown;
    bool rmbJustDown = rmbDown && !g_prevRmbDown;
    bool primaryJustDown = toggleKeyDown && !g_prevToggleKeyDown;
    bool reloadPrimaryJustDown = reloadKeyDown && !g_prevReloadKeyDown;
    bool crouchPrimaryJustDown = crouchKeyDown && !g_prevCrouchKeyDown;
    bool ctrlJustDown = ctrlDown && !g_prevCtrlDown;
    bool shiftJustDown = shiftDown && !g_prevShiftDown;
    bool altJustDown = altDown && !g_prevAltDown;

    /* Exact modifier combo evaluation for Direct-Aim toggle */
    bool modCtrl = false, modShift = false, modAlt = false;
    decode_modifier_choice(g_optToggleModifier, &modCtrl, &modShift, &modAlt);
    bool needCtrl = modCtrl && !is_ctrl_vk(g_optToggleKey);
    bool needShift = modShift && !is_shift_vk(g_optToggleKey);
    bool needAlt = modAlt && !is_alt_vk(g_optToggleKey);

    bool ctrlOk = is_ctrl_vk(g_optToggleKey) ? true : (ctrlDown == needCtrl);
    bool shiftOk = is_shift_vk(g_optToggleKey) ? true : (shiftDown == needShift);
    bool altOk = is_alt_vk(g_optToggleKey) ? true : (altDown == needAlt);

    bool comboDown = (g_optToggleKey > 0) && toggleKeyDown && ctrlOk && shiftOk && altOk;
    bool anyRequiredJustDown = primaryJustDown ||
                               (needCtrl && ctrlJustDown) ||
                               (needShift && shiftJustDown) ||
                               (needAlt && altJustDown);
    bool toggleJustDown = comboDown && !g_prevToggleComboDown && anyRequiredJustDown;

    /* Exact modifier combo evaluation for Tactical Reload on the Move */
    bool rModCtrl = false, rModShift = false, rModAlt = false;
    decode_modifier_choice(g_optReloadModifier, &rModCtrl, &rModShift, &rModAlt);
    bool rNeedCtrl = rModCtrl && !is_ctrl_vk(g_optReloadKey);
    bool rNeedShift = rModShift && !is_shift_vk(g_optReloadKey);
    bool rNeedAlt = rModAlt && !is_alt_vk(g_optReloadKey);

    bool rCtrlOk = is_ctrl_vk(g_optReloadKey) ? true : (ctrlDown == rNeedCtrl);
    bool rShiftOk = is_shift_vk(g_optReloadKey) ? true : (shiftDown == rNeedShift);
    bool rAltOk = is_alt_vk(g_optReloadKey) ? true : (altDown == rNeedAlt);

    bool reloadComboDown = g_optTacticalReload && (g_optReloadKey > 0) && reloadKeyDown && rCtrlOk && rShiftOk && rAltOk;
    bool rAnyRequiredJustDown = reloadPrimaryJustDown ||
                                (rNeedCtrl && ctrlJustDown) ||
                                (rNeedShift && shiftJustDown) ||
                                (rNeedAlt && altJustDown);
    bool reloadJustDown = reloadComboDown && !g_prevReloadComboDown && rAnyRequiredJustDown;

    /* Exact modifier combo evaluation for Crouch Key */
    bool cModCtrl = false, cModShift = false, cModAlt = false;
    decode_modifier_choice(g_optCrouchModifier, &cModCtrl, &cModShift, &cModAlt);
    bool cNeedCtrl = cModCtrl && !is_ctrl_vk(g_optCrouchKey);
    bool cNeedShift = cModShift && !is_shift_vk(g_optCrouchKey);
    bool cNeedAlt = cModAlt && !is_alt_vk(g_optCrouchKey);

    bool cCtrlOk = is_ctrl_vk(g_optCrouchKey) ? true : (ctrlDown == cNeedCtrl);
    bool cShiftOk = is_shift_vk(g_optCrouchKey) ? true : (shiftDown == cNeedShift);
    bool cAltOk = is_alt_vk(g_optCrouchKey) ? true : (altDown == cNeedAlt);

    bool crouchComboDown = g_optCrouchKeyEnabled && (g_optCrouchKey > 0) && crouchKeyDown && cCtrlOk && cShiftOk && cAltOk;
    bool cAnyRequiredJustDown = crouchPrimaryJustDown ||
                                (cNeedCtrl && ctrlJustDown) ||
                                (cNeedShift && shiftJustDown) ||
                                (cNeedAlt && altJustDown);
    bool crouchJustDown = crouchComboDown && !g_prevCrouchComboDown && cAnyRequiredJustDown;

    g_prevLmbDown = lmbDown;
    g_prevRmbDown = rmbDown;
    g_prevToggleKeyDown = toggleKeyDown;
    g_prevReloadKeyDown = reloadKeyDown;
    g_prevCrouchKeyDown = crouchKeyDown;
    g_prevCtrlDown = ctrlDown;
    g_prevShiftDown = shiftDown;
    g_prevAltDown = altDown;
    g_prevToggleComboDown = comboDown;
    g_prevReloadComboDown = reloadComboDown;
    g_prevCrouchComboDown = crouchComboDown;

    /* Tactical Reload on the Move (default R): triggers non-blocking reload on
     * the actively controlled or selected trooper so they keep moving along their
     * path and freely obey Look-At / RMB-drag / Direct-Aim commands! */
    if (reloadJustDown) {
        void* reloadTarget = NULL;
        if (g_optDshkSliderFire && g_activeDshkSlider && g_dshkSliderHumanId != 0 && lmbDown) {
            reloadTarget = pool_lookup(gameClient, g_dshkSliderHumanId, g_ppHumanClientType ? *g_ppHumanClientType : NULL);
            if (!is_friendly_live_client_human(reloadTarget)) reloadTarget = NULL;
        }
        if (!reloadTarget && rmbDown) {
            reloadTarget = get_rclick_drag_human(gameClient, gameInput);
        }
        if (!reloadTarget && g_toggleAimHumanId != 0) {
            reloadTarget = pool_lookup(gameClient, g_toggleAimHumanId, g_ppHumanClientType ? *g_ppHumanClientType : NULL);
            if (!is_friendly_live_client_human(reloadTarget)) reloadTarget = NULL;
        }
        if (!reloadTarget) {
            reloadTarget = get_selected_friendly_human(gameClient, gameInput);
        }
        if (reloadTarget) {
            uint32_t rid = *(const uint32_t*)((const uint8_t*)reloadTarget + g_offEntityId);
            if (dwc_coop_is_guest()) {
                char msg[DWC_COOP_MSG_LEN];
                snprintf(msg, sizeof(msg), "\x01" "DR%u", rid);
                dwc_coop_queue_msg(msg);
            } else {
                queue_tactical_reload(rid);
            }
            if (!g_loggedTacticalReload) {
                char rBindBuf[64];
                format_reload_keybind(rBindBuf, sizeof(rBindBuf));
                g_loggedTacticalReload = true;
                g_api->Log("Tactical Reload on the Move triggered on trooper %u (bind=%s)", rid, rBindBuf);
            }
        }
    }

    /* Crouch Key (default C): toggles crouch/stand on the actively controlled
     * or selected friendly trooper using native Human_Server::CmdQueueCrouch. */
    if (crouchJustDown) {
        void* crouchTarget = NULL;
        if (rmbDown) {
            crouchTarget = get_rclick_drag_human(gameClient, gameInput);
        }
        if (!crouchTarget && g_toggleAimHumanId != 0) {
            crouchTarget = pool_lookup(gameClient, g_toggleAimHumanId, g_ppHumanClientType ? *g_ppHumanClientType : NULL);
            if (!is_friendly_live_client_human(crouchTarget)) crouchTarget = NULL;
        }
        if (!crouchTarget) {
            crouchTarget = get_selected_friendly_human(gameClient, gameInput);
        }
        if (crouchTarget) {
            uint32_t mountedId = *(const uint32_t*)((const uint8_t*)crouchTarget + g_offHumanClientMountedId);
            if (mountedId == 0) {
                uint32_t cid = *(const uint32_t*)((const uint8_t*)crouchTarget + g_offEntityId);
                if (dwc_coop_is_guest()) {
                    char msg[DWC_COOP_MSG_LEN];
                    snprintf(msg, sizeof(msg), "\x01" "DC%u", cid);
                    dwc_coop_queue_msg(msg);
                } else {
                    queue_crouch_toggle(cid);
                }
                if (!g_loggedCrouchToggle) {
                    char cBindBuf[64];
                    format_crouch_keybind(cBindBuf, sizeof(cBindBuf));
                    g_loggedCrouchToggle = true;
                    g_api->Log("Crouch Key toggle triggered on trooper %u (bind=%s)", cid, cBindBuf);
                }
            }
        }
    }

    /* Safety cleanup if LMB was released off-widget while dragging DShK slider */
    if (g_activeDshkSlider && !lmbDown) {
        g_activeDshkSlider = NULL;
        g_dshkSliderHumanId = 0;
    }

    /* Validate existing Direct-Aim Toggle target */
    if (g_toggleAimHumanId != 0) {
        void* h = pool_lookup(gameClient, g_toggleAimHumanId, g_ppHumanClientType ? *g_ppHumanClientType : NULL);
        if (!is_friendly_live_client_human(h)) {
            g_toggleAimHumanId = 0;
        }
    }

    /* Toggle keybind switches Direct-Aim mode on/off for the selected unit */
    if (toggleJustDown) {
        void* sel = get_selected_friendly_human(gameClient, gameInput);
        uint32_t selId = sel ? *(const uint32_t*)((const uint8_t*)sel + g_offEntityId) : 0;
        if (g_toggleAimHumanId != 0 && (selId == 0 || selId == g_toggleAimHumanId)) {
            g_toggleAimHumanId = 0;
        } else if (selId != 0) {
            g_toggleAimHumanId = selId;
            if (dwc_coop_is_guest()) {
                char msg[DWC_COOP_MSG_LEN];
                snprintf(msg, sizeof(msg), "\x01" "DL%u", selId);
                dwc_coop_queue_msg(msg);
            } else {
                g_pendingClearLookAtHumanId = selId;
            }
            if (!g_loggedToggleAim) {
                char bindBuf[64];
                format_keybind(bindBuf, sizeof(bindBuf));
                g_loggedToggleAim = true;
                g_api->Log("Direct-Aim toggle activated on trooper %u (bind=%s)", selId, bindBuf);
            }
        }
    }

    /* Resolve active control mode in priority order:
     *   1. Mode C: DShK tilt-arc slider (LMB held on arrow + RMB tap/hold fire)
     *   2. Mode A: Vanilla Right-Click drag aim (RMB held + LMB tap/hold fire)
     *   3. Mode B: Direct-Aim Toggle keybind (mouse aims + LMB tap/hold fire)
     */

    /* --- Mode C: DShK white tilt-arc slider --- */
    if (g_optDshkSliderFire && g_activeDshkSlider && g_dshkSliderHumanId != 0 && lmbDown) {
        void* h = pool_lookup(gameClient, g_dshkSliderHumanId, g_ppHumanClientType ? *g_ppHumanClientType : NULL);
        if (is_friendly_live_client_human(h)) {
            uint32_t mountedId = *(const uint32_t*)((const uint8_t*)h + g_offHumanClientMountedId);
            uint32_t mask = *(const uint32_t*)((const uint8_t*)h + g_offHumanClientOwnerMask);
            if (mountedId != 0 && is_mission_running_unpaused(gameClient, mask)) {
                g_req.active = true;
                g_req.steerAim = false; /* vanilla slider steers the barrel */
                g_req.isDshkSlider = true;
                g_req.humanId = g_dshkSliderHumanId;
                g_req.holdFire = rmbDown;
                if (rmbJustDown) {
                    g_req.pendingSingleShot = true;
                    if (!g_loggedDshkSliderFire) {
                        g_loggedDshkSliderFire = true;
                        g_api->Log("DShK tilt-slider manual fire triggered (human=%u, mounted=%u)",
                                   g_dshkSliderHumanId, mountedId);
                    }
                }
                dwc_coop_send_guest_fire_state(rmbJustDown);
                return DK2ML_CALL_ORIGINAL;
            }
        }
    }

    /* --- Mode A: Vanilla Right-Click drag aim --- */
    void* rclickHuman = get_rclick_drag_human(gameClient, gameInput);
    if (rclickHuman && rmbDown) {
        uint32_t mask = *(const uint32_t*)((const uint8_t*)rclickHuman + g_offHumanClientOwnerMask);
        if (is_mission_running_unpaused(gameClient, mask)) {
            uint32_t hid = *(const uint32_t*)((const uint8_t*)rclickHuman + g_offEntityId);
            Vec3 worldPos = {0.0f, 0.0f, 0.0f};
            if (g_pCursorPos && g_fnConvertScreenToMap) {
                g_fnConvertScreenToMap(gameClient, &worldPos, g_pCursorPos->x, g_pCursorPos->y);
            }
            if (g_req.humanId != hid) {
                g_req.pendingSingleShot = false;
            }
            g_req.active = true;
            g_req.steerAim = (lmbDown || g_req.pendingSingleShot);
            g_req.isDshkSlider = false;
            g_req.humanId = hid;
            g_req.targetWorldPos = worldPos;
            g_req.holdFire = lmbDown;
            if (lmbJustDown) {
                g_req.pendingSingleShot = true;
                if (!g_loggedRmbFire) {
                    g_loggedRmbFire = true;
                    g_api->Log("RMB-aim + LMB manual fire triggered (human=%u)", hid);
                }
            }
            dwc_coop_send_guest_fire_state(lmbJustDown);
            return DK2ML_CALL_ORIGINAL;
        }
    }

    /* --- Mode B: Direct-Aim Toggle keybind --- */
    if (g_toggleAimHumanId != 0) {
        void* h = pool_lookup(gameClient, g_toggleAimHumanId, g_ppHumanClientType ? *g_ppHumanClientType : NULL);
        if (is_friendly_live_client_human(h)) {
            uint32_t mask = *(const uint32_t*)((const uint8_t*)h + g_offHumanClientOwnerMask);
            if (is_mission_running_unpaused(gameClient, mask)) {
                Vec3 worldPos = {0.0f, 0.0f, 0.0f};
                if (g_pCursorPos && g_fnConvertScreenToMap) {
                    g_fnConvertScreenToMap(gameClient, &worldPos, g_pCursorPos->x, g_pCursorPos->y);
                }
                if (g_req.humanId != g_toggleAimHumanId) {
                    g_req.pendingSingleShot = false;
                }
                g_req.active = true;
                g_req.steerAim = true;
                g_req.isDshkSlider = false;
                g_req.humanId = g_toggleAimHumanId;
                g_req.targetWorldPos = worldPos;
                g_req.holdFire = lmbDown;
                if (lmbJustDown) {
                    g_req.pendingSingleShot = true;
                }
                dwc_coop_send_guest_fire_state(lmbJustDown);
                return DK2ML_CALL_ORIGINAL;
            }
        }
    }

    /* No manual direct-fire mode active this frame */
    g_req.active = false;
    g_req.steerAim = false;
    g_req.isDshkSlider = false;
    g_req.holdFire = false;
    g_req.pendingSingleShot = false;
    dwc_coop_send_guest_fire_state(false);
    return DK2ML_CALL_ORIGINAL;
}

/* --- Hook 2: GameInput::Captured_RClickDrag (mask LMB click from cycling LookAt type) --- */
static int hook_captured_rclick_drag_pre(DK2ML_Regs* regs, void* user) {
    (void)user;
    regs->scratch[0] = 0;
    if (!g_optEnabled || !g_pButtonsJustDown) return DK2ML_CALL_ORIGINAL;

    void* gameClient = g_ppGameClient ? *g_ppGameClient : NULL;
    void* gameInput = (void*)DK2ML_Arg(regs, 0);
    void* h = get_rclick_drag_human(gameClient, gameInput);
    if (!h) return DK2ML_CALL_ORIGINAL;

    uint32_t mask = *(const uint32_t*)((const uint8_t*)h + g_offHumanClientOwnerMask);
    if (!is_mission_running_unpaused(gameClient, mask)) return DK2ML_CALL_ORIGINAL;

    /* Mask LMB just-down bit (bit 1 = 0x02) so clicking LMB to shoot never
     * cycles the LookAt waypoint type (DIR -> DIR_LOCKED -> POINT). */
    uint32_t saved = *g_pButtonsJustDown;
    if (saved & 0x02u) {
        regs->scratch[0] = 1;
        regs->scratch[1] = saved;
        *g_pButtonsJustDown = saved & ~0x02u;
    }
    return DK2ML_CALL_ORIGINAL;
}

static void hook_captured_rclick_drag_post(DK2ML_Regs* regs, void* user) {
    (void)user;
    if (regs->scratch[0] != 0 && g_pButtonsJustDown) {
        *g_pButtonsJustDown = (uint32_t)regs->scratch[1];
    }
}

/* --- Hooks 3a-c: Suppress LMB selection/path-drag while shooting in Mode A/B --- */
static int hook_block_lmb_pre(DK2ML_Regs* regs, void* user) {
    (void)user;
    if (should_block_lmb_game_input()) {
        DK2ML_SetResult(regs, 0);
        return DK2ML_SKIP_ORIGINAL;
    }
    return DK2ML_CALL_ORIGINAL;
}

/* --- Hooks 4a-c: Suppress RMB radial-menu/selection while firing on DShK slider --- */
static int hook_block_rmb_pre(DK2ML_Regs* regs, void* user) {
    (void)user;
    if (should_block_rmb_for_dshk_slider()) {
        DK2ML_SetResult(regs, 0);
        return DK2ML_SKIP_ORIGINAL;
    }
    return DK2ML_CALL_ORIGINAL;
}

/* --- Hooks 5a-b: GUI::Slider::OnCursorDown / OnCursorUp (DShK tilt-arc detection) ---
 * Signature:
 *   void GUI::Slider::OnCursorDown(GUI::Slider* self, Vec2 pos, int button)
 *   void GUI::Slider::OnCursorUp(GUI::Slider* self, Vec2 pos)
 */
static int hook_slider_cursor_down_pre(DK2ML_Regs* regs, void* user) {
    (void)user;
    if (!g_optEnabled || (!g_optDshkSliderFire && !g_optDshkSuppressToggle)) return DK2ML_CALL_ORIGINAL;

    void* slider = (void*)DK2ML_Arg(regs, 0);
    int32_t button = (int32_t)DK2ML_Arg(regs, 2);
    if (!slider) return DK2ML_CALL_ORIGINAL;

    /* While dragging a DShK tilt-slider with LMB, ignore RMB on the slider
     * itself so pressing RMB to fire never breaks the LMB drag! */
    if (g_optDshkSliderFire && g_activeDshkSlider && slider == g_activeDshkSlider && button == 2) {
        return DK2ML_SKIP_ORIGINAL;
    }

    if (button != 1) return DK2ML_CALL_ORIGINAL;

    void* gameClient = g_ppGameClient ? *g_ppGameClient : NULL;
    if (!gameClient) return DK2ML_CALL_ORIGINAL;

    uint32_t wpId = *(const uint32_t*)((const uint8_t*)slider + g_offGuiItemUserData + g_offGuiUserDataId);
    void* wp = pool_lookup(gameClient, wpId, g_ppActionWpClientType ? *g_ppActionWpClientType : NULL);
    if (!wp) return DK2ML_CALL_ORIGINAL;

    void* wpSlider = *(void**)((uint8_t*)wp + g_offActionWpClientSlider);
    if (wpSlider != slider) return DK2ML_CALL_ORIGINAL;

    uint8_t* actBase = (uint8_t*)wp + g_offActionWpClientAction;
    int32_t actType = *(const int32_t*)(actBase + g_offActionType);
    if (actType != (int32_t)g_actionMountWeapon) return DK2ML_CALL_ORIGINAL;

    uint32_t ownerId = *(const uint32_t*)(actBase + g_offActionOwnerId);
    void* human = pool_lookup(gameClient, ownerId, g_ppHumanClientType ? *g_ppHumanClientType : NULL);
    if (!is_friendly_live_client_human(human)) return DK2ML_CALL_ORIGINAL;

    uint32_t mountedId = *(const uint32_t*)((const uint8_t*)human + g_offHumanClientMountedId);
    if (mountedId == 0) return DK2ML_CALL_ORIGINAL;

    if (g_optDshkSliderFire) {
        g_activeDshkSlider = slider;
        g_dshkSliderHumanId = ownerId;
    }

    /* Double-click on the mounted DShK's tilt-arc arrow toggles independent
     * hands-free suppressive fire ON / OFF for this gunner without colliding
     * with DWC direct control of any other unit. */
    if (g_optDshkSuppressToggle && g_inRunningMission) {
        uint32_t now = GetTickCount();
        uint32_t intervalMs = (uint32_t)clamp_dblclick_ms(g_optDshkDblClickMs);
        if (g_dshkLastClickTick != 0 &&
            g_dshkLastClickSlider == slider &&
            g_dshkLastClickHumanId == ownerId &&
            (now - g_dshkLastClickTick) <= intervalMs) {
            bool activeNow = toggle_dshk_suppress(ownerId);
            if (dwc_coop_is_guest()) {
                char msg[DWC_COOP_MSG_LEN];
                snprintf(msg, sizeof(msg), "\x01" "DS%u,%d,%d,%d,%d,%d",
                         ownerId, activeNow ? 1 : 0,
                         clamp_dshk_burst_rounds(g_optDshkBurstRounds),
                         clamp_dshk_burst_pause_ms(g_optDshkBurstPauseMs),
                         g_optAutoReload ? 1 : 0, g_optTacticalReload ? 1 : 0);
                dwc_coop_queue_msg(msg);
            }
            g_dshkLastClickSlider = NULL;
            g_dshkLastClickHumanId = 0;
            g_dshkLastClickTick = 0;
            if (!g_loggedDshkSuppress) {
                g_loggedDshkSuppress = true;
                g_api->Log("DShK slider double-click suppressive fire %s (human=%u, mounted=%u, interval=%ums)",
                           activeNow ? "ON" : "OFF", ownerId, mountedId, intervalMs);
            }
        } else {
            g_dshkLastClickSlider = slider;
            g_dshkLastClickHumanId = ownerId;
            g_dshkLastClickTick = now;
        }
    }

    return DK2ML_CALL_ORIGINAL;
}

static int hook_slider_cursor_up_pre(DK2ML_Regs* regs, void* user) {
    (void)user;
    void* slider = (void*)DK2ML_Arg(regs, 0);
    if (g_activeDshkSlider && slider == g_activeDshkSlider) {
        /* If LMB is STILL held down, this OnCursorUp came from releasing RMB
         * (our DShK fire button) -> skip so the LMB slider drag continues! */
        if (g_optEnabled && g_optDshkSliderFire && is_key_down_vk(VK_LBUTTON)) {
            return DK2ML_SKIP_ORIGINAL;
        }
        g_activeDshkSlider = NULL;
        g_dshkSliderHumanId = 0;
    }
    return DK2ML_CALL_ORIGINAL;
}

/* --- Hook 7: AI::BrainPlayer::Think (suppress AI auto-aim/engage for directly controlled unit only) --- */
static bool is_unit_under_direct_control(uint32_t humanId) {
    if (humanId == 0) return false;
    if (g_optDisableAiAutoAim) {
        if (g_req.active && g_req.humanId == humanId) return true;
        if (g_toggleAimHumanId != 0 && g_toggleAimHumanId == humanId) return true;
        if (g_optDshkSuppressToggle && is_dshk_suppress_active(humanId)) return true;
    }
    for (int i = 0; i < MAX_REMOTE_REQS; ++i) {
        if (g_remoteReqs[i].active && g_remoteReqs[i].humanId == humanId && g_remoteReqs[i].disableAiAutoAim) {
            return true;
        }
    }
    return false;
}

static int hook_brain_player_think_pre(DK2ML_Regs* regs, void* user) {
    (void)user;
    if (!g_optEnabled) return DK2ML_CALL_ORIGINAL;

    void* brain = (void*)DK2ML_Arg(regs, 0);
    if (!brain) return DK2ML_CALL_ORIGINAL;

    void* owner = *(void**)((uint8_t*)brain + g_offBrainOwner);
    if (!owner) return DK2ML_CALL_ORIGINAL;

    uint32_t ownerId = *(const uint32_t*)((const uint8_t*)owner + g_offEntityId);
    if (is_unit_under_direct_control(ownerId)) {
        DK2ML_SetResult(regs, 0);
        return DK2ML_SKIP_ORIGINAL;
    }
    return DK2ML_CALL_ORIGINAL;
}

/* --- Hook 6: Human_Server::Update (post-hook: server aiming, manual firing, reload, crouch & DShK suppress) --- */
static void process_dshk_suppress_tick(void* human, int slotIdx, bool aliveFriendly, uint32_t mountedId, int32_t dtMs) {
    DshkSuppressSlot* slot = &g_dshkSuppress[slotIdx];
    if (!aliveFriendly || mountedId == 0 || (!slot->isRemote && !g_optDshkSuppressToggle)) {
        memset(slot, 0, sizeof(*slot));
        return;
    }

    void* firearm = *(void**)((uint8_t*)human + g_offHumanServerEquippedItem);
    if (!firearm) return;

    const void* tmpl = *(const void* const*)((const uint8_t*)firearm + g_offEqpTemplate);
    if (!tmpl || *(const int32_t*)((const uint8_t*)tmpl + g_offEqpTmplType) != (int32_t)g_eqpTypeFirearm) {
        return;
    }

    int32_t eqState = *(const int32_t*)((const uint8_t*)firearm + g_offEqpState);
    if (eqState == (int32_t)g_stateReloading) {
        slot->burstShotsFired = 0;
        slot->burstPauseRemainMs = 0;
        return;
    }
    if (eqState == (int32_t)g_stateGuarded || eqState == (int32_t)g_stateReadiedToGuarded) {
        ready_human_firearm(human, firearm);
        return;
    }
    if (eqState != (int32_t)g_stateReadied) {
        return; /* wait cleanly while cycling */
    }

    if (g_fnFirearmIsEmpty(firearm)) {
        slot->burstShotsFired = 0;
        slot->burstPauseRemainMs = 0;
        uint32_t now = GetTickCount();
        if ((now - slot->lastEmptyClickTick) >= EMPTY_CLICK_COOLDOWN_MS) {
            slot->lastEmptyClickTick = now;
            _Alignas(16) uint8_t shootBuf[FIREARM_SHOOT_BUF_MAX];
            build_shoot_params(shootBuf, 30.0f);
            fire_human_firearm(human, shootBuf);
        }
        bool useAutoRel = slot->isRemote ? slot->autoReload : g_optAutoReload;
        bool useTacRel = slot->isRemote ? slot->tacticalReload : g_optTacticalReload;
        if (useAutoRel) {
            if (useTacRel && g_fnFirearmReload) {
                try_start_tactical_reload_now(human);
            } else if (!g_fnTryFindQueuedCommand(human, (int)g_cmdFirearmReload)) {
                g_fnCreateQueueCommand(human, (int)g_cmdFirearmReload, g_fnProcessCmdFirearmReload, NULL);
            }
        } else {
            /* Auto-reload is OFF: stop sustained fire cleanly once the belt runs dry */
            memset(slot, 0, sizeof(*slot));
        }
        return;
    }

    int burstLimit = slot->isRemote ? clamp_dshk_burst_rounds(slot->burstRounds) : clamp_dshk_burst_rounds(g_optDshkBurstRounds);
    int pauseMs = slot->isRemote ? clamp_dshk_burst_pause_ms(slot->burstPauseMs) : clamp_dshk_burst_pause_ms(g_optDshkBurstPauseMs);
    if (burstLimit > 0) {
        if (slot->burstPauseRemainMs > pauseMs) {
            slot->burstPauseRemainMs = pauseMs;
        }
        if (slot->burstPauseRemainMs > 0) {
            slot->burstPauseRemainMs -= dtMs;
            if (slot->burstPauseRemainMs > 0) {
                return; /* pausing between bursts (sim-time, freezes when paused) */
            }
            slot->burstPauseRemainMs = 0;
            slot->burstShotsFired = 0;
        }
    } else {
        slot->burstShotsFired = 0;
        slot->burstPauseRemainMs = 0;
    }

    /* Fire strictly down the mounted DShK's actual barrel vector at cyclic rate */
    _Alignas(16) uint8_t shootBuf[FIREARM_SHOOT_BUF_MAX];
    build_shoot_params(shootBuf, 30.0f);
    if (fire_human_firearm(human, shootBuf) && burstLimit > 0) {
        slot->burstShotsFired++;
        if (slot->burstShotsFired >= burstLimit) {
            slot->burstShotsFired = 0;
            slot->burstPauseRemainMs = pauseMs;
        }
    }
}

static int hook_human_server_update_pre(DK2ML_Regs* regs, void* user) {
    (void)user;
    bool needPost = g_optEnabled &&
                    (g_req.active || has_any_active_remote_req() || has_any_pending_clear_lookat() ||
                     has_any_pending_reload() || has_any_pending_crouch() || has_any_dshk_suppress());
    regs->scratch[0] = needPost ? DK2ML_Arg(regs, 0) : 0;
    return DK2ML_CALL_ORIGINAL;
}

static void hook_human_server_update_post(DK2ML_Regs* regs, void* user) {
    (void)user;
    void* human = (void*)(uintptr_t)regs->scratch[0];
    if (!human || !g_optEnabled) return;

    void* gameServer = g_ppGameServer ? *g_ppGameServer : NULL;
    if (!gameServer) return;

    uint32_t hid = *(const uint32_t*)((const uint8_t*)human + g_offEntityId);
    float hp = *(const float*)((const uint8_t*)human + g_offEntityHealth);
    int32_t hType = *(const int32_t*)((const uint8_t*)human + g_offHumanServerType);
    bool aliveFriendly = (hp > 0.0f) && (hType == (int32_t)g_humanTypeGoodGuy);

    /* Undo any Look-At / Slicing-the-Pie commands as soon as DWC is enabled on
     * this unit (runs even if dt == 0 while paused so HUD markers clear right away). */
    bool shouldClearLookAt = false;
    if (g_pendingClearLookAtHumanId != 0 && hid == g_pendingClearLookAtHumanId) {
        g_pendingClearLookAtHumanId = 0;
        shouldClearLookAt = true;
    }
    for (int i = 0; i < MAX_PENDING_CLEAR_LOOKAT; ++i) {
        if (g_pendingClearLookAts[i] == hid) {
            g_pendingClearLookAts[i] = 0;
            shouldClearLookAt = true;
        }
    }
    if (shouldClearLookAt && aliveFriendly) {
        int removed = clear_lookat_and_pie_commands(human);
        if (!g_loggedClearLookAt && removed > 0) {
            g_loggedClearLookAt = true;
            g_api->Log("Cleared %d Look-At/Pie waypoint(s) on trooper %u upon DWC activation", removed, hid);
        }
    }

    int32_t dt = *(const int32_t*)((const uint8_t*)gameServer + g_offGameServerFrameDT);
    if (dt <= 0) return; /* paused */

    /* Consume pending Tactical Reload on the Move request for this trooper */
    int reloadSlot = find_pending_reload_slot(hid);
    if (reloadSlot >= 0) {
        if (!aliveFriendly) {
            g_pendingReloads[reloadSlot].humanId = 0;
        } else {
            uint32_t age = GetTickCount() - g_pendingReloads[reloadSlot].queuedTick;
            if (try_start_tactical_reload_now(human) || age > 2000u) {
                g_pendingReloads[reloadSlot].humanId = 0;
            }
        }
    }

    /* Consume pending Crouch Key toggle request for this trooper */
    int crouchSlot = find_pending_crouch_slot(hid);
    if (crouchSlot >= 0) {
        if (!aliveFriendly) {
            g_pendingCrouches[crouchSlot].humanId = 0;
        } else {
            uint32_t age = GetTickCount() - g_pendingCrouches[crouchSlot].queuedTick;
            if (try_toggle_crouch_now(human) || age > 2000u) {
                g_pendingCrouches[crouchSlot].humanId = 0;
            }
        }
    }

    uint32_t mountedId = *(const uint32_t*)((const uint8_t*)human + g_offHumanServerMountedId);

    /* Independent Mounted DShK Double-Click Suppressive Fire: runs per-unit
     * completely separately from g_req so you can freely use DWC on any other
     * trooper while one or more DShKs lay down sustained fire. */
    int dshkSuppSlot = find_dshk_suppress_slot(hid);
    if (dshkSuppSlot >= 0) {
        process_dshk_suppress_tick(human, dshkSuppSlot, aliveFriendly, mountedId, dt);
    }

    /* Select active direct-fire request: local Host g_req or remote Guest g_remoteReqs[] */
    bool isRemoteReq = false;
    RemoteFireRequest* remoteReq = NULL;
    bool reqSteerAim = false;
    bool reqIsDshkSlider = false;
    bool reqHoldFire = false;
    bool* pPendingSingle = NULL;
    uint32_t* pLastEmptyTick = NULL;
    Vec3 reqTargetPos = {0.0f, 0.0f, 0.0f};
    int32_t effAimMode = g_optAimMode;
    bool effAutoReload = g_optAutoReload;
    bool effTacReload = g_optTacticalReload;

    if (g_req.active && hid == g_req.humanId) {
        reqSteerAim = g_req.steerAim;
        reqIsDshkSlider = g_req.isDshkSlider;
        reqHoldFire = g_req.holdFire;
        pPendingSingle = &g_req.pendingSingleShot;
        pLastEmptyTick = &g_req.lastEmptyClickTick;
        reqTargetPos = g_req.targetWorldPos;
    } else {
        uint32_t nowTick = GetTickCount();
        for (int i = 0; i < MAX_REMOTE_REQS; ++i) {
            if (!g_remoteReqs[i].active) continue;
            if ((nowTick - g_remoteReqs[i].lastPacketTick) > DWC_REMOTE_STALE_MS) {
                g_remoteReqs[i].active = false;
                g_remoteReqs[i].pendingSingleShot = false;
                continue;
            }
            if (g_remoteReqs[i].humanId == hid) {
                remoteReq = &g_remoteReqs[i];
                isRemoteReq = true;
                reqSteerAim = remoteReq->steerAim;
                reqIsDshkSlider = remoteReq->isDshkSlider;
                reqHoldFire = remoteReq->holdFire;
                pPendingSingle = &remoteReq->pendingSingleShot;
                pLastEmptyTick = &remoteReq->lastEmptyClickTick;
                reqTargetPos = remoteReq->targetWorldPos;
                effAimMode = remoteReq->aimMode;
                effAutoReload = remoteReq->autoReload;
                effTacReload = remoteReq->tacticalReload;
                break;
            }
        }
        if (!isRemoteReq) return;
    }

    if (!aliveFriendly) {
        if (isRemoteReq && remoteReq) {
            remoteReq->active = false;
            remoteReq->pendingSingleShot = false;
        } else {
            g_req.active = false;
            g_req.pendingSingleShot = false;
        }
        return;
    }

    const Vec3* humanOrigin = (const Vec3*)((const uint8_t*)human + g_offEntityOrigin);

    Vec3 dirToCursor = {0.0f, 0.0f, 0.0f};
    float distToCursor = 20.0f;
    bool hasCursorDir = false;

    if (!reqIsDshkSlider) {
        float dx = reqTargetPos.x - humanOrigin->x;
        float dz = reqTargetPos.z - humanOrigin->z;
        float dist = sqrtf(dx * dx + dz * dz);
        if (dist > 0.15f) {
            dirToCursor.x = dx / dist;
            dirToCursor.y = 0.0f;
            dirToCursor.z = dz / dist;
            distToCursor = dist;
            hasCursorDir = true;
        }
    }

    /* Clamp aim inside DShK traverse arc if steering a mounted gunner via Mode B */
    if (hasCursorDir && mountedId != 0 && reqSteerAim) {
        void* mw = pool_lookup(gameServer, mountedId, g_ppMountedServerType ? *g_ppMountedServerType : NULL);
        if (mw) {
            Vec2 centerFwd = *(const Vec2*)((const uint8_t*)mw + g_offMountedServerCenterFwd);
            float halfArcDeg = *(const float*)((const uint8_t*)mw + g_offMountedServerHalfArcDeg);
            dirToCursor = clamp_dir_to_arc(dirToCursor, centerFwd, halfArcDeg);
        }
        /* Keep tripod footsteps unlocked when steering a mounted gunner via toggle key */
        uint32_t* moveFlags = (uint32_t*)((uint8_t*)human + g_offHumanServerMoveFlags);
        *moveFlags &= ~((uint32_t)g_moveFlagStand);
    }

    /* Steer trooper aim toward cursor in Mode B (and during active firing in Mode A) */
    if (reqSteerAim && hasCursorDir) {
        g_fnCmdLookInDirection(human, &dirToCursor);
        g_fnCmdAimInDirection(human, &dirToCursor);
    }

    /* Handle trigger pull (tap or hold) */
    if (!reqHoldFire && !(*pPendingSingle)) {
        return;
    }

    void* firearm = *(void**)((uint8_t*)human + g_offHumanServerEquippedItem);
    if (!firearm) {
        *pPendingSingle = false;
        return;
    }

    const void* tmpl = *(const void* const*)((const uint8_t*)firearm + g_offEqpTemplate);
    if (!tmpl || *(const int32_t*)((const uint8_t*)tmpl + g_offEqpTmplType) != (int32_t)g_eqpTypeFirearm) {
        *pPendingSingle = false;
        return;
    }

    int32_t eqState = *(const int32_t*)((const uint8_t*)firearm + g_offEqpState);

    /* If weapon is lowered/guarded, raise it immediately */
    if (eqState == (int32_t)g_stateGuarded || eqState == (int32_t)g_stateReadiedToGuarded) {
        ready_human_firearm(human, firearm);
        return;
    }

    /* Wait cleanly while raising, cycling between shots, or reloading */
    if (eqState != (int32_t)g_stateReadied) {
        return;
    }

    /* Empty magazine handling: play dry click (rate-limited) + optional auto-reload */
    if (g_fnFirearmIsEmpty(firearm)) {
        bool wasTap = *pPendingSingle;
        *pPendingSingle = false;

        uint32_t now = GetTickCount();
        if (wasTap || (now - *pLastEmptyTick) >= EMPTY_CLICK_COOLDOWN_MS) {
            *pLastEmptyTick = now;
            _Alignas(16) uint8_t shootBuf[FIREARM_SHOOT_BUF_MAX];
            build_shoot_params(shootBuf, distToCursor);
            fire_human_firearm(human, shootBuf);
        }

        if (effAutoReload) {
            if (effTacReload && g_fnFirearmReload) {
                try_start_tactical_reload_now(human);
            } else if (!g_fnTryFindQueuedCommand(human, (int)g_cmdFirearmReload)) {
                g_fnCreateQueueCommand(human, (int)g_cmdFirearmReload, g_fnProcessCmdFirearmReload, NULL);
            }
        }
        return;
    }

    Vec3* aimCur = (Vec3*)((uint8_t*)human + g_offHumanServerAimDir + g_offDirInterpCurrent);
    Vec3* aimNext = (Vec3*)((uint8_t*)human + g_offHumanServerAimDir + g_offDirInterpNext);

    /* Mode 1 (Wait for Muzzle Alignment): wait until trooper turns onto cursor
     * (DShK slider mode already aims straight down the barrel, so fire immediately). */
    if (effAimMode == AIM_MODE_WAIT_MUZZLE && !reqIsDshkSlider && hasCursorDir) {
        float cLen = sqrtf(aimCur->x * aimCur->x + aimCur->z * aimCur->z);
        if (cLen > 1e-4f) {
            float dot = (aimCur->x / cLen) * dirToCursor.x + (aimCur->z / cLen) * dirToCursor.z;
            if (dot < MUZZLE_ALIGN_DOT_MIN) {
                return;
            }
        }
    }

    _Alignas(16) uint8_t shootBuf[FIREARM_SHOOT_BUF_MAX];
    build_shoot_params(shootBuf, distToCursor);

    /* Mode 0 (Aim at Cursor / Free Fire) on unmounted troopers: fire straight
     * along dirToCursor immediately even while finishing turn; mounted DShK
     * always fires along its actual tripod barrel vector. */
    bool overrideAim = (effAimMode == AIM_MODE_FREE_CURSOR && !reqIsDshkSlider && mountedId == 0 && hasCursorDir);
    Vec3 savedAimCur = *aimCur;
    if (overrideAim) {
        *aimCur = dirToCursor;
        *aimNext = dirToCursor;
    }

    bool fired = fire_human_firearm(human, shootBuf);

    if (overrideAim) {
        *aimCur = savedAimCur;
    }

    if (fired) {
        *pPendingSingle = false;
        if (!g_loggedFirstShot) {
            g_loggedFirstShot = true;
            g_api->Log("first manual shot fired (human=%u, mounted=%u, dshkSlider=%d, aimMode=%d, remote=%d)",
                       hid, mountedId, reqIsDshkSlider ? 1 : 0, effAimMode, isRemoteReq ? 1 : 0);
        }
    }
}

/* --- Resolution helpers --- */

static bool req_sym(const char* name, void** out) {
    void* p = g_api->ResolveSymbol(name);
    if (!p) {
        g_api->Log("missing required symbol: %s", name);
        return false;
    }
    *out = p;
    return true;
}

static bool req_field(const char* typeName, const char* fieldName, int32_t* out) {
    int32_t off = g_api->GetFieldOffset(typeName, fieldName);
    if (off < 0) {
        g_api->Log("missing required field: %s::%s", typeName, fieldName);
        return false;
    }
    *out = off;
    return true;
}

static bool req_size(const char* typeName, uint32_t* out) {
    uint32_t sz = g_api->GetTypeSize(typeName);
    if (sz == 0) {
        g_api->Log("missing required type size: %s", typeName);
        return false;
    }
    *out = sz;
    return true;
}

static bool req_enum(const char* enumName, const char* valueName, int64_t* out) {
    if (g_api->GetEnumValue(enumName, valueName, out) != DK2ML_OK) {
        g_api->Log("missing required enum: %s::%s", enumName, valueName);
        return false;
    }
    return true;
}

static bool resolve_all_bindings(void) {
    void* tmp = NULL;

    /* Globals */
    if (!req_sym("g_pGameClient", &tmp)) return false;
    g_ppGameClient = (void**)tmp;
    if (!req_sym("g_pGameServer", &tmp)) return false;
    g_ppGameServer = (void**)tmp;
    if (!req_sym("g_pGameInput", &tmp)) return false;
    g_ppGameInput = (void**)tmp;
    if (!req_sym("g_pGameGUI", &tmp)) return false;
    g_ppGameGUI = (void**)tmp;
    if (!req_sym("Human_Client::s_pSelected", &tmp)) return false;
    g_ppSelectedHuman = (void**)tmp;
    if (!req_sym("Human_Client::Type", &tmp)) return false;
    g_ppHumanClientType = (void**)tmp;
    if (!req_sym("Human_Server::Type", &tmp)) return false;
    g_ppHumanServerType = (void**)tmp;
    if (!req_sym("ActionWP_Client::Type", &tmp)) return false;
    g_ppActionWpClientType = (void**)tmp;
    if (!req_sym("MountedWeapon_Server::Type", &tmp)) return false;
    g_ppMountedServerType = (void**)tmp;

    if (!req_sym("PointerState::m_buttonsDown", &tmp)) return false;
    g_pButtonsDown = (uint32_t*)tmp;
    if (!req_sym("PointerState::m_buttonsJustDown", &tmp)) return false;
    g_pButtonsJustDown = (uint32_t*)tmp;
    if (!req_sym("PointerState::m_cursor", &tmp)) return false;
    g_pCursorPos = (Vec2*)tmp;

    /* Hook targets */
    if (!req_sym("GameInput::Update", &g_fnGameInputUpdate)) return false;
    if (!req_sym("GameInput::Captured_RClickDrag", &g_fnCapturedRClickDrag)) return false;
    if (!req_sym("GameInput::Button1_Down", &g_fnButton1Down)) return false;
    if (!req_sym("GameInput::Button1_Click", &g_fnButton1Click)) return false;
    if (!req_sym("GameInput::Button1_Drag", &g_fnButton1Drag)) return false;
    if (!req_sym("GameInput::Button2_Down", &g_fnButton2Down)) return false;
    if (!req_sym("GameInput::Button2_Click", &g_fnButton2Click)) return false;
    if (!req_sym("GameInput::Button2_Drag", &g_fnButton2Drag)) return false;
    if (!req_sym("GUI::Slider::OnCursorDown", &g_fnSliderOnCursorDown)) return false;
    if (!req_sym("GUI::Slider::OnCursorUp", &g_fnSliderOnCursorUp)) return false;
    if (!req_sym("Human_Server::Update", &g_fnHumanServerUpdate)) return false;
    if (!req_sym("AI::BrainPlayer::Think", &g_fnBrainPlayerThink)) return false;
    if (!req_sym("?Net_ProcessCommand@GameClient@@AEAAXW4eServerCommand@@IAEBVBitPacker@@D@Z", &g_fnNetProcessCommand)) return false;

    /* Helper functions */
    if (!req_sym("?Net_SendChatMessage@GameClient@@AEAAXPEBD@Z", &tmp)) return false;
    g_fnNetSendChatMessage = (FnNetSendChatMessage)tmp;
    if (!req_sym("Human_Client::Net_CanLocalClientControl", &tmp)) return false;
    g_fnCanLocalClientControl = (FnCanLocalClientControl)tmp;
    if (!req_sym("GameGUI::IsAnyMenuOpened", &tmp)) return false;
    g_fnIsAnyMenuOpened = (FnIsAnyMenuOpened)tmp;
    g_fnIsPaused = (FnIsPaused)g_api->ResolveSymbol("GameClient::IsPaused");
    g_fnServerIsGamePaused = (FnServerIsGamePaused)g_api->ResolveSymbol("?IsGamePaused@GameServer@@QEBA_NXZ");
    g_ppGameRenderer = (void**)g_api->ResolveSymbol("GameRenderer::_instance");
    g_fnWillRenderPauseEffect = (FnWillRenderPauseEffect)g_api->ResolveSymbol("?WillRenderPauseEffect@GameRenderer@@AEAA_NXZ");
    if (!req_sym("GameInput::GetSelectedHuman", &tmp)) return false;
    g_fnGetSelectedHuman = (FnGetSelectedHuman)tmp;
    if (!req_sym("GameClient::ConvertScreenToMapCoords", &tmp)) return false;
    g_fnConvertScreenToMap = (FnConvertScreenToMapCoords)tmp;
    if (!req_sym("Human_Server::CmdLookInDirection", &tmp)) return false;
    g_fnCmdLookInDirection = (FnCmdAimLookDir)tmp;
    if (!req_sym("Human_Server::CmdAimInDirection", &tmp)) return false;
    g_fnCmdAimInDirection = (FnCmdAimLookDir)tmp;
    g_fnCmdFirearmShoot = (FnCmdFirearmShoot)g_api->ResolveSymbol("Human_Server::CmdFirearmShoot");
    if (!req_sym("Human_Server::CmdFirearmReadyAim", &tmp)) return false;
    g_fnCmdFirearmReadyAim = (FnCmdFirearmReadyAim)tmp;
    g_fnFirearmReadyAim = (FnFirearmReadyAim)g_api->ResolveSymbol("Firearm::ReadyAim");
    if (!req_sym("?Fire@Firearm@@QEAA_NAEBVVector3@@0MMAEBUsFirearmShoot@@@Z", &tmp)) return false;
    g_fnFirearmFire = (FnFirearmFire)tmp;
    if (!req_sym("Firearm::IsEmpty", &tmp)) return false;
    g_fnFirearmIsEmpty = (FnFirearmIsEmpty)tmp;
    if (!req_sym("Firearm::IsMagazineFull", &tmp)) return false;
    g_fnFirearmIsMagazineFull = (FnFirearmIsMagazineFull)tmp;
    if (!req_sym("Firearm::Reload", &tmp)) return false;
    g_fnFirearmReload = (FnFirearmReload)tmp;
    if (!req_sym("Human_Server::CmdQueueCrouch", &tmp)) return false;
    g_fnCmdQueueCrouch = (FnCmdQueueCrouch)tmp;
    if (!req_sym("?DeleteActionWaypoint@Human_Server@@AEAAXPEAVActionWP_Server@@@Z", &tmp)) return false;
    g_fnDeleteActionWaypoint = (FnDeleteActionWaypoint)tmp;
    if (!req_sym("Human_Server::TryFindQueuedCommand", &tmp)) return false;
    g_fnTryFindQueuedCommand = (FnTryFindQueuedCommand)tmp;
    if (!req_sym("Human_Server::CreateQueueCommand", &tmp)) return false;
    g_fnCreateQueueCommand = (FnCreateQueueCommand)tmp;
    if (!req_sym("Human_Server::ProcessCmdFirearmReload", &g_fnProcessCmdFirearmReload)) return false;

    /* Type sizes */
    if (!req_size("sFirearmShoot", &g_szFirearmShoot)) return false;
    if (!req_size("GameClient::MultiplayerChatMsg", &g_szChatMsg)) return false;
    if (!req_size("sClient", &g_szServerClient)) return false;
    if (g_szFirearmShoot > FIREARM_SHOOT_BUF_MAX) {
        g_api->Log("sFirearmShoot size (%u) exceeds buffer", g_szFirearmShoot);
        return false;
    }

    /* Field offsets */
    if (!req_field("GameCommon", "m_entityPool", &g_offEntityPool)) return false;
    if (!req_field("Entity_Common", "m_id", &g_offEntityId)) return false;
    if (!req_field("Entity_Common", "m_origin", &g_offEntityOrigin)) return false;
    if (!req_field("Entity_Common", "m_up", &g_offEntityUp)) return false;
    if (!req_field("Entity_Common", "m_health", &g_offEntityHealth)) return false;

    if (!req_field("GameClient", "m_state", &g_offGameClientState)) return false;
    if (!req_field("GameClient", "m_server", &g_offGameClientServer)) return false;
    if (!req_field("GameClient", "m_chatMsgs", &g_offGameClientChatMsgs)) return false;
    if (!req_field("GameClient", "m_numChatMsgs", &g_offGameClientNumChatMsgs)) return false;
    if (!req_field("GameClient::Server", "state", &g_offGcServerState)) return false;
    if (!req_field("GameClient::Server", "clientIndex", &g_offGcServerClientIndex)) return false;
    if (!req_field("GameClient::MultiplayerChatMsg", "txt", &g_offChatMsgTxt)) return false;
    if (!req_field("GameServer", "m_clients", &g_offGameServerClients)) return false;
    if (!req_field("sClient", "state", &g_offServerClientState)) return false;
    if (!req_field("GameServer", "m_gameTimeFrameDT", &g_offGameServerFrameDT)) return false;

    if (!req_field("GameInput", "m_state", &g_offGameInputState)) return false;
    if (!req_field("GameInput", "m_selectedEntityId", &g_offGameInputSelectedId)) return false;

    if (!req_field("Human_Client", "m_ownerMask", &g_offHumanClientOwnerMask)) return false;
    if (!req_field("Human_Client", "m_mountedWeaponID", &g_offHumanClientMountedId)) return false;
    if (!req_field("Human_Client", "m_isControlable", &g_offHumanClientControlable)) return false;

    if (!req_field("ActionWP_Client", "m_action", &g_offActionWpClientAction)) return false;
    if (!req_field("ActionWP_Client", "m_pSpyCameraSlider", &g_offActionWpClientSlider)) return false;
    if (!req_field("sActionWP", "type", &g_offActionType)) return false;
    if (!req_field("sActionWP", "ownerId", &g_offActionOwnerId)) return false;

    if (!req_field("GUI::Item", "m_userData", &g_offGuiItemUserData)) return false;
    if (!req_field("GUI::sUserData", "id", &g_offGuiUserDataId)) return false;

    if (!req_field("Human_Server", "m_humanType", &g_offHumanServerType)) return false;
    if (!req_field("Human_Server", "m_moveFlags", &g_offHumanServerMoveFlags)) return false;
    if (!req_field("Human_Server", "m_lookLockOwner", &g_offHumanServerLookLockOwner)) return false;
    if (!req_field("Human_Server", "m_aimDirection", &g_offHumanServerAimDir)) return false;
    if (!req_field("Human_Server", "m_mountedWeaponID", &g_offHumanServerMountedId)) return false;
    if (!req_field("Human_Server", "m_pEquippedItem", &g_offHumanServerEquippedItem)) return false;
    if (!req_field("Human_Server", "m_pAnimSet", &g_offHumanServerAnimSet)) return false;
    if (!req_field("Human_Server", "m_actionWaypoints", &g_offHumanServerActionWaypoints)) return false;
    if (!req_field("ActionWP_Server", "m_action", &g_offActionWpServerAction)) return false;
    if (!req_field("List<ActionWP_Server *>", "m_list", &g_offListPtr)) return false;
    if (!req_field("List<ActionWP_Server *>", "m_elements", &g_offListElements)) return false;
    if (!req_field("AI::Brain", "m_pOwner", &g_offBrainOwner)) return false;
    if (!req_field("DirectionInterpolator", "current", &g_offDirInterpCurrent)) return false;
    if (!req_field("DirectionInterpolator", "next", &g_offDirInterpNext)) return false;

    if (!req_field("MountedWeapon_Server", "centerFwd", &g_offMountedServerCenterFwd)) return false;
    if (!req_field("MountedWeapon_Server", "firingHalfArcDegs", &g_offMountedServerHalfArcDeg)) return false;

    if (!req_field("Equipment", "m_pTemplate", &g_offEqpTemplate)) return false;
    if (!req_field("Equipment", "m_state", &g_offEqpState)) return false;
    if (!req_field("Firearm", "m_muzzleDistance", &g_offFirearmMuzzleDist)) return false;
    if (!req_field("Equipment_Template", "type", &g_offEqpTmplType)) return false;

    if (!req_field("sFirearmShoot", "targetDist", &g_offShootDist)) return false;
    if (!req_field("sFirearmShoot", "targetRadius", &g_offShootRadius)) return false;
    if (!req_field("sFirearmShoot", "accuracyAdd", &g_offShootAccAdd)) return false;
    if (!req_field("sFirearmShoot", "critChanceAdd", &g_offShootCritAdd)) return false;
    if (!req_field("sFirearmShoot", "critChanceMul", &g_offShootCritMul)) return false;
    if (!req_field("sFirearmShoot", "rpsAdd", &g_offShootRpsAdd)) return false;
    if (!req_field("sFirearmShoot", "customRoundsPerSecond", &g_offShootCustomRps)) return false;
    if (!req_field("sFirearmShoot", "suppressionScale", &g_offShootSuppScale)) return false;
    if (!req_field("sFirearmShoot", "coverReduction", &g_offShootCoverRed)) return false;
    if (!req_field("sFirearmShoot", "ignoreArmor", &g_offShootIgnoreArmor)) return false;
    if (!req_field("sFirearmShoot", "noAISoundEvent", &g_offShootNoAISound)) return false;

    /* Enum values */
    if (!req_enum("GameClient::eCGameState", "CGAMESTATE_RUNNING", &g_gameStateRunning)) return false;
    if (!req_enum("GameInput::eInputState", "STATE_CAPTURED_RCLICK_DRAG", &g_inputStateRClickDrag)) return false;
    if (!req_enum("eHumanType", "HUMAN_GOODGUY", &g_humanTypeGoodGuy)) return false;
    if (!req_enum("EquipmentType::eType", "FIREARM", &g_eqpTypeFirearm)) return false;
    if (!req_enum("eActionType", "ACTION_MOUNT_WEAPON", &g_actionMountWeapon)) return false;
    if (!req_enum("eActionType", "ACTION_LOOK_AT_DIR", &g_actionLookAtDir)) return false;
    if (!req_enum("eActionType", "ACTION_LOOK_AT_DIR_LOCKED", &g_actionLookAtDirLocked)) return false;
    if (!req_enum("eActionType", "ACTION_LOOK_AT_POINT", &g_actionLookAtPoint)) return false;
    if (!req_enum("eEquipmentState", "FIREARM_STATE_GUARDED", &g_stateGuarded)) return false;
    if (!req_enum("eEquipmentState", "FIREARM_STATE_READIED", &g_stateReadied)) return false;
    if (!req_enum("eEquipmentState", "FIREARM_STATE_READIED_TO_GUARDED", &g_stateReadiedToGuarded)) return false;
    if (!req_enum("eEquipmentState", "FIREARM_STATE_RELOADING", &g_stateReloading)) return false;
    if (!req_enum("eHumanCommand", "HUMAN_CMD_FIREARM_RELOAD", &g_cmdFirearmReload)) return false;
    if (!req_enum("Human_Server::eMoveFlags", "MOVEFLAG_STAND", &g_moveFlagStand)) return false;
    if (!req_enum("Human_Server::eMoveFlags", "MOVEFLAG_LOOK_IN_DIR", &g_moveFlagLookInDir)) return false;
    if (!req_enum("Human_Server::eMoveFlags", "MOVEFLAG_AIM_IN_DIR", &g_moveFlagAimInDir)) return false;
    if (!req_enum("Human_Server::eMoveFlags", "MOVEFLAG_LOCK_VIEW_DIR", &g_moveFlagLockViewDir)) return false;
    if (!req_enum("Human_Server::eMoveFlags", "MOVEFLAG_LOCK_AIM_DIR", &g_moveFlagLockAimDir)) return false;
    if (!req_enum("Human_Server::eMoveFlags", "MOVEFLAG_CROUCHED", &g_moveFlagCrouched)) return false;

    /* Optional floating HUD indicator bindings (ImGui + Camera projection) */
    g_hudAvailable = false;
    {
        void* pCtx = g_api->ResolveSymbol("GImGui");
        void* pBegin = g_api->ResolveSymbol("ImGui::Begin");
        void* pEnd = g_api->ResolveSymbol("ImGui::End");
        void* pPushClip = g_api->ResolveSymbol("ImDrawList::PushClipRect");
        void* pPopClip = g_api->ResolveSymbol("ImDrawList::PopClipRect");
        void* pPolyFill = g_api->ResolveSymbol("ImDrawList::AddConvexPolyFilled");
        void* pPolyline = g_api->ResolveSymbol("ImDrawList::AddPolyline");
        void* pCircle = g_api->ResolveSymbol("ImDrawList::AddCircle");
        void* pCircleFill = g_api->ResolveSymbol("ImDrawList::AddCircleFilled");
        void* pLine = g_api->ResolveSymbol("ImDrawList::AddLine");

        int32_t offCam = g_api->GetFieldOffset("GameClient", "m_camera");
        int32_t offView = g_api->GetFieldOffset("Camera", "m_matView");
        int32_t offProj = g_api->GetFieldOffset("Camera", "m_matProjection");
        int32_t offIo = g_api->GetFieldOffset("ImGuiContext", "IO");
        int32_t offCurWin = g_api->GetFieldOffset("ImGuiContext", "CurrentWindow");
        int32_t offDisp = g_api->GetFieldOffset("ImGuiIO", "DisplaySize");
        int32_t offWinDl = g_api->GetFieldOffset("ImGuiWindow", "DrawList");

        int64_t fNoDec = 0, fNoInp = 0, fNoBg = 0, fNoSave = 0, fNoFocus = 0, fNoFront = 0, fNoMove = 0;
        bool enumsOk =
            g_api->GetEnumValue("ImGuiWindowFlags_", "ImGuiWindowFlags_NoDecoration", &fNoDec) == DK2ML_OK &&
            g_api->GetEnumValue("ImGuiWindowFlags_", "ImGuiWindowFlags_NoInputs", &fNoInp) == DK2ML_OK &&
            g_api->GetEnumValue("ImGuiWindowFlags_", "ImGuiWindowFlags_NoBackground", &fNoBg) == DK2ML_OK &&
            g_api->GetEnumValue("ImGuiWindowFlags_", "ImGuiWindowFlags_NoSavedSettings", &fNoSave) == DK2ML_OK &&
            g_api->GetEnumValue("ImGuiWindowFlags_", "ImGuiWindowFlags_NoFocusOnAppearing", &fNoFocus) == DK2ML_OK &&
            g_api->GetEnumValue("ImGuiWindowFlags_", "ImGuiWindowFlags_NoBringToFrontOnFocus", &fNoFront) == DK2ML_OK &&
            g_api->GetEnumValue("ImGuiWindowFlags_", "ImGuiWindowFlags_NoMove", &fNoMove) == DK2ML_OK;

        int64_t fClosed = 1;
        g_api->GetEnumValue("ImDrawFlags_", "ImDrawFlags_Closed", &fClosed);

        if (pCtx && pBegin && pEnd && pPushClip && pPopClip && pPolyFill && pPolyline && pCircle && pCircleFill && pLine &&
            offCam >= 0 && offView >= 0 && offProj >= 0 && offIo >= 0 && offCurWin >= 0 && offDisp >= 0 && offWinDl >= 0 &&
            enumsOk) {
            g_ppImGuiContext = (void**)pCtx;
            g_fnImGuiBegin = (FnImGuiBegin)pBegin;
            g_fnImGuiEnd = (FnImGuiEnd)pEnd;
            g_fnDrawPushClipRect = (FnDrawPushClipRect)pPushClip;
            g_fnDrawPopClipRect = (FnDrawPopClipRect)pPopClip;
            g_fnDrawAddConvexPolyFilled = (FnDrawAddConvexPolyFilled)pPolyFill;
            g_fnDrawAddPolyline = (FnDrawAddPolyline)pPolyline;
            g_fnDrawAddCircle = (FnDrawAddCircle)pCircle;
            g_fnDrawAddCircleFilled = (FnDrawAddCircleFilled)pCircleFill;
            g_fnDrawAddLine = (FnDrawAddLine)pLine;

            g_offGameClientCamera = offCam;
            g_offCameraMatView = offView;
            g_offCameraMatProj = offProj;
            g_offImGuiCtxIO = offIo;
            g_offImGuiCtxCurrentWin = offCurWin;
            g_offImGuiIODisplaySize = offDisp;
            g_offImGuiWinDrawList = offWinDl;
            g_imguiOverlayFlags = (int32_t)(fNoDec | fNoInp | fNoBg | fNoSave | fNoFocus | fNoFront | fNoMove);
            g_imguiDrawFlagsClosed = (int32_t)fClosed;
            g_hudAvailable = true;
        } else {
            g_api->Log("HUD indicator disabled: one or more ImGui/Camera symbols unavailable on this build");
        }
    }

    return true;
}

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

static bool register_options(void) {
    DK2ML_Option opts[] = {
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_HEADER,
            .label = "General",
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_BOOL,
            .label = "Enable Direct Weapon Control",
            .tooltip = "Hold Right-Click to aim and tap/hold Left-Click to fire while the clock is running.",
            .value = &g_optEnabled,
            .onChange = on_option_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_CHOICE,
            .label = "Manual fire aim mode",
            .tooltip = "Aim at Cursor (Free Fire): shoots straight toward the cursor right away (even at walls/cover). Wait for Muzzle Alignment: fires only along the trooper's actual muzzle direction after turning.",
            .value = &g_optAimMode,
            .choices = g_aimModeChoices,
            .choiceCount = 2,
            .onChange = on_option_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_BOOL,
            .label = "DShK tilt-slider firing (LMB drag + RMB fire)",
            .tooltip = "While holding Left-Click on a mounted DShK's white arc arrow to sweep left/right, tap or hold Right-Click to fire single rounds or continuous bursts.",
            .value = &g_optDshkSliderFire,
            .onChange = on_option_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_BOOL,
            .label = "DShK slider double-click suppressive fire",
            .tooltip = "Double-click the mounted DShK's tilt-arc arrow to toggle hands-free continuous firing down the barrel ON/OFF. Runs independently so you can still use Direct Weapon Control on other troopers.",
            .value = &g_optDshkSuppressToggle,
            .onChange = on_option_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_INT,
            .label = "Double-Click Interval Time",
            .tooltip = "Maximum time between two clicks on the DShK tilt-arc arrow to count as a double-click toggle (150-800 ms, default 350 ms).",
            .value = &g_optDshkDblClickMs,
            .min = 150.0f,
            .max = 800.0f,
            .format = "%d ms",
            .onChange = on_option_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_INT,
            .label = "Rounds per Burst for DShK",
            .tooltip = "Rounds fired per burst during DShK double-click suppressive fire (0 = Continuous fire, 1-20 rounds per burst, default 5).",
            .value = &g_optDshkBurstRounds,
            .min = 0.0f,
            .max = 20.0f,
            .format = "%d",
            .onChange = on_option_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_INT,
            .label = "DShK Burst Pause Time",
            .tooltip = "Pause duration between bursts during DShK double-click suppressive fire when Rounds per Burst > 0 (100-2000 ms, default 500 ms).",
            .value = &g_optDshkBurstPauseMs,
            .min = 100.0f,
            .max = 2000.0f,
            .format = "%d ms",
            .onChange = on_option_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_BOOL,
            .label = "Auto-reload when firing empty magazine",
            .tooltip = "Automatically starts reloading when you pull the trigger on an empty magazine.",
            .value = &g_optAutoReload,
            .onChange = on_option_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_BOOL,
            .label = "Show floating indicator above controlled unit",
            .tooltip = "Displays a yellow tactical diamond badge on the 10-o'clock ring rim of the trooper under Direct Weapon Control (crosshair) or DShK suppressive fire (suppressive icon).",
            .value = &g_optShowIndicator,
            .onChange = on_option_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_BOOL,
            .label = "Disable unit AI auto-aim during direct control",
            .tooltip = "Suppresses automatic AI target-acquisition, auto-turning, and auto-firing on the directly controlled unit only, restoring normal AI as soon as direct control ends.",
            .value = &g_optDisableAiAutoAim,
            .onChange = on_option_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_HEADER,
            .label = "Direct-Aim Toggle Keybind",
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_KEY,
            .label = "Toggle key",
            .tooltip = "Main key for Direct-Aim toggle on the selected unit (default F). Combine with the modifier selector below. Press again to exit.",
            .value = &g_optToggleKey,
            .onChange = on_option_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_CHOICE,
            .label = "Toggle modifier",
            .tooltip = "Optional modifier key(s) to hold with the Direct-Aim toggle key (None, Ctrl, Shift, Alt, or any combination).",
            .value = &g_optToggleModifier,
            .choices = g_modifierChoices,
            .choiceCount = MODIFIER_CHOICE_COUNT,
            .onChange = on_option_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_BUTTON,
            .label = "Reset toggle keybind to default (F)",
            .tooltip = "Resets the Direct-Aim toggle keybind back to F with no modifiers. Reopen the Modloader menu to refresh displayed controls.",
            .onChange = on_reset_keybind,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_HEADER,
            .label = "Tactical Reload on the Move",
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_BOOL,
            .label = "Enable Tactical Reload on the Move",
            .tooltip = "Pressing the reload keybind reloads without stopping movement, crouching, or locking Look-At / aiming.",
            .value = &g_optTacticalReload,
            .onChange = on_option_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_KEY,
            .label = "Reload key",
            .tooltip = "Main key for Tactical Reload on the Move (default R). Combine with the modifier selector below.",
            .value = &g_optReloadKey,
            .onChange = on_option_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_CHOICE,
            .label = "Reload modifier",
            .tooltip = "Optional modifier key(s) to hold with the Tactical Reload key (None, Ctrl, Shift, Alt, or any combination).",
            .value = &g_optReloadModifier,
            .choices = g_modifierChoices,
            .choiceCount = MODIFIER_CHOICE_COUNT,
            .onChange = on_option_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_BUTTON,
            .label = "Reset reload keybind to default (R)",
            .tooltip = "Resets the Tactical Reload keybind back to R with no modifiers. Reopen the Modloader menu to refresh displayed controls.",
            .onChange = on_reset_reload_keybind,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_HEADER,
            .label = "Crouch Key",
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_BOOL,
            .label = "Enable Crouch Key",
            .tooltip = "Pressing the crouch keybind toggles crouch/stand on the controlled or selected friendly unit.",
            .value = &g_optCrouchKeyEnabled,
            .onChange = on_option_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_KEY,
            .label = "Crouch key",
            .tooltip = "Main key to toggle crouch on the controlled or selected unit (default C). Combine with the modifier selector below.",
            .value = &g_optCrouchKey,
            .onChange = on_option_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_CHOICE,
            .label = "Crouch modifier",
            .tooltip = "Optional modifier key(s) to hold with the Crouch key (None, Ctrl, Shift, Alt, or any combination).",
            .value = &g_optCrouchModifier,
            .choices = g_modifierChoices,
            .choiceCount = MODIFIER_CHOICE_COUNT,
            .onChange = on_option_changed,
        },
        {
            .structSize = sizeof(DK2ML_Option),
            .type = DK2ML_OPTION_BUTTON,
            .label = "Reset crouch keybind to default (C)",
            .tooltip = "Resets the Crouch keybind back to C with no modifiers. Reopen the Modloader menu to refresh displayed controls.",
            .onChange = on_reset_crouch_keybind,
        },
    };
    for (size_t i = 0; i < sizeof(opts) / sizeof(opts[0]); ++i) {
        if (g_api->AddOption(&opts[i]) != DK2ML_OK) {
            g_api->Log("AddOption failed for '%s'", opts[i].label);
            return false;
        }
    }
    return true;
}

DK2ML_EXPORT int DK2ML_PluginInit(const DK2ML_API* api, const DK2ML_PluginInfo* info) {
    (void)info;
    if (!api || api->apiVersion < 1 || api->structSize < offsetof(DK2ML_API, Subscribe) + sizeof(api->Subscribe)) {
        return 1;
    }
    g_api = api;

    const wchar_t* cfgDir = api->GetConfigDir();
    if (cfgDir && cfgDir[0] != L'\0') {
        _snwprintf(g_iniPath, sizeof(g_iniPath) / sizeof(g_iniPath[0]) - 1, L"%lssettings.ini", cfgDir);
        g_iniPath[sizeof(g_iniPath) / sizeof(g_iniPath[0]) - 1] = L'\0';
        load_settings();
    }

    if (!resolve_all_bindings()) {
        api->Log("initialization aborted: incompatible game build or missing PDB symbols.");
        return 1;
    }

    if (!register_options()) {
        return 1;
    }

    api->Subscribe(DK2ML_EVENT_STATE_CHANGED, on_state_changed, NULL);
    api->Subscribe(DK2ML_EVENT_MAP_LOADED, on_map_loaded, NULL);
    api->Subscribe(DK2ML_EVENT_FRAME, on_frame, NULL);

    if (!install_hook(g_fnGameInputUpdate, hook_game_input_update_pre, NULL, "GameInput::Update")) return 1;
    if (!install_hook(g_fnCapturedRClickDrag, hook_captured_rclick_drag_pre, hook_captured_rclick_drag_post, "GameInput::Captured_RClickDrag")) return 1;
    if (!install_hook(g_fnButton1Down, hook_block_lmb_pre, NULL, "GameInput::Button1_Down")) return 1;
    if (!install_hook(g_fnButton1Click, hook_block_lmb_pre, NULL, "GameInput::Button1_Click")) return 1;
    if (!install_hook(g_fnButton1Drag, hook_block_lmb_pre, NULL, "GameInput::Button1_Drag")) return 1;
    if (!install_hook(g_fnButton2Down, hook_block_rmb_pre, NULL, "GameInput::Button2_Down")) return 1;
    if (!install_hook(g_fnButton2Click, hook_block_rmb_pre, NULL, "GameInput::Button2_Click")) return 1;
    if (!install_hook(g_fnButton2Drag, hook_block_rmb_pre, NULL, "GameInput::Button2_Drag")) return 1;
    if (!install_hook(g_fnSliderOnCursorDown, hook_slider_cursor_down_pre, NULL, "GUI::Slider::OnCursorDown")) return 1;
    if (!install_hook(g_fnSliderOnCursorUp, hook_slider_cursor_up_pre, NULL, "GUI::Slider::OnCursorUp")) return 1;
    if (!install_hook(g_fnHumanServerUpdate, hook_human_server_update_pre, hook_human_server_update_post, "Human_Server::Update")) return 1;
    if (!install_hook(g_fnBrainPlayerThink, hook_brain_player_think_pre, NULL, "AI::BrainPlayer::Think")) return 1;
    if (!install_hook(g_fnNetProcessCommand, hook_net_process_command_pre, hook_net_process_command_post, "GameClient::Net_ProcessCommand")) return 1;

    {
        char bindBuf[64];
        char rBindBuf[64];
        char cBindBuf[64];
        format_keybind(bindBuf, sizeof(bindBuf));
        format_reload_keybind(rBindBuf, sizeof(rBindBuf));
        format_crouch_keybind(cBindBuf, sizeof(cBindBuf));
        api->Log("%s %s ready (game v%u, enabled=%d, aimBind=%s, reload=%d[%s], crouch=%d[%s], aimMode=%d, dshkSlider=%d, dshkSupp=%d[%dms,burst=%d/%dms], autoReload=%d, hud=%d, noAiAutoAim=%d)",
                 MOD_NAME, MOD_VERSION, api->GetGameVersion(),
                 g_optEnabled ? 1 : 0, bindBuf,
                 g_optTacticalReload ? 1 : 0, rBindBuf,
                 g_optCrouchKeyEnabled ? 1 : 0, cBindBuf,
                 g_optAimMode, g_optDshkSliderFire ? 1 : 0,
                 g_optDshkSuppressToggle ? 1 : 0, clamp_dblclick_ms(g_optDshkDblClickMs),
                 clamp_dshk_burst_rounds(g_optDshkBurstRounds), clamp_dshk_burst_pause_ms(g_optDshkBurstPauseMs),
                 g_optAutoReload ? 1 : 0,
                 (g_hudAvailable && g_optShowIndicator) ? 1 : 0,
                 g_optDisableAiAutoAim ? 1 : 0);
    }
    return 0;
}

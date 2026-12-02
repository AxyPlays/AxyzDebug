#include "mods/service.hpp"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"

// Twilight Princess / Dusklight Headers
#include "d/d_com_inf_game.h"
#include "d/d_item_data.h"
#include "d/d_drawlist.h"
#include "f_op/f_op_actor_mng.h"
#include "f_op/f_op_actor_iter.h"
#include "m_Do/m_Do_controller_pad.h"
#include "m_Do/m_Do_graphic.h"
#include "JSystem/J2DGraph/J2DOrthoGraph.h"
#include "JSystem/J2DGraph/J2DPrint.h"

#include <cstdio>
#include <cstdarg>
#include <cmath>

DEFINE_MOD();

IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(HookService, svc_hook);

// ============================================================================
// 1. VERIFIED FUNCTION HOOKS & STICK-CLICK MASKS
// ============================================================================

DEFINE_HOOK(fopAcM_createItem, CreateItem);

#ifndef PAD_BUTTON_L3
#define PAD_BUTTON_L3 0x0040
#endif
#ifndef PAD_BUTTON_R3
#define PAD_BUTTON_R3 0x0080
#endif

// ============================================================================
// 2. SPAWNER PRESETS & ATTACHED SUMMON TRACKER
// ============================================================================

struct SpawnPreset {
    const char* label;
    const char* stageObjName;
    u32 params;
};

static const SpawnPreset kSpawnPresets[] = {
    { "Midna",            "Midna",  0x00000000 },
    { "Shadow Beast",     "E_S1",   0xFF000000 },
    { "Bulblin (Archer)", "E_RD",   0xFF000100 },
    { "Bulblin (Club)",   "E_RD",   0xFF000000 },
    { "Bokoblin",         "E_OC",   0xFF000000 },
    { "Darknut",          "E_TN",   0xFF000000 },
    { "Lizalfos",         "E_DN",   0xFF000000 },
    { "Keese",            "E_BA",   0xFF000000 },
    { "Stalfos",          "E_SF",   0xFF000000 },
    { "Cucco (Chicken)",  "Ni",     0x00000000 },
    { "Bomb",             "Bomb",   0x00000000 },
};

static constexpr int kPresetCount = static_cast<int>(sizeof(kSpawnPresets) / sizeof(kSpawnPresets[0]));

struct AttachedSummon {
    fpc_ProcID procId;
    s8         roomNo;
    cXyz       localOffset; // X = right, Y = up, Z = forward relative to Link
    s16        yawOffset;
    bool       active;
};

static constexpr int kMaxAttachedSummons = 32;
static AttachedSummon g_attachedSummons[kMaxAttachedSummons] = {};

enum MenuTab : int {
    TAB_SUMMON = 0,
    TAB_MODS,
    TAB_HITBOXES,
    TAB_COUNT
};

static const char* kTabNames[TAB_COUNT] = {
    "Summon",
    "Mods",
    "Hitboxes"
};

namespace DebugState {
    bool bInitialized       = false;
    bool bMenuOpen          = false;
    bool bStickComboLocked  = false;
    int  activeTab          = TAB_SUMMON;
    int  cursorIndex        = 0;

    // Summoner Options
    int  selectedPreset     = 0;
    int  attachRadius       = 110;
    int  attachHeight       = 20;
    int  summonCount        = 1;

    // Mod Toggles
    bool bGodMode           = false;
    bool bInfiniteAmmo      = false;
    bool bMoonJump          = true;
    bool bTargetSpamChaos   = true;
    bool bSuperSpeed        = false;
    bool bHeartToRupee      = false;

    // Hitbox Visualizer
    bool bShowHitboxes      = false;
    bool bShowEnemyBoxes    = true;
    bool bShowFriendlyBoxes = true;
    bool bShowLabelsAndHP   = true;

    // Status Toast
    char lastActionMsg[96]  = "Press L3+R3 (or L+Start) to open menu";
    int  toastTimer         = 240;
}

static void set_status(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vsnprintf(DebugState::lastActionMsg, sizeof(DebugState::lastActionMsg), fmt, args);
    va_end(args);
    DebugState::toastTimer = 240;
}

// ============================================================================
// 3. NON-INTERACTABLE PLAYER-ATTACHED SUMMON SYSTEM
// ============================================================================

static void clear_all_attached_summons(bool silent = false) {
    for (int i = 0; i < kMaxAttachedSummons; ++i) {
        if (g_attachedSummons[i].active) {
            fopAc_ac_c* actor = fopAcM_SearchByID(g_attachedSummons[i].procId);
            if (actor) {
                fopAcM_delete(actor);
            }
            g_attachedSummons[i].active = false;
            g_attachedSummons[i].procId = fpcM_ERROR_PROCESS_ID_e;
        }
    }
    if (!silent) {
        set_status("Cleared all attached summons");
    }
}

static void register_attached_summon(fpc_ProcID procId, s8 roomNo, const cXyz& localOffset, s16 yawOffset) {
    int slot = -1;
    for (int i = 0; i < kMaxAttachedSummons; ++i) {
        if (!g_attachedSummons[i].active) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        slot = 0;
        if (g_attachedSummons[0].active) {
            fopAc_ac_c* oldActor = fopAcM_SearchByID(g_attachedSummons[0].procId);
            if (oldActor) {
                fopAcM_delete(oldActor);
            }
        }
    }

    g_attachedSummons[slot].procId      = procId;
    g_attachedSummons[slot].roomNo      = roomNo;
    g_attachedSummons[slot].localOffset = localOffset;
    g_attachedSummons[slot].yawOffset   = yawOffset;
    g_attachedSummons[slot].active      = true;
}

static void neutralize_actor_interaction(fopAc_ac_c* actor) {
    if (!actor) return;

    // Disable Z-targeting, speak/grab prompts, and physics motion
    fopAcM_OffStatus(actor, fopAcStts_UNK_0x40000_e);
    actor->attention_info.flags = 0;
    actor->speedF = 0.0f;
    actor->speed.set(0.0f, 0.0f, 0.0f);
    actor->gravity = 0.0f;
    actor->maxFallSpeed = 0.0f;

    // Prevent attached enemies/actors from initiating combat or taking damage
    if (actor->group == fopAc_ENEMY_e) {
        actor->group = fopAc_ACTOR_e;
    }
}

static void update_attached_summons() {
    fopAc_ac_c* player = dComIfGp_getPlayer(0);
    if (!player) {
        for (int i = 0; i < kMaxAttachedSummons; ++i) {
            g_attachedSummons[i].active = false;
            g_attachedSummons[i].procId = fpcM_ERROR_PROCESS_ID_e;
        }
        return;
    }

    s8 currentRoom = dComIfGp_roomControl_getStayNo();
    if (currentRoom < 0) {
        currentRoom = fopAcM_GetRoomNo(player);
    }

    s16 playerYaw = player->shape_angle.y;
    f32 sinYaw = cM_ssin(playerYaw);
    f32 cosYaw = cM_scos(playerYaw);

    for (int i = 0; i < kMaxAttachedSummons; ++i) {
        if (!g_attachedSummons[i].active) continue;

        // Purge summons if Link transitioned to a different room/stage
        if (g_attachedSummons[i].roomNo != currentRoom) {
            fopAc_ac_c* stale = fopAcM_SearchByID(g_attachedSummons[i].procId);
            if (stale) fopAcM_delete(stale);
            g_attachedSummons[i].active = false;
            g_attachedSummons[i].procId = fpcM_ERROR_PROCESS_ID_e;
            continue;
        }

        fopAc_ac_c* actor = fopAcM_SearchByID(g_attachedSummons[i].procId);
        if (!actor) {
            g_attachedSummons[i].active = false;
            g_attachedSummons[i].procId = fpcM_ERROR_PROCESS_ID_e;
            continue;
        }

        neutralize_actor_interaction(actor);

        const cXyz& off = g_attachedSummons[i].localOffset;
        cXyz worldPos;
        worldPos.x = player->current.pos.x + (off.x * cosYaw + off.z * sinYaw);
        worldPos.y = player->current.pos.y + off.y;
        worldPos.z = player->current.pos.z + (-off.x * sinYaw + off.z * cosYaw);

        actor->current.pos = worldPos;
        actor->old.pos     = worldPos;
        actor->home.pos    = worldPos;

        s16 targetAngle = static_cast<s16>(playerYaw + g_attachedSummons[i].yawOffset);
        actor->current.angle.y = targetAngle;
        actor->shape_angle.y   = targetAngle;
    }
}

static void summon_attached_cluster(const char* stageObjName, const char* displayLabel, u32 params, int count) {
    if (count < 1) count = 1;
    if (count > 20) count = 20;

    fopAc_ac_c* player = dComIfGp_getPlayer(0);
    if (!player) {
        set_status("Load a save file first!");
        return;
    }

    dStage_objectNameInf* objInfo = dStage_searchName(stageObjName);
    if (!objInfo) {
        set_status("Not in stage table: %s", stageObjName);
        return;
    }

    s8 roomNo = dComIfGp_roomControl_getStayNo();
    if (roomNo < 0) {
        roomNo = fopAcM_GetRoomNo(player);
    }

    s16 playerYaw = player->shape_angle.y;
    f32 sinYaw = cM_ssin(playerYaw);
    f32 cosYaw = cM_scos(playerYaw);

    int spawned = 0;
    for (int i = 0; i < count; ++i) {
        cXyz localOffset;
        if (count == 1) {
            localOffset.set(
                static_cast<f32>(DebugState::attachRadius) * 0.65f,
                static_cast<f32>(DebugState::attachHeight),
                static_cast<f32>(DebugState::attachRadius) * 0.55f
            );
        } else {
            s16 ringAngle = static_cast<s16>((i * 0x10000) / count);
            f32 rad = static_cast<f32>(DebugState::attachRadius);
            localOffset.set(
                rad * cM_ssin(ringAngle),
                static_cast<f32>(DebugState::attachHeight),
                rad * cM_scos(ringAngle)
            );
        }

        cXyz worldPos;
        worldPos.x = player->current.pos.x + (localOffset.x * cosYaw + localOffset.z * sinYaw);
        worldPos.y = player->current.pos.y + localOffset.y;
        worldPos.z = player->current.pos.z + (-localOffset.x * sinYaw + localOffset.z * cosYaw);

        csXyz spawnAngle(0, playerYaw, 0);
        fpc_ProcID procId = fopAcM_create(
            objInfo->procname,
            params,
            &worldPos,
            roomNo,
            &spawnAngle,
            nullptr,
            objInfo->argument
        );

        if (procId != fpcM_ERROR_PROCESS_ID_e) {
            register_attached_summon(procId, roomNo, localOffset, 0);
            spawned++;
        }
    }

    if (spawned > 0) {
        set_status("Attached %dx %s to Link!", spawned, displayLabel);
        mods::log::info("[Dusklight Debugger] Attached %dx %s", spawned, displayLabel);
    } else {
        set_status("Failed to summon %s", displayLabel);
    }
}

static void summon_selected_preset(int presetIdx, int count) {
    if (presetIdx < 0 || presetIdx >= kPresetCount) presetIdx = 0;
    const SpawnPreset& preset = kSpawnPresets[presetIdx];
    summon_attached_cluster(preset.stageObjName, preset.label, preset.params, count);
}

// ============================================================================
// 4. GX / J2D RENDERING PRIMITIVES (State-Safe)
// ============================================================================

static void setup_2d_gx() {
    J2DOrthoGraph ortho(0.0f, 0.0f, 640.0f, 480.0f, -1.0f, 1.0f);
    ortho.setPort();

    GXClearVtxDesc();
    GXSetVtxDesc(GX_VA_POS, GX_DIRECT);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GXSetNumChans(1);
    GXSetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_REG, 0, GX_DF_NONE, GX_AF_NONE);
    GXSetNumTexGens(0);
    GXSetNumTevStages(1);
    GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    GXSetTevOp(GX_TEVSTAGE0, GX_PASSCLR);
    GXSetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GXSetCullMode(GX_CULL_NONE);
    GXSetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
}

static void restore_gx_defaults() {
    GXSetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    GXSetLineWidth(6, GX_TO_ZERO);
    GXSetCullMode(GX_CULL_BACK);
}

static void draw_filled_rect(f32 x, f32 y, f32 w, f32 h, const GXColor& col) {
    if (w <= 0.0f || h <= 0.0f) return;
    GXSetChanMatColor(GX_COLOR0A0, col);
    GXBegin(GX_QUADS, GX_VTXFMT0, 4);
    GXPosition3f32(x,     y,     0.0f);
    GXPosition3f32(x + w, y,     0.0f);
    GXPosition3f32(x + w, y + h, 0.0f);
    GXPosition3f32(x,     y + h, 0.0f);
    GXEnd();
}

static void draw_outline_rect(f32 x, f32 y, f32 w, f32 h, f32 lineWidth, const GXColor& col) {
    if (w <= 0.0f || h <= 0.0f) return;
    GXSetLineWidth(static_cast<u8>(lineWidth * 6.0f), GX_TO_ZERO);
    GXSetChanMatColor(GX_COLOR0A0, col);
    GXBegin(GX_LINESTRIP, GX_VTXFMT0, 5);
    GXPosition3f32(x,     y,     0.0f);
    GXPosition3f32(x + w, y,     0.0f);
    GXPosition3f32(x + w, y + h, 0.0f);
    GXPosition3f32(x,     y + h, 0.0f);
    GXPosition3f32(x,     y,     0.0f);
    GXEnd();
}

static void draw_line_2d(f32 x0, f32 y0, f32 x1, f32 y1, f32 lineWidth, const GXColor& col) {
    GXSetLineWidth(static_cast<u8>(lineWidth * 6.0f), GX_TO_ZERO);
    GXSetChanMatColor(GX_COLOR0A0, col);
    GXBegin(GX_LINES, GX_VTXFMT0, 2);
    GXPosition3f32(x0, y0, 0.0f);
    GXPosition3f32(x1, y1, 0.0f);
    GXEnd();
}

static J2DPrint make_printer(JUTFont* font) {
    return J2DPrint(font, JUtility::TColor(255, 255, 255, 255), JUtility::TColor(0, 0, 0, 255));
}

// ============================================================================
// 5. 3D-TO-2D PROJECTED HITBOX VISUALIZER
// ============================================================================

static bool world_to_screen(const view_class* view, const cXyz& worldPos, f32& outX, f32& outY) {
    if (!view) return false;
    if (!std::isfinite(worldPos.x) || !std::isfinite(worldPos.y) || !std::isfinite(worldPos.z)) return false;

    Vec camSpace;
    MTXMultVec(const_cast<MtxP>(view->viewMtx), reinterpret_cast<const Vec*>(&worldPos), &camSpace);

    if (camSpace.z >= -12.0f || !std::isfinite(camSpace.z)) return false;

    f32 fovyRad = (view->fovy * 3.14159265f) / 180.0f;
    f32 tanHalfFov = std::tan(fovyRad * 0.5f);
    if (tanHalfFov <= 0.001f || view->aspect <= 0.01f) return false;

    f32 invDepth = 1.0f / (-camSpace.z * tanHalfFov);
    f32 ndcX = (camSpace.x * invDepth) / view->aspect;
    f32 ndcY = camSpace.y * invDepth;

    if (!std::isfinite(ndcX) || !std::isfinite(ndcY)) return false;
    if (ndcX < -1.25f || ndcX > 1.25f || ndcY < -1.25f || ndcY > 1.25f) return false;

    outX = (ndcX + 1.0f) * 320.0f;
    outY = (1.0f - ndcY) * 240.0f;
    return true;
}

struct HitboxRenderCtx {
    view_class* view;
    JUTFont* font;
};

static void* draw_actor_projected_hitbox_cb(void* actorPtr, void* ctxPtr) {
    fopAc_ac_c* actor = static_cast<fopAc_ac_c*>(actorPtr);
    HitboxRenderCtx* ctx = static_cast<HitboxRenderCtx*>(ctxPtr);
    if (!actor || !ctx || !ctx->view) return nullptr;

    bool isEnemy = (actor->group == fopAc_ENEMY_e);
    if (isEnemy && !DebugState::bShowEnemyBoxes) return nullptr;
    if (!isEnemy && !DebugState::bShowFriendlyBoxes) return nullptr;

    f32 scaleX = (std::isfinite(actor->scale.x) && actor->scale.x > 0.1f) ? actor->scale.x : 1.0f;
    f32 scaleY = (std::isfinite(actor->scale.y) && actor->scale.y > 0.1f) ? actor->scale.y : 1.0f;

    f32 radius = scaleX * 48.0f;
    f32 height = scaleY * 130.0f;
    if (radius > 500.0f) radius = 500.0f;
    if (height > 700.0f) height = 700.0f;

    cXyz footPos = actor->current.pos;
    cXyz headPos(footPos.x, footPos.y + height, footPos.z);

    f32 sxFoot, syFoot, sxHead, syHead;
    if (!world_to_screen(ctx->view, footPos, sxFoot, syFoot)) return nullptr;
    if (!world_to_screen(ctx->view, headPos, sxHead, syHead)) return nullptr;

    f32 boxH = syFoot - syHead;
    if (boxH < 8.0f) boxH = 8.0f;
    if (boxH > 460.0f) boxH = 460.0f;

    f32 boxW = boxH * (radius / (height > 1.0f ? height : 1.0f)) * 1.65f;
    if (boxW < 10.0f) boxW = 10.0f;
    if (boxW > 600.0f) boxW = 600.0f;

    f32 left = sxFoot - boxW * 0.5f;
    f32 top  = syHead;

    GXColor borderCol = isEnemy
        ? GXColor{ 255, 55, 55, 245 }
        : GXColor{ 50, 235, 115, 235 };
    GXColor fillCol = isEnemy
        ? GXColor{ 255, 40, 40, 35 }
        : GXColor{ 40, 235, 110, 28 };

    draw_filled_rect(left, top, boxW, boxH, fillCol);
    draw_outline_rect(left, top, boxW, boxH, 2.0f, borderCol);
    draw_line_2d(sxFoot - 4.0f, syFoot, sxFoot + 4.0f, syFoot, 1.5f, borderCol);

    if (DebugState::bShowLabelsAndHP && ctx->font && top > 14.0f && top < 470.0f) {
        J2DPrint label = make_printer(ctx->font);
        label.initiate();
        label.setFontSize(10.5f, 10.5f);
        label.setCharColor(isEnemy
            ? JUtility::TColor(255, 130, 130, 25

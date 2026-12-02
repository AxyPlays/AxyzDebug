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
// 1. VERIFIED FUNCTION HOOKS & PAD BIT DEFINITIONS
// ============================================================================

DEFINE_HOOK(fopAcM_createItem, CreateItem);

// Standard Dolphin / Aurora / GameCube + Extended Stick-Click (L3 / R3) masks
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
    cXyz       localOffset; // Offset in Link's local space (X = right, Y = up, Z = forward)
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
    bool bMenuOpen          = false; // Opens on L3 + R3 (or L + Start)
    int  activeTab          = TAB_SUMMON;
    int  cursorIndex        = 0;

    // Summoner Options
    int  selectedPreset     = 0;
    int  attachRadius       = 110;
    int  attachHeight       = 35;
    int  summonCount        = 1;

    // Mod Toggles
    bool bGodMode           = false;
    bool bInfiniteAmmo      = false;
    bool bMoonJump          = true;
    bool bTargetSpamChaos   = true; // Target+A = 10 attached Bombs, Target+B = 15 attached Cuccos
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

static void clear_all_attached_summons() {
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
    set_status("Cleared all attached summons");
}

static void register_attached_summon(fpc_ProcID procId, const cXyz& localOffset, s16 yawOffset) {
    // Find an empty slot, or recycle the oldest slot if full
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
    g_attachedSummons[slot].localOffset = localOffset;
    g_attachedSummons[slot].yawOffset   = yawOffset;
    g_attachedSummons[slot].active      = true;
}

static void neutralize_actor_interaction(fopAc_ac_c* actor) {
    if (!actor) return;

    // Strip target-lock, talk/grab prompts, and standard physical push flags
    fopAcM_OffStatus(actor, fopAcStts_UNK_0x40000_e | fopAcStts_NOCULLEXEC_e);
    actor->attention_info.flags = 0;
    actor->speedF = 0.0f;
    actor->speed.set(0.0f, 0.0f, 0.0f);
    actor->gravity = 0.0f;
}

static void update_attached_summons() {
    fopAc_ac_c* player = dComIfGp_getPlayer(0);
    if (!player) return;

    s16 playerYaw = player->shape_angle.y;
    f32 sinYaw = cM_ssin(playerYaw);
    f32 cosYaw = cM_scos(playerYaw);

    for (int i = 0; i < kMaxAttachedSummons; ++i) {
        if (!g_attachedSummons[i].active) continue;

        fopAc_ac_c* actor = fopAcM_SearchByID(g_attachedSummons[i].procId);
        if (!actor) {
            g_attachedSummons[i].active = false;
            continue;
        }

        // Keep summon purely visual/attached and non-interactable
        neutralize_actor_interaction(actor);

        // Rotate local offset into world space around Link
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
        // Compute local offset around Link (arc or full ring)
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
            register_attached_summon(procId, localOffset, 0);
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
// 4. GX / J2D RENDERING PRIMITIVES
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
            ? JUtility::TColor(255, 130, 130, 255)
            : JUtility::TColor(140, 255, 180, 255));
        label.print(left, top - 3.0f, 255, "ID:%d HP:%d", fopAcM_GetName(actor), actor->health);
    }

    return nullptr;
}

// ============================================================================
// 6. IMGUI-STYLE WIDGETS & OVERLAY WINDOW
// ============================================================================

static void draw_imgui_checkbox(JUTFont* font, f32 x, f32 y, f32 w, const char* label, bool checked, bool hovered) {
    if (hovered) {
        draw_filled_rect(x - 4.0f, y - 2.0f, w + 8.0f, 19.0f, GXColor{ 41, 74, 122, 180 });
    }
    draw_filled_rect(x, y, 14.0f, 14.0f, GXColor{ 28, 42, 62, 240 });
    draw_outline_rect(x, y, 14.0f, 14.0f, 1.0f, GXColor{ 75, 130, 195, 220 });
    if (checked) {
        draw_filled_rect(x + 3.0f, y + 3.0f, 8.0f, 8.0f, GXColor{ 66, 150, 250, 255 });
    }
    if (font) {
        J2DPrint p = make_printer(font);
        p.initiate();
        p.setFontSize(13.0f, 13.0f);
        p.setCharColor(JUtility::TColor(235, 240, 248, 255));
        p.print(x + 21.0f, y + 12.0f, 255, "%s", label);
    }
}

static void draw_imgui_slider(JUTFont* font, f32 x, f32 y, f32 w, const char* label, int val, int minVal, int maxVal, bool hovered) {
    if (hovered) {
        draw_filled_rect(x - 4.0f, y - 2.0f, w + 8.0f, 19.0f, GXColor{ 41, 74, 122, 180 });
    }
    f32 barW = 125.0f;
    draw_filled_rect(x, y, barW, 14.0f, GXColor{ 28, 42, 62, 240 });
    draw_outline_rect(x, y, barW, 14.0f, 1.0f, GXColor{ 75, 130, 195, 220 });

    f32 denom = static_cast<f32>(maxVal - minVal);
    f32 t = (denom > 0.0f) ? (static_cast<f32>(val - minVal) / denom) : 0.0f;
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    f32 grabX = x + 2.0f + t * (barW - 12.0f);
    draw_filled_rect(grabX, y + 2.0f, 8.0f, 10.0f, GXColor{ 66, 150, 250, 255 });

    if (font) {
        J2DPrint p = make_printer(font);
        p.initiate();
        p.setFontSize(12.5f, 12.5f);
        p.setCharColor(JUtility::TColor(235, 240, 248, 255));
        p.print(x + 42.0f, y + 12.0f, 255, "%d", val);
        p.print(x + barW + 8.0f, y + 12.0f, 255, "%s", label);
    }
}

static void draw_imgui_button(JUTFont* font, f32 x, f32 y, f32 w, const char* label, bool hovered) {
    GXColor btnCol = hovered
        ? GXColor{ 66, 150, 250, 245 }
        : GXColor{ 41, 74, 122, 225 };
    draw_filled_rect(x, y, w, 18.0f, btnCol);
    draw_outline_rect(x, y, w, 18.0f, 1.0f, GXColor{ 95, 165, 245, 240 });

    if (font) {
        J2DPrint p = make_printer(font);
        p.initiate();
        p.setFontSize(13.0f, 13.0f);
        p.setCharColor(JUtility::TColor(255, 255, 255, 255));
        p.print(x + 10.0f, y + 14.0f, 255, "%s", label);
    }
}

static void render_imgui_overlay() {
    JUTFont* font = mDoExt_getMesgFont();
    setup_2d_gx();

    // 1. Projected Hitbox Visualizer
    if (DebugState::bShowHitboxes && dComIfGp_getPlayer(0)) {
        view_class* view = dComIfGd_getView();
        if (view) {
            HitboxRenderCtx ctx{ view, font };
            fopAcIt_Judge(draw_actor_projected_hitbox_cb, &ctx);
        }
    }

    // Only draw the floating picker window when toggled open via L3+R3
    if (!DebugState::bMenuOpen) {
        restore_gx_defaults();
        return;
    }

    // 2. Floating ImGui-Style Mod & Summon Picker Window
    const f32 winX = 16.0f;
    const f32 winY = 16.0f;
    const f32 winW = 295.0f;
    const f32 titleH = 22.0f;

    draw_filled_rect(winX, winY, winW, titleH, GXColor{ 26, 56, 96, 245 });
    draw_outline_rect(winX, winY, winW, titleH, 1.0f, GXColor{ 70, 120, 180, 230 });
    draw_filled_rect(winX + 7.0f, winY + 7.0f, 8.0f, 8.0f, GXColor{ 130, 195, 255, 255 });

    if (font) {
        J2DPrint title = make_printer(font);
        title.initiate();
        title.setFontSize(13.0f, 13.0f);
        title.setCharColor(JUtility::TColor(245, 248, 255, 255));
        title.print(winX + 21.0f, winY + 16.0f, 255, "Dusklight Mod Picker  [L3+R3]");
    }

    const f32 bodyY = winY + titleH;
    const f32 bodyH = 191.0f;

    draw_filled_rect(winX, bodyY, winW, bodyH, GXColor{ 15, 17, 22, 235 });
    draw_outline_rect(winX, bodyY, winW, bodyH, 1.0f, GXColor{ 65, 85, 115, 220 });

    // TabBar
    f32 tabY = bodyY + 4.0f;
    f32 tabW = (winW - 16.0f) / static_cast<f32>(TAB_COUNT);
    for (int t = 0; t < TAB_COUNT; ++t) {
        f32 tx = winX + 8.0f + t * tabW;
        bool active = (t == DebugState::activeTab);
        GXColor tCol = active ? GXColor{ 52, 115, 190, 250 } : GXColor{ 28, 34, 46, 230 };
        draw_filled_rect(tx, tabY, tabW - 2.0f, 19.0f, tCol);
        if (active) {
            draw_filled_rect(tx, tabY + 17.0f, tabW - 2.0f, 2.0f, GXColor{ 100, 180, 255, 255 });
        }
        if (font) {
            J2DPrint tp = make_printer(font);
            tp.initiate();
            tp.setFontSize(12.5f, 12.5f);
            tp.setCharColor(active ? JUtility::TColor(255, 255, 255, 255) : JUtility::TColor(165, 175, 190, 255));
            tp.print(tx + 12.0f, tabY + 14.0f, 255, "%s", kTabNames[t]);
        }
    }
    draw_line_2d(winX + 6.0f, tabY + 20.0f, winX + winW - 6.0f, tabY + 20.0f, 1.0f, GXColor{ 52, 115, 190, 240 });

    // Tab Contents (5 rows per tab)
    f32 itemX = winX + 12.0f;
    f32 itemW = winW - 24.0f;
    f32 rowY  = tabY + 27.0f;
    f32 stepY = 23.0f;

    if (DebugState::activeTab == TAB_SUMMON) {
        if (DebugState::cursorIndex == 0) {
            draw_filled_rect(itemX - 4.0f, rowY - 2.0f, itemW + 8.0f, 19.0f, GXColor{ 41, 74, 122, 180 });
        }
        draw_filled_rect(itemX, rowY, 165.0f, 15.0f, GXColor{ 28, 42, 62, 240 });
        draw_outline_rect(itemX, rowY, 165.0f, 15.0f, 1.0f, GXColor{ 75, 130, 195, 220 });
        if (font) {
            J2DPrint p = make_printer(font);
            p.initiate();
            p.setFontSize(12.5f, 12.5f);
            p.setCharColor(JUtility::TColor(240, 245, 255, 255));
            p.print(itemX + 6.0f, rowY + 12.0f, 255, "< %s >", kSpawnPresets[DebugState::selectedPreset].label);
            p.print(itemX + 173.0f, rowY + 12.0f, 255, "Summon");
        }

        draw_imgui_slider(font, itemX, rowY + stepY * 1, itemW, "Orbit Radius", DebugState::attachRadius, 50, 300, DebugState::cursorIndex == 1);
        draw_imgui_slider(font, itemX, rowY + stepY * 2, itemW, "Count", DebugState::summonCount, 1, 15, DebugState::cursorIndex == 2);
        draw_imgui_button(font, itemX, rowY + stepY * 3, itemW, "Summon Attached to Link [A]", DebugState::cursorIndex == 3);
        draw_imgui_button(font, itemX, rowY + stepY * 4, itemW, "Clear All Attached Summons [X]", DebugState::cursorIndex == 4);
    }
    else if (DebugState::activeTab == TAB_MODS) {
        draw_imgui_checkbox(font, itemX, rowY + stepY * 0, itemW, "God Mode (Full HP/Magic)", DebugState::bGodMode, DebugState::cursorIndex == 0);
        draw_imgui_checkbox(font, itemX, rowY + stepY * 1, itemW, "Infinite Arrows", DebugState::bInfiniteAmmo, DebugState::cursorIndex == 1);
        draw_imgui_checkbox(font, itemX, rowY + stepY * 2, itemW, "Moon Jump (Hold L+Z)", DebugState::bMoonJump, DebugState::cursorIndex == 2);
        draw_imgui_checkbox(font, itemX, rowY + stepY * 3, itemW, "Super Speed", DebugState::bSuperSpeed, DebugState::cursorIndex == 3);
        draw_imgui_checkbox(font, itemX, rowY + stepY * 4, itemW, "Target+A:Bombs | +B:Cuccos", DebugState::bTargetSpamChaos, DebugState::cursorIndex == 4);
    }
    else if (DebugState::activeTab == TAB_HITBOXES) {
        draw_imgui_checkbox(font, itemX, rowY + stepY * 0, itemW, "Enable Hitbox Overlay", DebugState::bShowHitboxes, DebugState::cursorIndex == 0);
        draw_imgui_checkbox(font, itemX, rowY + stepY * 1, itemW, "Enemy Hitboxes (Red)", DebugState::bShowEnemyBoxes, DebugState::cursorIndex == 1);
        draw_imgui_checkbox(font, itemX, rowY + stepY * 2, itemW, "Friendly / Attached (Green)", DebugState::bShowFriendlyBoxes, DebugState::cursorIndex == 2);
        draw_imgui_checkbox(font, itemX, rowY + stepY * 3, itemW, "Show Actor ID & HP Tags", DebugState::bShowLabelsAndHP, DebugState::cursorIndex == 3);
        draw_imgui_button(font, itemX, rowY + stepY * 4, itemW, "Clear Attached Summons", DebugState::cursorIndex == 4);
    }

    // Status Footer Bar
    f32 footY = bodyY + bodyH - 22.0f;
    draw_filled_rect(winX + 4.0f, footY, winW - 8.0f, 18.0f, GXColor{ 22, 26, 35, 240 });
    if (font) {
        J2DPrint fp = make_printer(font);
        fp.initiate();
        fp.setFontSize(11.0f, 11.0f);
        fp.setCharColor(JUtility::TColor(135, 195, 255, 255));
        if (DebugState::toastTimer > 0) {
            DebugState::toastTimer--;
            fp.print(winX + 10.0f, footY + 13.0f, 255, "%s", DebugState::lastActionMsg);
        } else {
            fp.print(winX + 10.0f, footY + 13.0f, 255, "L/R: Tab | DPad: Nav | A: Select | L3+R3: Close");
        }
    }

    restore_gx_defaults();
}

// ============================================================================
// 7. NATIVE 2D DRAWLIST ENTRY
// ============================================================================

class DebugOverlayDrawList final : public dDlst_base_c {
public:
    void draw() override {
        if (!DebugState::bInitialized) return;
        render_imgui_overlay();
    }
};

static DebugOverlayDrawList g_overlayDrawList;

// ============================================================================
// 8. HOOK CALLBACKS & INPUT CONTROLS
// ============================================================================

static HookAction on_create_item_pre(ModContext*, void* args, void*, void*) {
    if (DebugState::bHeartToRupee) {
        int& itemNo = mods::arg_ref<int>(args, 1);
        if (itemNo == dItemNo_HEART_e) itemNo = dItemNo_GREEN_RUPEE_e;
    }
    return HOOK_CONTINUE;
}

static void handle_controls() {
    u32 held    = mDoCPd_c::getHold(PAD_1);
    u32 trigger = mDoCPd_c::getTrig(PAD_1);

    // 1. Toggle Menu with L3 + R3 (both analog sticks pressed) OR L + Start
    bool l3r3Combo = ((held & (PAD_BUTTON_L3 | PAD_BUTTON_R3)) == (PAD_BUTTON_L3 | PAD_BUTTON_R3))
                  && ((trigger & (PAD_BUTTON_L3 | PAD_BUTTON_R3)) != 0);
    bool lStartCombo = ((held & PAD_TRIGGER_L) != 0) && ((trigger & PAD_BUTTON_START) != 0);

    if (l3r3Combo || lStartCombo) {
        DebugState::bMenuOpen = !DebugState::bMenuOpen;
        return;
    }

    // 2. When the Mod & Summon Picker is OPEN, D-Pad / L / R / A / X control the menu directly
    if (DebugState::bMenuOpen) {
        if (trigger & (PAD_TRIGGER_R | PAD_BUTTON_R)) {
            DebugState::activeTab = (DebugState::activeTab + 1) % TAB_COUNT;
            DebugState::cursorIndex = 0;
        }
        if (trigger & (PAD_TRIGGER_L | PAD_BUTTON_L)) {
            DebugState::activeTab = (DebugState::activeTab - 1 + TAB_COUNT) % TAB_COUNT;
            DebugState::cursorIndex = 0;
        }
        if (trigger & PAD_BUTTON_UP) {
            DebugState::cursorIndex = (DebugState::cursorIndex + 4) % 5;
        }
        if (trigger & PAD_BUTTON_DOWN) {
            DebugState::cursorIndex = (DebugState::cursorIndex + 1) % 5;
        }
        if (trigger & PAD_BUTTON_X) {
            clear_all_attached_summons();
        }

        bool left  = (trigger & PAD_BUTTON_LEFT) != 0;
        bool right = (trigger & PAD_BUTTON_RIGHT) != 0;
        bool press = (trigger & PAD_BUTTON_A) != 0;

        if (DebugState::activeTab == TAB_SUMMON) {
            if (DebugState::cursorIndex == 0) {
                if (left)  DebugState::selectedPreset = (DebugState::selectedPreset - 1 + kPresetCount) % kPresetCount;
                if (right || press) DebugState::selectedPreset = (DebugState::selectedPreset + 1) % kPresetCount;
            } else if (DebugState::cursorIndex == 1) {
                if (left && DebugState::attachRadius > 50) DebugState::attachRadius -= 15;
                if (right && DebugState::attachRadius < 300) DebugState::attachRadius += 15;
            } else if (DebugState::cursorIndex == 2) {
                if (left && DebugState::summonCount > 1) DebugState::summonCount--;
                if (right && DebugState::summonCount < 15) DebugState::summonCount++;
            } else if (DebugState::cursorIndex == 3 && (right || press)) {
                summon_selected_preset(DebugState::selectedPreset, DebugState::summonCount);
            } else if (DebugState::cursorIndex == 4 && (right || press)) {
                clear_all_attached_summons();
            }
        }
        else if (DebugState::activeTab == TAB_MODS && (left || right || press)) {
            if (DebugState::cursorIndex == 0) DebugState::bGodMode         = !DebugState::bGodMode;
            if (DebugState::cursorIndex == 1) DebugState::bInfiniteAmmo    = !DebugState::bInfiniteAmmo;
            if (DebugState::cursorIndex == 2) DebugState::bMoonJump        = !DebugState::bMoonJump;
            if (DebugState::cursorIndex == 3) DebugState::bSuperSpeed      = !DebugState::bSuperSpeed;
            if (DebugState::cursorIndex == 4) DebugState::bTargetSpamChaos = !DebugState::bTargetSpamChaos;
        }
        else if (DebugState::activeTab == TAB_HITBOXES && (left || right || press)) {
            if (DebugState::cursorIndex == 0) DebugState::bShowHitboxes      = !DebugState::bShowHitboxes;
            if (DebugState::cursorIndex == 1) DebugState::bShowEnemyBoxes    = !DebugState::bShowEnemyBoxes;
            if (DebugState::cursorIndex == 2) DebugState::bShowFriendlyBoxes = !DebugState::bShowFriendlyBoxes;
            if (DebugState::cursorIndex == 3) DebugState::bShowLabelsAndHP   = !DebugState::bShowLabelsAndHP;
            if (DebugState::cursorIndex == 4) clear_all_attached_summons();
        }
        return;
    }

    // 3. Gameplay Shortcuts (when menu is closed and holding Z-Target / L-Trigger)
    if (!(held & PAD_TRIGGER_L)) return;

    if (DebugState::bTargetSpamChaos) {
        if (trigger & PAD_BUTTON_A) {
            summon_attached_cluster("Bomb", "Attached Bombs", 0x00000000, 10);
        }
        if (trigger & PAD_BUTTON_B) {
            summon_attached_cluster("Ni", "Attached Cuccos", 0x00000000, 15);
        }
    }

    if (DebugState::bMoonJump && (held & PAD_TRIGGER_Z)) {
        fopAc_ac_c* player = dComIfGp_getPlayer(0);
        if (player) player->speed.y = 45.0f;
    }
}

// ============================================================================
// 9. MOD LIFECYCLE EXPORTS
// ============================================================================

extern "C" {

MOD_EXPORT ModResult mod_initialize(ModError*) {
    mods::hook::add_pre<CreateItem>(on_create_item_pre);
    DebugState::bInitialized = true;
    mods::log::info("[Dusklight Debugger] Loaded! Press L3+R3 to open Mod & Summon Picker.");
    return MOD_OK;
}

MOD_EXPORT ModResult mod_update(ModError*) {
    if (!DebugState::bInitialized) return MOD_OK;

    handle_controls();
    update_attached_summons();

    if (DebugState::bGodMode) {
        dComIfGs_setLife(dComIfGs_getMaxLife());
        dComIfGs_setMagic(dComIfGs_getMaxMagic());
    }
    if (DebugState::bInfiniteAmmo) {
        dComIfGs_setArrowNum(dComIfGs_getArrowMax());
    }
    if (DebugState::bSuperSpeed) {
        fopAc_ac_c* player = dComIfGp_getPlayer(0);
        if (player && player->speedF > 5.0f && player->speedF < 42.0f) {
            player->speedF = 42.0f;
        }
    }

    dComIfGd_set2DOpa(&g_overlayDrawList);

    return MOD_OK;
}

MOD_EXPORT ModResult mod_shutdown(ModError*) {
    clear_all_attached_summons();
    DebugState::bInitialized  = false;
    DebugState::bShowHitboxes = false;
    DebugState::bMenuOpen     = false;
    return MOD_OK;
}

} // extern "C"

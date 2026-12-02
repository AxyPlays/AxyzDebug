#include "mods/service.hpp"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"

// Twilight Princess / Dusklight Headers
#include "d/d_com_inf_game.h"
#include "d/d_item_data.h"
#include "d/cc/d_cc_d.h"
#include "f_op/f_op_actor_mng.h"
#include "f_op/f_op_actor_iter.h"
#include "m_Do/m_Do_controller_pad.h"
#include "m_Do/m_Do_graphic.h"
#include "JSystem/J2DGraph/J2DOrthoGraph.h"
#include "JSystem/J2DGraph/J2DPrint.h"

DEFINE_MOD();

IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(HookService, svc_hook);

// ============================================================================
// 1. HOOKS (Render 3D Hitboxes & 2D Menu during the actual graphics pass)
// ============================================================================

// Hook end of frame rendering so 3D GX lines & 2D menu draw on top of the game
DEFINE_HOOK(mDoGph_BlankingON, EndFrameRender);
DEFINE_HOOK(fopAcM_createItem, CreateItem);

// ============================================================================
// 2. SPAWNER PRESETS & MENU STATE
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
};

static constexpr int kPresetCount = static_cast<int>(sizeof(kSpawnPresets) / sizeof(kSpawnPresets[0]));

enum MenuTab : int {
    TAB_SPAWNER = 0,
    TAB_HITBOXES,
    TAB_PLAYER,
    TAB_COUNT
};

static const char* kTabNames[TAB_COUNT] = {
    "SPAWNER",
    "HITBOXES",
    "PLAYER"
};

namespace DebugState {
    bool bMenuOpen            = true;   // Starts open so you see it immediately!
    int  activeTab            = TAB_SPAWNER;
    int  cursorIndex          = 0;

    // Hitbox settings
    bool bShowHitboxes        = true;   // Enabled by default
    bool bShowEnemyBoxes      = true;   // Red
    bool bShowFriendlyBoxes   = true;   // Green
    bool bShowCollisionCyls   = true;   // Real dCcD / actor radius & height

    // Spawner settings
    int  selectedPresetIndex  = 0;
    int  spawnDistance        = 250;

    // Player cheats
    bool bGodMode             = false;
    bool bInfiniteArrows      = false;
    bool bMoonJump            = true;
    bool bHeartToRupee        = false;
}

// ============================================================================
// 3. ENTITY SPAWNER
// ============================================================================

static void spawn_selected_entity() {
    fopAc_ac_c* player = dComIfGp_getPlayer(0);
    if (!player) {
        mods::log::warn("[Debugger] Load a save file before spawning!");
        return;
    }

    const SpawnPreset& preset = kSpawnPresets[DebugState::selectedPresetIndex];
    dStage_objectNameInf* objInfo = dStage_searchName(preset.stageObjName);
    if (!objInfo) {
        mods::log::error("[Debugger] Actor entry not found: %s", preset.stageObjName);
        return;
    }

    cXyz spawnPos = player->current.pos;
    s16 angleY = player->shape_angle.y;
    spawnPos.x += static_cast<f32>(DebugState::spawnDistance) * cM_ssin(angleY);
    spawnPos.z += static_cast<f32>(DebugState::spawnDistance) * cM_scos(angleY);

    csXyz spawnAngle(0, static_cast<s16>(angleY + 0x8000), 0);
    s8 roomNo = dComIfGp_roomControl_getStayNo();
    if (roomNo < 0) {
        roomNo = fopAcM_GetRoomNo(player);
    }

    fpc_ProcID procId = fopAcM_create(
        objInfo->procname,
        preset.params,
        &spawnPos,
        roomNo,
        &spawnAngle,
        nullptr,
        objInfo->argument
    );

    if (procId != fpcM_ERROR_PROCESS_ID_e) {
        mods::log::info("[Debugger] Spawned %s (ProcID: 0x%X)", preset.label, procId);
    }
}

// ============================================================================
// 4. WORKING 3D HITBOX RENDERER (Draws in active camera space)
// ============================================================================

static void draw_wire_cylinder(const cXyz& pos, f32 radius, f32 height, const GXColor& col) {
    GXSetChanMatColor(GX_COLOR0A0, col);

    constexpr int kSegs = 16;
    GXBegin(GX_LINES, GX_VTXFMT0, kSegs * 6);
    for (int i = 0; i < kSegs; ++i) {
        s16 a0 = static_cast<s16>((i * 0x10000) / kSegs);
        s16 a1 = static_cast<s16>(((i + 1) * 0x10000) / kSegs);

        f32 x0 = pos.x + radius * cM_ssin(a0);
        f32 z0 = pos.z + radius * cM_scos(a0);
        f32 x1 = pos.x + radius * cM_ssin(a1);
        f32 z1 = pos.z + radius * cM_scos(a1);

        // Bottom ring
        GXPosition3f32(x0, pos.y, z0);
        GXPosition3f32(x1, pos.y, z1);
        // Top ring
        GXPosition3f32(x0, pos.y + height, z0);
        GXPosition3f32(x1, pos.y + height, z1);
        // Vertical strut
        GXPosition3f32(x0, pos.y, z0);
        GXPosition3f32(x0, pos.y + height, z0);
    }
    GXEnd();
}

static void* render_actor_hitbox_cb(void* actorPtr, void*) {
    fopAc_ac_c* actor = static_cast<fopAc_ac_c*>(actorPtr);
    if (!actor) return nullptr;

    bool isEnemy = (actor->group == fopAc_ENEMY_e);
    if (isEnemy && !DebugState::bShowEnemyBoxes) return nullptr;
    if (!isEnemy && !DebugState::bShowFriendlyBoxes) return nullptr;

    // Extract actual cull/collision bounds from actor if set, otherwise scale-based bounds
    f32 radius = actor->cull.size.box.max.x;
    f32 height = actor->cull.size.box.max.y - actor->cull.size.box.min.y;

    if (radius <= 5.0f || radius > 1000.0f) {
        radius = (actor->scale.x > 0.1f) ? (actor->scale.x * 45.0f) : 45.0f;
    }
    if (height <= 5.0f || height > 1000.0f) {
        height = (actor->scale.y > 0.1f) ? (actor->scale.y * 120.0f) : 120.0f;
    }

    GXColor col = isEnemy
        ? GXColor{ 255, 35, 35, 255 }   // Bright Red: Enemy hitbox
        : GXColor{ 35, 255, 90, 255 };  // Bright Green: Link / NPC / Item

    draw_wire_cylinder(actor->current.pos, radius, height, col);

    // Draw inner attack/core cylinder in yellow for enemies
    if (isEnemy && DebugState::bShowCollisionCyls) {
        draw_wire_cylinder(actor->current.pos, radius * 0.6f, height * 0.85f, GXColor{ 255, 220, 40, 255 });
    }

    return nullptr;
}

static void render_all_hitboxes_3d() {
    if (!DebugState::bShowHitboxes) return;
    if (!dComIfGp_getPlayer(0)) return; // Only draw when in-game

    // Load the active 3D camera projection & view matrices
    view_class* view = dComIfGd_getView();
    if (!view) return;

    GXSetProjection(view->projMtx, GX_PERSPECTIVE);
    GXLoadPosMtxImm(view->viewMtx, GX_PNMTX0);
    GXSetCurrentMtx(GX_PNMTX0);

    GXClearVtxDesc();
    GXSetVtxDesc(GX_VA_POS, GX_DIRECT);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);

    GXSetNumChans(1);
    GXSetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_REG, 0, GX_DF_NONE, GX_AF_NONE);
    GXSetNumTexGens(0);
    GXSetNumTevStages(1);
    GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    GXSetTevOp(GX_TEVSTAGE0, GX_PASSCLR);

    // Disable depth write & draw on top so hitboxes show through walls/models
    GXSetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GXSetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
    GXSetLineWidth(14, GX_TO_ZERO);

    fopAcIt_Judge(render_actor_hitbox_cb, nullptr);

    // Restore depth testing so we don't break subsequent 2D/3D draws
    GXSetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
}

// ============================================================================
// 5. ON-SCREEN VISUAL MENU & MOD TAB RENDERER
// ============================================================================

static void draw_rect_2d(f32 x, f32 y, f32 w, f32 h, const GXColor& col) {
    GXSetChanMatColor(GX_COLOR0A0, col);
    GXBegin(GX_QUADS, GX_VTXFMT0, 4);
    GXPosition3f32(x,     y,     0.0f);
    GXPosition3f32(x + w, y,     0.0f);
    GXPosition3f32(x + w, y + h, 0.0f);
    GXPosition3f32(x,     y + h, 0.0f);
    GXEnd();
}

static void render_debug_menu_2d() {
    JUTFont* font = mDoExt_getMesgFont();

    // Setup 2D Orthographic projection (640x480 virtual screen)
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
    GXSetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);

    // Always draw small status pill in top-left corner so you know the mod is loaded
    draw_rect_2d(14.0f, 14.0f, 225.0f, 22.0f, GXColor{ 15, 20, 30, 190 });
    if (font) {
        J2DPrint printer(font, 0.0f);
        printer.initiate();
        printer.setFontSize(13.0f, 13.0f);
        printer.setCharColor(JUtility::TColor(110, 235, 255, 255));
        printer.print(20.0f, 29.0f, DebugState::bMenuOpen ? "DUSKLIGHT DEBUGGER [L+START: Hide]" : "DUSKLIGHT DEBUGGER [L+START: Menu]");
    }

    if (!DebugState::bMenuOpen) return;

    // Main Menu Panel
    const f32 panelX = 14.0f;
    const f32 panelY = 40.0f;
    const f32 panelW = 290.0f;
    const f32 panelH = 225.0f;

    // Panel Background & Border
    draw_rect_2d(panelX, panelY, panelW, panelH, GXColor{ 12, 16, 24, 215 });
    draw_rect_2d(panelX, panelY, panelW, 2.0f, GXColor{ 80, 200, 255, 255 });

    // Tab Header Bar (SPAWNER | HITBOXES | PLAYER)
    f32 tabW = panelW / static_cast<f32>(TAB_COUNT);
    for (int t = 0; t < TAB_COUNT; ++t) {
        GXColor tabCol = (t == DebugState::activeTab)
            ? GXColor{ 45, 130, 180, 240 }
            : GXColor{ 25, 32, 46, 220 };
        draw_rect_2d(panelX + t * tabW, panelY + 2.0f, tabW - 1.0f, 24.0f, tabCol);
    }

    // Highlight selected row
    f32 rowStartY = panelY + 34.0f;
    f32 rowHeight = 22.0f;
    draw_rect_2d(panelX + 6.0f, rowStartY + DebugState::cursorIndex * rowHeight, panelW - 12.0f, rowHeight - 2.0f,
        GXColor{ 60, 165, 220, 140 });

    if (!font) return;

    J2DPrint text(font, 0.0f);
    text.initiate();
    text.setFontSize(14.0f, 14.0f);

    // Draw Tab Labels
    for (int t = 0; t < TAB_COUNT; ++t) {
        text.setCharColor(t == DebugState::activeTab
            ? JUtility::TColor(255, 255, 255, 255)
            : JUtility::TColor(160, 175, 195, 255));
        text.print(panelX + t * tabW + 12.0f, panelY + 19.0f, kTabNames[t]);
    }

    // Draw Active Tab Content
    text.setCharColor(JUtility::TColor(235, 240, 245, 255));
    f32 textX = panelX + 14.0f;
    f32 textY = rowStartY + 16.0f;

    if (DebugState::activeTab == TAB_SPAWNER) {
        text.print(textX, textY + rowHeight * 0, "Entity: < %s >", kSpawnPresets[DebugState::selectedPresetIndex].label);
        text.print(textX, textY + rowHeight * 1, "Distance: %d units", DebugState::spawnDistance);
        text.print(textX, textY + rowHeight * 2, "[PRESS A] SPAWN ENTITY NOW");
        text.print(textX, textY + rowHeight * 3, "[PRESS X] SPAWN MIDNA NOW");
    }
    else if (DebugState::activeTab == TAB_HITBOXES) {
        text.print(textX, textY + rowHeight * 0, "Master Hitboxes:   [%s]", DebugState::bShowHitboxes ? "ON" : "OFF");
        text.print(textX, textY + rowHeight * 1, "Enemy Boxes (Red): [%s]", DebugState::bShowEnemyBoxes ? "ON" : "OFF");
        text.print(textX, textY + rowHeight * 2, "Friendly (Green):  [%s]", DebugState::bShowFriendlyBoxes ? "ON" : "OFF");
        text.print(textX, textY + rowHeight * 3, "Inner Core (Yel):  [%s]", DebugState::bShowCollisionCyls ? "ON" : "OFF");
    }
    else if (DebugState::activeTab == TAB_PLAYER) {
        text.print(textX, textY + rowHeight * 0, "God Mode (HP/MP):  [%s]", DebugState::bGodMode ? "ON" : "OFF");
        text.print(textX, textY + rowHeight * 1, "Infinite Arrows:   [%s]", DebugState::bInfiniteArrows ? "ON" : "OFF");
        text.print(textX, textY + rowHeight * 2, "Moon Jump (L+Z):   [%s]", DebugState::bMoonJump ? "ON" : "OFF");
        text.print(textX, textY + rowHeight * 3, "Heart->Rupee Drop: [%s]", DebugState::bHeartToRupee ? "ON" : "OFF");
    }

    // Controls Footer
    text.setFontSize(11.5f, 11.5f);
    text.setCharColor(JUtility::TColor(150, 195, 220, 255));
    text.print(panelX + 10.0f, panelY + panelH - 10.0f, "L+D-Pad: Move | L+A: Select | L+R: Next Tab");
}

// ============================================================================
// 6. HOOK CALLBACKS & MENU INPUT NAVIGATION
// ============================================================================

static HookAction on_end_frame_render_pre(ModContext*, void*, void*, void*) {
    render_all_hitboxes_3d();
    render_debug_menu_2d();
    return HOOK_CONTINUE;
}

static HookAction on_create_item_pre(ModContext*, void* args, void*, void*) {
    if (DebugState::bHeartToRupee) {
        int& itemNo = mods::arg_ref<int>(args, 1);
        if (itemNo == dItemNo_HEART_e) {
            itemNo = dItemNo_GREEN_RUPEE_e;
        }
    }
    return HOOK_CONTINUE;
}

static void handle_menu_controls() {
    u32 held    = mDoCPd_c::getHold(PAD_1);
    u32 trigger = mDoCPd_c::getTrig(PAD_1);

    if (!(held & PAD_TRIGGER_L)) return;

    // L + Start: Toggle On-Screen Menu
    if (trigger & PAD_BUTTON_START) {
        DebugState::bMenuOpen = !DebugState::bMenuOpen;
        return;
    }

    // L + Z: Moon Jump
    if (DebugState::bMoonJump && (held & PAD_TRIGGER_Z)) {
        fopAc_ac_c* player = dComIfGp_getPlayer(0);
        if (player) player->speed.y = 45.0f;
    }

    if (!DebugState::bMenuOpen) return;

    // L + R: Switch Tab (SPAWNER -> HITBOXES -> PLAYER)
    if (trigger & PAD_TRIGGER_R) {
        DebugState::activeTab = (DebugState::activeTab + 1) % TAB_COUNT;
        DebugState::cursorIndex = 0;
    }

    // L + D-Pad Up/Down: Move Cursor
    if (trigger & PAD_BUTTON_UP) {
        DebugState::cursorIndex = (DebugState::cursorIndex + 3) % 4;
    }
    if (trigger & PAD_BUTTON_DOWN) {
        DebugState::cursorIndex = (DebugState::cursorIndex + 1) % 4;
    }

    // L + D-Pad Left/Right or L + A: Activate / Cycle Option
    bool left  = (trigger & PAD_BUTTON_LEFT) != 0;
    bool right = (trigger & PAD_BUTTON_RIGHT) != 0;
    bool press = (trigger & PAD_BUTTON_A) != 0;

    if (DebugState::activeTab == TAB_SPAWNER) {
        if (DebugState::cursorIndex == 0) {
            if (left)  DebugState::selectedPresetIndex = (DebugState::selectedPresetIndex - 1 + kPresetCount) % kPresetCount;
            if (right || press) DebugState::selectedPresetIndex = (DebugState::selectedPresetIndex + 1) % kPresetCount;
        } else if (DebugState::cursorIndex == 1) {
            if (left && DebugState::spawnDistance > 100) DebugState::spawnDistance -= 50;
            if (right || press) DebugState::spawnDistance += 50;
        } else if (DebugState::cursorIndex == 2 && press) {
            spawn_selected_entity();
        } else if (DebugState::cursorIndex == 3 && press) {
            int prev = DebugState::selectedPresetIndex;
            DebugState::selectedPresetIndex = 0; // Midna
            spawn_selected_entity();
            DebugState::selectedPresetIndex = prev;
        }
    }
    else if (DebugState::activeTab == TAB_HITBOXES && (left || right || press)) {
        if (DebugState::cursorIndex == 0) DebugState::bShowHitboxes      = !DebugState::bShowHitboxes;
        if (DebugState::cursorIndex == 1) DebugState::bShowEnemyBoxes    = !DebugState::bShowEnemyBoxes;
        if (DebugState::cursorIndex == 2) DebugState::bShowFriendlyBoxes = !DebugState::bShowFriendlyBoxes;
        if (DebugState::cursorIndex == 3) DebugState::bShowCollisionCyls = !DebugState::bShowCollisionCyls;
    }
    else if (DebugState::activeTab == TAB_PLAYER && (left || right || press)) {
        if (DebugState::cursorIndex == 0) DebugState::bGodMode        = !DebugState::bGodMode;
        if (DebugState::cursorIndex == 1) DebugState::bInfiniteArrows = !DebugState::bInfiniteArrows;
        if (DebugState::cursorIndex == 2) DebugState::bMoonJump       = !DebugState::bMoonJump;
        if (DebugState::cursorIndex == 3) DebugState::bHeartToRupee   = !DebugState::bHeartToRupee;
    }

    // Shortcut: L + X spawns Midna immediately from any tab
    if (trigger & PAD_BUTTON_X) {
        int prev = DebugState::selectedPresetIndex;
        DebugState::selectedPresetIndex = 0;
        spawn_selected_entity();
        DebugState::selectedPresetIndex = prev;
    }
}

// ============================================================================
// 7. MOD LIFECYCLE EXPORTS
// ============================================================================

extern "C" {

MOD_EXPORT ModResult mod_initialize(ModError*) {
    if (mods::hook::add_pre<EndFrameRender>(on_end_frame_render_pre) != MOD_OK) {
        mods::log::error("[Debugger] Failed to hook mDoGph_BlankingON");
    }
    if (mods::hook::add_pre<CreateItem>(on_create_item_pre) != MOD_OK) {
        mods::log::error("[Debugger] Failed to hook fopAcM_createItem");
    }

    mods::log::info("[Dusklight Debugger] On-Screen Menu & 3D Hitboxes Ready!");
    return MOD_OK;
}

MOD_EXPORT ModResult mod_update(ModError*) {
    handle_menu_controls();

    if (DebugState::bGodMode) {
        dComIfGs_setLife(dComIfGs_getMaxLife());
        dComIfGs_setMagic(dComIfGs_getMaxMagic());
    }
    if (DebugState::bInfiniteArrows) {
        dComIfGs_setArrowNum(dComIfGs_getArrowMax());
    }

    return MOD_OK;
}

MOD_EXPORT ModResult mod_shutdown(ModError*) {
    DebugState::bShowHitboxes = false;
    DebugState::bMenuOpen     = false;
    return MOD_OK;
}

} // extern "C"

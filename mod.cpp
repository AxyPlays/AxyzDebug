#include "mods/service.hpp"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"

// Twilight Princess / Dusklight Headers
#include "d/d_com_inf_game.h"
#include "d/d_item_data.h"
#include "f_op/f_op_actor_mng.h"
#include "f_op/f_op_actor_iter.h"
#include "m_Do/m_Do_controller_pad.h"

DEFINE_MOD();

IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(HookService, svc_hook);

// ============================================================================
// 1. HOOK DEFINITIONS (Unambiguous non-overloaded functions)
// ============================================================================

DEFINE_HOOK(fopAcM_createItem, CreateItem);

// ============================================================================
// 2. SPAWN PRESETS (Resolved via dStage_searchName at runtime)
// ============================================================================

struct SpawnPreset {
    const char* label;
    const char* stageObjName;
    u32 params;
};

static const SpawnPreset kSpawnPresets[] = {
    { "Midna",            "Midna",  0xFFFFFFFF },
    { "Shadow Beast",     "E_S1",   0xFFFFFFFF },
    { "Bulblin (Archer)", "E_RD",   0x00000100 },
    { "Bulblin (Club)",   "E_RD",   0x00000000 },
    { "Bokoblin",         "E_OC",   0xFFFFFFFF },
    { "Darknut",          "E_TN",   0xFFFFFFFF },
    { "Lizalfos",         "E_DN",   0xFFFFFFFF },
    { "Keese",            "E_BA",   0xFFFFFFFF },
    { "Stalfos",          "E_SF",   0xFFFFFFFF },
};

static constexpr int kPresetCount = static_cast<int>(sizeof(kSpawnPresets) / sizeof(kSpawnPresets[0]));

namespace DebugState {
    bool bShowHitboxes        = false;
    bool bGodMode             = false;
    bool bInfiniteArrowsBombs = false;
    bool bHeartToRupee        = false;
    int  selectedPresetIndex  = 0;
}

// ============================================================================
// 3. HELPER FUNCTIONS (SPAWNER & ACTOR / HITBOX INSPECTOR)
// ============================================================================

static void* inspect_actor_cb(void* actorPtr, void* countPtr) {
    fopAc_ac_c* actor = static_cast<fopAc_ac_c*>(actorPtr);
    int* count = static_cast<int*>(countPtr);
    if (!actor || !count) return nullptr;

    (*count)++;
    mods::log::info("  [%02d] ProcID: 0x%X | NameID: %d | Group: %d | HP: %d | Pos: (%.1f, %.1f, %.1f) | Vel: (%.1f, %.1f, %.1f)",
        *count,
        fopAcM_GetID(actor),
        fopAcM_GetName(actor),
        actor->group,
        actor->health,
        actor->current.pos.x, actor->current.pos.y, actor->current.pos.z,
        actor->speed.x, actor->speed.y, actor->speed.z
    );
    return nullptr;
}

static void* draw_hitbox_gx_cb(void* actorPtr, void*) {
    fopAc_ac_c* actor = static_cast<fopAc_ac_c*>(actorPtr);
    if (!actor) return nullptr;

    // Draw 3D wireframe bounding cylinder around each active actor using GX
    cXyz pos = actor->current.pos;
    f32 r = actor->scale.x * 50.0f;
    f32 h = actor->scale.y * 120.0f;
    if (r < 25.0f) r = 40.0f;
    if (h < 25.0f) h = 110.0f;

    GXColor col = (actor->group == fopAc_ENEMY_e)
        ? GXColor{ 255, 40, 40, 220 }   // Red: Enemy
        : GXColor{ 40, 255, 80, 220 };  // Green: Player / NPC

    GXClearVtxDesc();
    GXSetVtxDesc(GX_VA_POS, GX_DIRECT);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GXSetNumChans(1);
    GXSetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_REG, 0, GX_DF_NONE, GX_AF_NONE);
    GXSetChanMatColor(GX_COLOR0A0, col);
    GXSetNumTexGens(0);
    GXSetNumTevStages(1);
    GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    GXSetTevOp(GX_TEVSTAGE0, GX_PASSCLR);
    GXSetLineWidth(12, GX_TO_ZERO);
    GXLoadPosMtxImm(j3dSys.getViewMtx(), GX_PNMTX0);
    GXSetCurrentMtx(GX_PNMTX0);

    constexpr int kSegs = 12;
    GXBegin(GX_LINES, GX_VTXFMT0, kSegs * 6);
    for (int i = 0; i < kSegs; ++i) {
        s16 a0 = static_cast<s16>((i * 0x10000) / kSegs);
        s16 a1 = static_cast<s16>(((i + 1) * 0x10000) / kSegs);

        f32 x0 = pos.x + r * cM_ssin(a0);
        f32 z0 = pos.z + r * cM_scos(a0);
        f32 x1 = pos.x + r * cM_ssin(a1);
        f32 z1 = pos.z + r * cM_scos(a1);

        // Bottom ring
        GXPosition3f32(x0, pos.y, z0);
        GXPosition3f32(x1, pos.y, z1);
        // Top ring
        GXPosition3f32(x0, pos.y + h, z0);
        GXPosition3f32(x1, pos.y + h, z1);
        // Vertical pillar
        GXPosition3f32(x0, pos.y, z0);
        GXPosition3f32(x0, pos.y + h, z0);
    }
    GXEnd();

    return nullptr;
}

static void spawn_selected_entity() {
    fopAc_ac_c* player = dComIfGp_getPlayer(0);
    if (!player) {
        mods::log::warn("[Debugger] Cannot spawn: Player not loaded yet.");
        return;
    }

    const SpawnPreset& preset = kSpawnPresets[DebugState::selectedPresetIndex];
    dStage_objectNameInf* objInfo = dStage_searchName(preset.stageObjName);
    if (!objInfo) {
        mods::log::error("[Debugger] Could not find actor entry for '%s'", preset.stageObjName);
        return;
    }

    // Spawn 250 units in front of Link
    cXyz spawnPos = player->current.pos;
    s16 angleY = player->shape_angle.y;
    spawnPos.x += 250.0f * cM_ssin(angleY);
    spawnPos.z += 250.0f * cM_scos(angleY);

    csXyz spawnAngle(0, static_cast<s16>(angleY + 0x8000), 0);
    s8 roomNo = fopAcM_GetRoomNo(player);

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
        mods::log::info("[Debugger] Spawned %s (ProcID: 0x%X) at (%.1f, %.1f, %.1f)",
            preset.label, procId, spawnPos.x, spawnPos.y, spawnPos.z);
    } else {
        mods::log::error("[Debugger] Failed to spawn %s", preset.label);
    }
}

// ============================================================================
// 4. HOOK CALLBACKS
// ============================================================================

static HookAction on_create_item_pre(ModContext*, void* args, void*, void*) {
    if (DebugState::bHeartToRupee) {
        int& itemNo = mods::arg_ref<int>(args, 1);
        if (itemNo == dItemNo_HEART_e) {
            itemNo = dItemNo_GREEN_RUPEE_e;
        }
    }
    return HOOK_CONTINUE;
}

// ============================================================================
// 5. MOD LIFECYCLE EXPORTS
// ============================================================================

extern "C" {

MOD_EXPORT ModResult mod_initialize(ModError*) {
    ModResult res = mods::hook::add_pre<CreateItem>(on_create_item_pre);
    if (res != MOD_OK) {
        mods::log::error("[Debugger] Failed to install CreateItem hook");
        return res;
    }

    mods::log::info("[Dusklight Debugger] Initialized! Hold L + Button:");
    mods::log::info("  L + D-Pad Up    : Toggle Hitbox Wireframes");
    mods::log::info("  L + D-Pad Left  : Previous Spawn Preset");
    mods::log::info("  L + D-Pad Right : Next Spawn Preset");
    mods::log::info("  L + D-Pad Down  : Spawn Selected Entity (Midna / Enemy)");
    mods::log::info("  L + Y           : Dump All Active Actors & Hitbox Coords");
    mods::log::info("  L + X           : Toggle Heart -> Green Rupee Drop Swap");
    mods::log::info("  L + R + Start   : Toggle God Mode & Infinite Arrows");
    mods::log::info("  L + Z (Hold)    : Moon Jump");

    return MOD_OK;
}

MOD_EXPORT ModResult mod_update(ModError*) {
    u32 held    = mDoCPd_c::getHold(PAD_1);
    u32 trigger = mDoCPd_c::getTrig(PAD_1);

    if (held & PAD_TRIGGER_L) {
        // L + D-Pad Up: Toggle Hitboxes
        if (trigger & PAD_BUTTON_UP) {
            DebugState::bShowHitboxes = !DebugState::bShowHitboxes;
            mods::log::info("[Debugger] Hitboxes: %s", DebugState::bShowHitboxes ? "ON" : "OFF");
        }

        // L + D-Pad Left / Right: Cycle Spawner Preset
        if (trigger & PAD_BUTTON_LEFT) {
            DebugState::selectedPresetIndex = (DebugState::selectedPresetIndex - 1 + kPresetCount) % kPresetCount;
            mods::log::info("[Debugger] Selected Spawn: %s", kSpawnPresets[DebugState::selectedPresetIndex].label);
        }
        if (trigger & PAD_BUTTON_RIGHT) {
            DebugState::selectedPresetIndex = (DebugState::selectedPresetIndex + 1) % kPresetCount;
            mods::log::info("[Debugger] Selected Spawn: %s", kSpawnPresets[DebugState::selectedPresetIndex].label);
        }

        // L + D-Pad Down: Spawn Midna / Selected Enemy
        if (trigger & PAD_BUTTON_DOWN) {
            spawn_selected_entity();
        }

        // L + Y: Dump active actors
        if (trigger & PAD_BUTTON_Y) {
            int count = 0;
            mods::log::info("[Debugger] === Active Actors Dump ===");
            fopAcIt_Judge(inspect_actor_cb, &count);
            mods::log::info("[Debugger] Total Active Actors: %d", count);
        }

        // L + X: Toggle Heart -> Green Rupee hook
        if (trigger & PAD_BUTTON_X) {
            DebugState::bHeartToRupee = !DebugState::bHeartToRupee;
            mods::log::info("[Debugger] Heart -> Rupee Swap: %s", DebugState::bHeartToRupee ? "ON" : "OFF");
        }

        // L + R + Start: Toggle God Mode & Infinite Arrows
        if ((held & PAD_TRIGGER_R) && (trigger & PAD_BUTTON_START)) {
            DebugState::bGodMode = !DebugState::bGodMode;
            DebugState::bInfiniteArrowsBombs = DebugState::bGodMode;
            mods::log::info("[Debugger] God Mode: %s", DebugState::bGodMode ? "ON" : "OFF");
        }

        // L + Z: Moon Jump
        if (held & PAD_TRIGGER_Z) {
            fopAc_ac_c* player = dComIfGp_getPlayer(0);
            if (player) {
                player->speed.y = 45.0f;
            }
        }
    }

    // Draw GX wireframes around all loaded actors when enabled
    if (DebugState::bShowHitboxes) {
        fopAcIt_Judge(draw_hitbox_gx_cb, nullptr);
    }

    // Persistent God Mode & Infinite Arrows
    if (DebugState::bGodMode) {
        dComIfGs_setLife(dComIfGs_getMaxLife());
        dComIfGs_setMagic(dComIfGs_getMaxMagic());
    }
    if (DebugState::bInfiniteArrowsBombs) {
        dComIfGs_setArrowNum(dComIfGs_getArrowMax());
    }

    return MOD_OK;
}

MOD_EXPORT ModResult mod_shutdown(ModError*) {
    DebugState::bShowHitboxes = false;
    mods::log::info("[Dusklight Debugger] Shut down.");
    return MOD_OK;
}

} // extern "C"

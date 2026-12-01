#include "mods/service.hpp"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"

// Twilight Princess / Dusklight Decomp Headers
#include "d/d_com_inf_game.h"
#include "d/d_procname.h"
#include "d/cc/d_cc_d.h"
#include "d/cc/d_cc_s.h"
#include "d/d_debug_viewer.h"
#include "f_op/f_op_actor_mng.h"
#include "f_op/f_op_actor_iter.h"
#include "m_Do/m_Do_controller_pad.h"
#include "SSystem/SComponent/c_xyz.h"

DEFINE_MOD();

IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(HookService, svc_hook);

// ============================================================================
// 1. HOOK DEFINITIONS
// ============================================================================

// Hook collision check / draw step to visualize hitboxes every frame
DEFINE_HOOK(dCcS_MoveAfterCheck, CcMoveAfterCheck);
// Hook actor creation to log or intercept spawns
DEFINE_HOOK(fopAcM_create, ActorCreate);

// ============================================================================
// 2. DEBUGGER STATE & SPAWN PRESETS
// ============================================================================

struct SpawnPreset {
    const char* name;
    s16 procName;
    u32 params;
    s8 subtype;
};

static const SpawnPreset kSpawnPresets[] = {
    { "Midna (Companion)",   fpcNm_MIDNA_e,     0xFFFFFFFF, -1 },
    { "Shadow Beast",        fpcNm_E_S1_e,      0xFFFFFFFF, -1 },
    { "Bulblin (Archer)",    fpcNm_E_RD_e,      0x00000100, -1 },
    { "Bulblin (Club)",      fpcNm_E_RD_e,      0x00000000, -1 },
    { "Bokoblin",            fpcNm_E_OC_e,      0xFFFFFFFF, -1 },
    { "Darknut",             fpcNm_E_TN_e,      0xFFFFFFFF, -1 },
    { "Lizalfos",            fpcNm_E_DN_e,      0xFFFFFFFF, -1 },
    { "Keese",               fpcNm_E_BA_e,      0xFFFFFFFF, -1 },
    { "Heart Piece",         fpcNm_ITEM_e,      0x00000021, -1 },
};

static constexpr int kPresetCount = sizeof(kSpawnPresets) / sizeof(kSpawnPresets[0]);

namespace DebugState {
    bool bShowAttackHitboxes  = true;  // Red (AT)
    bool bShowHurtboxes       = true;  // Green (TG)
    bool bShowPushboxes       = false; // Blue (CO)
    bool bGodMode             = false;
    bool bInfiniteArrowsBombs = false;
    bool bLogSpawns           = false;
    int  selectedPresetIndex  = 0;
}

// ============================================================================
// 3. HELPER FUNCTIONS (SPAWNING & HITBOX DRAWING)
// ============================================================================

static void spawn_selected_entity() {
    fopAc_ac_c* player = dComIfGp_getPlayer(0);
    if (!player) {
        mods::log::warn("[Debugger] Cannot spawn: Player actor not loaded.");
        return;
    }

    const SpawnPreset& preset = kSpawnPresets[DebugState::selectedPresetIndex];

    // Calculate position 250.0f units in front of Link's facing angle
    cXyz spawnPos = player->current.pos;
    s16 angleY = player->shape_angle.y;
    spawnPos.x += 250.0f * cM_ssin(angleY);
    spawnPos.z += 250.0f * cM_scos(angleY);

    csXyz spawnAngle(0, angleY + 0x8000, 0); // Face toward Link
    s8 roomNo = fopAcM_GetRoomNo(player);

    fpc_ProcID procId = fopAcM_create(
        preset.procName,
        preset.params,
        &spawnPos,
        roomNo,
        &spawnAngle,
        nullptr,
        preset.subtype
    );

    if (procId != fpcM_ERROR_PROCESS_ID_e) {
        mods::log::info("[Debugger] Spawned %s (ProcID: 0x%X) at (%.1f, %.1f, %.1f)",
                        preset.name, procId, spawnPos.x, spawnPos.y, spawnPos.z);
    } else {
        mods::log::error("[Debugger] Failed to spawn %s", preset.name);
    }
}

static void draw_collider_object(cCcD_Obj* obj, const GXColor& color) {
    if (!obj) return;

    cCcD_ShapeAttr* shape = obj->GetShapeAttr();
    if (!shape) return;

    // Cylinder Collider (Most actors, Link, enemies)
    if (shape->GetCoCP()) {
        cCcD_CylAttr* cyl = static_cast<cCcD_CylAttr*>(shape);
        cXyz center = cyl->GetCoCP();
        f32 radius  = cyl->GetR();
        f32 height  = cyl->GetH();
        dDbVw_drawCylinderXlu(center, radius, height, color, 1);
    }
    // Sphere Collider (Projectiles, bombs, Midna hair/energy)
    else if (shape->GetCoSP()) {
        cCcD_SphAttr* sph = static_cast<cCcD_SphAttr*>(shape);
        cXyz center = sph->GetCoSP();
        f32 radius  = sph->GetR();
        dDbVw_drawSphereXlu(center, radius, color, 1);
    }
}

// ============================================================================
// 4. HOOK CALLBACKS
// ============================================================================

static HookAction on_cc_move_after_check_post(ModContext*, void*, void*, void*) {
    if (!DebugState::bShowAttackHitboxes && !DebugState::bShowHurtboxes && !DebugState::bShowPushboxes) {
        return HOOK_CONTINUE;
    }

    dCcS* ccSys = dComIfG_Ccsp();
    if (!ccSys) return HOOK_CONTINUE;

    // Color definitions (RGBA)
    static const GXColor kColorAttack = { 255, 40,  40,  110 }; // Red: Attack Hitbox (AT)
    static const GXColor kColorHurt   = { 40,  255, 40,  90  }; // Green: Hurtbox (TG)
    static const GXColor kColorPush   = { 40,  120, 255, 70  }; // Blue: Push/Collision (CO)

    // Iterate active Attack (AT) colliders
    if (DebugState::bShowAttackHitboxes) {
        u16 atCount = ccSys->GetAtObjNum();
        for (u16 i = 0; i < atCount; ++i) {
            cCcD_Obj* obj = ccSys->GetAtObj(i);
            if (obj && obj->ChkAtSet()) {
                draw_collider_object(obj, kColorAttack);
            }
        }
    }

    // Iterate active Defense / Hurt (TG) colliders
    if (DebugState::bShowHurtboxes) {
        u16 tgCount = ccSys->GetTgObjNum();
        for (u16 i = 0; i < tgCount; ++i) {
            cCcD_Obj* obj = ccSys->GetTgObj(i);
            if (obj && obj->ChkTgSet()) {
                draw_collider_object(obj, kColorHurt);
            }
        }
    }

    // Iterate active Push (CO) colliders
    if (DebugState::bShowPushboxes) {
        u16 coCount = ccSys->GetCoObjNum();
        for (u16 i = 0; i < coCount; ++i) {
            cCcD_Obj* obj = ccSys->GetCoObj(i);
            if (obj && obj->ChkCoSet()) {
                draw_collider_object(obj, kColorPush);
            }
        }
    }

    return HOOK_CONTINUE;
}

static HookAction on_actor_create_pre(ModContext*, void* args, void*, void*) {
    if (DebugState::bLogSpawns) {
        s16 procName = mods::arg_ref<s16>(args, 0);
        u32 params   = mods::arg_ref<u32>(args, 1);
        mods::log::info("[ActorSpawn] ProcName: %d | Params: 0x%08X", procName, params);
    }
    return HOOK_CONTINUE;
}

// ============================================================================
// 5. MOD LIFECYCLE EXPORTS
// ============================================================================

extern "C" {

    MOD_EXPORT ModResult mod_initialize(ModError*) {
        if (mods::hook::add_post<CcMoveAfterCheck>(on_cc_move_after_check_post) != MOD_OK) {
            mods::log::error("[Debugger] Failed to install post-hook on dCcS::MoveAfterCheck");
            return MOD_ERR_HOOK;
        }

        if (mods::hook::add_pre<ActorCreate>(on_actor_create_pre) != MOD_OK) {
            mods::log::error("[Debugger] Failed to install pre-hook on fopAcM_create");
            return MOD_ERR_HOOK;
        }

        mods::log::info("[Dusklight Debugger] Initialized! Controls:");
        mods::log::info("  L + D-Pad Up    : Toggle Hitboxes (AT/TG/CO)");
        mods::log::info("  L + D-Pad Left  : Previous Spawn Preset");
        mods::log::info("  L + D-Pad Right : Next Spawn Preset");
        mods::log::info("  L + D-Pad Down  : Spawn Selected Entity (Midna / Enemy)");
        mods::log::info("  L + R + Start   : Toggle God Mode & Infinite Ammo");

        return MOD_OK;
    }

    MOD_EXPORT ModResult mod_update(ModError*) {
        // Read Pad 0 inputs
        u32 held    = mDoCPd_c::getHold(PAD_1);
        u32 trigger = mDoCPd_c::getTrig(PAD_1);

        // Hold L trigger for debug commands
        if (held & CButton::L) {
            // L + D-Pad Up: Cycle Hitbox Visualization Modes
            if (trigger & CButton::DPAD_UP) {
                if (DebugState::bShowAttackHitboxes && DebugState::bShowHurtboxes && !DebugState::bShowPushboxes) {
                    DebugState::bShowPushboxes = true;
                    mods::log::info("[Debugger] Hitboxes: AT + TG + CO (All)");
                } else if (DebugState::bShowPushboxes) {
                    DebugState::bShowAttackHitboxes = false;
                    DebugState::bShowHurtboxes      = false;
                    DebugState::bShowPushboxes      = false;
                    mods::log::info("[Debugger] Hitboxes: OFF");
                } else {
                    DebugState::bShowAttackHitboxes = true;
                    DebugState::bShowHurtboxes      = true;
                    DebugState::bShowPushboxes      = false;
                    mods::log::info("[Debugger] Hitboxes: AT (Red) + TG (Green)");
                }
            }

            // L + D-Pad Left / Right: Cycle Spawner Preset
            if (trigger & CButton::DPAD_LEFT) {
                DebugState::selectedPresetIndex = (DebugState::selectedPresetIndex - 1 + kPresetCount) % kPresetCount;
                mods::log::info("[Debugger] Selected Spawn: %s", kSpawnPresets[DebugState::selectedPresetIndex].name);
            }
            if (trigger & CButton::DPAD_RIGHT) {
                DebugState::selectedPresetIndex = (DebugState::selectedPresetIndex + 1) % kPresetCount;
                mods::log::info("[Debugger] Selected Spawn: %s", kSpawnPresets[DebugState::selectedPresetIndex].name);
            }

            // L + D-Pad Down: Spawn Midna / Selected Enemy
            if (trigger & CButton::DPAD_DOWN) {
                spawn_selected_entity();
            }

            // L + R + Start: Toggle God Mode & Infinite Ammo
            if ((held & CButton::R) && (trigger & CButton::START)) {
                DebugState::bGodMode = !DebugState::bGodMode;
                DebugState::bInfiniteArrowsBombs = DebugState::bGodMode;
                mods::log::info("[Debugger] God Mode: %s", DebugState::bGodMode ? "ON" : "OFF");
            }

            // L + Z: Moon Jump
            if (held & CButton::Z) {
                fopAc_ac_c* player = dComIfGp_getPlayer(0);
                if (player) {
                    player->speed.y = 45.0f;
                }
            }
        }

        // Apply persistent player debug states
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
        DebugState::bShowAttackHitboxes = false;
        DebugState::bShowHurtboxes      = false;
        DebugState::bShowPushboxes      = false;
        mods::log::info("[Dusklight Debugger] Shut down.");
        return MOD_OK;
    }

} // extern "C"

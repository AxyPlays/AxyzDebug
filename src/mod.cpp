#include "mods/service.hpp"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"

// Core Twilight Princess / Dusklight Headers (verified in build log)
#include "d/d_com_inf_game.h"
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

DEFINE_HOOK(fopAcM_create, ActorCreate);

// ============================================================================
// 2. SPAWN PRESETS & DEBUG STATE
// ============================================================================

struct SpawnPreset {
    const char* name;
    s16 procName;
    u32 params;
    s8 subtype;
};

static const SpawnPreset kSpawnPresets[] = {
    { "Midna",               PROC_MIDNA,  0xFFFFFFFF, -1 },
    { "Shadow Beast",        PROC_E_S1,   0xFFFFFFFF, -1 },
    { "Bulblin (Archer)",    PROC_E_RD,   0x00000100, -1 },
    { "Bulblin (Club)",      PROC_E_RD,   0x00000000, -1 },
    { "Bokoblin",            PROC_E_OC,   0xFFFFFFFF, -1 },
    { "Darknut",             PROC_E_TN,   0xFFFFFFFF, -1 },
    { "Lizalfos",            PROC_E_DN,   0xFFFFFFFF, -1 },
    { "Keese",               PROC_E_BA,   0xFFFFFFFF, -1 },
    { "Heart Recovery",      PROC_ITEM,   0x00000000, -1 },
};

static constexpr int kPresetCount = static_cast<int>(sizeof(kSpawnPresets) / sizeof(kSpawnPresets[0]));

namespace DebugState {
    bool bShowHitboxes        = false;
    bool bGodMode             = false;
    bool bInfiniteArrowsBombs = false;
    bool bLogSpawns           = false;
    int  selectedPresetIndex  = 0;
}

// ============================================================================
// 3. ACTOR & HITBOX DEBUGGER HELPERS
// ============================================================================

static void* draw_actor_hitbox_cb(void* actorPtr, void*) {
    fopAc_ac_c* actor = static_cast<fopAc_ac_c*>(actorPtr);
    if (!actor) return nullptr;

    // Draw actor cylinder / bounding box using engine debug viewer if available,
    // and inspect active collision flags
    if (actor->acch.ChkWallHit() || actor->acch.ChkGroundHit() || actor->health > 0) {
        cXyz pos = actor->current.pos;
        f32 radius = actor->scale.x * 50.0f;
        f32 height = actor->scale.y * 120.0f;
        if (radius < 20.0f) radius = 35.0f;
        if (height < 20.0f) height = 100.0f;

        // Red for enemies, Green for player/friendly actors
        GXColor color = (actor->group == fopAc_ENEMY_e)
            ? GXColor{ 255, 45, 45, 110 }
            : GXColor{ 45, 255, 80, 90 };

        dDbVw_drawCylinderXlu(pos, radius, height, color, 1);
    }

    return nullptr;
}

static void* dump_actor_info_cb(void* actorPtr, void* countPtr) {
    fopAc_ac_c* actor = static_cast<fopAc_ac_c*>(actorPtr);
    int* count = static_cast<int*>(countPtr);
    if (!actor || !count) return nullptr;

    (*count)++;
    mods::log::info("  [%02d] ProcName: %d | Group: %d | HP: %d | Pos: (%.1f, %.1f, %.1f)",
        *count,
        fopAcM_GetName(actor),
        actor->group,
        actor->health,
        actor->current.pos.x,
        actor->current.pos.y,
        actor->current.pos.z
    );
    return nullptr;
}

static void spawn_selected_entity() {
    fopAc_ac_c* player = dComIfGp_getPlayer(0);
    if (!player) {
        mods::log::warn("[Debugger] Cannot spawn: Player actor not loaded.");
        return;
    }

    const SpawnPreset& preset = kSpawnPresets[DebugState::selectedPresetIndex];

    // Spawn 250 units in front of Link
    cXyz spawnPos = player->current.pos;
    s16 angleY = player->shape_angle.y;
    spawnPos.x += 250.0f * cM_ssin(angleY);
    spawnPos.z += 250.0f * cM_scos(angleY);

    csXyz spawnAngle(0, static_cast<s16>(angleY + 0x8000), 0);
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

// ============================================================================
// 4. HOOK CALLBACKS
// ============================================================================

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
    if (mods::hook::add_pre<ActorCreate>(on_actor_create_pre) != MOD_OK) {
        mods::log::error("[Debugger] Failed to hook fopAcM_create");
        return MOD_ERR_HOOK;
    }

    mods::log::info("[Dusklight Debugger] Loaded! Hold L + Button:");
    mods::log::info("  L + D-Pad Up    : Toggle Hitbox Cylinders");
    mods::log::info("  L + D-Pad Left  : Previous Spawn Preset");
    mods::log::info("  L + D-Pad Right : Next Spawn Preset");
    mods::log::info("  L + D-Pad Down  : Spawn Selected Entity (Midna / Enemy)");
    mods::log::info("  L + Y           : Dump Active Actors & Positions to Log");
    mods::log::info("  L + X           : Toggle Spawn Logger");
    mods::log::info("  L + R + Start   : Toggle God Mode & Infinite Arrows");
    mods::log::info("  L + Z (Hold)    : Moon Jump");

    return MOD_OK;
}

MOD_EXPORT ModResult mod_update(ModError*) {
    u32 held    = mDoCPd_c::getHold(PAD_1);
    u32 trigger = mDoCPd_c::getTrig(PAD_1);

    if (held & CButton::L) {
        // L + D-Pad Up: Toggle Hitboxes
        if (trigger & CButton::DPAD_UP) {
            DebugState::bShowHitboxes = !DebugState::bShowHitboxes;
            mods::log::info("[Debugger] Hitboxes: %s", DebugState::bShowHitboxes ? "ON" : "OFF");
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

        // L + D-Pad Down: Spawn Selected Entity
        if (trigger & CButton::DPAD_DOWN) {
            spawn_selected_entity();
        }

        // L + Y: Dump all active actors in room
        if (trigger & CButton::Y) {
            int actorCount = 0;
            mods::log::info("[Debugger] === Active Actors Dump ===");
            fopAcIt_Judge(dump_actor_info_cb, &actorCount);
            mods::log::info("[Debugger] Total Actors: %d", actorCount);
        }

        // L + X: Toggle Spawn Logger
        if (trigger & CButton::X) {
            DebugState::bLogSpawns = !DebugState::bLogSpawns;
            mods::log::info("[Debugger] Spawn Logger: %s", DebugState::bLogSpawns ? "ON" : "OFF");
        }

        // L + R + Start: Toggle God Mode & Infinite Arrows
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

    // Render hitboxes across all loaded actors
    if (DebugState::bShowHitboxes) {
        fopAcIt_Judge(draw_actor_hitbox_cb, nullptr);
    }

    // Persistent God Mode / Infinite Ammo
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

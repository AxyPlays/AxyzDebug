#include "mods/service.hpp"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"
#include "mods/svc/resource.h"
#include "mods/svc/ui.h"

#include "d/d_com_inf_game.h"
#include "d/d_item_data.h"
#include "f_op/f_op_actor_mng.h"
#include "f_op/f_op_actor_iter.h"
#include "m_Do/m_Do_controller_pad.h"
#include "m_Do/m_Do_graphic.h"

#include <cmath>
#include <string>

DEFINE_MOD();
IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(HookService, svc_hook);
IMPORT_SERVICE(UiService, svc_ui);
IMPORT_SERVICE(ResourceService, svc_resource);

DEFINE_HOOK_SYMBOL("mDoGph_BlankingON", void(), EndFrameRender);
DEFINE_HOOK(fopAcM_createItem, CreateItem);

#ifndef PAD_BUTTON_L3
#define PAD_BUTTON_L3 0x0040
#endif
#ifndef PAD_BUTTON_R3
#define PAD_BUTTON_R3 0x0080
#endif

struct SpawnPreset {
    const char* label;
    const char* stageObjName;
    u32 params;
};

static const SpawnPreset kSpawnPresets[] = {
    { "Midna", "Midna", 0x00000000 },
    { "Shadow Beast", "E_S1", 0xFF000000 },
    { "Bulblin (Archer)", "E_RD", 0xFF000100 },
    { "Bulblin (Club)", "E_RD", 0xFF000000 },
    { "Bokoblin", "E_OC", 0xFF000000 },
    { "Darknut", "E_TN", 0xFF000000 },
    { "Lizalfos", "E_DN", 0xFF000000 },
    { "Keese", "E_BA", 0xFF000000 },
    { "Stalfos", "E_SF", 0xFF000000 },
    { "Cucco (Chicken)", "Ni", 0x00000000 },
    { "Bomb", "Bomb", 0x00000000 },
};

static constexpr int kPresetCount = static_cast<int>(sizeof(kSpawnPresets) / sizeof(kSpawnPresets[0]));
static const char* kPresetLabels[kPresetCount] = {
    "Midna", "Shadow Beast", "Bulblin (Archer)", "Bulblin (Club)", "Bokoblin",
    "Darknut", "Lizalfos", "Keese", "Stalfos", "Cucco (Chicken)", "Bomb",
};

namespace DebugState {
    bool bMenuOpen = false;
    bool bStickComboLocked = false;
    bool bShowHitboxes = true;
    bool bShowEnemyBoxes = true;
    bool bShowFriendlyBoxes = true;
    bool bShowCollisionCyls = true;
    bool bGodMode = false;
    bool bInfiniteArrows = false;
    bool bMoonJump = true;
    bool bHeartToRupee = false;
    int selectedPresetIndex = 0;
    int spawnDistance = 250;
}

static std::string g_menuMarkup;
static UiWindowHandle g_menuWindow = 0;
static UiMenuTabHandle g_menuTab = 0;
static UiStyleHandle g_menuStyle = 0;

static void spawn_selected_entity() {
    fopAc_ac_c* player = dComIfGp_getPlayer(0);
    if (!player) {
        mods::log::warn("[Axyz Debug] Load a save file before spawning.");
        return;
    }

    const SpawnPreset& preset = kSpawnPresets[DebugState::selectedPresetIndex];
    dStage_objectNameInf* objInfo = dStage_searchName(preset.stageObjName);
    if (!objInfo) {
        mods::log::error("[Axyz Debug] Actor entry not found: %s", preset.stageObjName);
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
        mods::log::info("[Axyz Debug] Spawned {} (ProcID: 0x{:X})", preset.label, procId);
    } else {
        mods::log::error("[Axyz Debug] Failed to spawn {}", preset.label);
    }
}

static void draw_wire_cylinder(const cXyz& pos, f32 radius, f32 height, const GXColor& color) {
    GXSetChanMatColor(GX_COLOR0A0, color);

    constexpr int kSegments = 16;
    GXBegin(GX_LINES, GX_VTXFMT0, kSegments * 6);
    for (int i = 0; i < kSegments; ++i) {
        const s16 angle0 = static_cast<s16>((i * 0x10000) / kSegments);
        const s16 angle1 = static_cast<s16>(((i + 1) * 0x10000) / kSegments);
        const f32 x0 = pos.x + radius * cM_ssin(angle0);
        const f32 z0 = pos.z + radius * cM_scos(angle0);
        const f32 x1 = pos.x + radius * cM_ssin(angle1);
        const f32 z1 = pos.z + radius * cM_scos(angle1);

        GXPosition3f32(x0, pos.y, z0);
        GXPosition3f32(x1, pos.y, z1);
        GXPosition3f32(x0, pos.y + height, z0);
        GXPosition3f32(x1, pos.y + height, z1);
        GXPosition3f32(x0, pos.y, z0);
        GXPosition3f32(x0, pos.y + height, z0);
    }
    GXEnd();
}

static void* render_actor_hitbox(void* actorPtr, void*) {
    fopAc_ac_c* actor = static_cast<fopAc_ac_c*>(actorPtr);
    if (!actor) return nullptr;

    const bool isEnemy = actor->group == fopAc_ENEMY_e;
    if ((isEnemy && !DebugState::bShowEnemyBoxes) ||
        (!isEnemy && !DebugState::bShowFriendlyBoxes)) {
        return nullptr;
    }

    const f32 scaleX = std::isfinite(actor->scale.x) && actor->scale.x > 0.1f ? actor->scale.x : 1.0f;
    const f32 scaleY = std::isfinite(actor->scale.y) && actor->scale.y > 0.1f ? actor->scale.y : 1.0f;
    const f32 radius = scaleX * 45.0f;
    const f32 height = scaleY * 120.0f;

    draw_wire_cylinder(
        actor->current.pos,
        radius,
        height,
        isEnemy ? GXColor{ 255, 35, 35, 255 } : GXColor{ 35, 255, 90, 255 }
    );
    if (isEnemy && DebugState::bShowCollisionCyls) {
        draw_wire_cylinder(actor->current.pos, radius * 0.6f, height * 0.85f, GXColor{ 255, 220, 40, 255 });
    }
    return nullptr;
}

static void render_all_hitboxes() {
    if (!DebugState::bShowHitboxes || !dComIfGp_getPlayer(0)) return;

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
    GXSetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GXSetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
    GXSetLineWidth(14, GX_TO_ZERO);

    fopAcIt_Judge(render_actor_hitbox, nullptr);
    GXSetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
}

static HookAction on_end_frame_render(ModContext*, void*, void*, void*) {
    render_all_hitboxes();
    return HOOK_CONTINUE;
}

static HookAction on_create_item(ModContext*, void* args, void*, void*) {
    if (DebugState::bHeartToRupee) {
        int& itemNo = mods::arg_ref<int>(args, 1);
        if (itemNo == dItemNo_HEART_e) {
            itemNo = dItemNo_GREEN_RUPEE_e;
        }
    }
    return HOOK_CONTINUE;
}

static void get_toggle(ModContext*, void* userData, UiControlValue* value) {
    value->bool_value = *static_cast<bool*>(userData);
}

static void set_toggle(ModContext*, void* userData, const UiControlValue* value) {
    *static_cast<bool*>(userData) = value->bool_value;
}

static void get_integer(ModContext*, void* userData, UiControlValue* value) {
    value->int_value = *static_cast<int*>(userData);
}

static void set_integer(ModContext*, void* userData, const UiControlValue* value) {
    *static_cast<int*>(userData) = static_cast<int>(value->int_value);
}

static ModResult add_toggle(ModContext* ctx, UiElementHandle pane, const char* label, bool* state) {
    UiControlDesc control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_TOGGLE;
    control.label = label;
    control.binding = UI_BINDING_CALLBACKS;
    control.get = get_toggle;
    control.set = set_toggle;
    control.user_data = state;
    return svc_ui->pane_add_control(ctx, pane, &control, nullptr);
}

static ModResult add_number(
    ModContext* ctx, UiElementHandle pane, const char* label, int* value,
    int64_t minimum, int64_t maximum, int64_t step
) {
    UiControlDesc control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_NUMBER;
    control.label = label;
    control.binding = UI_BINDING_CALLBACKS;
    control.get = get_integer;
    control.set = set_integer;
    control.user_data = value;
    control.min = minimum;
    control.max = maximum;
    control.step = step;
    return svc_ui->pane_add_control(ctx, pane, &control, nullptr);
}

static ModResult build_spawner_tab(
    ModContext* ctx, UiWindowHandle, UiElementHandle pane, UiElementHandle,
    void*, ModError*
) {
    ModResult result = svc_ui->pane_add_rml(ctx, pane, g_menuMarkup.c_str(), nullptr);
    if (result != MOD_OK) return result;

    UiControlDesc preset = UI_CONTROL_DESC_INIT;
    preset.kind = UI_CONTROL_SELECT;
    preset.label = "Entity";
    preset.binding = UI_BINDING_CALLBACKS;
    preset.get = get_integer;
    preset.set = set_integer;
    preset.user_data = &DebugState::selectedPresetIndex;
    preset.options = kPresetLabels;
    preset.option_count = kPresetCount;
    result = svc_ui->pane_add_control(ctx, pane, &preset, nullptr);
    if (result != MOD_OK) return result;

    result = add_number(ctx, pane, "Spawn distance", &DebugState::spawnDistance, 100, 1000, 50);
    if (result != MOD_OK) return result;

    UiControlDesc spawn = UI_CONTROL_DESC_INIT;
    spawn.kind = UI_CONTROL_BUTTON;
    spawn.label = "Spawn selected entity";
    spawn.on_pressed = [](ModContext*, void*) { spawn_selected_entity(); };
    return svc_ui->pane_add_control(ctx, pane, &spawn, nullptr);
}

static ModResult build_hitboxes_tab(
    ModContext* ctx, UiWindowHandle, UiElementHandle pane, UiElementHandle,
    void*, ModError*
) {
    ModResult result = svc_ui->pane_add_rml(ctx, pane, g_menuMarkup.c_str(), nullptr);
    if (result != MOD_OK) return result;
    result = add_toggle(ctx, pane, "Show hitboxes", &DebugState::bShowHitboxes);
    if (result != MOD_OK) return result;
    result = add_toggle(ctx, pane, "Enemy boxes", &DebugState::bShowEnemyBoxes);
    if (result != MOD_OK) return result;
    result = add_toggle(ctx, pane, "Friendly boxes", &DebugState::bShowFriendlyBoxes);
    if (result != MOD_OK) return result;
    return add_toggle(ctx, pane, "Enemy inner cylinders", &DebugState::bShowCollisionCyls);
}

static ModResult build_player_tab(
    ModContext* ctx, UiWindowHandle, UiElementHandle pane, UiElementHandle,
    void*, ModError*
) {
    ModResult result = svc_ui->pane_add_rml(ctx, pane, g_menuMarkup.c_str(), nullptr);
    if (result != MOD_OK) return result;
    result = add_toggle(ctx, pane, "God mode (restore health and magic)", &DebugState::bGodMode);
    if (result != MOD_OK) return result;
    result = add_toggle(ctx, pane, "Infinite arrows", &DebugState::bInfiniteArrows);
    if (result != MOD_OK) return result;
    result = add_toggle(ctx, pane, "Moon jump (hold L + Z)", &DebugState::bMoonJump);
    if (result != MOD_OK) return result;
    return add_toggle(ctx, pane, "Hearts drop as rupees", &DebugState::bHeartToRupee);
}

static void on_window_closed(ModContext*, UiWindowHandle, void*) {
    g_menuWindow = 0;
    DebugState::bMenuOpen = false;
}

static ModResult open_menu(ModContext* ctx) {
    if (g_menuWindow) return MOD_OK;

    static UiTabDesc tabs[] = {
        { sizeof(UiTabDesc), "Spawner", build_spawner_tab, nullptr, nullptr },
        { sizeof(UiTabDesc), "Hitboxes", build_hitboxes_tab, nullptr, nullptr },
        { sizeof(UiTabDesc), "Player", build_player_tab, nullptr, nullptr },
    };

    UiWindowDesc window = UI_WINDOW_DESC_INIT;
    window.tabs = tabs;
    window.tab_count = sizeof(tabs) / sizeof(tabs[0]);
    window.on_closed = on_window_closed;
    ModResult result = svc_ui->window_push(ctx, &window, &g_menuWindow);
    if (result == MOD_OK) {
        DebugState::bMenuOpen = true;
    }
    return result;
}

static void on_menu_tab_selected(ModContext* ctx, void*) {
    ModResult result = open_menu(ctx);
    if (result != MOD_OK) {
        mods::log::error("[Axyz Debug] Failed to open menu.");
    }
}

static void handle_controls() {
    const u32 held = mDoCPd_c::getHold(PAD_1);
    const u32 trigger = mDoCPd_c::getTrig(PAD_1);
    const bool bothSticksHeld =
        (held & (PAD_BUTTON_L3 | PAD_BUTTON_R3)) == (PAD_BUTTON_L3 | PAD_BUTTON_R3);
    const bool togglePressed = bothSticksHeld && !DebugState::bStickComboLocked;
    DebugState::bStickComboLocked = bothSticksHeld;

    const bool lStartPressed = (held & PAD_TRIGGER_L) && (trigger & PAD_BUTTON_START);
    if (togglePressed || lStartPressed) {
        if (g_menuWindow) {
            ModResult result = svc_ui->window_close(mod_ctx, g_menuWindow);
            if (result != MOD_OK) {
                mods::log::error("[Axyz Debug] Failed to close menu.");
            }
        } else {
            bool documentVisible = false;
            ModResult result = svc_ui->is_any_document_visible(mod_ctx, &documentVisible);
            if (result != MOD_OK) {
                mods::log::error("[Axyz Debug] Failed to check UI state.");
            } else if (!documentVisible) {
                result = open_menu(mod_ctx);
                if (result != MOD_OK) {
                    mods::log::error("[Axyz Debug] Failed to open menu.");
                }
            }
        }
    }

    if (DebugState::bMoonJump && !g_menuWindow &&
        (held & PAD_TRIGGER_L) && (held & PAD_TRIGGER_Z)) {
        bool documentVisible = false;
        ModResult result = svc_ui->is_any_document_visible(mod_ctx, &documentVisible);
        if (result != MOD_OK) {
            mods::log::error("[Axyz Debug] Failed to check UI state for moon jump.");
        } else if (!documentVisible) {
            fopAc_ac_c* player = dComIfGp_getPlayer(0);
            if (player) player->speed.y = 45.0f;
        }
    }
}

extern "C" {

MOD_EXPORT ModResult mod_initialize(ModError*) {
    ResourceBuffer markup = RESOURCE_BUFFER_INIT;
    ModResult result = svc_resource->load(mod_ctx, "menu.html", &markup);
    if (result != MOD_OK) {
        mods::log::error("[Axyz Debug] Failed to load res/menu.html.");
        return result;
    }
    g_menuMarkup.assign(static_cast<const char*>(markup.data), markup.size);
    svc_resource->free(mod_ctx, &markup);

    result = svc_ui->register_styles_file(mod_ctx, UI_SCOPE_WINDOW, "menu.rcss", &g_menuStyle);
    if (result != MOD_OK) {
        mods::log::error("[Axyz Debug] Failed to load res/menu.rcss.");
        return result;
    }

    UiMenuTabDesc menuTab = UI_MENU_TAB_DESC_INIT;
    menuTab.label = "Axyz Debug";
    menuTab.on_selected = on_menu_tab_selected;
    result = svc_ui->register_menu_tab(mod_ctx, &menuTab, &g_menuTab);
    if (result != MOD_OK) {
        mods::log::error("[Axyz Debug] Failed to register menu tab.");
        return result;
    }

    result = mods::hook::add_pre<EndFrameRender>(on_end_frame_render);
    if (result != MOD_OK) {
        mods::log::error("[Axyz Debug] Failed to install hitbox render hook.");
        return result;
    }
    result = mods::hook::add_pre<CreateItem>(on_create_item);
    if (result != MOD_OK) {
        mods::log::error("[Axyz Debug] Failed to install item hook.");
        return result;
    }

    mods::log::info("[Axyz Debug] Ready. Open the menu with L3+R3 or L+Start.");
    return MOD_OK;
}

MOD_EXPORT ModResult mod_update(ModError*) {
    handle_controls();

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
    if (g_menuWindow) {
        ModResult result = svc_ui->window_close(mod_ctx, g_menuWindow);
        if (result != MOD_OK) {
            mods::log::error("[Axyz Debug] Failed to close menu during shutdown.");
        }
        g_menuWindow = 0;
    }
    DebugState::bMenuOpen = false;
    DebugState::bShowHitboxes = false;
    g_menuMarkup.clear();
    g_menuTab = 0;
    g_menuStyle = 0;
    return MOD_OK;
}

} // extern "C"

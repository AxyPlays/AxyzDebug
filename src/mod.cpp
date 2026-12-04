#include "mods/service.hpp"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"
#include "mods/svc/resource.h"
#include "mods/svc/ui.h"

#include "d/d_com_inf_game.h"
#include "d/d_item_data.h"
#include "d/actor/d_a_alink.h"
#include "d/actor/d_a_midna.h"
#include "d/actor/d_a_player.h"
#include "f_op/f_op_actor_mng.h"
#include "f_op/f_op_actor_iter.h"
#include "f_pc/f_pc_layer.h"
#include "f_pc/f_pc_node.h"
#include "m_Do/m_Do_controller_pad.h"
#include "m_Do/m_Do_ext.h"
#include "m_Do/m_Do_graphic.h"
#include "m_Do/m_Do_mtx.h"
#include "JSystem/J3DGraphBase/J3DDrawBuffer.h"

#include <cmath>
#include <array>
#include <string>

DEFINE_MOD();
IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(HookService, svc_hook);
IMPORT_SERVICE(UiService, svc_ui);
IMPORT_SERVICE(ResourceService, svc_resource);

DEFINE_HOOK(&daAlink_c::draw, PlayerDraw);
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
    { "Midna", "Midna", 0xFFFFFFFF },
    { "Shadow Beast", "E_s1", 0xFFFFFFFF },
    { "Bulblin (Archer)", "E_rdb", 0xFFFFFFFF },
    { "Bulblin (Club)", "E_rd", 0xFFFFFFFF },
    { "Bokoblin", "E_oc", 0xFFFFFFFF },
    { "Darknut", "E_dn", 0xFFFFFFFF },
    { "Lizalfos", "E_dd", 0xFFFFFFFF },
    { "Keese", "E_ba", 0xFFFFFFFF },
    { "Stalfos", "E_sf", 0xFFFFFFFF },
    { "Cucco (Chicken)", "Ni", 0xFFFFFFFF },
    { "Bomb", "Bombf", 0xFFFFFFFF },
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
    bool bMidnaReplacement = false;
    int selectedPresetIndex = 0;
    int spawnDistance = 250;
}

static std::string g_menuMarkup;
static UiWindowHandle g_menuWindow = 0;
static UiMenuTabHandle g_menuTab = 0;
static UiStyleHandle g_menuStyle = 0;
static bool gMidnaReplacementActive = false;
static bool gPlayerWasHidden = false;
static int gMidnaAttackFrames = 0;
static bool gMidnaArchiveRequested = false;
static bool gMidnaArchiveReady = false;
static bool gMidnaArchiveFailed = false;
static request_of_phase_process_class gMidnaArchivePhase{};

struct MidnaModel {
    explicit MidnaModel(u32 animationBufferSize) : animationHeap(animationBufferSize) {}

    daPy_anmHeap_c animationHeap;
    JKRHeap* bufferHeap = nullptr;
    mDoExt_McaMorfSO* morf = nullptr;
    u16 animationResId = 0xFFFF;
    bool failed = false;

    bool initialize(J3DModelData* modelData) {
        if (morf || failed) return morf != nullptr;
        if (!modelData) {
            failed = true;
            mods::log::error("[Axyz Debug] Midna model resource is missing.");
            return false;
        }

        bufferHeap = JKRHeap::getCurrentHeap();
        if (!bufferHeap) {
            failed = true;
            mods::log::error("[Axyz Debug] No game heap is available for Midna's model.");
            return false;
        }
        animationHeap.setBuffer(static_cast<u8*>(bufferHeap->alloc(
            animationHeap.getBufferSize(), 0x20
        )));
        if (!animationHeap.getBuffer()) {
            failed = true;
            mods::log::error("[Axyz Debug] Failed to allocate Midna animation buffer.");
            return false;
        }
        PLAYER_CREATE_ANM_HEAP(animationHeap, daPy_anmHeap_c::HEAP_TYPE_4, "AxyzDebug Midna");

        J3DAnmTransform* idle = loadAnimation(
            daMidna_c::m_anmDataTable[daMidna_c::ANM_WAITA].mResID
        );
        if (!idle) {
            release();
            failed = true;
            mods::log::error("[Axyz Debug] Failed to load Midna's idle animation.");
            return false;
        }

        morf = JKR_NEW mDoExt_McaMorfSO(
            modelData, nullptr, nullptr, idle, J3DFrameCtrl::EMode_LOOP,
            1.0f, 0, -1, nullptr, 0, 0x11000284
        );
        if (!morf || !morf->getModel()) {
            mods::log::error("[Axyz Debug] Failed to create Midna's animated model.");
            release();
            failed = true;
            return false;
        }
        animationResId = daMidna_c::m_anmDataTable[daMidna_c::ANM_WAITA].mResID;
        return true;
    }

    void setAnimation(daMidna_c::daMidna_ANM animation) {
        if (!morf) return;
        const u16 resourceId = daMidna_c::m_anmDataTable[animation].mResID;
        if (resourceId == animationResId) return;

        J3DAnmTransform* next = loadAnimation(resourceId);
        if (!next) {
            mods::log::error("[Axyz Debug] Failed to load Midna animation resource 0x{:X}.", resourceId);
            return;
        }
        morf->setAnm(next, J3DFrameCtrl::EMode_LOOP, 5.0f, 1.0f, 0.0f, -1.0f);
        animationResId = resourceId;
    }

    void release() {
        if (morf) {
            delete morf;
            morf = nullptr;
        }
        if (animationHeap.mAnimeHeap) {
            mDoExt_destroySolidHeap(animationHeap.mAnimeHeap);
            animationHeap.mAnimeHeap = nullptr;
        }
        if (animationHeap.getBuffer() && bufferHeap) {
            bufferHeap->free(animationHeap.getBuffer());
            animationHeap.setBuffer(nullptr);
        }
        bufferHeap = nullptr;
        animationResId = 0xFFFF;
        failed = false;
    }

private:
    J3DAnmTransform* loadAnimation(u16 resourceId) {
        if (resourceId == animationResId) {
            return morf ? morf->getAnm() : nullptr;
        }
        return static_cast<J3DAnmTransform*>(animationHeap.loadDataIdx(resourceId));
    }
};

static MidnaModel gSpawnedMidnaModel(0x3800);
static MidnaModel gReplacementMidnaModel(0x3800);
static bool gSpawnedMidna = false;
static cXyz gSpawnedMidnaPosition;
static s16 gSpawnedMidnaAngle = 0;
static s8 gSpawnedMidnaRoom = -1;

static void spawn_selected_entity() {
    fopAc_ac_c* player = dComIfGp_getPlayer(0);
    if (!player) {
        mods::log::warn("[Axyz Debug] Load a save file before spawning.");
        return;
    }

    const SpawnPreset& preset = kSpawnPresets[DebugState::selectedPresetIndex];
    if (DebugState::selectedPresetIndex == 0) {
        if (gSpawnedMidna) {
            mods::log::warn("[Axyz Debug] A standalone Midna model is already spawned.");
            return;
        }

        gSpawnedMidnaPosition = player->current.pos;
        gSpawnedMidnaAngle = player->shape_angle.y;
        gSpawnedMidnaPosition.x +=
            static_cast<f32>(DebugState::spawnDistance) * cM_ssin(gSpawnedMidnaAngle);
        gSpawnedMidnaPosition.z +=
            static_cast<f32>(DebugState::spawnDistance) * cM_scos(gSpawnedMidnaAngle);
        gSpawnedMidnaRoom = player->current.roomNo;
        gSpawnedMidna = true;
        mods::log::info("[Axyz Debug] Queued standalone Midna model.");
        return;
    }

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
    const s8 roomNo = player->current.roomNo;

    layer_class* savedLayer = fpcLy_CurrentLayer();
    base_process_class* playScene = fpcM_SearchByName(fpcNm_PLAY_SCENE_e);
    if (playScene) {
        fpcLy_SetCurrentLayer(&reinterpret_cast<process_node_class*>(playScene)->layer);
    }

    const cXyz spawnScale(1.0f, 1.0f, 1.0f);
    fpc_ProcID procId = fopAcM_create(
        objInfo->procname,
        preset.params,
        &spawnPos,
        roomNo,
        &spawnAngle,
        &spawnScale,
        objInfo->argument
    );
    fpcLy_SetCurrentLayer(savedLayer);

    if (procId != fpcM_ERROR_PROCESS_ID_e) {
        mods::log::info("[Axyz Debug] Spawned {} (ProcID: 0x{:X})", preset.label, procId);
    } else {
        mods::log::error("[Axyz Debug] Failed to spawn {}", preset.label);
    }
}

struct HitboxSnapshot {
    cXyz position;
    f32 radius;
    f32 height;
    bool isEnemy;
};

class HitboxRenderPacket : public J3DPacket {
public:
    void clear() { mCount = 0; }

    void add(fopAc_ac_c* actor) {
        if (!actor || mCount == mHitboxes.size()) return;

        const bool isEnemy = actor->group == fopAc_ENEMY_e;
        if ((isEnemy && !DebugState::bShowEnemyBoxes) ||
            (!isEnemy && !DebugState::bShowFriendlyBoxes)) {
            return;
        }

        const f32 scaleX = std::isfinite(actor->scale.x) && actor->scale.x > 0.1f
            ? actor->scale.x : 1.0f;
        const f32 scaleY = std::isfinite(actor->scale.y) && actor->scale.y > 0.1f
            ? actor->scale.y : 1.0f;
        mHitboxes[mCount++] = { actor->current.pos, scaleX * 45.0f, scaleY * 120.0f, isEnemy };
    }

    void draw() override {
        if (mCount == 0) return;

        view_class* view = dComIfGd_getView();
        if (!view) return;

        j3dSys.reinitGX();
        GXSetProjection(view->projMtx, GX_PERSPECTIVE);
        GXLoadPosMtxImm(view->viewMtx, GX_PNMTX0);
        GXSetCurrentMtx(GX_PNMTX0);
        GXClearVtxDesc();
        GXSetVtxDesc(GX_VA_POS, GX_DIRECT);
        GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
        GXSetNumChans(1);
        GXSetChanCtrl(GX_COLOR0, GX_DISABLE, GX_SRC_REG, GX_SRC_REG, GX_LIGHT_NULL, GX_DF_CLAMP, GX_AF_NONE);
        GXSetNumTexGens(0);
        GXSetNumTevStages(1);
        GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
        GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_C0);
        GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_ENABLE, GX_TEVPREV);
        GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_A0);
        GXSetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_ENABLE, GX_TEVPREV);
        GXSetZCompLoc(GX_ENABLE);
        GXSetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
        GXSetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
        GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_OR, GX_ALWAYS, 0);
        GXSetFog(GX_FOG_NONE, 0.0f, 0.0f, 0.0f, 0.0f, g_clearColor);
        GXSetFogRangeAdj(GX_DISABLE, 0, nullptr);
        GXSetCullMode(GX_CULL_NONE);
        GXSetDither(GX_ENABLE);
        GXSetClipMode(GX_CLIP_ENABLE);
        GXSetNumIndStages(0);
        GXSetLineWidth(8, GX_TO_ZERO);

        for (size_t i = 0; i < mCount; ++i) {
            const HitboxSnapshot& hitbox = mHitboxes[i];
            draw_wire_cylinder(
                hitbox.position,
                hitbox.radius,
                hitbox.height,
                hitbox.isEnemy ? GXColor{ 255, 35, 35, 255 } : GXColor{ 35, 255, 90, 255 }
            );
            if (hitbox.isEnemy && DebugState::bShowCollisionCyls) {
                draw_wire_cylinder(
                    hitbox.position, hitbox.radius * 0.6f, hitbox.height * 0.85f,
                    GXColor{ 255, 220, 40, 255 }
                );
            }
        }

        J3DShape::resetVcdVatCache();
        j3dSys.reinitGX();
        mCount = 0;
    }

private:
    void draw_wire_cylinder(
        const cXyz& pos, f32 radius, f32 height, const GXColor& color
    ) {
        GXSetTevColor(GX_TEVREG0, color);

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

    std::array<HitboxSnapshot, 256> mHitboxes{};
    size_t mCount = 0;
};

static HitboxRenderPacket gHitboxRenderPacket;

static void* collect_actor_hitbox(void* actorPtr, void*) {
    gHitboxRenderPacket.add(static_cast<fopAc_ac_c*>(actorPtr));
    return nullptr;
}

static void queue_all_hitboxes() {
    if (!DebugState::bShowHitboxes || !dComIfGp_getPlayer(0)) return;

    gHitboxRenderPacket.clear();
    fopAcIt_Judge(collect_actor_hitbox, nullptr);
    dComIfGd_getListPacket()->entryImm(&gHitboxRenderPacket, 0);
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

static void update_midna_replacement() {
    daAlink_c* player = daAlink_getAlinkActorClass();
    const bool replacing = DebugState::bMidnaReplacement && player &&
        gReplacementMidnaModel.morf && !dComIfGp_event_runCheck();

    if (!replacing) {
        if (gMidnaReplacementActive) {
            if (player && !gPlayerWasHidden) player->offPlayerNoDraw();
            gMidnaReplacementActive = false;
            gMidnaAttackFrames = 0;
        }
        return;
    }

    if (!gMidnaReplacementActive) {
        gPlayerWasHidden = player->checkNoResetFlg0(daPy_py_c::FLG0_PLAYER_NO_DRAW);
        gMidnaReplacementActive = true;
    }
    player->onPlayerNoDraw();

    if (player->swordTrigger()) {
        gMidnaAttackFrames = 30;
    }
    if (gMidnaAttackFrames > 0) {
        gReplacementMidnaModel.setAnimation(daMidna_c::ANM_HIT);
        --gMidnaAttackFrames;
    } else if (std::fabs(player->speedF) > 0.1f) {
        gReplacementMidnaModel.setAnimation(daMidna_c::ANM_LEADST);
    } else {
        gReplacementMidnaModel.setAnimation(daMidna_c::ANM_WAITA);
    }
}

static void update_midna_models() {
    const bool needsMidna = gSpawnedMidna || DebugState::bMidnaReplacement;
    if (!needsMidna || gMidnaArchiveFailed) return;

    if (!gMidnaArchiveRequested) {
        gMidnaArchiveRequested = true;
    }
    if (!gMidnaArchiveReady) {
        const int phase = dComIfG_resLoad(&gMidnaArchivePhase, "Midna");
        if (phase == cPhs_ERROR_e) {
            gMidnaArchiveFailed = true;
            mods::log::error("[Axyz Debug] Failed to load Midna's model archive.");
            return;
        }
        if (phase != cPhs_COMPLEATE_e) return;
        gMidnaArchiveReady = true;
    }

    J3DModelData* modelData =
        static_cast<J3DModelData*>(dComIfG_getObjectRes("Midna", 14));
    if (gSpawnedMidna) gSpawnedMidnaModel.initialize(modelData);
    if (DebugState::bMidnaReplacement) gReplacementMidnaModel.initialize(modelData);

    if (gSpawnedMidnaModel.morf) {
        gSpawnedMidnaModel.morf->play(0, dComIfGp_getReverb(gSpawnedMidnaRoom));
    }
    if (gReplacementMidnaModel.morf) {
        fopAc_ac_c* player = dComIfGp_getPlayer(0);
        if (player && DebugState::bMidnaReplacement && !dComIfGp_event_runCheck()) {
            gReplacementMidnaModel.morf->play(0, dComIfGp_getReverb(player->current.roomNo));
        }
    }
}

static void draw_midna_model(
    MidnaModel& midna, const cXyz& position, s16 angle, dKy_tevstr_c& tevStr
) {
    if (!midna.morf || !midna.morf->getModel()) return;

    mDoMtx_stack_c::transS(position);
    mDoMtx_stack_c::YrotM(angle);
    midna.morf->getModel()->setBaseTRMtx(mDoMtx_stack_c::get());
    midna.morf->modelCalc();
    g_env_light.setLightTevColorType_MAJI(midna.morf->getModel(), &tevStr);
    dComIfGd_setListDark();
    midna.morf->entryDL();
    dComIfGd_setList();
}

static void on_player_draw(ModContext*, void* args, void*, void*) {
    daAlink_c* player = mods::arg<daAlink_c*>(args, 0);
    if (!player) return;

    if (gSpawnedMidna && gSpawnedMidnaRoom == player->current.roomNo) {
        draw_midna_model(
            gSpawnedMidnaModel, gSpawnedMidnaPosition, gSpawnedMidnaAngle, player->tevStr
        );
    }
    if (gMidnaReplacementActive) {
        draw_midna_model(
            gReplacementMidnaModel, player->current.pos, player->shape_angle.y, player->tevStr
        );
    }
    queue_all_hitboxes();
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
    result = add_toggle(ctx, pane, "Hearts drop as rupees", &DebugState::bHeartToRupee);
    if (result != MOD_OK) return result;
    return add_toggle(ctx, pane, "Replace Link with Midna", &DebugState::bMidnaReplacement);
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

    result = mods::hook::add_pre<CreateItem>(on_create_item);
    if (result != MOD_OK) {
        mods::log::error("[Axyz Debug] Failed to install item hook.");
        return result;
    }
    result = mods::hook::add_post<PlayerDraw>(on_player_draw);
    if (result != MOD_OK) {
        mods::log::error("[Axyz Debug] Failed to install player model hook.");
        return result;
    }

    mods::log::info("[Axyz Debug] Ready. Open the menu with L3+R3 or L+Start.");
    return MOD_OK;
}

MOD_EXPORT ModResult mod_update(ModError*) {
    handle_controls();
    update_midna_models();
    update_midna_replacement();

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
    DebugState::bMidnaReplacement = false;
    update_midna_replacement();
    gSpawnedMidna = false;
    gSpawnedMidnaModel.release();
    gReplacementMidnaModel.release();
    if (gMidnaArchiveRequested) {
        const int phase = dComIfG_resDelete(&gMidnaArchivePhase, "Midna");
        if (phase == cPhs_ERROR_e) {
            mods::log::error("[Axyz Debug] Failed to release Midna's model archive.");
        }
        gMidnaArchiveRequested = false;
        gMidnaArchiveReady = false;
        gMidnaArchiveFailed = false;
    }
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

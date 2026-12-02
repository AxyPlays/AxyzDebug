#include "mods/service.hpp"
#include "mods/svc/log.hpp"
#include "d/d_com_inf_game.h"
#include "d/d_drawlist.h"
#include "m_Do/m_Do_controller_pad.h"
#include "m_Do/m_Do_graphic.h"
#include "JSystem/J2DGraph/J2DOrthoGraph.h"
#include "JSystem/J2DGraph/J2DPrint.h"

DEFINE_MOD();
IMPORT_SERVICE(LogService, svc_log);

#ifndef PAD_BUTTON_L3
#define PAD_BUTTON_L3 0x0040
#endif
#ifndef PAD_BUTTON_R3
#define PAD_BUTTON_R3 0x0080
#endif

enum MenuTab : int { TAB_MAIN = 0, TAB_EXTRA, TAB_COUNT };
static const char* kTabNames[TAB_COUNT] = { "Menu", "Options" };

namespace MenuState {
    bool bInitialized      = false;
    bool bMenuOpen         = false;
    bool bStickComboLocked = false;
    int  activeTab         = TAB_MAIN;
    int  cursorIndex       = 0;
}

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
    GXPosition3f32(x, y, 0.0f); GXPosition3f32(x + w, y, 0.0f);
    GXPosition3f32(x + w, y + h, 0.0f); GXPosition3f32(x, y + h, 0.0f);
    GXEnd();
}

static void draw_outline_rect(f32 x, f32 y, f32 w, f32 h, f32 lineWidth, const GXColor& col) {
    if (w <= 0.0f || h <= 0.0f) return;
    GXSetLineWidth(static_cast<u8>(lineWidth * 6.0f), GX_TO_ZERO);
    GXSetChanMatColor(GX_COLOR0A0, col);
    GXBegin(GX_LINESTRIP, GX_VTXFMT0, 5);
    GXPosition3f32(x, y, 0.0f); GXPosition3f32(x + w, y, 0.0f);
    GXPosition3f32(x + w, y + h, 0.0f); GXPosition3f32(x, y + h, 0.0f);
    GXPosition3f32(x, y, 0.0f);
    GXEnd();
}

static void draw_line_2d(f32 x0, f32 y0, f32 x1, f32 y1, f32 lineWidth, const GXColor& col) {
    GXSetLineWidth(static_cast<u8>(lineWidth * 6.0f), GX_TO_ZERO);
    GXSetChanMatColor(GX_COLOR0A0, col);
    GXBegin(GX_LINES, GX_VTXFMT0, 2);
    GXPosition3f32(x0, y0, 0.0f); GXPosition3f32(x1, y1, 0.0f);
    GXEnd();
}

static J2DPrint make_printer(JUTFont* font) {
    return J2DPrint(font, JUtility::TColor(255, 255, 255, 255), JUtility::TColor(0, 0, 0, 255));
}

static void render_menu() {
    if (!MenuState::bMenuOpen) return;

    JUTFont* font = mDoExt_getMesgFont();
    setup_2d_gx();

    const f32 winX = 16.0f, winY = 16.0f, winW = 280.0f, titleH = 22.0f;
    draw_filled_rect(winX, winY, winW, titleH, GXColor{ 26, 56, 96, 245 });
    draw_outline_rect(winX, winY, winW, titleH, 1.0f, GXColor{ 70, 120, 180, 230 });
    draw_filled_rect(winX + 7.0f, winY + 7.0f, 8.0f, 8.0f, GXColor{ 130, 195, 255, 255 });

    if (font) {
        J2DPrint title = make_printer(font);
        title.initiate();
        title.setFontSize(13.0f, 13.0f);
        title.setCharColor(JUtility::TColor(245, 248, 255, 255));
        title.print(winX + 21.0f, winY + 16.0f, 255, "Dusklight Menu  [L3+R3]");
    }

    const f32 bodyY = winY + titleH, bodyH = 168.0f;
    draw_filled_rect(winX, bodyY, winW, bodyH, GXColor{ 15, 17, 22, 235 });
    draw_outline_rect(winX, bodyY, winW, bodyH, 1.0f, GXColor{ 65, 85, 115, 220 });

    f32 tabY = bodyY + 4.0f, tabW = (winW - 16.0f) / static_cast<f32>(TAB_COUNT);
    for (int t = 0; t < TAB_COUNT; ++t) {
        f32 tx = winX + 8.0f + t * tabW;
        bool active = (t == MenuState::activeTab);
        draw_filled_rect(tx, tabY, tabW - 2.0f, 19.0f, active ? GXColor{ 52, 115, 190, 250 } : GXColor{ 28, 34, 46, 230 });
        if (active) draw_filled_rect(tx, tabY + 17.0f, tabW - 2.0f, 2.0f, GXColor{ 100, 180, 255, 255 });
        if (font) {
            J2DPrint tp = make_printer(font);
            tp.initiate();
            tp.setFontSize(12.5f, 12.5f);
            tp.setCharColor(active ? JUtility::TColor(255, 255, 255, 255) : JUtility::TColor(165, 175, 190, 255));
            tp.print(tx + 12.0f, tabY + 14.0f, 255, "%s", kTabNames[t]);
        }
    }
    draw_line_2d(winX + 6.0f, tabY + 20.0f, winX + winW - 6.0f, tabY + 20.0f, 1.0f, GXColor{ 52, 115, 190, 240 });

    f32 itemX = winX + 12.0f, itemW = winW - 24.0f, rowY = tabY + 27.0f, stepY = 23.0f;
    for (int i = 0; i < 4; ++i) {
        f32 ry = rowY + stepY * i;
        if (MenuState::cursorIndex == i) {
            draw_filled_rect(itemX - 4.0f, ry - 2.0f, itemW + 8.0f, 19.0f, GXColor{ 41, 74, 122, 180 });
        }
        if (font) {
            J2DPrint p = make_printer(font);
            p.initiate();
            p.setFontSize(13.0f, 13.0f);
            p.setCharColor(JUtility::TColor(235, 240, 248, 255));
            p.print(itemX + 4.0f, ry + 12.0f, 255, "%s Slot %d", kTabNames[MenuState::activeTab], i + 1);
        }
    }

    f32 footY = bodyY + bodyH - 22.0f;
    draw_filled_rect(winX + 4.0f, footY, winW - 8.0f, 18.0f, GXColor{ 22, 26, 35, 240 });
    if (font) {
        J2DPrint fp = make_printer(font);
        fp.initiate();
        fp.setFontSize(11.0f, 11.0f);
        fp.setCharColor(JUtility::TColor(135, 195, 255, 255));
        fp.print(winX + 10.0f, footY + 13.0f, 255, "L/R: Tab | DPad: Nav | L3+R3: Close");
    }

    restore_gx_defaults();
}

class MenuOverlayDrawList final : public dDlst_base_c {
public:
    void draw() override { if (MenuState::bInitialized) render_menu(); }
};
static MenuOverlayDrawList g_overlayDrawList;

static void handle_controls() {
    u32 held = mDoCPd_c::getHold(PAD_1);
    u32 trigger = mDoCPd_c::getTrig(PAD_1);

    bool bothSticksHeld = (held & (PAD_BUTTON_L3 | PAD_BUTTON_R3)) == (PAD_BUTTON_L3 | PAD_BUTTON_R3);
    bool l3r3Pressed = false;
    if (bothSticksHeld) {
        if (!MenuState::bStickComboLocked) { MenuState::bStickComboLocked = true; l3r3Pressed = true; }
    } else {
        MenuState::bStickComboLocked = false;
    }

    bool lStartPressed = ((held & PAD_TRIGGER_L) != 0) && ((trigger & PAD_BUTTON_START) != 0);
    if (l3r3Pressed || lStartPressed) {
        MenuState::bMenuOpen = !MenuState::bMenuOpen;
        return;
    }

    if (!MenuState::bMenuOpen) return;

    if (trigger & PAD_TRIGGER_R) { MenuState::activeTab = (MenuState::activeTab + 1) % TAB_COUNT; MenuState::cursorIndex = 0; }
    if (trigger & PAD_TRIGGER_L) { MenuState::activeTab = (MenuState::activeTab - 1 + TAB_COUNT) % TAB_COUNT; MenuState::cursorIndex = 0; }
    if (trigger & PAD_BUTTON_UP)   MenuState::cursorIndex = (MenuState::cursorIndex + 3) % 4;
    if (trigger & PAD_BUTTON_DOWN) MenuState::cursorIndex = (MenuState::cursorIndex + 1) % 4;
}

extern "C" {
MOD_EXPORT ModResult mod_initialize(ModError*) {
    MenuState::bInitialized = true;
    mods::log::info("[Dusklight Menu] Initialized! Press L3+R3 to toggle menu.");
    return MOD_OK;
}
MOD_EXPORT ModResult mod_update(ModError*) {
    if (!MenuState::bInitialized) return MOD_OK;
    handle_controls();
    dComIfGd_set2DOpa(&g_overlayDrawList);
    return MOD_OK;
}
MOD_EXPORT ModResult mod_shutdown(ModError*) {
    MenuState::bInitialized = false;
    MenuState::bMenuOpen = false;
    return MOD_OK;
}
} // extern "C"

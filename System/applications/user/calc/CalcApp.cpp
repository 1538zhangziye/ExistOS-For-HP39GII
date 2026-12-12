#include "CalcApp.h"
#include "CalcCatalog.h"
#include "CalcEngine.h"
#include "CalcHistory.h"
#include "CalcPretty.h"

#include "FreeRTOS.h"
#include "task.h"

#include "SystemConfig.h"
#include "SystemFs.h"
#include "SystemUI.h"
#include "UICore.h"
#include "UI_Config.h"
#include "CalcStorage.h"
#include "keyboard_gii39.h"
#include "sys_llapi.h"

extern "C" {
void SystemNotifyUserActivity(void);
bool SystemCheckAutoPowerOff(void);
}

#include <ctype.h>
#include <math.h>
#include <new>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern "C" {
    uint32_t getHeapAllocateSize(void);
    size_t getTotalHeapCapacity(void);
}

#ifdef __arm__
#define CALC_DRAW_FAST __attribute__((target("arm"), optimize("O2")))
#else
#define CALC_DRAW_FAST
#endif

namespace {

/* ============================================================================
 * Constants & Layout Geometry (256x127 8-bit Grayscale LCD)
 * ============================================================================ */

static const int CALC_HIST_MAX            = 20;
static const int CALC_HIST_VISIBLE        = 3;
static const size_t CALC_HIST_EXPR_MAX    = CALC_EXPR_MAX;
static const size_t CALC_HIST_RES_MAX     = CALC_OUT_MAX;
/* E, two tabs, 191 input bytes, 255 result bytes, newline. With an
 * alternate the two shorter strings and their separator fit in 255 bytes. */
static const size_t CALC_HIST_LINE_MAX    = CALC_HIST_EXPR_MAX + CALC_HIST_RES_MAX + 2U;
static const size_t CALC_HIST_FILE_MAX    = CALC_HIST_MAX * CALC_HIST_LINE_MAX + 1U;
static const CalcStoragePaths CALC_HIST_FILES = {
    "/calc_history.txt", "/calc_history.bak", "/calc_history.tmp"
};

/* Partial-redraw dirty bitmask (avoids full-screen DMA on typing/busy ticks) */
static const uint8_t CALC_DIRTY_TOP       = 0x01U;
static const uint8_t CALC_DIRTY_HIST      = 0x02U;
static const uint8_t CALC_DIRTY_ED        = 0x04U;
static const uint8_t CALC_DIRTY_SOFT      = 0x08U;
static const uint8_t CALC_DIRTY_TRACE     = 0x10U;
static const uint8_t CALC_DIRTY_FULL      = 0x0FU;

/* Calc Mode vertical layout */
static const int CALC_HIST_Y0             = 14;
static const int CALC_HIST_Y1             = 92;
static const int CALC_HIST_ITEM_H         = 25;
static const int CALC_HIST_ITEM_STRIDE    = 26;

static const int CALC_ED_Y0               = 93;
static const int CALC_ED_Y1               = 111;
static const int CALC_ED_BOX_X            = 3;
static const int CALC_ED_BOX_Y            = 94;
static const int CALC_ED_BOX_W            = 250;
static const int CALC_ED_BOX_H            = 16;
static const int CALC_ED_TEXT_X           = 7;
static const int CALC_ED_TEXT_Y           = 96;
static const int CALC_ED_VIS_CHARS        = 40;

/* Plot Mode canvas layout */
static const int PLOT_X0                  = 0;
static const int PLOT_X1                  = LCD_PIX_W - 1;
static const int PLOT_W                   = LCD_PIX_W;
static const int PLOT_Y0                  = UI_CONTENT_Y;
static const int PLOT_Y1                  = UI_CONTENT_Y + UI_CONTENT_H - 1;
static const int PLOT_H                   = UI_CONTENT_H;

static const double PLOT_DEFAULT_XMIN     = -6.5;
static const double PLOT_DEFAULT_XMAX     = 6.5;
static const double PLOT_PIXEL_ASPECT     = (double)(PLOT_H - 1) / (double)(PLOT_W - 1);
static const double PLOT_DEFAULT_YMIN     = -6.5 * PLOT_PIXEL_ASPECT;
static const double PLOT_DEFAULT_YMAX     = 6.5 * PLOT_PIXEL_ASPECT;

/* Key repeat & animation timings */
static const uint32_t KEY_REPEAT_DELAY_MS = 260U;
static const uint32_t KEY_REPEAT_RATE_MS  = 45U;
static const uint32_t CURSOR_BLINK_MS     = 500U;
static const uint32_t BUSY_ANIM_MS        = 250U;
static const uint32_t TOAST_DURATION_MS   = 1100U;

enum CalcMode {
    MODE_CALC  = 0,
    MODE_PLOT  = 1,
    MODE_TABLE = 2,
    MODE_SYMB  = 3
};

enum CalcPopup {
    POPUP_NONE       = 0,
    POPUP_CAS        = 1,
    POPUP_FUNC       = 2,
    POPUP_MENU       = 3,
    POPUP_CATALOG    = 4,
    POPUP_VARS       = 5,
    POPUP_PRETTY     = 6,
    POPUP_PLOT_CALC  = 7,
    POPUP_MATRIX     = 8,
    POPUP_LIST       = 9,
    POPUP_CHARS      = 10,
    POPUP_PLOT_SETUP = 11,
    POPUP_NUM_SETUP  = 12,
    POPUP_MODES      = 13,
    POPUP_HELP       = 14,
    POPUP_JUMP_X     = 15,
    POPUP_CONFIRM
};

/* Distinct 16-level solid grayscale shades for f1..f4 (pure black -> light-mid gray) */
static const uint8_t kPlotCurveCol[CALC_PLOT_SLOTS] = { 0, 68, 119, 153 };

struct CalcCharItem {
    const char *label;
    const char *token;
};

static const int CHARS_COUNT = 24;
static const CalcCharItem kCharsItems[CHARS_COUNT] = {
    { "_",   "_" },      { ":=",  ":=" },     { "->",  "->" },     { "!=",  "!=" },     { "<=",  "<=" },     { ">=",  ">=" },
    { "<",   "<" },      { ">",   ">" },      { "==",  "==" },     { "|",   "|" },      { "'",   "'" },      { "oo",  "oo" },
    { "|_",  "|_" },     { "+-",  "+-" },     { "th",  "theta" },  { "al",  "alpha" },  { "be",  "beta" },   { "ga",  "gamma" },
    { "de",  "delta" },  { "De",  "Delta" },  { "la",  "lambda" }, { "mu",  "mu" },     { "si",  "sigma" },  { "om",  "omega" }
};

static const int MAT_OP_COUNT = 6;
static const char *const kMatOpNames[MAT_OP_COUNT] = {
    "Raw", "rref", "det", "inv", "tran", "eig"
};
static const char *const kMatOpPrefix[MAT_OP_COUNT] = {
    "", "rref(", "det(", "inv(", "tran(", "eigenvals("
};

static const int LIST_OP_COUNT = 7;
static const char *const kListOpNames[LIST_OP_COUNT] = {
    "Raw", "mean", "std", "med", "sum", "sort", "var"
};
static const char *const kListOpPrefix[LIST_OP_COUNT] = {
    "", "mean(", "stddev(", "median(", "sum(", "sort(", "variance("
};

struct GridEditor {
    CalcGrid data;
    int r, c, op, scroll;
    bool editing, dirty, pending, confirm;
    uint32_t after_save;
};

static bool gridPopup(CalcPopup p) { return p == POPUP_MATRIX || p == POPUP_LIST; }

static inline bool isCn(void) {
    return config_get_language() == UI_LANG_CN;
}

static inline const char *L(const char *en, const char *cn) {
    return isCn() ? cn : en;
}

struct CalcTemplateItem {
    const char *label;
    const char *text;
    int cursor_back;
};

static const int CAS_TEMPLATE_COUNT = 10;
static const CalcTemplateItem kCasTemplates[CAS_TEMPLATE_COUNT] = {
    { "diff(,x)",       "diff(,x)",       3 },
    { "int(,x)",        "int(,x)",        3 },
    { "solve(=0,x)",    "solve(=0,x)",    5 },
    { "factor()",       "factor()",       1 },
    { "expand()",       "expand()",       1 },
    { "simplify()",     "simplify()",     1 },
    { "limit(,x,0)",    "limit(,x,0)",    5 },
    { "series(,x,0,5)", "series(,x,0,5)", 7 },
    { "subst(,x=)",     "subst(,x=)",     4 },
    { "partfrac()",     "partfrac()",     1 }
};

static const int FUNC_TEMPLATE_COUNT = 10;
static const CalcTemplateItem kFuncTemplates[FUNC_TEMPLATE_COUNT] = {
    { "sqrt()",      "sqrt()",      1 },
    { "abs()",       "abs()",       1 },
    { "pi",          "pi",          0 },
    { "e",           "e",           0 },
    { "i",           "i",           0 },
    { "infinity",    "infinity",    0 },
    { "sum(,k,1,n)", "sum(,k,1,n)", 7 },
    { "det()",       "det()",       1 },
    { "rref()",      "rref()",      1 },
    { "approx()",    "approx()",    1 }
};

static const int MENU_ITEM_COUNT = 9;
static const char *const kMenuItemsEn[MENU_ITEM_COUNT] = {
    "CAS Catalog",
    "Variables (VARS)",
    "Matrix Editor (SH+4)",
    "List Editor (SH+7)",
    "Plot f1..f4 (SYMB)",
    "2D Math View",
    "Modes (SH+HOME)",
    "Clear History",
    "Restart CAS"
};
static const char *const kMenuItemsCn[MENU_ITEM_COUNT] = {
    "CAS \xC4\xBF\xC2\xBC",
    "\xB1\xE4\xC1\xBF (VARS)",
    "\xBE\xD8\xD5\xF3\xB1\xE0\xBC\xAD (SH+4)",
    "List \xB1\xE0\xBC\xAD (SH+7)",
    "\xBB\xE6\xCD\xBC f1..f4 (SYMB)",
    "2D \xB9\xAB\xCA\xBD",
    "\xC4\xA3\xCA\xBD\xC9\xE8\xD6\xC3",
    "\xC7\xE5\xB3\xFD\xC0\xFA\xCA\xB7",
    "\xD6\xD8\xC6\xF4" "CAS"
};

static const int PLOT_CALC_COUNT = 8;
static const char *const kPlotCalcEn[PLOT_CALC_COUNT] = {
    "Root (f = 0)",
    "Minimum",
    "Maximum",
    "Intersect",
    "Slope dy/dx",
    "Jump to x=...",
    "Window Setup",
    "Value Table (NUM)"
};
static const char *const kPlotCalcCn[PLOT_CALC_COUNT] = {
    "\xC7\xF3\xB8\xF9 (f = 0)",
    "\xD7\xEE\xD0\xA1\xD6\xB5",
    "\xD7\xEE\xB4\xF3\xD6\xB5",
    "\xBD\xBB\xB5\xE3",
    "dy/dx",
    "x = ...",
    "\xBB\xE6\xCD\xBC\xC9\xE8\xD6\xC3",
    "\xBA\xAF\xCA\xFD\xB1\xED (NUM)"
};

static const int TABLE_STEP_COUNT = 6;
static const double kTableSteps[TABLE_STEP_COUNT] = {
    0.1, 0.25, 0.5, 1.0, 0.7853981633974483, 1.5707963267948966
};
static const char *const kTableStepLabels[TABLE_STEP_COUNT] = {
    "0.1", "0.25", "0.5", "1", "pi/4", "pi/2"
};

/* ============================================================================
 * Heap-Allocated Calculator State (keeps UI_Task 4 KB stack untouched)
 * ============================================================================ */

struct CalcHistCardLayout {
    int card_h;
    int top_h;
    int res_h;
    bool top_is_2d;
    bool res_is_2d;
    bool res_small;
    bool res_clipped;
    CalcPrettyBounds eb;
    CalcPrettyBounds rb;
};

struct CalcHistEntry : CalcHistoryText {
    char expr[CALC_HIST_EXPR_MAX];
    bool is_error;
    bool is_approx;
    bool layout_valid;
    int16_t layout_inner_w;
    CalcHistCardLayout layout;
};

struct CalcEditor {
    char buf[CALC_EXPR_MAX];
    int len;
    int cursor;
    int scroll;
};

struct CalcState {
    CalcEngine engine;

    CalcMode mode;
    CalcPopup popup;
    int popup_sel;

    bool deg_mode;
    bool approx_mode;
    bool pretty_mode;
    int shift; /* 0 = off, 1 = one-shot shift */
    int alpha; /* 0 = off, 1 = A..Z, 2 = a..z */

    CalcHistory<CalcHistEntry, CALC_HIST_MAX> hist;
    int hist_count;
    int hist_focus;   /* -1 = editor focused, 0..hist_count-1 = browsing */
    int hist_scroll;  /* first visible history index */
    int hist_hscroll; /* horizontal char scroll for long focused result */
    bool history_dirty;

    CalcEditor editor;
    CalcEditor plot_edit;

    /* Async job state */
    bool eval_pending;
    bool eval_from_editor = false;
    char pending_expr[CALC_EXPR_MAX];
    // Both are transient UI-only scratch. The worker owns its own result.
    union {
        CalcEvalResult tmp_eval;
        float plot_sort_scratch[CALC_PLOT_MAX_SAMPLES];
    };

    bool reset_pending;
    bool vars_pending;
    bool purge_pending;
    bool cas_was_ready;

    /* Catalog popup state */
    uint8_t cat_id;
    char cat_query[24];
    int cat_query_len;
    uint16_t cat_matches[140];
    int cat_match_count;
    int cat_scroll;

    /* VARS popup state */
    // Mutually exclusive popups. Engine mailbox prevents concurrent VARS/grid replies.
    union { CalcVarList vars_list; GridEditor grid; };
    uint8_t last_slot[2] = {};
    int vars_scroll;

    /* 2D Pretty-Print popup state */
    int pretty_hist_idx;
    int pretty_view_mode; /* 0 = Both (expr+res), 1 = Result, 2 = Input */
    int pretty_pan_x;
    int pretty_pan_y;
    int pretty_last_res_h;
    CalcPrettyBounds pretty_bounds;

    /* 2D Multi-Function Plotter state (slots 0..3 = f1..f4) */
    char plot_expr[CALC_PLOT_SLOTS][CALC_EXPR_MAX];
    bool plot_enabled[CALC_PLOT_SLOTS];
    double pending_x_min, pending_x_max, pending_y_min, pending_y_max;
    bool plot_deg_compiled[CALC_PLOT_SLOTS];
    uint32_t plot_revision[CALC_PLOT_SLOTS];
    bool plot_pending;
    int plot_pending_slot;
    uint32_t plot_pending_revision;
    bool plot_pending_deg;
    bool plot_autofit_pending;
    uint8_t plot_compile_queue;
    bool plot_autofit_queued;
    bool plot_trace_mode;
    int plot_trace_fn;     /* 0..3 = f1..f4 */
    int plot_trace_branch; /* branch selector on multi-valued implicit plots */
    bool follow_root = false;
    int plot_root_slot1;
    int plot_root_slot2;
    bool plot_editing_fx;
    int plot_edit_slot; /* 0..3 = f1..f4 */
    int symb_sel;       /* 0..3 in MODE_SYMB */
    bool plot_y_fitted;
    bool plot_autocenter_pending;
    double plot_x_min;
    double plot_x_max;
    double plot_y_min;
    double plot_y_max;
    int trace_px;
    double trace_exact_x = NAN;
    int16_t marker_x, marker_y;
    uint8_t marker_bg[11][11];
    CalcPlotData plot_data[CALC_PLOT_SLOTS];

    /* NUM Value Table state */
    double table_x0;
    int table_step_idx;
    double table_custom_step; /* > 0 overrides kTableSteps[] */
    int table_col_offset;

    /* Clipboard, setup form & on-demand Matrix/List editors */
    char clipboard[CALC_EXPR_MAX];
    int form_sel;
    char form_buf[4][26];
    int help_page;

    /* UI timers, indicators & feedback */
    bool cursor_visible;
    uint32_t last_blink_ms;
    uint32_t last_sec;
    uint32_t last_hm;
    uint32_t last_batt_dv;
    uint32_t last_busy_ms;
    uint8_t busy_anim;
    int last_ind_mask;

    char toast_msg[48];
    uint32_t toast_until_ms;

    char scratch[256]; /* shared heap formatting buffer */

    int exit_code;
    bool running;
    uint8_t dirty_mask;

    CalcState()
        : engine(),
          mode(MODE_CALC),
          popup(POPUP_NONE),
          popup_sel(0),
          deg_mode(false),
          approx_mode(false),
          pretty_mode(true),
          shift(0),
          alpha(0),
          hist_count(0),
          hist_focus(-1),
          hist_scroll(0),
          hist_hscroll(0),
          history_dirty(false),
          eval_pending(false),
          reset_pending(false),
          vars_pending(false),
          purge_pending(false),
          cas_was_ready(false),
          cat_id(CAT_ALL),
          cat_query_len(0),
          cat_match_count(0),
          cat_scroll(0),
          vars_scroll(0),
          pretty_hist_idx(-1),
          pretty_view_mode(0),
          pretty_pan_x(0),
          pretty_pan_y(0),
          pretty_last_res_h(44),
          plot_revision{},
          plot_pending(false),
          plot_pending_slot(0),
          plot_pending_revision(0U),
          plot_pending_deg(false),
          plot_autofit_pending(false),
          plot_compile_queue(0U),
          plot_autofit_queued(false),
          plot_trace_mode(true),
          plot_trace_fn(0),
          plot_trace_branch(0),
          plot_root_slot1(0),
          plot_root_slot2(1),
          plot_editing_fx(false),
          plot_edit_slot(0),
          symb_sel(0),
          plot_y_fitted(false),
          plot_autocenter_pending(false),
          plot_x_min(PLOT_DEFAULT_XMIN),
          plot_x_max(PLOT_DEFAULT_XMAX),
          plot_y_min(PLOT_DEFAULT_YMIN),
          plot_y_max(PLOT_DEFAULT_YMAX),
          trace_px(PLOT_W / 2),
          marker_x(-1), marker_y(-1),
          table_x0(0.0),
          table_step_idx(2),
          table_custom_step(0.0),
          table_col_offset(0),
          form_sel(0),
          help_page(0),
          cursor_visible(true),
          last_blink_ms(0U),
          last_sec(0U),
          last_hm(0xFFFFFFFFU),
          last_batt_dv(0xFFFFFFFFU),
          last_busy_ms(0U),
          busy_anim(0U),
          last_ind_mask(-1),
          toast_until_ms(0U),
          exit_code(CALC_EXIT_HOME),
          running(true),
          dirty_mask(CALC_DIRTY_FULL) {
        memset(&editor, 0, sizeof(editor));
        memset(&plot_edit, 0, sizeof(plot_edit));
        memset(pending_expr, 0, sizeof(pending_expr));
        memset(&tmp_eval, 0, sizeof(tmp_eval));
        memset(cat_query, 0, sizeof(cat_query));
        memset(cat_matches, 0, sizeof(cat_matches));
        memset(&vars_list, 0, sizeof(vars_list));
        memset(&pretty_bounds, 0, sizeof(pretty_bounds));
        memset(plot_expr, 0, sizeof(plot_expr));
        memset(clipboard, 0, sizeof(clipboard));
        memset(form_buf, 0, sizeof(form_buf));
        memset(toast_msg, 0, sizeof(toast_msg));
        memset(scratch, 0, sizeof(scratch));
        for (int s = 0; s < CALC_PLOT_SLOTS; s++) {
            plot_enabled[s] = false;
            plot_deg_compiled[s] = false;
        }
        strncpy(plot_expr[0], "sin(x)", sizeof(plot_expr[0]) - 1U);
        plot_enabled[0] = true;
    }


};

/* ============================================================================
 * Small Utilities
 * ============================================================================ */

static void drainKeyFifo() {
    while (ll_vm_pop_key() != 0xFFFFFFFFU) {
    }
}

static bool isRepeatableKey(uint32_t key) {
    return (key == KEY_LEFT || key == KEY_RIGHT ||
            key == KEY_UP || key == KEY_DOWN ||
            key == KEY_BACKSPACE || key == KEY_PLUS ||
            key == KEY_SUBTRACTION);
}

static void copyStrSafe(char *dst, size_t dst_sz, const char *src) {
    if (dst == NULL || dst_sz == 0U) return;
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= dst_sz) {
        n = dst_sz - 1U;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void refreshIndicators(CalcState *st, bool force) {
    if (st == NULL) return;
    int ind = 0;
    if (st->shift != 0) ind |= INDICATE_LEFT;
    if (st->alpha == 1) ind |= INDICATE_A__Z;
    else if (st->alpha == 2) ind |= INDICATE_a__z;
    if (st->engine.isBusy()) ind |= INDICATE_BUSY;

    if (force || ind != st->last_ind_mask) {
        st->last_ind_mask = ind;
        ll_disp_set_indicator(ind, -1);
    }
}

static void setToast(CalcState *st, const char *msg) {
    if (st == NULL || msg == NULL) return;
    copyStrSafe(st->toast_msg, sizeof(st->toast_msg), msg);
    st->toast_until_ms = ll_get_time_ms() + TOAST_DURATION_MS;
    st->dirty_mask |= CALC_DIRTY_HIST;
}

static void resetCursorBlink(CalcState *st) {
    if (st == NULL) return;
    st->cursor_visible = true;
    st->last_blink_ms = ll_get_time_ms();
}

static void formatCompactNum(double v, char *out, size_t out_sz) {
    if (out == NULL || out_sz == 0U) return;
    if (!isfinite(v)) {
        copyStrSafe(out, out_sz, "undef");
        return;
    }
    double av = fabs(v);
    if (av == 0.0) {
        copyStrSafe(out, out_sz, "0");
        return;
    }
    if (av >= 1e5 || av < 1e-3) {
        snprintf(out, out_sz, "%.3g", v);
    } else {
        snprintf(out, out_sz, "%.4g", v);
    }
    /* Normalize "-0" to "0" */
    if (out[0] == '-' && out[1] == '0' && out[2] == '\0') {
        out[0] = '0';
        out[1] = '\0';
    }
}

/* ============================================================================
 * Expression Editor Helpers
 * ============================================================================ */

static void editorUpdateScroll(CalcEditor *ed, int vis_chars) {
    if (ed == NULL || vis_chars <= 1) return;
    if (ed->cursor < 0) ed->cursor = 0;
    if (ed->cursor > ed->len) ed->cursor = ed->len;
    if (ed->scroll < 0) ed->scroll = 0;
    if (ed->cursor < ed->scroll) {
        ed->scroll = ed->cursor;
    } else if (ed->cursor > ed->scroll + vis_chars) {
        ed->scroll = ed->cursor - vis_chars;
    }
    int max_scroll = ed->len - vis_chars;
    if (max_scroll < 0) max_scroll = 0;
    if (ed->scroll > max_scroll) {
        ed->scroll = max_scroll;
    }
}

static void editorClear(CalcEditor *ed) {
    if (ed == NULL) return;
    ed->buf[0] = '\0';
    ed->len = 0;
    ed->cursor = 0;
    ed->scroll = 0;
}

static void editorSetText(CalcEditor *ed, const char *text, int vis_chars) {
    if (ed == NULL) return;
    copyStrSafe(ed->buf, sizeof(ed->buf), text);
    ed->len = (int)strlen(ed->buf);
    ed->cursor = ed->len;
    ed->scroll = 0;
    editorUpdateScroll(ed, vis_chars);
}

static bool editorInsert(CalcEditor *ed, const char *text, int cursor_back, int vis_chars) {
    if (ed == NULL || text == NULL) return false;
    if (!insertCalcText(ed->buf, sizeof(ed->buf), ed->len, ed->cursor, text, cursor_back))
        return false;
    editorUpdateScroll(ed, vis_chars);
    return true;
}

static bool insertEditorResult(CalcState *st, const char *text) {
    if (editorInsert(&st->editor, text, 0, CALC_ED_VIS_CHARS)) return true;
    setToast(st, "Result too long for editor");
    return false;
}

static bool editorBackspace(CalcEditor *ed, int vis_chars) {
    if (ed == NULL || ed->cursor <= 0 || ed->len <= 0) return false;
    memmove(&ed->buf[ed->cursor - 1], &ed->buf[ed->cursor], (size_t)(ed->len - ed->cursor + 1));
    ed->cursor--;
    ed->len--;
    ed->buf[ed->len] = '\0';
    editorUpdateScroll(ed, vis_chars);
    return true;
}

static void editorMoveCursor(CalcEditor *ed, int delta, int vis_chars) {
    if (ed == NULL) return;
    ed->cursor += delta;
    if (ed->cursor < 0) ed->cursor = 0;
    if (ed->cursor > ed->len) ed->cursor = ed->len;
    editorUpdateScroll(ed, vis_chars);
}

/* ============================================================================
 * History Management & Persistence (/calc_history.txt)
 * ============================================================================ */

static void histEnsureVisible(CalcState *st) {
    if (st == NULL) return;
    int max_scroll = st->hist_count - CALC_HIST_VISIBLE;
    if (max_scroll < 0) max_scroll = 0;
    if (st->hist_focus >= 0 && st->hist_focus < st->hist_count) {
        if (st->hist_focus < st->hist_scroll) {
            st->hist_scroll = st->hist_focus;
        } else if (st->hist_focus >= st->hist_scroll + CALC_HIST_VISIBLE) {
            st->hist_scroll = st->hist_focus - CALC_HIST_VISIBLE + 1;
        }
    } else {
        st->hist_scroll = max_scroll;
    }
    if (st->hist_scroll < 0) st->hist_scroll = 0;
    if (st->hist_scroll > max_scroll) st->hist_scroll = max_scroll;
}

static void histAppend(CalcState *st, const char *expr, const char *res,
                       const char *alternate, bool is_error, bool is_approx) {
    if (st == NULL || expr == NULL || res == NULL) return;
    if (st->hist_count >= CALC_HIST_MAX) {
        st->hist.erase(0, CALC_HIST_MAX);
        if (st->popup == POPUP_PRETTY && st->pretty_hist_idx > 0) --st->pretty_hist_idx;
        st->hist_count = CALC_HIST_MAX - 1;
        if (st->hist_focus > 0) st->hist_focus--;
    }
    CalcHistEntry *e = &st->hist[st->hist_count++];
    copyStrSafe(e->expr, sizeof(e->expr), expr);
    if (!e->setResult(res, alternate)) {
        e->setResult("Result too large", NULL);
        is_error = true;
    }
    e->is_error = is_error;
    e->is_approx = is_approx;
    e->layout_valid = false;
    e->layout_inner_w = 0;
    if (st->hist_focus <= 0) st->hist_hscroll = 0;
    histEnsureVisible(st);
}

static void sanitizeField(char *dst, size_t dst_sz, const char *src) {
    if (dst == NULL || dst_sz == 0U) return;
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    size_t j = 0U;
    for (size_t i = 0U; src[i] != '\0' && j + 1U < dst_sz; i++) {
        char c = src[i];
        if (c == '\t' || c == '\r' || c == '\n') {
            c = ' ';
        }
        dst[j++] = c;
    }
    dst[j] = '\0';
}

static void parseHistoryLine(CalcState *st, char *line) {
    if (st == NULL || line == NULL) return;
    size_t n = strlen(line);
    while (n > 0U && (line[n - 1U] == '\r' || line[n - 1U] == '\n')) {
        line[--n] = '\0';
    }
    if (n == 0U) return;

    char *tab = strchr(line, '\t');
    if (tab == NULL) return;
    *tab = '\0';

    bool is_error = false;
    bool is_approx = false;
    const char *expr = line;
    const char *res = tab + 1;
    const char *alternate = "";

    /* Accept legacy two-field and mode-tagged three/four-field records. */
    if ((line[0] == 'E' || line[0] == 'A' || line[0] == '!') && line[1] == '\0') {
        char *tab2 = strchr(tab + 1, '\t');
        if (tab2 != NULL) {
            *tab2 = '\0';
            is_error = (line[0] == '!');
            is_approx = (line[0] == 'A');
            expr = tab + 1;
            res = tab2 + 1;
            char *tab3 = strchr(tab2 + 1, '\t');
            if (tab3 != NULL) {
                *tab3 = '\0';
                alternate = tab3 + 1;
            }
        }
    }
    if (expr[0] == '\0') return;

    /* Repair any legacy UTF-8 math bytes (e.g. π = 0xCF 0x80) stored in older history files */
    char norm_expr[CALC_HIST_EXPR_MAX];
    char norm_res[CALC_HIST_RES_MAX];
    char norm_alt[CALC_CONVERSION_MAX];
    bool truncated = false;
    calcNormalizeMathUtf8(expr, norm_expr, sizeof(norm_expr), &truncated);
    if (truncated || !norm_expr[0]) return;
    calcNormalizeMathUtf8(res, norm_res, sizeof(norm_res), &truncated);
    if (truncated) is_error = true;
    calcNormalizeMathUtf8(alternate, norm_alt, sizeof(norm_alt), &truncated);
    if (truncated) norm_alt[0] = '\0';

    histAppend(st, norm_expr, norm_res, norm_alt, is_error, is_approx);
}

static void loadHistory(CalcState *st) {
    if (st == NULL || !SystemFSIsMounted()) return;

    FIL *fp = (FIL *)malloc(sizeof(FIL));
    char *chunk = (char *)malloc(256U);
    char *line = (char *)malloc(CALC_HIST_LINE_MAX);
    if (fp == NULL || chunk == NULL || line == NULL) {
        free(line);
        free(chunk);
        free(fp);
        return;
    }

    if (calcStorageOpen(fp, CALC_HIST_FILES, CALC_HIST_FILE_MAX)) {
        size_t total_read = 0U;
        size_t line_len = 0U;
        bool overflow = false;

        const FSIZE_t payload = f_size(fp) - f_tell(fp);
        while (payload <= CALC_HIST_FILE_MAX && total_read < payload) {
            UINT to_read = (UINT)((payload - total_read < 256U)
                                      ? (payload - total_read)
                                      : 256U);
            UINT br = 0U;
            if (f_read(fp, chunk, to_read, &br) != FR_OK || br != to_read) {
                break;
            }
            total_read += br;
            for (UINT i = 0U; i < br; i++) {
                char c = chunk[i];
                if (c == '\n') {
                    if (!overflow && line_len > 0U) {
                        line[line_len] = '\0';
                        parseHistoryLine(st, line);
                    }
                    line_len = 0U;
                    overflow = false;
                } else if (c != '\r') {
                    if (line_len + 1U < CALC_HIST_LINE_MAX) {
                        line[line_len++] = c;
                    } else {
                        overflow = true;
                    }
                }
            }
        }
        if (total_read != payload) {
            st->hist_count = 0;
            setToast(st, "History read failed");
        } else if (!overflow && line_len > 0U) {
            line[line_len] = '\0';
            parseHistoryLine(st, line);
        }
        (void)f_close(fp);
    }

    free(line);
    free(chunk);
    free(fp);

    st->history_dirty = false;
    st->hist_focus = -1;
    histEnsureVisible(st);
}

static void saveHistory(CalcState *st) {
    if (st == NULL || !st->history_dirty || !SystemFSIsMounted()) return;

    FIL *fp = (FIL *)malloc(sizeof(FIL));
    char *buf = (char *)malloc(CALC_HIST_FILE_MAX);
    if (fp == NULL || buf == NULL) {
        free(buf);
        free(fp);
        return;
    }

    size_t pos = 0U;
    for (int i = 0; i < st->hist_count; i++) {
        const CalcHistEntry *e = &st->hist[i];
        if (e->expr[0] == '\0') continue;

        char clean_e[CALC_HIST_EXPR_MAX];
        char clean_r[CALC_HIST_RES_MAX];
        char clean_a[CALC_CONVERSION_MAX];
        sanitizeField(clean_e, sizeof(clean_e), e->expr);
        sanitizeField(clean_r, sizeof(clean_r), e->result);
        sanitizeField(clean_a, sizeof(clean_a), e->alternate());

        char flag = e->is_error ? '!' : (e->is_approx ? 'A' : 'E');
        int n = snprintf(buf + pos, CALC_HIST_FILE_MAX - pos, "%c\t%s\t%s%s%s\n",
                         flag, clean_e, clean_r, clean_a[0] ? "\t" : "", clean_a);
        if (n <= 0 || pos + (size_t)n >= CALC_HIST_FILE_MAX) {
            free(buf);
            free(fp);
            return;
        }
        pos += (size_t)n;
    }

    if (calcStorageSave(fp, CALC_HIST_FILES, buf, pos, CALC_HIST_FILE_MAX)) {
        st->history_dirty = false;
    }

    free(buf);
    free(fp);
}

/* ============================================================================
 * Plot Math & Resampling Helpers
 * ============================================================================ */

static bool plotSlotEnabled(const CalcState *st, int slot) {
    return st != NULL && slot >= 0 && slot < CALC_PLOT_SLOTS &&
           st->plot_enabled[slot] &&
           st->plot_expr[slot][0] != '\0';
}

static int firstActivePlotSlot(const CalcState *st) {
    if (st == NULL) return -1;
    for (int s = 0; s < CALC_PLOT_SLOTS; s++) {
        if (plotSlotEnabled(st, s)) return s;
    }
    return -1;
}

static int nextActivePlotSlot(const CalcState *st, int cur, int dir) {
    if (st == NULL) return -1;
    if (cur < 0 || cur >= CALC_PLOT_SLOTS) return firstActivePlotSlot(st);
    for (int step = 1; step <= CALC_PLOT_SLOTS; step++) {
        int s = (cur + dir * step + CALC_PLOT_SLOTS * 4) % CALC_PLOT_SLOTS;
        if (plotSlotEnabled(st, s)) return s;
    }
    return -1;
}

static int activePlotCount(const CalcState *st) {
    int n = 0;
    if (st == NULL) return 0;
    for (int s = 0; s < CALC_PLOT_SLOTS; s++) {
        if (plotSlotEnabled(st, s)) n++;
    }
    return n;
}

static void applyAutoYRange(CalcState *st, float ymin_f, float ymax_f) {
    double ymin = (double)ymin_f;
    double ymax = (double)ymax_f;
    if (!isfinite(ymin) || !isfinite(ymax) || ymin > ymax) {
        st->plot_y_min = PLOT_DEFAULT_YMIN;
        st->plot_y_max = PLOT_DEFAULT_YMAX;
        return;
    }
    double span = ymax - ymin;
    if (span < 1e-6) {
        double mid = 0.5 * (ymin + ymax);
        double pad = (fabs(mid) > 1.0) ? (fabs(mid) * 0.25) : 1.0;
        st->plot_y_min = mid - pad;
        st->plot_y_max = mid + pad;
    } else {
        st->plot_y_min = ymin;
        st->plot_y_max = ymax;
    }
}

static bool plotSamplesMatchView(const CalcState *st, int slot);

static bool applyMergedAutoYRange(CalcState *st) {
    if (st == NULL) return false;
    float ymin = 1e30f;
    float ymax = -1e30f;
    bool found = false;
    for (int s = 0; s < CALC_PLOT_SLOTS; s++) {
        if (!plotSamplesMatchView(st, s) || st->plot_data[s].is_implicit) {
            continue;
        }
        float a = st->plot_data[s].y_min_auto;
        float b = st->plot_data[s].y_max_auto;
        if (!isfinite(a) || !isfinite(b) || a > b) continue;
        if (!found || a < ymin) ymin = a;
        if (!found || b > ymax) ymax = b;
        found = true;
    }
    if (!found) return false;
    applyAutoYRange(st, ymin, ymax);
    return true;
}

static bool usableAxis(double lo, double hi) {
    const double span = hi - lo;
    // Reject overflowing scales and windows whose adjacent samples collapse.
    return span > 0 && isfinite(span) && isfinite(PLOT_W / span) &&
           lo + span / PLOT_W > lo && hi - span / PLOT_W < hi;
}

static bool usableTable(double x, double step) {
    return step > 0 && isfinite(x + 6 * step) && x + step > x &&
           x + 6 * step > x + 5 * step;
}

static void applySquareYRange(CalcState *st, double center_y) {
    if (st == NULL) return;
    double x_span = st->plot_x_max - st->plot_x_min;
    if (!(x_span > 0.0) || !isfinite(x_span)) {
        st->plot_x_min = PLOT_DEFAULT_XMIN;
        st->plot_x_max = PLOT_DEFAULT_XMAX;
        x_span = PLOT_DEFAULT_XMAX - PLOT_DEFAULT_XMIN;
    }
    double half_y = 0.5 * x_span * PLOT_PIXEL_ASPECT;
    if (!usableAxis(center_y - half_y, center_y + half_y)) center_y = 0;
    st->plot_y_min = center_y - half_y;
    st->plot_y_max = center_y + half_y;
    st->plot_y_fitted = false;
}

static void ensureSquareCurveVisible(CalcState *st) {
    if (st == NULL) return;
    double raw_min = 1e30, raw_max = -1e30;
    bool any_visible = false;
    bool any_finite = false;
    for (int s = 0; s < CALC_PLOT_SLOTS; s++) {
        if (!plotSamplesMatchView(st, s)) continue;
        const CalcPlotData &d = st->plot_data[s];
        if (d.is_implicit || d.count <= 0) continue;
        for (int i = 0; i < d.count; i++) {
            double y = (double)d.samples.y[i];
            if (!isfinite(y)) continue;
            any_finite = true;
            if (y >= st->plot_y_min && y <= st->plot_y_max) {
                any_visible = true;
                break;
            }
            if (y < raw_min) raw_min = y;
            if (y > raw_max) raw_max = y;
        }
        if (any_visible) return;
    }
    if (!any_finite || any_visible) return;

    double half_y = 0.5 * (st->plot_y_max - st->plot_y_min);
    if (!(half_y > 0.0)) return;
    double cy = 0.5 * (raw_min + raw_max);
    if ((raw_max - raw_min) > 1.6 * half_y) {
        cy = (raw_min > st->plot_y_max) ? (raw_min + 0.6 * half_y) : (raw_max - 0.6 * half_y);
    }
    applySquareYRange(st, cy);
}

static void queuePlotCompile(CalcState *st, int slot, bool autofit_y) {
    if (slot < 0 || slot >= CALC_PLOT_SLOTS) return;
    if (st->plot_pending && st->plot_pending_slot == slot &&
        st->plot_pending_revision == st->plot_revision[slot] &&
        st->plot_pending_deg == st->deg_mode &&
        st->pending_x_min == st->plot_x_min && st->pending_x_max == st->plot_x_max &&
        st->pending_y_min == st->plot_y_min && st->pending_y_max == st->plot_y_max) {
        // SYMB -> PLOT -> NUM may request the very same in-flight result.
        st->plot_compile_queue &= (uint8_t)~(1U << slot);
        if (autofit_y) st->plot_autofit_pending = true;
        return;
    }
    st->plot_compile_queue |= (uint8_t)(1U << slot);
    if (autofit_y) st->plot_autofit_queued = true;
}

static bool plotSlotPending(const CalcState *st, int slot) {
    return ((st->plot_compile_queue & (1U << slot)) != 0U) ||
           (st->plot_pending && st->plot_pending_slot == slot);
}

static void startQueuedPlotCompile(CalcState *st) {
    if (st->plot_compile_queue == 0U || st->plot_pending ||
        !st->engine.isReady() || st->engine.isBusy()) return;

    /* Drain the 4 slots independently. A new viewport replaces a queued
     * request for a slot while leaving other slots' requests intact. */
    for (int slot = 0; slot < CALC_PLOT_SLOTS; ++slot) {
        uint8_t bit = (uint8_t)(1U << slot);
        if ((st->plot_compile_queue & bit) == 0U) continue;
        if (!plotSlotEnabled(st, slot)) {
            st->plot_compile_queue &= (uint8_t)~bit;
            continue;
        }
        // The slot is invalidated on every edit and CAS reset. Reuse only
        // the program of a previously accepted result at the same angle mode.
        const bool reuse = st->plot_data[slot].used_fast_rpn &&
                           st->plot_deg_compiled[slot] == st->deg_mode &&
                           st->engine.isImplicitPlot(slot) && st->engine.hasFastPlot(slot);
        if (!st->engine.beginPlotCompile(st->plot_expr[slot], st->deg_mode,
                                         st->plot_x_min, st->plot_x_max,
                                         st->plot_y_min, st->plot_y_max,
                                         PLOT_W, slot, reuse)) return;
        st->plot_compile_queue &= (uint8_t)~bit;
        if (!reuse) st->plot_data[slot].used_fast_rpn = false;
        st->plot_pending = true;
        st->plot_pending_slot = slot;
        st->pending_x_min = st->plot_x_min;
        st->pending_x_max = st->plot_x_max;
        st->pending_y_min = st->plot_y_min;
        st->pending_y_max = st->plot_y_max;
        st->plot_pending_revision = st->plot_revision[slot];
        st->plot_pending_deg = st->deg_mode;
        st->plot_autofit_pending = st->plot_autofit_queued;
        if (st->plot_compile_queue == 0U) {
            st->plot_autofit_queued = false;
        }
        refreshIndicators(st, false);
        st->dirty_mask = CALC_DIRTY_FULL;
        return;
    }
}

static bool plotSamplesMatchView(const CalcState *st, int slot) {
    const CalcPlotData &data = st->plot_data[slot];
    if (!plotSlotEnabled(st, slot) || !data.valid ||
        st->plot_deg_compiled[slot] != st->deg_mode || plotSlotPending(st, slot) ||
        data.x_min != st->plot_x_min || data.x_max != st->plot_x_max) {
        return false;
    }
    if (data.is_implicit &&
        (data.y_min != st->plot_y_min || data.y_max != st->plot_y_max)) {
        return false;
    }
    return true;
}

static bool plotRpnReady(const CalcState *st, int slot) {
    return !st->reset_pending && !plotSlotPending(st, slot) &&
           st->plot_deg_compiled[slot] == st->deg_mode && st->plot_data[slot].used_fast_rpn &&
           st->engine.hasFastPlot(slot);
}

static void invalidatePlotSlot(CalcState *st, int slot) {
    if (slot < 0 || slot >= CALC_PLOT_SLOTS) return;
    ++st->plot_revision[slot];
    st->plot_data[slot].valid = false;
    st->plot_data[slot].used_fast_rpn = false;
    st->plot_data[slot].is_implicit = false;
    st->plot_data[slot].err_msg[0] = '\0';
    st->plot_data[slot].releaseImplicitBits();
}

static bool anyPlotImplicit(const CalcState *st) {
    if (st == NULL) return false;
    for (int s = 0; s < CALC_PLOT_SLOTS; s++) {
        if (plotSlotEnabled(st, s) &&
            (st->plot_data[s].is_implicit || st->engine.isImplicitPlot(s))) {
            return true;
        }
    }
    return false;
}

static void evalSlotFromRpnOrQueue(CalcState *st, int slot, bool autofit_y) {
    if (plotRpnReady(st, slot) && !st->engine.isImplicitPlot(slot)) {
        st->engine.evalPlotFast(st->plot_x_min, st->plot_x_max,
                                PLOT_W, st->deg_mode, &st->plot_data[slot], slot,
                                st->plot_sort_scratch);
    } else {
        queuePlotCompile(st, slot, autofit_y);
    }
}

static void resamplePlot(CalcState *st, bool autofit_y) {
    if (st == NULL) return;
    for (int s = 0; s < CALC_PLOT_SLOTS; s++) {
        if (!plotSlotEnabled(st, s) || plotSamplesMatchView(st, s)) continue;
        evalSlotFromRpnOrQueue(st, s, autofit_y);
    }
    bool any_explicit_ready = false;
    bool any_explicit_pending = false;
    for (int s = 0; s < CALC_PLOT_SLOTS; s++) {
        if (!plotSlotEnabled(st, s)) continue;
        if (plotSlotPending(st, s)) {
            if (!st->plot_data[s].is_implicit && !st->engine.isImplicitPlot(s)) {
                any_explicit_pending = true;
            }
        } else if (plotSamplesMatchView(st, s) && !st->plot_data[s].is_implicit) {
            any_explicit_ready = true;
        }
    }
    if (any_explicit_ready && !any_explicit_pending) {
        if (autofit_y) {
            applyMergedAutoYRange(st);
            for (int s = 0; s < CALC_PLOT_SLOTS; s++) {
                if (plotSlotEnabled(st, s) && st->plot_data[s].is_implicit &&
                    !plotSamplesMatchView(st, s)) {
                    evalSlotFromRpnOrQueue(st, s, false);
                }
            }
        } else if (st->plot_autocenter_pending && !st->plot_y_fitted) {
            ensureSquareCurveVisible(st);
            st->plot_autocenter_pending = false;
            for (int s = 0; s < CALC_PLOT_SLOTS; s++) {
                if (plotSlotEnabled(st, s) && st->plot_data[s].is_implicit &&
                    !plotSamplesMatchView(st, s)) {
                    queuePlotCompile(st, s, false);
                }
            }
        }
    }
    startQueuedPlotCompile(st);
    st->dirty_mask = CALC_DIRTY_FULL;
}

static double plotPixelToX(const CalcState *st, int px) {
    if (px < 0) px = 0;
    if (px >= PLOT_W) px = PLOT_W - 1;
    return st->plot_x_min +
           ((double)px / (double)(PLOT_W - 1)) * (st->plot_x_max - st->plot_x_min);
}

static double traceX(const CalcState *st) {
    return isfinite(st->trace_exact_x) ? st->trace_exact_x : plotPixelToX(st, st->trace_px);
}

static bool plotEvalAtX(const CalcState *st, int slot, double x, double *y_out) {
    if (!plotSlotEnabled(st, slot) ||
        st->reset_pending || plotSlotPending(st, slot) ||
        st->plot_deg_compiled[slot] != st->deg_mode) return false;
    if (plotRpnReady(st, slot)) {
        return st->engine.evalPlotPointFast(x, st->deg_mode, y_out, slot);
    }
    const CalcPlotData &data = st->plot_data[slot];
    if (!data.valid || data.count < 2 || !(data.x_max > data.x_min) ||
        !(x >= data.x_min && x <= data.x_max)) return false;
    double pos = (x - data.x_min) / (data.x_max - data.x_min) * (data.count - 1);
    int idx = (int)pos;
    double y = data.samples.y[idx];
    if (!isfinite(y)) return false;

    if (idx < data.count - 1 && pos != idx) {
        double next = data.samples.y[idx + 1];
        if (!isfinite(next)) return false;
        y += (pos - idx) * (next - y);
    }
    *y_out = y;
    return true;
}

static bool plotGetImplicitTraceY(const CalcState *st, int slot, int px,
                                    double x, double *y_out) {
    const CalcPlotData &data = st->plot_data[slot];
    if (!plotSamplesMatchView(st, slot) || !data.is_implicit || (unsigned)px >= CALC_PLOT_IMPL_W) {
        return false;
    }

    const uint8_t *bits = data.implicit_bits;
    double run_mid_py[12];
    int run_cnt = 0;
    int py = 0;
    while (py < CALC_PLOT_IMPL_H && run_cnt < 12) {
        while (py < CALC_PLOT_IMPL_H && !calcPlotImplTestBit(bits, px, py)) {
            py++;
        }
        if (py >= CALC_PLOT_IMPL_H) break;
        int start_py = py;
        while (py < CALC_PLOT_IMPL_H && calcPlotImplTestBit(bits, px, py)) {
            py++;
        }
        run_mid_py[run_cnt++] = 0.5 * (double)(start_py + py - 1);
    }

    if (run_cnt == 0) return false;
    int idx = st->plot_trace_branch % run_cnt;
    if (idx < 0) idx += run_cnt;

    double y_span = st->plot_y_max - st->plot_y_min;
    if (!(y_span > 0.0)) return false;
    double dy_px = y_span / (double)(CALC_PLOT_IMPL_H - 1);
    double y_center = st->plot_y_max - run_mid_py[idx] * dy_px;

    if (plotRpnReady(st, slot) && st->engine.isImplicitPlot(slot)) {
        double y0 = y_center - 2.0 * dy_px;
        double y1 = y_center + 2.0 * dy_px;
        const int steps = 16;
        double step = (y1 - y0) / (double)steps;
        double prev_y = y0, prev_f = 0.0;
        bool prev_ok = false;
        double best_y = y_center, best_abs_f = 1e300;
        for (int s = 0; s <= steps; s++) {
            double cy = y0 + step * (double)s;
            double cf = 0.0;
            if (!st->engine.evalImplicitPointFast(x, cy, st->deg_mode, &cf, slot)) {
                prev_ok = false;
                continue;
            }
            if (fabs(cf) < best_abs_f) {
                best_abs_f = fabs(cf);
                best_y = cy;
            }
            if (prev_ok && (cf == 0.0 || (cf < 0.0) != (prev_f < 0.0))) {
                double a = prev_y, fa = prev_f;
                double b = cy;
                for (int it = 0; it < 16; it++) {
                    double m = 0.5 * (a + b);
                    double fm = 0.0;
                    if (!st->engine.evalImplicitPointFast(x, m, st->deg_mode, &fm, slot)) break;
                    if (fm == 0.0) { a = b = m; break; }
                    if ((fa < 0.0) != (fm < 0.0)) { b = m; }
                    else { a = m; fa = fm; }
                }
                *y_out = 0.5 * (a + b);
                return true;
            }
            prev_y = cy;
            prev_f = cf;
            prev_ok = true;
        }
        *y_out = best_y;
        return true;
    }

    *y_out = y_center;
    return true;
}

static void openPlotSetupPopup(CalcState *st);
static void enterTableMode(CalcState *st);
static void openJumpXPopup(CalcState *st);

static int plotGetImplicitBranchCount(const CalcState *st, int slot, int px) {
    if (st == NULL || slot < 0 || slot >= CALC_PLOT_SLOTS) return 0;
    const CalcPlotData &data = st->plot_data[slot];
    if (!plotSamplesMatchView(st, slot) || !data.is_implicit ||
        data.implicit_bits == NULL || (unsigned)px >= CALC_PLOT_IMPL_W) {
        return 0;
    }
    const uint8_t *bits = data.implicit_bits;
    int run_cnt = 0;
    int py = 0;
    while (py < CALC_PLOT_IMPL_H && run_cnt < 12) {
        while (py < CALC_PLOT_IMPL_H && !calcPlotImplTestBit(bits, px, py)) py++;
        if (py >= CALC_PLOT_IMPL_H) break;
        while (py < CALC_PLOT_IMPL_H && calcPlotImplTestBit(bits, px, py)) py++;
        run_cnt++;
    }
    return run_cnt;
}

static bool plotGetTracePoint(const CalcState *st, double *x_out, double *y_out) {
    double x = traceX(st);
    if (x_out != NULL) *x_out = x;

    int fn = plotSlotEnabled(st, st->plot_trace_fn) ? st->plot_trace_fn : firstActivePlotSlot(st);
    double y = NAN;
    if (fn >= 0) {
        if (st->plot_data[fn].is_implicit) {
            if (!plotGetImplicitTraceY(st, fn, st->trace_px, x, &y)) {
                y = NAN;
            }
        } else if (!plotEvalAtX(st, fn, x, &y)) {
            y = NAN;
        }
    }
    if (y_out != NULL) *y_out = y;
    return isfinite(y);
}

static void plotJumpTraceToX(CalcState *st, double x) {
    double span = st->plot_x_max - st->plot_x_min;
    if (!(span > 0.0)) return;
    if (!isfinite(x) || x < st->plot_x_min || x > st->plot_x_max) return;
    int px = (int)lround(((x - st->plot_x_min) / span) * (double)(PLOT_W - 1));
    if (px < 0) px = 0;
    if (px >= PLOT_W) px = PLOT_W - 1;
    st->trace_exact_x = x;
    st->trace_px = px;
    st->plot_trace_mode = true;
}

/* Root and intersection use the CAS worker so each candidate can be evaluated
 * directly, even for curves whose displayed points are interpolated. */
static void runPlotAnalysis(CalcState *st, int action) {
    if (st == NULL) return;
    double a0 = st->plot_x_min;
    double b0 = st->plot_x_max;
    if (!(b0 > a0)) return;

    if (action == 5) { /* Jump to x=... */
        openJumpXPopup(st);
        return;
    }
    if (action == 6) { /* Window Setup */
        openPlotSetupPopup(st);
        return;
    }
    if (action == 7) { /* Value Table (NUM) */
        enterTableMode(st);
        return;
    }

    int fk = plotSlotEnabled(st, st->plot_trace_fn) ? st->plot_trace_fn : firstActivePlotSlot(st);
    if (fk < 0) {
        setToast(st, "No active curve");
        st->dirty_mask = CALC_DIRTY_FULL;
        return;
    }
    st->plot_trace_fn = fk;

    if (action == 0 || action == 3) {
        const bool intersection = (action == 3);
        int fj = intersection ? nextActivePlotSlot(st, fk, 1) : fk;
        if (st->plot_pending || st->plot_compile_queue != 0U || st->engine.isBusy()) {
            setToast(st, "Wait for calculation");
        } else if (!plotSamplesMatchView(st, fk)) {
            setToast(st, "Active curve invalid");
        } else if (intersection && (fj < 0 || fj == fk || !plotSamplesMatchView(st, fj))) {
            setToast(st, "Enable 2+ curves in SYMB");
        } else if (intersection && st->plot_data[fk].is_implicit && st->plot_data[fj].is_implicit) {
            setToast(st, "Need 1 explicit y=f(x)");
        } else {
            const double near_x = traceX(st);
            st->plot_root_slot1 = fk;
            st->plot_root_slot2 = fj;
            if (st->engine.beginPlotRootForSlots(intersection, fk, fj, st->deg_mode, a0, b0, near_x)) {
                st->follow_root = true;
                setToast(st, intersection ? "Finding intersect..." : "Finding root...");
            } else {
                setToast(st, "CAS unavailable");
            }
        }
        st->dirty_mask = CALC_DIRTY_FULL;
        return;
    }

    if (st->plot_data[fk].is_implicit || st->engine.isImplicitPlot(fk)) {
        setToast(st, "Use explicit y=f(x)");
        st->dirty_mask = CALC_DIRTY_FULL;
        return;
    }

    if (action == 4) { /* Slope dy/dx at traced x */
        double tx = traceX(st);
        double h = (b0 - a0) * 1e-4;
        if (!(h > 1e-9)) h = 1e-5;
        double yp = 0.0, ym = 0.0;
        if (plotEvalAtX(st, fk, tx + h, &yp) && plotEvalAtX(st, fk, tx - h, &ym)) {
            double slope = (yp - ym) / (2.0 * h);
            char sx[16], sd[16];
            formatCompactNum(tx, sx, sizeof(sx));
            formatCompactNum(slope, sd, sizeof(sd));
            snprintf(st->scratch, sizeof(st->scratch), "f%d'(%s) = %s", fk + 1, sx, sd);
            setToast(st, st->scratch);
        } else {
            setToast(st, "Slope undefined here");
        }
        st->dirty_mask = CALC_DIRTY_FULL;
        return;
    }

    const int N = 128;
    const double dx = (b0 - a0) / N;

    /* Minimum (action==1) or Maximum (action==2) of fk in visible window */
    bool find_min = (action == 1);
    bool found = false;
    double best_x = a0, best_y = 0.0;
    for (int i = 0; i <= N; i++) {
        double xv = a0 + dx * (double)i;
        double yv = 0.0;
        if (!plotEvalAtX(st, fk, xv, &yv)) continue;
        if (!found || (find_min ? (yv < best_y) : (yv > best_y))) {
            found = true;
            best_x = xv;
            best_y = yv;
        }
    }
    if (found) {
        /* Golden-section refinement around best_x +- dx */
        double lo = (best_x - dx > a0) ? (best_x - dx) : a0;
        double hi = (best_x + dx < b0) ? (best_x + dx) : b0;
        const double invphi = 0.6180339887498949;
        for (int it = 0; it < 28; it++) {
            double c = hi - invphi * (hi - lo);
            double d = lo + invphi * (hi - lo);
            double fc = 0.0, fd = 0.0;
            if (!plotEvalAtX(st, fk, c, &fc) || !plotEvalAtX(st, fk, d, &fd)) break;
            if (find_min ? (fc < fd) : (fc > fd)) {
                hi = d;
            } else {
                lo = c;
            }
        }
        double candidate_x = 0.5 * (lo + hi);
        double candidate_y;
        if (plotEvalAtX(st, fk, candidate_x, &candidate_y) &&
            (find_min ? candidate_y < best_y : candidate_y > best_y)) {
            best_x = candidate_x;
            best_y = candidate_y;
        }
        st->plot_trace_fn = fk;
        plotJumpTraceToX(st, best_x);
        char sx[16], sy[16];
        formatCompactNum(best_x, sx, sizeof(sx));
        formatCompactNum(best_y, sy, sizeof(sy));
        snprintf(st->scratch, sizeof(st->scratch), "%s x=%s y=%s",
                 find_min ? "Min" : "Max", sx, sy);
        setToast(st, st->scratch);
    } else {
        setToast(st, "No extremum found");
    }
    st->dirty_mask = CALC_DIRTY_FULL;
}

static double niceGridStep(double span, int target_lines) {
    if (!(span > 0.0) || !isfinite(span) || target_lines <= 0) return 1.0;
    double raw = span / (double)target_lines;
    if (!(raw > 0.0) || !isfinite(raw)) return 1.0;
    double p10 = pow(10.0, floor(log10(raw)));
    if (!(p10 > 0.0) || !isfinite(p10)) return 1.0;
    double norm = raw / p10;
    double nice;
    if (norm <= 1.5) nice = 1.0;
    else if (norm <= 3.5) nice = 2.0;
    else if (norm <= 7.5) nice = 5.0;
    else nice = 10.0;
    return nice * p10;
}

static bool plotMapY(double y, double y_min, double y_max, int *py_out) {
    if (!isfinite(y)) return false;
    double span = y_max - y_min;
    if (!(span > 0.0) || !isfinite(span)) return false;
    double t = (y_max - y) / span;
    if (t < -4.0) t = -4.0;
    if (t > 5.0) t = 5.0;
    *py_out = PLOT_Y0 + (int)lround(t * (double)(PLOT_H - 1));
    return true;
}

static inline int fastPlotRound(double v) {
    // Cancellation in clipped high-dynamic-range segments can overshoot.
    if (!(v > -32768.0)) return -32768;
    if (v > 32768.0) return 32768;
    return (v >= 0.0) ? (int)(v + 0.5) : (int)(v - 0.5);
}

static __attribute__((noinline)) CALC_DRAW_FAST void
drawClippedMathSegment(UI_Display *disp,
                       double x0, double y0, double x1, double y1,
                       double x_min, double x_max, double y_min, double y_max,
                       double x_scale, double y_scale,
                       uint8_t col, bool thick) {
    if (!isfinite(x0) || !isfinite(y0) || !isfinite(x1) || !isfinite(y1)) return;
    if ((y0 < y_min && y1 < y_min) || (y0 > y_max && y1 > y_max)) return;
    if ((x0 < x_min && x1 < x_min) || (x0 > x_max && x1 > x_max)) return;

    double dx = x1 - x0;
    double dy = y1 - y0;
    double t0 = 0.0;
    double t1 = 1.0;

    auto clipTest = [&](double p, double q) -> bool {
        if (p == 0.0) return q >= 0.0;
        double r = q / p;
        if (p < 0.0) {
            if (r > t1) return false;
            if (r > t0) t0 = r;
        } else {
            if (r < t0) return false;
            if (r < t1) t1 = r;
        }
        return true;
    };

    if (!clipTest(-dx, x0 - x_min) || !clipTest(dx, x_max - x0) ||
        !clipTest(-dy, y0 - y_min) || !clipTest(dy, y_max - y0)) {
        return;
    }

    double cx0 = x0 + t0 * dx;
    double cy0 = y0 + t0 * dy;
    double cx1 = x0 + t1 * dx;
    double cy1 = y0 + t1 * dy;

    int px0 = PLOT_X0 + fastPlotRound((cx0 - x_min) * x_scale);
    int py0 = PLOT_Y0 + fastPlotRound((y_max - cy0) * y_scale);
    int px1 = PLOT_X0 + fastPlotRound((cx1 - x_min) * x_scale);
    int py1 = PLOT_Y0 + fastPlotRound((y_max - cy1) * y_scale);

    if (px0 < PLOT_X0) px0 = PLOT_X0;
    if (px0 > PLOT_X1) px0 = PLOT_X1;
    if (px1 < PLOT_X0) px1 = PLOT_X0;
    if (px1 > PLOT_X1) px1 = PLOT_X1;
    if (py0 < PLOT_Y0) py0 = PLOT_Y0;
    if (py0 > PLOT_Y1) py0 = PLOT_Y1;
    if (py1 < PLOT_Y0) py1 = PLOT_Y0;
    if (py1 > PLOT_Y1) py1 = PLOT_Y1;

    if (px0 == px1 && py0 == py1) {
        disp->draw_point((uint32_t)px0, (uint32_t)py0, col);
        if (thick && py0 + 1 <= PLOT_Y1) {
            disp->draw_point((uint32_t)px0, (uint32_t)(py0 + 1), col);
        }
        return;
    }

    disp->draw_line((uint32_t)px0, (uint32_t)py0, (uint32_t)px1, (uint32_t)py1, col);
    if (thick) {
        int adx = (px1 >= px0) ? (px1 - px0) : (px0 - px1);
        int ady = (py1 >= py0) ? (py1 - py0) : (py0 - py1);
        if (adx >= ady) {
            int oy = (py0 + 1 <= PLOT_Y1 && py1 + 1 <= PLOT_Y1) ? 1 : -1;
            disp->draw_line((uint32_t)px0, (uint32_t)(py0 + oy),
                            (uint32_t)px1, (uint32_t)(py1 + oy), col);
        } else {
            int ox = (px0 + 1 <= PLOT_X1 && px1 + 1 <= PLOT_X1) ? 1 : -1;
            disp->draw_line((uint32_t)(px0 + ox), (uint32_t)py0,
                            (uint32_t)(px1 + ox), (uint32_t)py1, col);
        }
    }
}

static __attribute__((noinline)) CALC_DRAW_FAST void
drawPoleBranch(UI_Display *disp, const CalcEngine &engine, int slot, bool deg_mode,
               double x_in, double y_in, double x_other, double y_other,
               double x_min, double x_max, double y_min, double y_max,
               double x_scale, double y_scale, uint8_t col, bool thick) {
    if (y_in < y_min || y_in > y_max) return;

    double xg = x_in;
    double yg = y_in;
    double xb = x_other;
    for (int k = 0; k < 10; k++) {
        double xm = 0.5 * (xg + xb);
        double ym = 0.0;
        if (engine.evalPlotPointFast(xm, deg_mode, &ym, slot) &&
            fabs(ym) < 1e30 &&
            ((ym - yg) * (y_other - yg) <= 0.0)) {
            xg = xm;
            yg = ym;
            if (yg < y_min || yg > y_max) break;
        } else {
            xb = xm;
        }
    }
    if (xg != x_in || yg != y_in) {
        drawClippedMathSegment(disp, x_in, y_in, xg, yg,
                               x_min, x_max, y_min, y_max,
                               x_scale, y_scale, col, thick);
    }
}

static void closePopup(CalcState *st) {
    if (st == NULL) return;
    st->shift = 0;
    st->popup = POPUP_NONE;
    st->dirty_mask = CALC_DIRTY_FULL;
}

static CalcEditor *activeEditor(CalcState *st, int *vis_chars_out) {
    if ((st->mode == MODE_SYMB || st->mode == MODE_PLOT) && st->plot_editing_fx) {
        if (vis_chars_out != NULL) *vis_chars_out = 36;
        return &st->plot_edit;
    }
    if (vis_chars_out != NULL) *vis_chars_out = CALC_ED_VIS_CHARS;
    return &st->editor;
}

static void enterSymbMode(CalcState *st) {
    if (st == NULL) return;
    closePopup(st);
    st->shift = 0;
    st->alpha = 0;
    st->hist_focus = -1;
    st->mode = MODE_SYMB;
    st->plot_editing_fx = false;
    if (st->symb_sel < 0 || st->symb_sel >= CALC_PLOT_SLOTS) st->symb_sel = 0;
    st->dirty_mask = CALC_DIRTY_FULL;
}

// Every entry path (including setup, history and SYMB) needs current samples.
static bool requirePlotSlot(CalcState *st) {
    if (!plotSlotEnabled(st, st->plot_trace_fn)) {
        st->plot_trace_fn = firstActivePlotSlot(st);
        st->plot_trace_branch = 0;
    }
    if (st->plot_trace_fn >= 0) return true;
    enterSymbMode(st);
    setToast(st, "Enter or enable a curve");
    return false;
}

static void enterTableMode(CalcState *st) {
    closePopup(st);
    st->shift = st->alpha = 0;
    st->hist_focus = -1;
    if (!requirePlotSlot(st)) return;
    st->mode = MODE_TABLE;
    resamplePlot(st, false);
}

static void enterPlotMode(CalcState *st) {
    if (st == NULL) return;
    const char *candidate = st->hist_focus >= 0 && st->hist_focus < st->hist_count
                                ? st->hist[st->hist_focus].expr : st->editor.buf;
    closePopup(st);
    st->shift = 0;
    st->alpha = 0;
    st->hist_focus = -1;
    st->mode = MODE_PLOT;
    st->plot_editing_fx = false;
    st->plot_trace_mode = true;
    st->plot_trace_branch = 0;

    // Import only an explicit choice. Disabled slots still belong to the user.
    while (*candidate == ' ') ++candidate;
    if (!*candidate || strstr(candidate, ":=") || strchr(candidate, '[')) candidate = NULL;

    if (candidate != NULL) {
        int target = -1;
        for (int s = 0; s < CALC_PLOT_SLOTS; s++) {
            if (st->plot_expr[s][0] != '\0' && strcmp(st->plot_expr[s], candidate) == 0) {
                target = s;
                break;
            }
        }
        if (target < 0) {
            for (int s = 0; s < CALC_PLOT_SLOTS; ++s) {
                if (!st->plot_expr[s][0]) { target = s; break; }
            }
            if (target < 0) {
                enterSymbMode(st);
                setToast(st, "Slots full - clear one first");
                return;
            }
            copyStrSafe(st->plot_expr[target], sizeof(st->plot_expr[target]), candidate);
            invalidatePlotSlot(st, target);
            st->plot_autocenter_pending = !st->plot_y_fitted;
        }
        st->plot_enabled[target] = true;
        st->plot_trace_fn = target;
    }
    if (requirePlotSlot(st)) resamplePlot(st, false);
}

static void zoomPlot(CalcState *st, double factor) {
    if (st == NULL) return;
    double cx = 0.5 * (st->plot_x_min + st->plot_x_max);
    double cy = 0.5 * (st->plot_y_min + st->plot_y_max);

    if (st->plot_trace_mode) {
        double tx = cx;
        double ty = cy;
        if (plotGetTracePoint(st, &tx, &ty)) {
            cx = tx;
            if (ty >= st->plot_y_min && ty <= st->plot_y_max) {
                cy = ty;
            }
        } else {
            cx = tx;
        }
    }

    double hx = 0.5 * (st->plot_x_max - st->plot_x_min) * factor;
    double hy = 0.5 * (st->plot_y_max - st->plot_y_min) * factor;
    if (hx < 1e-6) hx = 1e-6;
    if (hx > 1e8) hx = 1e8;
    if (hy < 1e-6) hy = 1e-6;
    if (hy > 1e8) hy = 1e8;

    if (!usableAxis(cx - hx, cx + hx) || !usableAxis(cy - hy, cy + hy)) {
        setToast(st, "Zoom limit");
        return;
    }
    st->plot_x_min = cx - hx;
    st->plot_x_max = cx + hx;
    st->plot_y_min = cy - hy;
    st->plot_y_max = cy + hy;
    if (st->plot_trace_mode) {
        st->trace_px = PLOT_W / 2;
        st->trace_exact_x = NAN;
    }
    st->plot_y_fitted = false;
    resamplePlot(st, false);
}

/* ============================================================================
 * Async CAS Evaluation Helpers
 * ============================================================================ */

static bool startEval(CalcState *st, const char *expr, bool approx) {
    if (st == NULL || expr == NULL) return false;
    bool from_editor = expr == st->editor.buf;
    while (*expr == ' ') expr++;
    if (*expr == '\0') return false;

    if (!st->engine.isReady()) {
        setToast(st, L("CAS initializing...", "CAS \xB3\xF5\xCA\xBC\xBB\xAF..."));
        return false;
    }
    if (st->eval_pending || st->engine.isBusy()) {
        setToast(st, L("Busy - press [ON] to cancel", "\xBC\xC6\xCB\xE3\xD6\xD0 - [ON]\xC8\xA1\xCF\xFB"));
        return false;
    }

    if (st->engine.beginEval(expr, approx, st->deg_mode)) {
        copyStrSafe(st->pending_expr, sizeof(st->pending_expr), expr);
        st->eval_pending = true;
        st->eval_from_editor = from_editor;
    } else {
        st->eval_pending = false;
        setToast(st, "CAS engine busy");
    }
    refreshIndicators(st, false);
    st->dirty_mask |= (CALC_DIRTY_TOP | CALC_DIRTY_HIST | CALC_DIRTY_ED);
    return st->eval_pending;
}

static void handleToggleSD(CalcState *st) {
    if (st == NULL) return;
    int idx = st->hist_focus;
    if (idx < 0 || idx >= st->hist_count) {
        st->approx_mode = !st->approx_mode;
        config_set_calc_approx(st->approx_mode);
        st->dirty_mask |= CALC_DIRTY_TOP;
        if (st->editor.len != 0 || st->hist_count == 0) {
            return;
        }
        idx = st->hist_count - 1;
    }

    CalcHistEntry &entry = st->hist[idx];
    if (entry.is_error || !entry.toggle()) {
        setToast(st, "No saved conversion");
        st->dirty_mask |= CALC_DIRTY_HIST;
        return;
    }

    entry.is_approx = !entry.is_approx;
    entry.layout_valid = false;
    entry.layout_inner_w = 0;
    st->hist_hscroll = 0;
    st->history_dirty = true;
    st->dirty_mask |= CALC_DIRTY_HIST;
}

static void refreshCatalogFilter(CalcState *st) {
    if (st == NULL) return;
    st->cat_match_count = calcCatalogFilter(st->cat_id, st->cat_query, st->cat_matches, 140);
    st->popup_sel = 0;
    st->cat_scroll = 0;
}

static void openCatalogPopup(CalcState *st) {
    if (st == NULL) return;
    st->shift = 0;
    st->popup = POPUP_CATALOG;
    st->cat_id = CAT_ALL;
    st->cat_query[0] = '\0';
    st->cat_query_len = 0;
    refreshCatalogFilter(st);
    st->dirty_mask = CALC_DIRTY_FULL;
}

static void openVarsPopup(CalcState *st) {
    if (st == NULL) return;
    st->shift = 0;
    if (!st->engine.isReady() || st->engine.isBusy() || st->vars_pending ||
        st->purge_pending || !st->engine.beginListVars()) {
        setToast(st, "Wait for CAS");
        return;
    }
    st->vars_pending = true;
    st->vars_list.count = 0;
    st->popup = POPUP_VARS;
    st->popup_sel = 0;
    st->vars_scroll = 0;
    st->dirty_mask = CALC_DIRTY_FULL;
}

static void openPrettyPopup(CalcState *st, int hist_idx) {
    if (st == NULL || st->hist_count <= 0) {
        setToast(st, "No result to view");
        return;
    }
    if (hist_idx < 0 || hist_idx >= st->hist_count) {
        hist_idx = st->hist_count - 1;
    }
    closePopup(st);
    st->shift = 0;
    st->popup = POPUP_PRETTY;
    st->pretty_hist_idx = hist_idx;
    st->pretty_view_mode = 0;
    st->pretty_pan_x = 0;
    st->pretty_pan_y = 0;
    st->dirty_mask = CALC_DIRTY_FULL;
}

static bool requestGrid(CalcState *st, CalcGridCommand cmd) {
    GridEditor &ed = st->grid;
    ed.data.cmd = cmd;
    if (!st->engine.beginGrid(ed.data, st->deg_mode)) {
        setToast(st, "Wait for CAS");
        return false;
    }
    ed.pending = true;
    st->dirty_mask = CALC_DIRTY_FULL;
    return true;
}

static void openGrid(CalcState *st, bool matrix) {
    closePopup(st);
    st->grid = GridEditor{};
    st->grid.data.matrix = matrix;
    st->grid.data.slot = st->last_slot[matrix];
    if (!requestGrid(st, GRID_INDEX)) return;
    st->alpha = 0;
    st->popup = matrix ? POPUP_MATRIX : POPUP_LIST;
    st->toast_until_ms = 0;
}

static void openCharsPopup(CalcState *st) {
    if (st == NULL) return;
    closePopup(st);
    st->shift = 0;
    st->popup = POPUP_CHARS;
    st->popup_sel = 0;
    st->dirty_mask = CALC_DIRTY_FULL;
}

static void formatSetupValue(double v, char *out, size_t size) {
    // Keep simple decimals readable and preserve the original double on OK.
    snprintf(out, size, "%.12g", v);
    if (strtod(out, NULL) != v) snprintf(out, size, "%.17g", v);
}

static void openPlotSetupPopup(CalcState *st) {
    if (st == NULL) return;
    closePopup(st);
    st->shift = 0;
    st->popup = POPUP_PLOT_SETUP;
    st->form_sel = 0;
    formatSetupValue(st->plot_x_min, st->form_buf[0], sizeof(st->form_buf[0]));
    formatSetupValue(st->plot_x_max, st->form_buf[1], sizeof(st->form_buf[1]));
    formatSetupValue(st->plot_y_min, st->form_buf[2], sizeof(st->form_buf[2]));
    formatSetupValue(st->plot_y_max, st->form_buf[3], sizeof(st->form_buf[3]));
    st->dirty_mask = CALC_DIRTY_FULL;
}

static void openNumSetupPopup(CalcState *st) {
    if (st == NULL) return;
    closePopup(st);
    st->shift = 0;
    st->popup = POPUP_NUM_SETUP;
    st->form_sel = 0;
    formatSetupValue(st->table_x0, st->form_buf[0], sizeof(st->form_buf[0]));
    double step = (st->table_custom_step > 0.0)
                      ? st->table_custom_step
                      : kTableSteps[st->table_step_idx % TABLE_STEP_COUNT];
    formatSetupValue(step, st->form_buf[1], sizeof(st->form_buf[1]));
    st->dirty_mask = CALC_DIRTY_FULL;
}

static void openJumpXPopup(CalcState *st) {
    if (st == NULL) return;
    closePopup(st);
    st->shift = 0;
    st->popup = POPUP_JUMP_X;
    st->form_sel = 0;
    st->form_buf[0][0] = '\0';
    st->dirty_mask = CALC_DIRTY_FULL;
}

static void openModesPopup(CalcState *st) {
    if (st == NULL) return;
    closePopup(st);
    st->shift = 0;
    st->popup = POPUP_MODES;
    st->popup_sel = 0;
    st->dirty_mask = CALC_DIRTY_FULL;
}

static void openHelpPopup(CalcState *st) {
    if (st == NULL) return;
    closePopup(st);
    st->shift = 0;
    st->popup = POPUP_HELP;
    st->help_page = 0;
    st->dirty_mask = CALC_DIRTY_FULL;
}

/* ============================================================================
 * Rendering: Top Bar, Softkey Bar, Calc View, Popups, Plot View, Table View
 * ============================================================================ */

static void drawCurveSwatch(UI_Display *disp, int x, int y, int slot, bool enabled) {
    if (slot < 0 || slot >= CALC_PLOT_SLOTS) return;
    if (enabled) {
        disp->draw_rect(x, y, 6, 6, UI_COL_INK, kPlotCurveCol[slot]);
    } else {
        disp->draw_rect(x, y, 6, 6, UI_COL_BORDER, UI_COL_WHITE);
    }
}

static int drawTopPill(UI_Display *disp, int x, int max_x, const char *text,
                       uint8_t fill_col, uint8_t text_col) {
    int tw = disp->measure_text_px(text, 8);
    int pw = tw + 4;
    if (x + pw > max_x) return x;
    disp->draw_round_rect(x, 2, pw, 10, -1, fill_col);
    disp->draw_text_raw(x + 2, 3, 8, text_col, -1, text);
    return x + pw + 2;
}

static void drawTopBar(UI_Display *disp, CalcState *st, double *trace_y = NULL) {
    disp->setClip(0, UI_TOPBAR_Y, LCD_PIX_W - 1, UI_TOPBAR_Y + UI_TOPBAR_H - 1);
    disp->draw_box(0, UI_TOPBAR_Y, LCD_PIX_W - 1, UI_TOPBAR_Y + UI_TOPBAR_H - 1, -1, UI_COL_INK);

    if (st->mode == MODE_CALC) {
        /* Right cluster: HH:MM + battery/USB */
        int rx = LCD_PIX_W - 5;
        uint32_t sec = ll_rtc_get_sec();
        char hm[8];
        snprintf(hm, sizeof(hm), "%02lu:%02lu",
                 (unsigned long)((sec / 3600U) % 24U),
                 (unsigned long)((sec / 60U) % 60U));
        int hm_w = disp->measure_text_px(hm, 8);
        rx -= hm_w;
        disp->draw_text_raw(rx, 3, 8, UI_COL_WHITE, -1, hm);

        rx -= 6;
        uint32_t mv = ll_get_bat_voltage();
        char bat[16];
        if (mv < 400U) {
            copyStrSafe(bat, sizeof(bat), "USB");
        } else {
            snprintf(bat, sizeof(bat), "%lu.%luV",
                     (unsigned long)(mv / 1000U),
                     (unsigned long)((mv % 1000U) / 100U));
        }
        int bat_w = disp->measure_text_px(bat, 8);
        rx -= bat_w;
        disp->draw_text_raw(rx, 3, 8, UI_COL_PILL_BG, -1, bat);

        int max_left = rx - 4;

        /* Left title + compact status pills (y=0 aligns 12px title with 8px pills/clock) */
        const char *title = L("Calc", "\xBC\xC6\xCB\xE3\xC6\xF7");
        disp->draw_text_raw(5, 0, 12, UI_COL_WHITE, -1, title);
        int px = 5 + disp->measure_text_px(title, 12) + 4;
        px = drawTopPill(disp, px, max_left, st->deg_mode ? "DEG" : "RAD",
                         UI_COL_PILL_BG, UI_COL_INK);
        px = drawTopPill(disp, px, max_left, st->approx_mode ? "DEC" : "EXACT",
                         UI_COL_PILL_BG, UI_COL_INK);

        if (st->shift != 0) {
            px = drawTopPill(disp, px, max_left, "SH", UI_COL_WHITE, UI_COL_BLACK);
        }
        if (st->alpha == 1) {
            px = drawTopPill(disp, px, max_left, "A-Z", UI_COL_WHITE, UI_COL_BLACK);
        } else if (st->alpha == 2) {
            px = drawTopPill(disp, px, max_left, "a-z", UI_COL_WHITE, UI_COL_BLACK);
        }
        if (!st->engine.isReady()) {
            px = drawTopPill(disp, px, max_left, "CAS...", UI_COL_WHITE, UI_COL_INK);
        } else if (st->engine.isBusy()) {
            static const char *const kBusyStr[3] = { "BUSY.", "BUSY..", "BUSY..." };
            px = drawTopPill(disp, px, max_left, kBusyStr[st->busy_anim % 3U],
                             UI_COL_WHITE, UI_COL_INK);
        }
    } else if (st->mode == MODE_SYMB) {
        const char *title = L("Symb", "\xBA\xAF\xCA\xFD");
        disp->draw_text_raw(5, 0, 12, UI_COL_WHITE, -1, title);
        int rx = LCD_PIX_W - 4;
        const char *ang = st->deg_mode ? "DEG" : "RAD";
        int ang_w = disp->measure_text_px(ang, 8) + 4;
        rx -= ang_w;
        disp->draw_round_rect(rx, 2, ang_w, 10, -1, UI_COL_PILL_BG);
        disp->draw_text_raw(rx + 2, 3, 8, UI_COL_INK, -1, ang);

        if (st->shift != 0) {
            int sw = disp->measure_text_px("SH", 8) + 4;
            rx -= (sw + 2);
            disp->draw_round_rect(rx, 2, sw, 10, -1, UI_COL_WHITE);
            disp->draw_text_raw(rx + 2, 3, 8, UI_COL_BLACK, -1, "SH");
        } else if (st->alpha != 0) {
            const char *al = (st->alpha == 1) ? "A-Z" : "a-z";
            int aw = disp->measure_text_px(al, 8) + 4;
            rx -= (aw + 2);
            disp->draw_round_rect(rx, 2, aw, 10, -1, UI_COL_WHITE);
            disp->draw_text_raw(rx + 2, 3, 8, UI_COL_BLACK, -1, al);
        }

        int info_x = 5 + disp->measure_text_px(title, 12) + 4;
        int info_w = rx - info_x - 3;
        if (info_w > 12) {
            if (st->plot_editing_fx) {
                snprintf(st->scratch, sizeof(st->scratch), "Edit f%d(x) or eq", st->plot_edit_slot + 1);
            } else {
                snprintf(st->scratch, sizeof(st->scratch), "f1..f4 (%d active)", activePlotCount(st));
            }
            disp->draw_text_clipped(info_x, 3, info_w, 8, UI_COL_PILL_BG, -1, st->scratch);
        }
    } else if (st->mode == MODE_TABLE) {
        const char *title = L("Table", "\xB1\xED\xB8\xF1");
        disp->draw_text_raw(5, 0, 12, UI_COL_WHITE, -1, title);
        char sdx[16];
        if (st->table_custom_step > 0.0) {
            formatCompactNum(st->table_custom_step, sdx, sizeof(sdx));
        } else {
            copyStrSafe(sdx, sizeof(sdx), kTableStepLabels[st->table_step_idx % TABLE_STEP_COUNT]);
        }
        snprintf(st->scratch, sizeof(st->scratch), "dx=%s  %s", sdx, st->deg_mode ? "DEG" : "RAD");
        int sw = disp->measure_text_px(st->scratch, 8);
        disp->draw_text_raw(LCD_PIX_W - 5 - sw, 3, 8, UI_COL_PILL_BG, -1, st->scratch);
    } else {
        /* Plot mode top bar */
        const char *title = L("Plot", "\xBB\xE6\xCD\xBC");
        disp->draw_text_raw(5, 0, 12, UI_COL_WHITE, -1, title);

        /* Right angle pill */
        const char *ang = st->deg_mode ? "DEG" : "RAD";
        int ang_w = disp->measure_text_px(ang, 8) + 4;
        int rx = LCD_PIX_W - 4 - ang_w;
        disp->draw_round_rect(rx, 2, ang_w, 10, -1, UI_COL_PILL_BG);
        disp->draw_text_raw(rx + 2, 3, 8, UI_COL_INK, -1, ang);

        if (st->shift != 0) {
            int sw = disp->measure_text_px("SH", 8) + 4;
            rx -= (sw + 2);
            disp->draw_round_rect(rx, 2, sw, 10, -1, UI_COL_WHITE);
            disp->draw_text_raw(rx + 2, 3, 8, UI_COL_BLACK, -1, "SH");
        }

        int info_x = 5 + disp->measure_text_px(title, 12) + 4;
        int info_w = rx - info_x - 3;
        if (info_w > 12) {
            if (st->plot_trace_mode) {
                double tx = 0.0, ty = NAN;
                plotGetTracePoint(st, &tx, &ty);
                if (trace_y) *trace_y = ty;
                char sx[20], sy[20];
                formatCompactNum(tx, sx, sizeof(sx));
                formatCompactNum(ty, sy, sizeof(sy));
                int fn = plotSlotEnabled(st, st->plot_trace_fn) ? st->plot_trace_fn : firstActivePlotSlot(st);
                if (fn < 0) fn = 0;
                snprintf(st->scratch, sizeof(st->scratch), "f%d x=%s y=%s", fn + 1, sx, sy);
                disp->draw_text_clipped(info_x, 3, info_w, 8, UI_COL_WHITE, -1, st->scratch);
            } else {
                int nx = drawTopPill(disp, info_x, rx - 3, "PAN", UI_COL_WHITE, UI_COL_INK);
                int rem_w = rx - nx - 3;
                if (rem_w > 12) {
                    int fn = firstActivePlotSlot(st);
                    if (fn < 0) fn = 0;
                    snprintf(st->scratch, sizeof(st->scratch), "f%d=%s", fn + 1, st->plot_expr[fn]);
                    disp->draw_text_clipped(nx, 3, rem_w, 8, UI_COL_PILL_BG, -1, st->scratch);
                }
            }
        }
    }

    disp->resetClip();
}

static void drawSoftkeyBar(UI_Display *disp, const CalcState *st) {
    const char *labels[UI_SOFTKEY_COUNT] = { "", "", "", "", "", "" };
    int active_idx = -1;
    bool dim_others = false;

    if (st->popup == POPUP_CONFIRM) {
        labels[4] = "OK";
        labels[5] = "Cancel";
        active_idx = 5;
    } else if (gridPopup(st->popup)) {
        const GridEditor &ed = st->grid;
        const bool mat = ed.data.matrix;
        if (ed.confirm) {
            labels[4] = ed.editing ? "Discard" : "Clear";
            labels[5] = "Cancel";
            active_idx = 5;
        } else if (!ed.pending) {
            labels[0] = !ed.editing ? "Edit" : mat ? (st->shift ? "Row-" : "Row+") : "Add";
            labels[1] = !ed.editing ? "Clear" : mat ? (st->shift ? "Col-" : "Col+") : "Del";
            labels[2] = mat ? kMatOpNames[ed.op] : kListOpNames[ed.op];
            labels[3] = L("Ins", "\xB2\xE5\xC8\xEB");
            labels[4] = ed.editing && !st->shift ? "Save" : "Eval";
            labels[5] = "Back";
            active_idx = ed.editing ? 4 : 0;
        }
    } else if (st->popup == POPUP_CHARS) {
        labels[0] = "";
        labels[1] = "";
        labels[2] = "";
        labels[3] = "";
        labels[4] = L("Ins", "\xB2\xE5\xC8\xEB");
        labels[5] = L("Close", "\xB9\xD8\xB1\xD5");
        active_idx = 4;
    } else if (st->popup == POPUP_PLOT_SETUP) {
        labels[0] = "Std";
        labels[1] = "Trig";
        labels[2] = "1:1";
        labels[3] = "Clr";
        labels[4] = "OK";
        labels[5] = L("Close", "\xB9\xD8\xB1\xD5");
        active_idx = 4;
    } else if (st->popup == POPUP_NUM_SETUP || st->popup == POPUP_JUMP_X) {
        labels[0] = "Clr";
        labels[1] = "";
        labels[2] = "";
        labels[3] = "";
        labels[4] = "OK";
        labels[5] = L("Close", "\xB9\xD8\xB1\xD5");
        active_idx = 4;
    } else if (st->popup == POPUP_MODES) {
        labels[0] = "";
        labels[1] = "";
        labels[2] = "";
        labels[3] = "";
        labels[4] = "Tog";
        labels[5] = L("Close", "\xB9\xD8\xB1\xD5");
        active_idx = 5;
    } else if (st->popup == POPUP_HELP) {
        labels[0] = (st->help_page == 0) ? "Next>" : "<Prev";
        labels[1] = "";
        labels[2] = "";
        labels[3] = "";
        labels[4] = "";
        labels[5] = L("Close", "\xB9\xD8\xB1\xD5");
        active_idx = 5;
    } else if (st->popup == POPUP_PLOT_CALC) {
        labels[0] = "";
        labels[1] = "";
        labels[2] = "";
        labels[3] = "";
        labels[4] = "OK";
        labels[5] = L("Close", "\xB9\xD8\xB1\xD5");
        active_idx = 5;
    } else if (st->popup == POPUP_PRETTY) {
        static const char *const kViewLabels[3] = { "Both", "Res", "In" };
        labels[0] = L("Copy", "\xB8\xB4\xD6\xC6");
        labels[1] = kViewLabels[st->pretty_view_mode % 3];
        labels[2] = "S<>D";
        labels[3] = (st->pretty_hist_idx > 0) ? "<Prev" : "";
        labels[4] = (st->pretty_hist_idx + 1 < st->hist_count) ? "Next>" : "";
        labels[5] = L("Close", "\xB9\xD8\xB1\xD5");
        active_idx = 5;
    } else if (st->popup == POPUP_VARS) {
        labels[0] = L("Ins", "\xB2\xE5\xC8\xEB");
        labels[1] = "";
        labels[2] = "";
        labels[3] = L("Del", "\xC9\xBE\xB3\xFD");
        labels[4] = "";
        labels[5] = L("Close", "\xB9\xD8\xB1\xD5");
        active_idx = 5;
    } else if (st->popup == POPUP_CATALOG) {
        labels[0] = "<Cat";
        labels[1] = "Cat>";
        labels[2] = "Clr";
        labels[3] = "";
        labels[4] = L("Ins", "\xB2\xE5\xC8\xEB");
        labels[5] = L("Close", "\xB9\xD8\xB1\xD5");
        active_idx = 5;
    } else if (st->popup != POPUP_NONE) {
        labels[0] = "CAS";
        labels[1] = L("Cat", "\xC4\xBF\xC2\xBC");
        labels[2] = "";
        labels[3] = "";
        labels[4] = st->plot_editing_fx ? "Ins" : L("Menu", "\xB2\xCB\xB5\xA5");
        labels[5] = L("Close", "\xB9\xD8\xB1\xD5");
        active_idx = 5;
        dim_others = true;
    } else if (st->mode == MODE_SYMB) {
        if (st->plot_editing_fx) {
            labels[0] = "Clr";
            labels[1] = L("Func", "\xBA\xAF\xCA\xFD");
            labels[2] = "y";
            labels[3] = "=";
            labels[4] = "OK";
            labels[5] = L("Back", "\xB7\xB5\xBB\xD8");
            active_idx = 4;
        } else {
            labels[0] = L("Edit", "\xB1\xE0\xBC\xAD");
            labels[1] = "Chk";
            labels[2] = "Clr";
            labels[3] = "Win";
            labels[4] = L("Plot", "\xBB\xE6\xCD\xBC");
            labels[5] = L("Calc", "\xBC\xC6\xCB\xE3");
            active_idx = 4;
        }
    } else if (st->mode == MODE_TABLE) {
        labels[0] = "PgUp";
        labels[1] = "PgDn";
        labels[2] = "x=0";
        labels[3] = "dx<>";
        labels[4] = (activePlotCount(st) > 2) ? "Cols" : L("Plot", "\xBB\xE6\xCD\xBC");
        labels[5] = L("Back", "\xB7\xB5\xBB\xD8");
        active_idx = 4;
    } else if (st->mode == MODE_PLOT) {
        labels[0] = st->plot_trace_mode ? L("Trace", "\xD7\xB7\xD7\xD9") : L("Pan", "\xC6\xBD\xD2\xC6");
        labels[1] = "Z+";
        labels[2] = "Z-";
        labels[3] = st->plot_y_fitted ? "1:1" : L("Auto", "\xCA\xCA\xD3\xA6");
        labels[4] = "Symb";
        labels[5] = L("Back", "\xB7\xB5\xBB\xD8");
        active_idx = 0;
    } else if (st->hist_focus >= 0) {
        labels[0] = "CopyE";
        labels[1] = "CopyR";
        labels[2] = "S<>D";
        labels[3] = L("2D", "\xB9\xAB\xCA\xBD");
        labels[4] = L("Del", "\xC9\xBE\xB3\xFD");
        labels[5] = L("Edit", "\xB1\xE0\xBC\xAD");
    } else {
        labels[0] = "CAS";
        labels[1] = L("Func", "\xBA\xAF\xCA\xFD");
        labels[2] = "S<>D";
        labels[3] = st->deg_mode ? L("Deg", "\xBD\xC7\xB6\xC8") : L("Rad", "\xBB\xA1\xB6\xC8");
        labels[4] = L("Menu", "\xB2\xCB\xB5\xA5");
        labels[5] = L("Plot", "\xBB\xE6\xCD\xBC");
    }

    disp->setClip(0, UI_SOFTKEY_Y, LCD_PIX_W - 1, LCD_PIX_H - 1);
    disp->draw_hline(0, LCD_PIX_W - 1, UI_SOFTKEY_Y, UI_COL_BORDER);

    for (int i = 0; i < UI_SOFTKEY_COUNT; i++) {
        int x0 = (i * LCD_PIX_W) / UI_SOFTKEY_COUNT;
        int x1 = ((i + 1) * LCD_PIX_W) / UI_SOFTKEY_COUNT - 1;
        int w = x1 - x0 + 1;
        bool is_active = (i == active_idx);

        if (is_active) {
            disp->draw_box((uint32_t)x0, UI_SOFTKEY_Y, (uint32_t)x1, LCD_PIX_H - 1, -1, UI_COL_INK);
        } else {
            disp->draw_box((uint32_t)x0, UI_SOFTKEY_Y + 1, (uint32_t)x1, LCD_PIX_H - 1, -1, UI_COL_SURFACE);
            if (i + 1 < UI_SOFTKEY_COUNT && (i + 1) != active_idx) {
                disp->draw_vline(x1, UI_SOFTKEY_Y + 2, LCD_PIX_H - 2, UI_COL_BORDER);
            }
        }

        if (labels[i] != NULL && labels[i][0] != '\0') {
            uint8_t fg = is_active ? UI_COL_WHITE : (dim_others ? UI_COL_MUTED : UI_COL_TEXT);
            disp->draw_text_centered(x0 + 1, UI_SOFTKEY_Y + 1, w - 2, 12, fg, -1, labels[i]);
        }
    }

    disp->resetClip();
}

static void drawEditorBox(UI_Display *disp, const CalcEditor *ed,
                          int box_x, int box_y, int box_w, int box_h,
                          int text_x, int text_y, int vis_chars,
                          bool focused, bool cursor_vis) {
    disp->draw_round_rect(box_x, box_y, box_w, box_h,
                          focused ? UI_COL_INK : UI_COL_BORDER, UI_COL_WHITE);

    disp->setClip(box_x + 2, box_y + 1, box_x + box_w - 3, box_y + box_h - 2);

    /* Subtle horizontal scroll hints */
    if (ed->scroll > 0) {
        disp->draw_vline(box_x + 2, text_y + 2, text_y + 9, UI_COL_MUTED);
    }
    if (ed->scroll + vis_chars < ed->len) {
        disp->draw_vline(box_x + box_w - 3, text_y + 2, text_y + 9, UI_COL_MUTED);
    }

    int x = text_x;
    int end_idx = ed->scroll + vis_chars;
    if (end_idx > ed->len) end_idx = ed->len;
    for (int i = ed->scroll; i < end_idx; i++) {
        disp->draw_char_ascii(x, text_y, ed->buf[i], 12, UI_COL_INK, -1);
        x += 6;
    }

    if (focused && cursor_vis) {
        int col = ed->cursor - ed->scroll;
        if (col >= 0 && col <= vis_chars) {
            int cx = text_x + col * 6;
            if (cx + 1 <= box_x + box_w - 3) {
                disp->draw_rect(cx, text_y, 2, 12, -1, UI_COL_INK);
            }
        }
    }

    disp->resetClip();
}

static void measureHistCard(CalcHistEntry *e, int inner_w, CalcHistCardLayout *out) {
    if (e->layout_valid && (int)e->layout_inner_w == inner_w) {
        *out = e->layout;
        return;
    }

    memset(out, 0, sizeof(*out));
    out->top_h = 10;
    out->res_h = 13;

    if (!e->is_error && calcPrettyHasRichMath(e->result)) {
        if (calcPrettyMeasure(e->result, false, &out->rb) && out->rb.ok && out->rb.height <= 38) {
            out->res_is_2d = true;
            out->res_small = false;
        } else if (calcPrettyMeasure(e->result, true, &out->rb) && out->rb.ok) {
            out->res_is_2d = true;
            out->res_small = true;
        }
    }

    /* For tall 2D outputs (e.g. 3x3/4x4 matrices), keep top input compact 1-line text
     * so maximum vertical room inside the 77px history area goes to the matrix itself. */
    bool tall_result = out->res_is_2d && out->rb.height > 34;
    if (!tall_result && calcPrettyHasRichMath(e->expr) &&
        calcPrettyMeasure(e->expr, true, &out->eb) &&
        out->eb.ok && out->eb.height <= 26 && out->eb.width <= inner_w - 8) {
        out->top_is_2d = true;
        out->top_h = out->eb.height + 2;
        if (out->top_h < 10) out->top_h = 10;
    }

    if (out->res_is_2d) {
        int max_res_h = 77 - out->top_h - 4;
        if (max_res_h < 13) max_res_h = 13;
        int h = out->rb.height + 2;
        if (h < 13) h = 13;
        if (h > max_res_h) h = max_res_h;
        out->res_h = h;
        out->res_clipped = (out->rb.height + 2 > max_res_h || out->rb.width > inner_w - 14);
    }

    int ch = out->top_h + out->res_h + 4;
    if (ch < 25) ch = 25;
    if (ch > 77) ch = 77;
    out->card_h = ch;

    e->layout = *out;
    e->layout_inner_w = (int16_t)inner_w;
    e->layout_valid = true;
}

static void drawHistPlainResult(UI_Display *disp, CalcState *st, const CalcHistEntry &entry,
                                bool focused, int card_x, int card_w, int y) {
    const int inner_x = card_x + 6;
    const int inner_w = card_w - 11;
    const char *prefix = entry.is_error ? "[!] " : (entry.is_approx ? "~ " : "= ");
    const uint8_t fg = entry.is_error ? UI_COL_MUTED : UI_COL_INK;
    size_t pfx_len = strlen(prefix);
    memcpy(st->scratch, prefix, pfx_len);
    if (entry.is_error) {
        copyStrSafe(st->scratch + pfx_len, sizeof(st->scratch) - pfx_len, entry.result);
    } else {
        calcFormatPlainDisplay(entry.result, st->scratch + pfx_len, sizeof(st->scratch) - pfx_len);
    }

    const int width = disp->measure_text_px(st->scratch, 12);
    if (width <= inner_w) {
        disp->draw_text_raw(card_x + card_w - 5 - width, y, 12, fg, -1, st->scratch);
        return;
    }

    int end = (int)strlen(st->scratch) - inner_w / 6;
    if (end < 0) end = 0;
    int scroll = 0;
    if (focused) {
        scroll = st->hist_hscroll;
        if (scroll > end) scroll = end;
        st->hist_hscroll = scroll;
    }
    disp->draw_text_clipped(inner_x, y, inner_w, 12, fg, -1, st->scratch + scroll);
    if (focused && scroll > 0) {
        disp->draw_char_ascii(card_x + 2, y + 3, '<', 8, UI_COL_MUTED, UI_COL_SURFACE);
    }
    if (focused && scroll < end) {
        disp->draw_char_ascii(card_x + card_w - 7, y + 3, '>', 8, UI_COL_MUTED, UI_COL_SURFACE);
    }
}

static void drawCalcHistory(UI_Display *disp, CalcState *st) {
    disp->setClip(0, CALC_HIST_Y0, LCD_PIX_W - 1, CALC_HIST_Y1);
    disp->draw_box(0, CALC_HIST_Y0, LCD_PIX_W - 1, CALC_HIST_Y1, -1, UI_COL_WHITE);

    if (st->hist_count == 0) {
        disp->draw_round_rect(8, 22, 240, 62, UI_COL_BORDER, UI_COL_SURFACE);
        disp->draw_text_centered(12, 24, 232, 12, UI_COL_INK, -1, "ExistOS CAS");
        disp->draw_hline(24, 231, 38, UI_COL_PILL_BG);
        disp->draw_text_centered(12, 43, 232, 8, UI_COL_MUTED, -1,
                                 "diff(sin(x),x)   int(x^2,x)");
        disp->draw_text_centered(12, 54, 232, 8, UI_COL_MUTED, -1,
                                 "solve(x^2-2=0,x)   factor(x^4-1)");
        disp->draw_text_centered(12, 68, 232, 8, UI_COL_TEXT, -1,
                                 "[F1] CAS  [F2] Func  [F6] Plot");
    } else if (!st->pretty_mode) {
        bool has_sb = (st->hist_count > CALC_HIST_VISIBLE);
        int card_x = 3;
        int card_w = has_sb ? 245 : 250;
        int visible = (st->hist_count < CALC_HIST_VISIBLE) ? st->hist_count : CALC_HIST_VISIBLE;
        int first_slot = CALC_HIST_VISIBLE - visible;

        for (int i = 0; i < visible; i++) {
            int idx = st->hist_scroll + i;
            if (idx < 0 || idx >= st->hist_count) continue;
            const CalcHistEntry *e = &st->hist[idx];
            bool focused = (idx == st->hist_focus);
            int card_y = 15 + (first_slot + i) * CALC_HIST_ITEM_STRIDE;

            if (focused) {
                disp->draw_round_rect(card_x, card_y, card_w, CALC_HIST_ITEM_H,
                                      UI_COL_INK, UI_COL_SURFACE);
                disp->draw_rect(card_x + 1, card_y + 2, 2, CALC_HIST_ITEM_H - 4,
                                -1, UI_COL_INK);
            } else if (i + 1 < visible) {
                disp->draw_hline(card_x + 4, card_x + card_w - 5,
                                 card_y + CALC_HIST_ITEM_H, UI_COL_PILL_BG);
            }

            /* Top sub-row: "> expr" left-aligned */
            int inner_x = card_x + 6;
            int inner_w = card_w - 11;
            snprintf(st->scratch, sizeof(st->scratch), "> %s", e->expr);
            disp->draw_text_clipped(inner_x, card_y + 2, inner_w, 8, UI_COL_MUTED, -1, st->scratch);

            drawHistPlainResult(disp, st, *e, focused, card_x, card_w, card_y + 10);
        }

        if (has_sb) {
            disp->draw_scrollbar(251, 16, 75,
                                 (uint32_t)st->hist_count,
                                 (uint32_t)CALC_HIST_VISIBLE,
                                 (uint32_t)st->hist_scroll);
        }
    } else {
        /* Inline Adaptive 2D Natural Display Mode */
        const int avail_h = 77; /* y = 15..91 */
        bool has_sb = (st->hist_count > 1);
        int card_x = 3;
        int card_w = has_sb ? 245 : 250;
        int inner_x = card_x + 6;
        int inner_w = card_w - 11;

        /* Pack visible cards (up to 3 fit in 77px) */
        int vis_idx[CALC_HIST_VISIBLE];
        CalcHistCardLayout vis_lay[CALC_HIST_VISIBLE];
        int vis_cnt = 0;
        int total_h = 0;

        if (st->hist_focus < 0 || st->hist_focus >= st->hist_count) {
            /* Editor focused: anchor newest entries at bottom */
            for (int idx = st->hist_count - 1; idx >= 0 && vis_cnt < CALC_HIST_VISIBLE; idx--) {
                CalcHistCardLayout lay;
                measureHistCard(&st->hist[idx], inner_w, &lay);
                int need = lay.card_h + ((vis_cnt > 0) ? 1 : 0);
                if (vis_cnt > 0 && total_h + need > avail_h) break;
                vis_idx[vis_cnt] = idx;
                vis_lay[vis_cnt] = lay;
                vis_cnt++;
                total_h += need;
            }
            /* Reverse so vis_idx[0..vis_cnt-1] is oldest -> newest */
            for (int i = 0; i < vis_cnt / 2; i++) {
                int ti = vis_idx[i];
                vis_idx[i] = vis_idx[vis_cnt - 1 - i];
                vis_idx[vis_cnt - 1 - i] = ti;
                CalcHistCardLayout tl = vis_lay[i];
                vis_lay[i] = vis_lay[vis_cnt - 1 - i];
                vis_lay[vis_cnt - 1 - i] = tl;
            }
        } else {
            /* Browsing history: guarantee hist_focus is visible */
            const int f = st->hist_focus;
            vis_idx[0] = f;
            measureHistCard(&st->hist[f], inner_w, &vis_lay[0]);
            vis_cnt = 1;
            total_h = vis_lay[0].card_h;

            /* Expand downward first, then upward */
            for (int idx = f + 1; idx < st->hist_count && vis_cnt < CALC_HIST_VISIBLE; idx++) {
                measureHistCard(&st->hist[idx], inner_w, &vis_lay[vis_cnt]);
                const int need = 1 + vis_lay[vis_cnt].card_h;
                if (total_h + need > avail_h) break;
                vis_idx[vis_cnt++] = idx;
                total_h += need;
            }
            for (int idx = f - 1; idx >= 0 && vis_cnt < CALC_HIST_VISIBLE; idx--) {
                CalcHistCardLayout play;
                measureHistCard(&st->hist[idx], inner_w, &play);
                if (total_h + 1 + play.card_h > avail_h) break;
                for (int i = vis_cnt; i > 0; i--) {
                    vis_idx[i] = vis_idx[i - 1];
                    vis_lay[i] = vis_lay[i - 1];
                }
                vis_idx[0] = idx;
                vis_lay[0] = play;
                vis_cnt++;
                total_h += 1 + play.card_h;
            }
        }

        if (vis_cnt > 0) {
            st->hist_scroll = vis_idx[0];
        }
        bool show_sb = (vis_cnt < st->hist_count);
        int cur_y = 15 + (avail_h - total_h);
        if (cur_y < 15) cur_y = 15;

        for (int i = 0; i < vis_cnt; i++) {
            int idx = vis_idx[i];
            const CalcHistEntry *e = &st->hist[idx];
            const CalcHistCardLayout &lay = vis_lay[i];
            bool focused = (idx == st->hist_focus);
            int card_y = cur_y;

            if (focused) {
                disp->draw_round_rect(card_x, card_y, card_w, lay.card_h,
                                      UI_COL_INK, UI_COL_SURFACE);
                disp->draw_rect(card_x + 1, card_y + 2, 2, lay.card_h - 4,
                                -1, UI_COL_INK);
            } else if (i + 1 < vis_cnt) {
                disp->draw_hline(card_x + 4, card_x + card_w - 5,
                                 card_y + lay.card_h, UI_COL_PILL_BG);
            }

            /* Top sub-row: Input expression (compact 2D or 8px text) */
            int top_y = card_y + 2;
            if (lay.top_is_2d) {
                int my = top_y + lay.eb.baseline - 6;
                if (my < top_y) my = top_y;
                disp->draw_char_ascii(inner_x, my, '>', 8, UI_COL_MUTED, -1);
                calcPrettyRenderEx(disp, e->expr,
                                   inner_x + 8, top_y, inner_w - 8, lay.top_h,
                                   0, 0, PRETTY_ALIGN_LEFT, true, UI_COL_TEXT, NULL);
                disp->setClip(0, CALC_HIST_Y0, LCD_PIX_W - 1, CALC_HIST_Y1);
            } else {
                snprintf(st->scratch, sizeof(st->scratch), "> %s", e->expr);
                disp->draw_text_clipped(inner_x, top_y, inner_w, 8, UI_COL_MUTED, -1, st->scratch);
            }

            /* Bottom sub-row: Output result (2D right-aligned/pannable or 1D fallback) */
            int res_y = top_y + lay.top_h + 1;
            if (lay.res_is_2d) {
                char pfx = e->is_approx ? '~' : '=';
                int draw_top = (lay.rb.height <= lay.res_h)
                                   ? (res_y + (lay.res_h - lay.rb.height) / 2)
                                   : (res_y + 1);
                int pfx_y = draw_top + lay.rb.baseline - 9;
                if (pfx_y < res_y) pfx_y = res_y;
                if (pfx_y + 12 > res_y + lay.res_h) pfx_y = res_y + lay.res_h - 12;

                if (lay.rb.width <= inner_w - 12) {
                    int rx = card_x + card_w - 5 - lay.rb.width;
                    disp->draw_char_ascii(rx - 10, pfx_y, pfx, 12, UI_COL_MUTED, -1);
                    calcPrettyRenderEx(disp, e->result,
                                       rx, res_y, lay.rb.width, lay.res_h,
                                       0, 0, PRETTY_ALIGN_LEFT, lay.res_small, UI_COL_INK, NULL);
                    disp->setClip(0, CALC_HIST_Y0, LCD_PIX_W - 1, CALC_HIST_Y1);
                } else {
                    int vw = inner_w - 12;
                    int max_px = lay.rb.width - vw + 4;
                    if (max_px < 0) max_px = 0;
                    int pan = 0;
                    if (focused) {
                        pan = st->hist_hscroll * 10;
                        if (pan > max_px) {
                            pan = max_px;
                            st->hist_hscroll = (max_px + 9) / 10;
                        }
                    }
                    disp->draw_char_ascii(inner_x, pfx_y, pfx, 12, UI_COL_MUTED, -1);
                    calcPrettyRenderEx(disp, e->result,
                                       inner_x + 10, res_y, vw, lay.res_h,
                                       pan, 0, PRETTY_ALIGN_LEFT, lay.res_small, UI_COL_INK, NULL);
                    disp->setClip(0, CALC_HIST_Y0, LCD_PIX_W - 1, CALC_HIST_Y1);
                    if (focused) {
                        if (pan > 0) {
                            disp->draw_char_ascii(card_x + 2, res_y + lay.res_h / 2 - 4, '<', 8, UI_COL_MUTED, UI_COL_SURFACE);
                        }
                        if (pan < max_px) {
                            disp->draw_char_ascii(card_x + card_w - 7, res_y + lay.res_h / 2 - 4, '>', 8, UI_COL_MUTED, UI_COL_SURFACE);
                        }
                    }
                }
                if (lay.rb.height + 2 > lay.res_h) {
                    disp->draw_char_ascii(card_x + card_w - 7, res_y + lay.res_h - 8, 'v', 8, UI_COL_MUTED,
                                          focused ? UI_COL_SURFACE : UI_COL_WHITE);
                }
            } else {
                drawHistPlainResult(disp, st, *e, focused, card_x, card_w, res_y);
            }

            cur_y += lay.card_h + 1;
        }

        if (show_sb) {
            disp->draw_scrollbar(251, 16, 75,
                                 (uint32_t)st->hist_count,
                                 (uint32_t)(vis_cnt > 0 ? vis_cnt : 1),
                                 (uint32_t)st->hist_scroll);
        }
    }

    /* Floating busy strip or transient toast at bottom of history area */
    if (st->engine.isBusy()) {
        disp->draw_round_rect(25, 75, 208, 16, -1, UI_COL_BORDER);
        disp->draw_round_rect(24, 74, 208, 16, UI_COL_INK, UI_COL_WHITE);
        disp->draw_text_centered(28, 78, 200, 8, UI_COL_INK, -1, "Computing... [ON] Cancel");
    } else if (st->toast_until_ms != 0U &&
               (int32_t)(ll_get_time_ms() - st->toast_until_ms) < 0) {
        int tw = disp->measure_text_px(st->toast_msg, 8) + 14;
        if (tw < 92) tw = 92;
        if (tw > 224) tw = 224;
        int tx = (LCD_PIX_W - tw) / 2;
        disp->draw_round_rect(tx, 76, tw, 14, UI_COL_INK, UI_COL_INK);
        disp->draw_text_centered(tx + 4, 79, tw - 8, 8, UI_COL_WHITE, -1, st->toast_msg);
    }

    disp->resetClip();
}

static void drawCalcPopup(UI_Display *disp, CalcState *st) {
    if (st->popup == POPUP_NONE) return;

    if (st->popup == POPUP_CONFIRM) {
        disp->draw_round_rect(12, 37, 232, 50, UI_COL_INK, UI_COL_WHITE);
        disp->draw_text_centered(15, 46, 226, 12, UI_COL_INK, -1,
                                 st->popup_sel == 7 ? "Clear all history?" : "Erase all vars incl. M1-L9?");
        disp->draw_text_centered(15, 66, 226, 8, UI_COL_MUTED, -1, "ENTER / F5: OK     F6: Cancel");
    } else if (st->popup == POPUP_CAS || st->popup == POPUP_FUNC) {
        const CalcTemplateItem *items =
            (st->popup == POPUP_CAS) ? kCasTemplates : kFuncTemplates;
        const int count =
            (st->popup == POPUP_CAS) ? CAS_TEMPLATE_COUNT : FUNC_TEMPLATE_COUNT;
        const char *title =
            (st->popup == POPUP_CAS) ? "CAS Templates" : "Math Functions";

        const int mx = 10;
        const int my = 17;
        const int mw = 236;
        const int mh = 92;

        disp->draw_round_rect(mx + 2, my + 2, mw, mh, -1, UI_COL_BORDER);
        disp->draw_round_rect(mx, my, mw, mh, UI_COL_INK, UI_COL_WHITE);
        disp->draw_rect(mx + 1, my + 1, mw - 2, 13, -1, UI_COL_INK);

        disp->draw_text_raw(mx + 6, my + 4, 8, UI_COL_WHITE, -1, title);
        disp->draw_text_raw(mx + mw - 72, my + 4, 8, UI_COL_PILL_BG, -1, "1-0 / ENTER");

        for (int i = 0; i < count; i++) {
            int row = i / 2;
            int col = i % 2;
            int cx = mx + 4 + col * 116;
            int cy = my + 17 + row * 14;
            int cw = 112;
            int ch = 13;
            bool sel = (i == st->popup_sel);

            if (sel) {
                disp->draw_round_rect(cx, cy, cw, ch, UI_COL_INK, UI_COL_FOCUS_BG);
            } else if ((row & 1) != 0) {
                disp->draw_round_rect(cx, cy, cw, ch, -1, UI_COL_ALT_ROW);
            }

            char digit = (i < 9) ? (char)('1' + i) : '0';
            snprintf(st->scratch, sizeof(st->scratch), "%c %s", digit, items[i].label);
            disp->draw_text_clipped(cx + 3, cy + 3, cw - 6, 8,
                                    sel ? UI_COL_WHITE : UI_COL_TEXT, -1, st->scratch);
        }
    } else if (st->popup == POPUP_MENU) {
        const int mx = 28;
        const int my = 15;
        const int mw = 200;
        const int mh = 96;
        const int vis = 6;

        disp->draw_round_rect(mx + 2, my + 2, mw, mh, -1, UI_COL_BORDER);
        disp->draw_round_rect(mx, my, mw, mh, UI_COL_INK, UI_COL_WHITE);
        disp->draw_rect(mx + 1, my + 1, mw - 2, 13, -1, UI_COL_INK);

        disp->draw_text_raw(mx + 6, my + 4, 8, UI_COL_WHITE, -1, "Menu");
        disp->draw_text_raw(mx + mw - 66, my + 4, 8, UI_COL_PILL_BG, -1, "1-9 / OK");

        int scroll = 0;
        if (st->popup_sel >= vis) scroll = st->popup_sel - vis + 1;
        if (scroll > MENU_ITEM_COUNT - vis) scroll = MENU_ITEM_COUNT - vis;

        const char *const *items = isCn() ? kMenuItemsCn : kMenuItemsEn;
        for (int r = 0; r < vis; r++) {
            int i = scroll + r;
            if (i >= MENU_ITEM_COUNT) break;
            int ry = my + 16 + r * 13;
            bool sel = (i == st->popup_sel);
            if (sel) {
                disp->draw_round_rect(mx + 4, ry, mw - 12, 13, UI_COL_INK, UI_COL_FOCUS_BG);
            } else if ((r & 1) != 0) {
                disp->draw_rect(mx + 4, ry, mw - 12, 13, -1, UI_COL_ALT_ROW);
            }
            const char *lbl = items[i];
            snprintf(st->scratch, sizeof(st->scratch), "%d. %s", i + 1, lbl);
            disp->draw_text_clipped(mx + 8, ry, mw - 20, 12,
                                    sel ? UI_COL_WHITE : UI_COL_TEXT, -1, st->scratch);
        }
        disp->draw_scrollbar(mx + mw - 6, my + 16, vis * 13, MENU_ITEM_COUNT, vis, (uint32_t)scroll);
    } else if (st->popup == POPUP_CATALOG) {
        const int mx = 6;
        const int my = 15;
        const int mw = 244;
        const int mh = 95;
        const int vis = 5;

        disp->draw_round_rect(mx + 2, my + 2, mw, mh, -1, UI_COL_BORDER);
        disp->draw_round_rect(mx, my, mw, mh, UI_COL_INK, UI_COL_WHITE);
        disp->draw_rect(mx + 1, my + 1, mw - 2, 13, -1, UI_COL_INK);

        snprintf(st->scratch, sizeof(st->scratch), "CAS [%s] %s_",
                 calcCatalogCatName(st->cat_id), st->cat_query);
        disp->draw_text_clipped(mx + 5, my + 4, mw - 42, 8, UI_COL_WHITE, -1, st->scratch);
        char ccnt[12];
        snprintf(ccnt, sizeof(ccnt), "%d", st->cat_match_count);
        int cw = disp->measure_text_px(ccnt, 8);
        disp->draw_text_raw(mx + mw - 5 - cw, my + 4, 8, UI_COL_PILL_BG, -1, ccnt);

        if (st->cat_match_count <= 0) {
            disp->draw_text_centered(mx + 6, my + 38, mw - 12, 8, UI_COL_MUTED, -1, "No matching commands");
        } else {
            for (int r = 0; r < vis; r++) {
                int idx = st->cat_scroll + r;
                if (idx >= st->cat_match_count) break;
                const CalcCatalogEntry *e = calcCatalogGet((int)st->cat_matches[idx]);
                if (e == NULL) continue;
                int ry = my + 16 + r * 13;
                bool sel = (idx == st->popup_sel);
                if (sel) {
                    disp->draw_round_rect(mx + 4, ry, mw - 12, 12, UI_COL_INK, UI_COL_FOCUS_BG);
                } else if ((r & 1) != 0) {
                    disp->draw_rect(mx + 4, ry, mw - 12, 12, -1, UI_COL_ALT_ROW);
                }
                disp->draw_text_clipped(mx + 8, ry + 2, 110, 8,
                                        sel ? UI_COL_WHITE : UI_COL_INK, -1, e->tmpl);
                disp->draw_text_clipped(mx + 120, ry + 2, mw - 130, 8,
                                        sel ? UI_COL_PILL_BG : UI_COL_MUTED, -1, e->hint);
            }
            if (st->cat_match_count > vis) {
                disp->draw_scrollbar(mx + mw - 6, my + 16, vis * 13,
                                     (uint32_t)st->cat_match_count, (uint32_t)vis, (uint32_t)st->cat_scroll);
            }
            const CalcCatalogEntry *cur = calcCatalogGet((int)st->cat_matches[st->popup_sel]);
            disp->draw_hline(mx + 4, mx + mw - 5, my + mh - 12, UI_COL_BORDER);
            if (cur != NULL) {
                disp->draw_text_clipped(mx + 6, my + mh - 10, mw - 12, 8, UI_COL_MUTED, -1, cur->hint);
            }
        }
    } else if (st->popup == POPUP_VARS) {
        const int mx = 10;
        const int my = 17;
        const int mw = 236;
        const int mh = 92;
        const int vis = 5;

        disp->draw_round_rect(mx + 2, my + 2, mw, mh, -1, UI_COL_BORDER);
        disp->draw_round_rect(mx, my, mw, mh, UI_COL_INK, UI_COL_WHITE);
        disp->draw_rect(mx + 1, my + 1, mw - 2, 13, -1, UI_COL_INK);
        disp->draw_text_raw(mx + 6, my + 4, 8, UI_COL_WHITE, -1, "Variables (VARS)");
        disp->draw_text_raw(mx + mw - 78, my + 4, 8, UI_COL_PILL_BG, -1, "OK:Ins DEL:Rm");

        if (st->vars_pending || st->purge_pending) {
            disp->draw_text_centered(mx + 6, my + 40, mw - 12, 8, UI_COL_MUTED, -1, "Loading...");
        } else if (st->vars_list.count <= 0) {
            disp->draw_text_centered(mx + 6, my + 38, mw - 12, 8, UI_COL_MUTED, -1, "No user variables");
            disp->draw_text_centered(mx + 6, my + 52, mw - 12, 8, UI_COL_MUTED, -1, "Use a:=5 or f(x):=x^2");
        } else {
            for (int r = 0; r < vis; r++) {
                int idx = st->vars_scroll + r;
                if (idx >= st->vars_list.count) break;
                int ry = my + 17 + r * 14;
                bool sel = (idx == st->popup_sel);
                if (sel) {
                    disp->draw_round_rect(mx + 4, ry, mw - 12, 13, UI_COL_INK, UI_COL_FOCUS_BG);
                } else if ((r & 1) != 0) {
                    disp->draw_rect(mx + 4, ry, mw - 12, 13, -1, UI_COL_ALT_ROW);
                }
                char plain_prev[sizeof(st->vars_list.items[idx].preview)];
                calcFormatPlainDisplay(st->vars_list.items[idx].preview, plain_prev, sizeof(plain_prev));
                snprintf(st->scratch, sizeof(st->scratch), "%s = %s",
                         st->vars_list.items[idx].name, plain_prev);
                disp->draw_text_clipped(mx + 8, ry + 3, mw - 20, 8,
                                        sel ? UI_COL_WHITE : UI_COL_TEXT, -1, st->scratch);
            }
            if (st->vars_list.count > vis) {
                disp->draw_scrollbar(mx + mw - 6, my + 17, vis * 14,
                                     (uint32_t)st->vars_list.count, (uint32_t)vis, (uint32_t)st->vars_scroll);
            }
        }
    } else if (st->popup == POPUP_PRETTY) {
        const int mx = 6;
        const int my = 16;
        const int mw = 244;
        const int mh = 93;

        disp->draw_round_rect(mx + 2, my + 2, mw, mh, -1, UI_COL_BORDER);
        disp->draw_round_rect(mx, my, mw, mh, UI_COL_INK, UI_COL_WHITE);
        disp->draw_rect(mx + 1, my + 1, mw - 2, 13, -1, UI_COL_INK);

        if (st->pretty_hist_idx >= 0 && st->pretty_hist_idx < st->hist_count) {
            const CalcHistEntry &e = st->hist[st->pretty_hist_idx];
            static const char *const kModeNames[3] = { "Both", "Result", "Input" };
            snprintf(st->scratch, sizeof(st->scratch), "2D [%s] #%d/%d",
                     kModeNames[st->pretty_view_mode % 3],
                     st->pretty_hist_idx + 1, st->hist_count);
            disp->draw_text_clipped(mx + 5, my + 4, mw - 72, 8, UI_COL_WHITE, -1, st->scratch);
            disp->draw_text_raw(mx + mw - 66, my + 4, 8, UI_COL_PILL_BG, -1, "Arrows:Pan");

            int vx = mx + 4;
            int vy = my + 16;
            int vw = mw - 8;
            int vh = mh - 20;

            if (st->pretty_view_mode == 1) {
                st->pretty_last_res_h = vh;
                calcPrettyRenderEx(disp, e.result, vx, vy, vw, vh,
                                   st->pretty_pan_x, st->pretty_pan_y,
                                   PRETTY_ALIGN_CENTER, false, UI_COL_INK, &st->pretty_bounds);
            } else if (st->pretty_view_mode == 2) {
                st->pretty_last_res_h = vh;
                calcPrettyRenderEx(disp, e.expr, vx, vy, vw, vh,
                                   st->pretty_pan_x, st->pretty_pan_y,
                                   PRETTY_ALIGN_CENTER, false, UI_COL_INK, &st->pretty_bounds);
            } else {
                /* Both mode: input expr in top band (up to 28px), divider, result in bottom band */
                CalcPrettyBounds eb;
                bool small_in = false;
                int in_h = 26;
                if (calcPrettyMeasure(e.expr, false, &eb) && eb.ok && eb.height <= 26) {
                    in_h = (eb.height < 16) ? 18 : (eb.height + 4);
                } else {
                    small_in = true;
                    if (calcPrettyMeasure(e.expr, true, &eb) && eb.ok) {
                        in_h = eb.height + 4;
                        if (in_h < 14) in_h = 14;
                        if (in_h > 28) in_h = 28;
                    }
                }
                calcPrettyRenderEx(disp, e.expr, vx, vy, vw, in_h,
                                   0, 0, PRETTY_ALIGN_LEFT, small_in, UI_COL_TEXT, NULL);
                int div_y = vy + in_h + 1;
                disp->draw_hline(vx + 2, vx + vw - 3, div_y, UI_COL_PILL_BG);
                int res_y = div_y + 2;
                int res_h = (vy + vh) - res_y;
                if (res_h < 16) res_h = 16;
                st->pretty_last_res_h = res_h;
                calcPrettyRenderEx(disp, e.result, vx, res_y, vw, res_h,
                                   st->pretty_pan_x, st->pretty_pan_y,
                                   PRETTY_ALIGN_CENTER, false, UI_COL_INK, &st->pretty_bounds);
            }
        }
    } else if (st->popup == POPUP_PLOT_CALC) {
        const int mx = 28;
        const int my = 15;
        const int mw = 200;
        const int mh = 96;
        const int vis = 6;

        disp->draw_round_rect(mx + 2, my + 2, mw, mh, -1, UI_COL_BORDER);
        disp->draw_round_rect(mx, my, mw, mh, UI_COL_INK, UI_COL_WHITE);
        disp->draw_rect(mx + 1, my + 1, mw - 2, 13, -1, UI_COL_INK);
        int fk = plotSlotEnabled(st, st->plot_trace_fn) ? st->plot_trace_fn : firstActivePlotSlot(st);
        if (fk < 0) fk = 0;
        snprintf(st->scratch, sizeof(st->scratch), "Plot Analysis (f%d)", fk + 1);
        disp->draw_text_raw(mx + 6, my + 4, 8, UI_COL_WHITE, -1, st->scratch);
        disp->draw_text_raw(mx + mw - 54, my + 4, 8, UI_COL_PILL_BG, -1, "1-8 / OK");

        int scroll = 0;
        if (st->popup_sel >= vis) scroll = st->popup_sel - vis + 1;
        if (scroll > PLOT_CALC_COUNT - vis) scroll = PLOT_CALC_COUNT - vis;

        const char *const *items = isCn() ? kPlotCalcCn : kPlotCalcEn;
        for (int r = 0; r < vis; r++) {
            int i = scroll + r;
            if (i >= PLOT_CALC_COUNT) break;
            int ry = my + 16 + r * 13;
            bool sel = (i == st->popup_sel);
            if (sel) {
                disp->draw_round_rect(mx + 4, ry, mw - 12, 13, UI_COL_INK, UI_COL_FOCUS_BG);
            } else if ((r & 1) != 0) {
                disp->draw_rect(mx + 4, ry, mw - 12, 13, -1, UI_COL_ALT_ROW);
            }
            snprintf(st->scratch, sizeof(st->scratch), "%d. %s", i + 1, items[i]);
            disp->draw_text_clipped(mx + 8, ry, mw - 20, 12,
                                    sel ? UI_COL_WHITE : UI_COL_TEXT, -1, st->scratch);
        }
        disp->draw_scrollbar(mx + mw - 6, my + 16, vis * 13, PLOT_CALC_COUNT, vis, (uint32_t)scroll);
    } else if (gridPopup(st->popup) && !st->grid.editing) {
        const GridEditor &ed = st->grid;
        const CalcGrid &g = ed.data;
        disp->draw_round_rect(6, 15, 244, 96, UI_COL_INK, UI_COL_WHITE);
        disp->draw_rect(7, 16, 242, 13, -1, UI_COL_INK);
        disp->draw_text_raw(13, 19, 8, UI_COL_WHITE, -1,
                            g.matrix ? "Matrix    M1 - M9" : "List    L1 - L9");
        disp->draw_text_raw(166, 19, 8, UI_COL_WHITE, -1, "1-9: Edit");
        for (int i=0; i<9; ++i) {
            const int x=12 + i%3*78, y=33 + i/3*21;
            const bool sel = i == g.slot;
            const int size = g.sizes[i];
            char info[10];
            if (size == 255 || !size) strcpy(info, size ? "Other" : "-");
            else if (g.matrix) snprintf(info, sizeof(info), "%dx%d", size/8, size%8);
            else snprintf(info, sizeof(info), "%d", size);
            snprintf(st->scratch, sizeof(st->scratch), "%c%d  %s", g.matrix ? 'M' : 'L', i+1, info);
            disp->draw_round_rect(x, y, 76, 19, sel ? UI_COL_INK : UI_COL_BORDER,
                                  sel ? UI_COL_FOCUS_BG : UI_COL_ALT_ROW);
            disp->draw_text_centered(x+1, y+6, 74, 8, sel ? UI_COL_WHITE : UI_COL_INK, -1, st->scratch);
        }
        disp->draw_text_centered(9, 99, 238, 8, UI_COL_MUTED, -1, "F3: Op    F4: Insert    F5: Evaluate");
    } else if (st->popup == POPUP_MATRIX) {
        const GridEditor *m = &st->grid;
        const int mx = 6;
        const int my = 15;
        const int mw = 244;
        const int mh = 96;

        disp->draw_round_rect(mx + 2, my + 2, mw, mh, -1, UI_COL_BORDER);
        disp->draw_round_rect(mx, my, mw, mh, UI_COL_INK, UI_COL_WHITE);
        disp->draw_rect(mx + 1, my + 1, mw - 2, 13, -1, UI_COL_INK);
        snprintf(st->scratch, sizeof(st->scratch), "M%d%s  %dx%d [%s]", m->data.slot+1, m->dirty ? "*" : "",
                 m->data.rows, m->data.cols, kMatOpNames[m->op % MAT_OP_COUNT]);
        disp->draw_text_raw(mx + 6, my + 4, 8, UI_COL_WHITE, -1, st->scratch);
        snprintf(st->scratch, sizeof(st->scratch), "SH+F1/F2: -   SH+F5: Eval");
        int cw = disp->measure_text_px(st->scratch, 8);
        disp->draw_text_raw(mx + mw - 6 - cw, my + 4, 8, UI_COL_PILL_BG, -1, st->scratch);

        int cell_w = (mw - 12) / m->data.cols;
        if (cell_w > 56) cell_w = 56;
        int cell_h = 12;
        int grid_w = cell_w * m->data.cols;
        int gx0 = mx + (mw - grid_w) / 2;
        int gy0 = my + 17;

        for (int r = 0; r < m->data.rows; r++) {
            for (int c = 0; c < m->data.cols; c++) {
                int cx = gx0 + c * cell_w;
                int cy = gy0 + r * (cell_h + 1);
                bool sel = (r == m->r && c == m->c);
                disp->draw_rect(cx, cy, cell_w - 1, cell_h,
                                sel ? UI_COL_INK : UI_COL_BORDER,
                                sel ? UI_COL_FOCUS_BG : ((r & 1) ? UI_COL_ALT_ROW : UI_COL_WHITE));
                const char *val = m->data.cells[5*r+c][0] ? m->data.cells[5*r+c] : "0";
                disp->draw_text_clipped(cx + 2, cy + 3, cell_w - 5, 8,
                                        sel ? UI_COL_WHITE : UI_COL_TEXT, -1, val);
            }
        }
        disp->draw_hline(mx + 4, mx + mw - 5, my + mh - 12, UI_COL_BORDER);
        snprintf(st->scratch, sizeof(st->scratch), "R%d C%d = %s_", m->r + 1, m->c + 1,
                 m->data.cells[5*m->r+m->c]);
        disp->draw_text_clipped(mx + 6, my + mh - 10, mw - 12, 8, UI_COL_MUTED, -1, st->scratch);
    } else if (st->popup == POPUP_LIST) {
        const GridEditor *l = &st->grid;
        const int mx = 14;
        const int my = 15;
        const int mw = 228;
        const int mh = 96;
        const int vis = 5;

        disp->draw_round_rect(mx + 2, my + 2, mw, mh, -1, UI_COL_BORDER);
        disp->draw_round_rect(mx, my, mw, mh, UI_COL_INK, UI_COL_WHITE);
        disp->draw_rect(mx + 1, my + 1, mw - 2, 13, -1, UI_COL_INK);
        snprintf(st->scratch, sizeof(st->scratch), "L%d%s  (%d) [%s]", l->data.slot+1, l->dirty ? "*" : "",
                 l->data.rows, kListOpNames[l->op % LIST_OP_COUNT]);
        disp->draw_text_raw(mx + 6, my + 4, 8, UI_COL_WHITE, -1, st->scratch);
        disp->draw_text_raw(mx + mw - 66, my + 4, 8, UI_COL_PILL_BG, -1, "SH+F5: Eval");

        for (int r = 0; r < vis; r++) {
            int idx = l->scroll + r;
            if (idx >= l->data.rows) break;
            int ry = my + 17 + r * 13;
            bool sel = (idx == l->r);
            if (sel) {
                disp->draw_round_rect(mx + 4, ry, mw - 14, 12, UI_COL_INK, UI_COL_FOCUS_BG);
            } else if ((r & 1) != 0) {
                disp->draw_rect(mx + 4, ry, mw - 14, 12, -1, UI_COL_ALT_ROW);
            }
            const char *val = l->data.cells[idx][0] ? l->data.cells[idx] : "_";
            snprintf(st->scratch, sizeof(st->scratch), "[%d]  %s", idx + 1, val);
            disp->draw_text_clipped(mx + 8, ry + 2, mw - 22, 8,
                                    sel ? UI_COL_WHITE : UI_COL_TEXT, -1, st->scratch);
        }
        if (l->data.rows > vis) {
            disp->draw_scrollbar(mx + mw - 6, my + 17, vis * 13,
                                 (uint32_t)l->data.rows, (uint32_t)vis, (uint32_t)l->scroll);
        }
        disp->draw_hline(mx + 4, mx + mw - 5, my + mh - 12, UI_COL_BORDER);
        disp->draw_text_clipped(mx + 6, my + mh - 10, mw - 12, 8, UI_COL_MUTED, -1,
                                "ENTER: Next    F5: Save    F6: Back");
    } else if (st->popup == POPUP_CHARS) {
        const int mx = 10;
        const int my = 17;
        const int mw = 236;
        const int mh = 92;
        const int cols = 6;

        disp->draw_round_rect(mx + 2, my + 2, mw, mh, -1, UI_COL_BORDER);
        disp->draw_round_rect(mx, my, mw, mh, UI_COL_INK, UI_COL_WHITE);
        disp->draw_rect(mx + 1, my + 1, mw - 2, 13, -1, UI_COL_INK);
        disp->draw_text_raw(mx + 6, my + 4, 8, UI_COL_WHITE, -1, "Special Chars (SH+Vars)");
        disp->draw_text_raw(mx + mw - 56, my + 4, 8, UI_COL_PILL_BG, -1, "OK:Insert");

        int cw = (mw - 10) / cols;
        int ch = 16;
        int gx0 = mx + (mw - cw * cols) / 2;
        for (int i = 0; i < CHARS_COUNT; i++) {
            int r = i / cols;
            int c = i % cols;
            int cx = gx0 + c * cw;
            int cy = my + 18 + r * (ch + 1);
            bool sel = (i == st->popup_sel);
            disp->draw_round_rect(cx, cy, cw - 2, ch,
                                  sel ? UI_COL_INK : UI_COL_BORDER,
                                  sel ? UI_COL_FOCUS_BG : ((r & 1) ? UI_COL_ALT_ROW : UI_COL_WHITE));
            disp->draw_text_centered(cx + 1, cy + 4, cw - 4, 8,
                                     sel ? UI_COL_WHITE : UI_COL_TEXT, -1, kCharsItems[i].label);
        }
    } else if (st->popup == POPUP_PLOT_SETUP) {
        static const char *const kLabels[4] = { "Xmin:", "Xmax:", "Ymin:", "Ymax:" };
        const int mx = 22;
        const int my = 17;
        const int mw = 212;
        const int mh = 90;

        disp->draw_round_rect(mx + 2, my + 2, mw, mh, -1, UI_COL_BORDER);
        disp->draw_round_rect(mx, my, mw, mh, UI_COL_INK, UI_COL_WHITE);
        disp->draw_rect(mx + 1, my + 1, mw - 2, 13, -1, UI_COL_INK);
        disp->draw_text_raw(mx + 6, my + 4, 8, UI_COL_WHITE, -1, "Plot Window Setup");
        disp->draw_text_raw(mx + mw - 66, my + 4, 8, UI_COL_PILL_BG, -1, "Expr ok (pi)");

        for (int i = 0; i < 4; i++) {
            int ry = my + 18 + i * 15;
            bool sel = (i == st->form_sel);
            disp->draw_text_raw(mx + 8, ry + 3, 8, UI_COL_TEXT, -1, kLabels[i]);
            disp->draw_round_rect(mx + 46, ry, mw - 54, 13,
                                  sel ? UI_COL_INK : UI_COL_BORDER,
                                  sel ? UI_COL_SURFACE : UI_COL_WHITE);
            snprintf(st->scratch, sizeof(st->scratch), "%s%s", st->form_buf[i], sel ? "_" : "");
            disp->draw_text_clipped(mx + 50, ry + 3, mw - 62, 8, UI_COL_INK, -1, st->scratch);
        }
        disp->draw_text_centered(mx + 6, my + mh - 10, mw - 12, 8, UI_COL_MUTED, -1,
                                 "F1:Std  F2:Trig  F3:1:1  F5:OK");
    } else if (st->popup == POPUP_NUM_SETUP) {
        static const char *const kLabels[2] = { "Xstart:", "Xstep:" };
        const int mx = 26;
        const int my = 26;
        const int mw = 204;
        const int mh = 66;

        disp->draw_round_rect(mx + 2, my + 2, mw, mh, -1, UI_COL_BORDER);
        disp->draw_round_rect(mx, my, mw, mh, UI_COL_INK, UI_COL_WHITE);
        disp->draw_rect(mx + 1, my + 1, mw - 2, 13, -1, UI_COL_INK);
        disp->draw_text_raw(mx + 6, my + 4, 8, UI_COL_WHITE, -1, "Table Setup (SH+NUM)");

        for (int i = 0; i < 2; i++) {
            int ry = my + 19 + i * 17;
            bool sel = (i == st->form_sel);
            disp->draw_text_raw(mx + 8, ry + 3, 8, UI_COL_TEXT, -1, kLabels[i]);
            disp->draw_round_rect(mx + 56, ry, mw - 64, 14,
                                  sel ? UI_COL_INK : UI_COL_BORDER,
                                  sel ? UI_COL_SURFACE : UI_COL_WHITE);
            snprintf(st->scratch, sizeof(st->scratch), "%s%s", st->form_buf[i], sel ? "_" : "");
            disp->draw_text_clipped(mx + 60, ry + 3, mw - 72, 8, UI_COL_INK, -1, st->scratch);
        }
        disp->draw_text_centered(mx + 6, my + mh - 11, mw - 12, 8, UI_COL_MUTED, -1,
                                 "UP/DN:Field  ENTER/F5:Apply");
    } else if (st->popup == POPUP_JUMP_X) {
        const int mx = 30;
        const int my = 32;
        const int mw = 196;
        const int mh = 54;

        disp->draw_round_rect(mx + 2, my + 2, mw, mh, -1, UI_COL_BORDER);
        disp->draw_round_rect(mx, my, mw, mh, UI_COL_INK, UI_COL_WHITE);
        disp->draw_rect(mx + 1, my + 1, mw - 2, 13, -1, UI_COL_INK);
        disp->draw_text_raw(mx + 6, my + 4, 8, UI_COL_WHITE, -1, "Jump Trace to x =");

        disp->draw_round_rect(mx + 8, my + 19, mw - 16, 15, UI_COL_INK, UI_COL_SURFACE);
        snprintf(st->scratch, sizeof(st->scratch), "%s_", st->form_buf[0]);
        disp->draw_text_clipped(mx + 12, my + 23, mw - 24, 8, UI_COL_INK, -1, st->scratch);
        disp->draw_text_centered(mx + 6, my + 40, mw - 12, 8, UI_COL_MUTED, -1,
                                 "Supports pi, e, /  [ENTER] Go");
    } else if (st->popup == POPUP_MODES) {
        const int mx = 26;
        const int my = 17;
        const int mw = 204;
        const int mh = 90;

        disp->draw_round_rect(mx + 2, my + 2, mw, mh, -1, UI_COL_BORDER);
        disp->draw_round_rect(mx, my, mw, mh, UI_COL_INK, UI_COL_WHITE);
        disp->draw_rect(mx + 1, my + 1, mw - 2, 13, -1, UI_COL_INK);
        disp->draw_text_raw(mx + 6, my + 4, 8, UI_COL_WHITE, -1, "Modes (SH+HOME)");
        disp->draw_text_raw(mx + mw - 54, my + 4, 8, UI_COL_PILL_BG, -1, "OK:Toggle");

        char contrast_row[28];
        snprintf(contrast_row, sizeof(contrast_row), "Contrast: %d (L/R)", config_get_contrast());
        const char *rows[5] = {
            st->deg_mode ? "Angle: Degrees (DEG)" : "Angle: Radians (RAD)",
            st->approx_mode ? "Format: Decimal (DEC)" : "Format: Exact (EXACT)",
            st->pretty_mode ? "2D Math Display: ON" : "2D Math Display: OFF",
            isCn() ? "Language: Chinese" : "Language: English",
            contrast_row
        };
        for (int i = 0; i < 5; i++) {
            int ry = my + 17 + i * 14;
            bool sel = (i == st->popup_sel);
            if (sel) {
                disp->draw_round_rect(mx + 4, ry, mw - 8, 13, UI_COL_INK, UI_COL_FOCUS_BG);
            } else if ((i & 1) != 0) {
                disp->draw_rect(mx + 4, ry, mw - 8, 13, -1, UI_COL_ALT_ROW);
            }
            disp->draw_text_clipped(mx + 8, ry + 3, mw - 16, 8,
                                    sel ? UI_COL_WHITE : UI_COL_TEXT, -1, rows[i]);
        }
    } else if (st->popup == POPUP_HELP) {
        static const char *const kHelpPage0[6] = {
            "SYMB: f1..f4  PLOT: Graph  NUM: Table",
            "SH+PLOT: Window   SH+NUM: Table Setup",
            "SH+4: M1-M9     SH+7: L1-L9",
            "SH+Vars: Chars    SH+Math: CAS Tmpl",
            "SH+(: Copy        SH+): Paste",
            "HOME: Calc   VIEWS: SYMB   APPS: Apps"
        };
        static const char *const kHelpPage1[6] = {
            "Plot: UP/DN switch curve/branch",
            "Plot: 1..4 jump Trace to f1..f4",
            "Plot: MATH=Analysis  +/-=Zoom  BS=1:1",
            "SH+1: :=   SH+(-): abs()  SH++: sum()",
            "SH+a b/c: *pi/180   SH+,: Free RAM",
            "SH+ALPHA: a-z/A-Z   ON: Cancel/Clear"
        };
        const int mx = 6;
        const int my = 15;
        const int mw = 244;
        const int mh = 95;

        disp->draw_round_rect(mx + 2, my + 2, mw, mh, -1, UI_COL_BORDER);
        disp->draw_round_rect(mx, my, mw, mh, UI_COL_INK, UI_COL_WHITE);
        disp->draw_rect(mx + 1, my + 1, mw - 2, 13, -1, UI_COL_INK);
        snprintf(st->scratch, sizeof(st->scratch), "Keymap Help (%d/2)", (st->help_page & 1) + 1);
        disp->draw_text_raw(mx + 6, my + 4, 8, UI_COL_WHITE, -1, st->scratch);
        disp->draw_text_raw(mx + mw - 72, my + 4, 8, UI_COL_PILL_BG, -1, "L/R:Page F6:X");

        const char *const *lines = (st->help_page & 1) ? kHelpPage1 : kHelpPage0;
        for (int i = 0; i < 6; i++) {
            disp->draw_text_clipped(mx + 6, my + 18 + i * 12, mw - 12, 8, UI_COL_TEXT, -1, lines[i]);
        }
    }
    if (gridPopup(st->popup) && (st->grid.confirm || st->grid.pending)) {
        const GridEditor &ed = st->grid;
        char name[3];
        ed.data.name(name);
        snprintf(st->scratch, sizeof(st->scratch), ed.confirm ?
                 (ed.editing ? "Discard changes to %s?" : "Clear %s?") :
                 (ed.data.cmd == GRID_SAVE || ed.data.cmd == GRID_CLEAR ? "Saving %s..." : "Loading %s..."), name);
        disp->draw_round_rect(20, 45, 216, 32, UI_COL_INK, UI_COL_WHITE);
        disp->draw_text_centered(23, 55, 210, 12, UI_COL_INK, -1, st->scratch);
    }
}

// The marker is the last layer of a settled canvas. Keep only the pixels
// it covers, so horizontal Trace never needs a second framebuffer.
static void drawTraceMarker(UI_Display *disp, CalcState *st, double y, bool restore) {
    disp->setClip(PLOT_X0, PLOT_Y0, PLOT_X1, PLOT_Y1);
    if (restore && st->marker_x >= 0) {
        for (int j = 0; j < 11; ++j) {
            for (int i = 0; i < 11; ++i) {
                disp->draw_point(st->marker_x + i - 5, st->marker_y + j - 5, st->marker_bg[j][i]);
            }
        }
    }
    st->marker_x = -1;
    int py;
    if (st->plot_trace_mode && plotSlotEnabled(st, st->plot_trace_fn) &&
        plotSamplesMatchView(st, st->plot_trace_fn) &&
        plotMapY(y, st->plot_y_min, st->plot_y_max, &py)) {
        const int cx = st->trace_px;
        const bool visible = py >= PLOT_Y0 && py <= PLOT_Y1;
        if (!visible) py = py < PLOT_Y0 ? PLOT_Y0 + 1 : PLOT_Y1 - 2;
        st->marker_x = cx;
        st->marker_y = py;
        for (int j = 0; j < 11; ++j)
            for (int i = 0; i < 11; ++i)
                st->marker_bg[j][i] = disp->pixelAt(cx + i - 5, py + j - 5);
        if (visible) {
            disp->draw_hline(cx - 5, cx - 3, py, UI_COL_INK);
            disp->draw_hline(cx + 3, cx + 5, py, UI_COL_INK);
            disp->draw_vline(cx, py - 5, py - 3, UI_COL_INK);
            disp->draw_vline(cx, py + 3, py + 5, UI_COL_INK);
            disp->draw_rect(cx - 2, py - 2, 5, 5, UI_COL_INK, UI_COL_WHITE);
            disp->draw_point(cx, py, UI_COL_BLACK);
        } else {
            disp->draw_rect(cx - 1, py, 3, 2, -1, UI_COL_INK);
        }
    }
    disp->resetClip();
}

static CALC_DRAW_FAST void
drawPlotCanvas(UI_Display *disp, CalcState *st) {
    disp->setClip(PLOT_X0, PLOT_Y0, PLOT_X1, PLOT_Y1);
    disp->draw_box(PLOT_X0, PLOT_Y0, PLOT_X1, PLOT_Y1, -1, UI_COL_WHITE);

    double x_min = st->plot_x_min;
    double x_max = st->plot_x_max;
    double y_min = st->plot_y_min;
    double y_max = st->plot_y_max;
    double x_span = x_max - x_min;
    double y_span = y_max - y_min;

    if (x_span > 0.0 && y_span > 0.0 && isfinite(x_span) && isfinite(y_span)) {
        double x_scale = (double)(PLOT_W - 1) / x_span;
        double y_scale = (double)(PLOT_H - 1) / y_span;
        double x_step = niceGridStep(x_span, 6);
        double y_step = st->plot_y_fitted ? niceGridStep(y_span, 5) : x_step;
        double tick_step_x = (!st->plot_y_fitted) ? (0.5 * x_step) : x_step;
        double tick_step_y = (!st->plot_y_fitted) ? (0.5 * y_step) : y_step;

        /* Subtle dotted gridlines (square cells in 1:1 mode) */
        double gx0 = ceil(x_min / x_step) * x_step;
        for (int n = 0; n < 24; n++) {
            double gx = gx0 + (double)n * x_step;
            if (gx > x_max + 1e-9 * x_step) break;
            int px = fastPlotRound((gx - x_min) * x_scale);
            if (px >= PLOT_X0 && px <= PLOT_X1) {
                for (int py = PLOT_Y0 + 1; py <= PLOT_Y1 - 1; py += 3) {
                    disp->draw_point((uint32_t)px, (uint32_t)py, UI_COL_SURFACE);
                }
            }
        }

        double gy0 = ceil(y_min / y_step) * y_step;
        for (int n = 0; n < 24; n++) {
            double gy = gy0 + (double)n * y_step;
            if (gy > y_max + 1e-9 * y_step) break;
            int py = PLOT_Y0 + fastPlotRound((y_max - gy) * y_scale);
            if (py >= PLOT_Y0 && py <= PLOT_Y1) {
                for (int px = PLOT_X0 + 1; px <= PLOT_X1 - 1; px += 3) {
                    disp->draw_point((uint32_t)px, (uint32_t)py, UI_COL_SURFACE);
                }
            }
        }

        /* Solid muted axes at x=0 and y=0 with crisp unit ticks */
        int ax_x = -1;
        if (x_min <= 0.0 && x_max >= 0.0) {
            ax_x = fastPlotRound((0.0 - x_min) * x_scale);
            if (ax_x >= PLOT_X0 && ax_x <= PLOT_X1) {
                disp->draw_vline(ax_x, PLOT_Y0, PLOT_Y1, UI_COL_PILL_BG);
                double ty0 = ceil(y_min / tick_step_y) * tick_step_y;
                for (int n = 0; n < 32; n++) {
                    double gy = ty0 + (double)n * tick_step_y;
                    if (gy > y_max + 1e-9 * tick_step_y) break;
                    int py = PLOT_Y0 + fastPlotRound((y_max - gy) * y_scale);
                    if (py >= PLOT_Y0 && py <= PLOT_Y1) {
                        disp->draw_hline(ax_x - 1, ax_x + 1, py, UI_COL_BORDER);
                    }
                }
            }
        }

        int ax_y = -1;
        if (y_min <= 0.0 && y_max >= 0.0) {
            ax_y = PLOT_Y0 + fastPlotRound((y_max - 0.0) * y_scale);
            if (ax_y >= PLOT_Y0 && ax_y <= PLOT_Y1) {
                disp->draw_hline(PLOT_X0, PLOT_X1, ax_y, UI_COL_PILL_BG);
                double tx0 = ceil(x_min / tick_step_x) * tick_step_x;
                for (int n = 0; n < 32; n++) {
                    double gx = tx0 + (double)n * tick_step_x;
                    if (gx > x_max + 1e-9 * tick_step_x) break;
                    int px = fastPlotRound((gx - x_min) * x_scale);
                    if (px >= PLOT_X0 && px <= PLOT_X1) {
                        disp->draw_vline(px, ax_y - 1, ax_y + 1, UI_COL_BORDER);
                    }
                }
            }
        }

        /* Function curves: solid 2px grayscale shades f4 (lightest) down to f1 (black) */
        for (int pass = CALC_PLOT_SLOTS - 1; pass >= 0; pass--) {
            if (!plotSamplesMatchView(st, pass)) {
                continue;
            }
            const CalcPlotData &pdata = st->plot_data[pass];
            uint8_t col = kPlotCurveCol[pass];
            bool thick = true;

            if (pdata.is_implicit) {
                if (pdata.implicit_bits == NULL) continue;
                const int stride = CALC_PLOT_IMPL_W / 8;
                for (int py = 0; py < CALC_PLOT_IMPL_H; py++) {
                    const uint8_t *row = pdata.implicit_bits + py * stride;
                    for (int w = 0; w < (CALC_PLOT_IMPL_W / 32); w++) {
                        uint32_t mask;
                        memcpy(&mask, row + w * sizeof(mask), sizeof(mask));
                        if (mask == 0U) continue;
                        int base_x = w * 32;
                        while (mask != 0U) {
                            int b = __builtin_ctz(mask);
                            mask &= (mask - 1U);
                            int px = base_x + b;
                            int scr_x = PLOT_X0 + px;
                            int scr_y = PLOT_Y0 + py;
                            disp->draw_point((uint32_t)scr_x, (uint32_t)scr_y, col);
                            if (thick) {
                                if (calcPlotImplTestBit(pdata.implicit_bits, px + 1, py) ||
                                    calcPlotImplTestBit(pdata.implicit_bits, px - 1, py)) {
                                    int ny = (py + 1 < CALC_PLOT_IMPL_H) ? (scr_y + 1) : (scr_y - 1);
                                    disp->draw_point((uint32_t)scr_x, (uint32_t)ny, col);
                                } else {
                                    int nx = (px + 1 < PLOT_W) ? (scr_x + 1) : (scr_x - 1);
                                    disp->draw_point((uint32_t)nx, (uint32_t)scr_y, col);
                                }
                            }
                        }
                    }
                }
                continue;
            }

            if (pdata.count <= 0) {
                continue;
            }
            int cnt = pdata.count;
            if (cnt > PLOT_W) cnt = PLOT_W;
            bool rpn_ok = plotRpnReady(st, pass);
            double dx_col = (cnt > 1) ? ((pdata.x_max - pdata.x_min) / (double)(cnt - 1)) : 0.0;

            bool has_prev = false;
            double prev_x = 0.0;
            double prev_y = 0.0;

            for (int px = 0; px < cnt; px++) {
                double cur_x = pdata.x_min + dx_col * (double)px;
                double cur_y = (double)pdata.samples.y[px];
                bool cur_ok = isfinite(cur_y);

                if (cur_ok) {
                    if (has_prev) {
                        if (!((prev_y < y_min && cur_y < y_min) ||
                              (prev_y > y_max && cur_y > y_max))) {
                            double ady = fabs(cur_y - prev_y);
                            if (ady <= 0.30 * y_span) {
                                drawClippedMathSegment(disp, prev_x, prev_y, cur_x, cur_y,
                                                       x_min, x_max, y_min, y_max,
                                                       x_scale, y_scale, col, thick);
                            } else if (rpn_ok) {
                                double x_mid = 0.5 * (prev_x + cur_x);
                                double y_mid = 0.0;
                                double lo = (prev_y < cur_y) ? prev_y : cur_y;
                                double hi = (prev_y > cur_y) ? prev_y : cur_y;
                                bool mid_ok = st->engine.evalPlotPointFast(x_mid, st->deg_mode, &y_mid, pass) &&
                                              fabs(y_mid) < 1e30;
                                if (mid_ok && y_mid > lo && y_mid < hi) {
                                    /* Smooth monotonic steep curve (e.g. ln(x), exp(x), 1/x^2): connect via midpoint */
                                    drawClippedMathSegment(disp, prev_x, prev_y, x_mid, y_mid,
                                                           x_min, x_max, y_min, y_max,
                                                           x_scale, y_scale, col, thick);
                                    drawClippedMathSegment(disp, x_mid, y_mid, cur_x, cur_y,
                                                           x_min, x_max, y_min, y_max,
                                                           x_scale, y_scale, col, thick);
                                } else {
                                    /* Pole or jump discontinuity: never bridge across pole; extend visible branches */
                                    drawPoleBranch(disp, st->engine, pass, st->deg_mode,
                                                   prev_x, prev_y, cur_x, cur_y,
                                                   x_min, x_max, y_min, y_max,
                                                   x_scale, y_scale, col, thick);
                                    drawPoleBranch(disp, st->engine, pass, st->deg_mode,
                                                   cur_x, cur_y, prev_x, prev_y,
                                                   x_min, x_max, y_min, y_max,
                                                   x_scale, y_scale, col, thick);
                                }
                            } else {
                                bool opp_sides = ((prev_y > y_max && cur_y < y_min) ||
                                                  (prev_y < y_min && cur_y > y_max));
                                if (!opp_sides && ady < 3.0 * y_span) {
                                    drawClippedMathSegment(disp, prev_x, prev_y, cur_x, cur_y,
                                                           x_min, x_max, y_min, y_max,
                                                           x_scale, y_scale, col, thick);
                                }
                            }
                        }
                    } else {
                        drawClippedMathSegment(disp, cur_x, cur_y, cur_x, cur_y,
                                               x_min, x_max, y_min, y_max,
                                               x_scale, y_scale, col, thick);
                    }
                }

                has_prev = cur_ok;
                prev_x = cur_x;
                prev_y = cur_y;
            }

            /* Domain boundary / domain-asymptote refined endpoints */
            int ecnt = pdata.edge_count;
            if (ecnt > CALC_PLOT_MAX_EDGES) ecnt = CALC_PLOT_MAX_EDGES;
            for (int e = 0; e < ecnt; e++) {
                drawClippedMathSegment(disp,
                                       pdata.samples.edges[e].x0, pdata.samples.edges[e].y0,
                                       pdata.samples.edges[e].x1, pdata.samples.edges[e].y1,
                                       x_min, x_max, y_min, y_max,
                                       x_scale, y_scale, col, thick);
            }
        }

    }

    /* Corner labels on subtle white backing boxes for crisp legibility */
    {
        char sy0[16], sy1[16];
        formatCompactNum(y_min, sy0, sizeof(sy0));
        formatCompactNum(y_max, sy1, sizeof(sy1));
        char ylbl[44];
        snprintf(ylbl, sizeof(ylbl), "y:[%s,%s]", sy0, sy1);
        int yw = disp->measure_text_px(ylbl, 8);
        if (yw > 120) yw = 120;
        disp->draw_rect(1, PLOT_Y0 + 1, yw + 3, 10, -1, UI_COL_WHITE);
        disp->draw_text_clipped(3, PLOT_Y0 + 2, yw, 8, UI_COL_MUTED, -1, ylbl);

        char sx0[16], sx1[16];
        formatCompactNum(x_min, sx0, sizeof(sx0));
        formatCompactNum(x_max, sx1, sizeof(sx1));
        char xlbl[44];
        snprintf(xlbl, sizeof(xlbl), "x:[%s,%s]", sx0, sx1);
        int xw = disp->measure_text_px(xlbl, 8);
        if (xw > 120) xw = 120;
        int bx = PLOT_X1 - xw - 4;
        disp->draw_rect(bx, PLOT_Y1 - 10, xw + 3, 10, -1, UI_COL_WHITE);
        disp->draw_text_clipped(bx + 2, PLOT_Y1 - 9, xw, 8, UI_COL_MUTED, -1, xlbl);

        /* Bottom-left grayscale swatch legend for active curves */
        int max_lx = bx - 3;
        int active_n = activePlotCount(st);
        if (active_n > 0 && max_lx > 20) {
            if (active_n == 1) {
                int s = firstActivePlotSlot(st);
                snprintf(st->scratch, sizeof(st->scratch), "f%d=%s", s + 1, st->plot_expr[s]);
                int fw = disp->measure_text_px(st->scratch, 8);
                if (fw > max_lx - 12) fw = max_lx - 12;
                if (fw > 8) {
                    disp->draw_rect(1, PLOT_Y1 - 10, fw + 12, 10, -1, UI_COL_WHITE);
                    drawCurveSwatch(disp, 3, PLOT_Y1 - 8, s, true);
                    disp->draw_text_clipped(11, PLOT_Y1 - 9, fw, 8, UI_COL_MUTED, -1, st->scratch);
                }
            } else {
                int vis_slots[CALC_PLOT_SLOTS];
                int vis_n = 0;
                int lx = 2;
                for (int s = 0; s < CALC_PLOT_SLOTS; s++) {
                    if (!plotSlotEnabled(st, s)) continue;
                    if (lx + 23 > max_lx) break;
                    vis_slots[vis_n++] = s;
                    lx += 23;
                }
                if (vis_n > 0) {
                    int legend_w = vis_n * 23 + 1;
                    if (legend_w > max_lx - 1) legend_w = max_lx - 1;
                    disp->draw_rect(1, PLOT_Y1 - 10, legend_w, 10, -1, UI_COL_WHITE);
                    lx = 2;
                    for (int i = 0; i < vis_n; i++) {
                        int s = vis_slots[i];
                        drawCurveSwatch(disp, lx + 1, PLOT_Y1 - 8, s, true);
                        char tag[4] = { 'f', (char)('1' + s), '\0', '\0' };
                        uint8_t fg = (s == st->plot_trace_fn) ? UI_COL_INK : UI_COL_MUTED;
                        disp->draw_text_raw(lx + 9, PLOT_Y1 - 9, 8, fg, -1, tag);
                        lx += 23;
                    }
                }
            }
        }
    }

    /* Error card if all enabled curves failed */
    {
        bool any_valid = false;
        bool any_pending = false;
        const char *first_err = NULL;
        for (int s = 0; s < CALC_PLOT_SLOTS; s++) {
            if (!plotSlotEnabled(st, s)) continue;
            if (plotSlotPending(st, s)) any_pending = true;
            else if (st->plot_data[s].valid) any_valid = true;
            else if (first_err == NULL && st->plot_data[s].err_msg[0] != '\0') {
                first_err = st->plot_data[s].err_msg;
            }
        }
        if (!any_valid && !any_pending && first_err != NULL && st->popup == POPUP_NONE) {
            disp->draw_round_rect(22, 34, 212, 42, UI_COL_INK, UI_COL_WHITE);
            disp->draw_text_centered(26, 41, 204, 12, UI_COL_INK, -1, first_err);
            disp->draw_text_centered(26, 58, 204, 8, UI_COL_MUTED, -1, "Press [SYMB] / [F5] to edit");
        }
    }

    /* Transient toast on Plot (e.g. Root / Min / Max / Intersect / Slope result) */
    if (!st->plot_pending && st->popup == POPUP_NONE &&
        st->toast_until_ms != 0U && (int32_t)(ll_get_time_ms() - st->toast_until_ms) < 0) {
        int tw = disp->measure_text_px(st->toast_msg, 8) + 14;
        if (tw < 92) tw = 92;
        if (tw > 236) tw = 236;
        int tx = (LCD_PIX_W - tw) / 2;
        disp->draw_round_rect(tx, 18, tw, 14, UI_COL_INK, UI_COL_INK);
        disp->draw_text_centered(tx + 4, 21, tw - 8, 8, UI_COL_WHITE, -1, st->toast_msg);
    }

    /* Busy badge during Giac fallback sampling */
    if (st->plot_pending || st->engine.isBusy()) {
        static const char *const kPlotBusy[3] = {
            "Plotting.   [ON] Cancel",
            "Plotting..  [ON] Cancel",
            "Plotting... [ON] Cancel"
        };
        disp->draw_round_rect(35, 21, 186, 16, -1, UI_COL_BORDER);
        disp->draw_round_rect(34, 20, 186, 16, UI_COL_INK, UI_COL_WHITE);
        disp->draw_text_centered(38, 24, 178, 8, UI_COL_INK, -1, kPlotBusy[st->busy_anim % 3U]);
    }

    disp->resetClip();
}

static void drawSymbView(UI_Display *disp, CalcState *st) {
    disp->setClip(0, UI_CONTENT_Y, LCD_PIX_W - 1, UI_CONTENT_Y + UI_CONTENT_H - 1);
    disp->draw_box(0, UI_CONTENT_Y, LCD_PIX_W - 1, UI_CONTENT_Y + UI_CONTENT_H - 1, -1, UI_COL_WHITE);

    for (int s = 0; s < CALC_PLOT_SLOTS; s++) {
        int ry = UI_CONTENT_Y + 3 + s * 19;
        bool sel = (s == st->symb_sel);
        bool en = plotSlotEnabled(st, s);
        if (sel) {
            disp->draw_round_rect(3, ry, LCD_PIX_W - 6, 17, UI_COL_INK, UI_COL_SURFACE);
            disp->draw_rect(4, ry + 2, 2, 13, -1, UI_COL_INK);
        } else {
            disp->draw_hline(6, LCD_PIX_W - 7, ry + 18, UI_COL_PILL_BG);
        }

        /* Checkbox [x] / [ ] */
        disp->draw_rect(9, ry + 4, 9, 9, UI_COL_INK, en ? UI_COL_INK : UI_COL_WHITE);
        if (en) {
            disp->draw_char_ascii(11, ry + 5, 'x', 8, UI_COL_WHITE, -1);
        }

        /* 6x6 grayscale swatch */
        drawCurveSwatch(disp, 22, ry + 6, s, en);

        /* f1..f4 label */
        char flbl[6];
        snprintf(flbl, sizeof(flbl), "f%d:", s + 1);
        disp->draw_text_raw(31, ry + 3, 12, UI_COL_INK, -1, flbl);

        /* Status badge on right */
        const char *badge = "";
        if (st->plot_expr[s][0] != '\0') {
            if (plotSlotPending(st, s)) badge = "...";
            else if (st->plot_data[s].err_msg[0] != '\0' && !st->plot_data[s].valid) badge = "!Err";
            else if (st->plot_data[s].is_implicit || strchr(st->plot_expr[s], '=') != NULL) badge = "eq";
        }
        int bw = badge[0] ? (disp->measure_text_px(badge, 8) + 4) : 0;
        if (bw > 0) {
            disp->draw_text_raw(LCD_PIX_W - 6 - bw, ry + 5, 8, UI_COL_MUTED, -1, badge);
        }

        int expr_x = 50;
        int expr_w = LCD_PIX_W - expr_x - 8 - bw;
        if (st->plot_expr[s][0] != '\0') {
            disp->draw_text_clipped(expr_x, ry + 3, expr_w, 12,
                                    en ? UI_COL_INK : UI_COL_MUTED, -1, st->plot_expr[s]);
        } else {
            disp->draw_text_clipped(expr_x, ry + 5, expr_w, 8, UI_COL_BORDER, -1, "(empty)");
        }
    }

    /* Bottom hint bar inside Symb content area (y=94..107) */
    disp->draw_hline(4, LCD_PIX_W - 5, UI_CONTENT_Y + 80, UI_COL_BORDER);
    disp->draw_text_centered(4, UI_CONTENT_Y + 83, LCD_PIX_W - 8, 8, UI_COL_MUTED, -1,
                             "ENTER:Edit  F2:Chk  F4:Win  F5/PLOT:Draw");

    /* Inline edit box overlay when editing selected slot */
    if (st->plot_editing_fx) {
        const int mx = 8;
        const int my = 32;
        const int mw = 240;
        const int mh = 54;

        disp->draw_round_rect(mx + 2, my + 2, mw, mh, -1, UI_COL_BORDER);
        disp->draw_round_rect(mx, my, mw, mh, UI_COL_INK, UI_COL_WHITE);
        disp->draw_rect(mx + 1, my + 1, mw - 2, 13, -1, UI_COL_INK);
        snprintf(st->scratch, sizeof(st->scratch), "Edit f%d(x) or F(x,y)=0", st->plot_edit_slot + 1);
        disp->draw_text_raw(mx + 6, my + 4, 8, UI_COL_WHITE, -1, st->scratch);

        drawEditorBox(disp, &st->plot_edit,
                      mx + 6, my + 18, mw - 12, 16,
                      mx + 10, my + 20, 36,
                      true, st->cursor_visible);

        disp->setClip(0, UI_CONTENT_Y, LCD_PIX_W - 1, UI_CONTENT_Y + UI_CONTENT_H - 1);
        disp->draw_text_centered(mx + 6, my + 39, mw - 12, 8, UI_COL_MUTED, -1,
                                 "[ENTER] Save   [F3] y   [F4] =");
    }

    disp->resetClip();
}

static void formatTableValue(const CalcState *st, int slot, double x, char *buf, size_t cap) {
    if (plotSlotPending(st, slot)) {
        copyStrSafe(buf, cap, "...");
        return;
    }
    if (st->plot_data[slot].is_implicit || st->engine.isImplicitPlot(slot)) {
        copyStrSafe(buf, cap, "eq");
        return;
    }
    double y;
    if (plotEvalAtX(st, slot, x, &y)) {
        if (!plotRpnReady(st, slot)) {
            *buf++ = '~';
            --cap;
        }
        formatCompactNum(y, buf, cap);
    } else if (!plotRpnReady(st, slot) &&
               (!st->plot_data[slot].valid || x < st->plot_data[slot].x_min ||
                x > st->plot_data[slot].x_max)) {
        copyStrSafe(buf, cap, "--");
    } else {
        copyStrSafe(buf, cap, "undef");
    }
}

static void drawTableView(UI_Display *disp, CalcState *st) {
    disp->setClip(0, UI_CONTENT_Y, LCD_PIX_W - 1, UI_CONTENT_Y + UI_CONTENT_H - 1);
    disp->draw_box(0, UI_CONTENT_Y, LCD_PIX_W - 1, UI_CONTENT_Y + UI_CONTENT_H - 1, -1, UI_COL_WHITE);

    int active_slots[CALC_PLOT_SLOTS];
    int active_n = 0;
    for (int s = 0; s < CALC_PLOT_SLOTS; s++) {
        if (plotSlotEnabled(st, s)) active_slots[active_n++] = s;
    }
    if (active_n == 0) {
        disp->resetClip();
        return;
    }
    int max_off = (active_n > 2) ? (active_n - 2) : 0;
    if (st->table_col_offset < 0) st->table_col_offset = 0;
    if (st->table_col_offset > max_off) st->table_col_offset = max_off;

    int slotA = active_slots[st->table_col_offset];
    bool has_B = (st->table_col_offset + 1 < active_n);
    int slotB = has_B ? active_slots[st->table_col_offset + 1] : -1;

    int col_x = 4;
    int col_f1 = has_B ? 84 : 112;
    int col_f2 = 170;

    /* Column header row (y=14..26) */
    disp->draw_box(0, UI_CONTENT_Y, LCD_PIX_W - 1, UI_CONTENT_Y + 12, -1, UI_COL_SURFACE);
    disp->draw_hline(0, LCD_PIX_W - 1, UI_CONTENT_Y + 13, UI_COL_BORDER);
    disp->draw_text_raw(col_x + 4, UI_CONTENT_Y + 3, 8, UI_COL_INK, -1, "x");

    char hdrA[12];
    snprintf(hdrA, sizeof(hdrA), "f%d(x)", slotA + 1);
    drawCurveSwatch(disp, col_f1 + 4, UI_CONTENT_Y + 4, slotA, true);
    disp->draw_text_clipped(col_f1 + 13, UI_CONTENT_Y + 3, has_B ? 70 : 126, 8, UI_COL_INK, -1, hdrA);
    if (has_B) {
        char hdrB[12];
        snprintf(hdrB, sizeof(hdrB), "f%d(x)", slotB + 1);
        drawCurveSwatch(disp, col_f2 + 4, UI_CONTENT_Y + 4, slotB, true);
        disp->draw_text_clipped(col_f2 + 13, UI_CONTENT_Y + 3, 70, 8, UI_COL_INK, -1, hdrB);
    }

    /* Vertical dividers */
    disp->draw_vline(col_f1, UI_CONTENT_Y, UI_CONTENT_Y + UI_CONTENT_H - 1, UI_COL_BORDER);
    if (has_B) {
        disp->draw_vline(col_f2, UI_CONTENT_Y, UI_CONTENT_Y + UI_CONTENT_H - 1, UI_COL_BORDER);
    }

    double step = (st->table_custom_step > 0.0)
                      ? st->table_custom_step
                      : kTableSteps[st->table_step_idx % TABLE_STEP_COUNT];
    for (int r = 0; r < 6; r++) {
        int ry = UI_CONTENT_Y + 15 + r * 13;
        if ((r & 1) != 0) {
            disp->draw_box(0, (uint32_t)ry, LCD_PIX_W - 1, (uint32_t)(ry + 12), -1, UI_COL_ALT_ROW);
            disp->draw_vline(col_f1, ry, ry + 12, UI_COL_BORDER);
            if (has_B) disp->draw_vline(col_f2, ry, ry + 12, UI_COL_BORDER);
        }

        double xv = st->table_x0 + step * (double)r;
        char bx[20], b1[20], b2[20];
        formatCompactNum(xv, bx, sizeof(bx));
        formatTableValue(st, slotA, xv, b1, sizeof(b1));
        disp->draw_text_clipped(col_x + 2, ry + 2, col_f1 - col_x - 4, 8, UI_COL_TEXT, -1, bx);
        disp->draw_text_clipped(col_f1 + 4, ry + 2, (has_B ? col_f2 : LCD_PIX_W) - col_f1 - 6, 8, UI_COL_INK, -1, b1);
        if (has_B) {
            formatTableValue(st, slotB, xv, b2, sizeof(b2));
            disp->draw_text_clipped(col_f2 + 4, ry + 2, LCD_PIX_W - col_f2 - 6, 8, UI_COL_TEXT, -1, b2);
        }
    }

    disp->resetClip();
}

static void renderScreen(UI_Display *disp, CalcState *st) {
    if (disp == NULL || !disp->hasBuffer() || st == NULL || st->dirty_mask == 0U) return;

    uint8_t mask = st->dirty_mask;
    st->dirty_mask = 0U;

    disp->beginFrame();
    if (st->mode == MODE_CALC) {
        if (mask & CALC_DIRTY_TOP) {
            drawTopBar(disp, st);
        }
        // A full-screen formula pan only changes the opaque popup. The
        // narrow history margins remain intact until the next full redraw.
        if ((mask & CALC_DIRTY_HIST) && !(mask == CALC_DIRTY_HIST && st->popup == POPUP_PRETTY)) {
            drawCalcHistory(disp, st);
        }
        if (mask & CALC_DIRTY_ED) {
            disp->draw_box(0, CALC_ED_Y0, LCD_PIX_W - 1, CALC_ED_Y1, -1, UI_COL_WHITE);
            bool ed_focused = (st->hist_focus < 0 && st->popup == POPUP_NONE);
            drawEditorBox(disp, &st->editor,
                          CALC_ED_BOX_X, CALC_ED_BOX_Y, CALC_ED_BOX_W, CALC_ED_BOX_H,
                          CALC_ED_TEXT_X, CALC_ED_TEXT_Y, CALC_ED_VIS_CHARS,
                          ed_focused, st->cursor_visible && !st->engine.isBusy());
        }
        if (st->popup != POPUP_NONE && (mask & (CALC_DIRTY_HIST | CALC_DIRTY_ED))) {
            drawCalcPopup(disp, st);
        }
        if (mask & CALC_DIRTY_SOFT) {
            drawSoftkeyBar(disp, st);
        }
    } else if (mask == CALC_DIRTY_TOP) {
        drawTopBar(disp, st);
    } else {
        double trace_y = NAN;
        drawTopBar(disp, st, &trace_y);
        bool trace_only = st->mode == MODE_PLOT && st->popup == POPUP_NONE &&
                          (mask & ~CALC_DIRTY_TOP) == CALC_DIRTY_TRACE;
        if (trace_only) {
            // Flush the header separately, avoiding the rectangle spanning
            // the entire screen width from the header down to the cursor.
            disp->endFrame();
            disp->beginFrame();
        } else if (st->mode == MODE_SYMB) {
            drawSymbView(disp, st);
        } else if (st->mode == MODE_TABLE) {
            drawTableView(disp, st);
        } else {
            drawPlotCanvas(disp, st);
        }
        if (st->popup != POPUP_NONE) drawCalcPopup(disp, st);
        else if (st->mode == MODE_PLOT) drawTraceMarker(disp, st, trace_y, trace_only);
        if (!trace_only) drawSoftkeyBar(disp, st);
    }
    if ((mask & CALC_DIRTY_HIST) && st->toast_until_ms &&
        (st->popup != POPUP_NONE || st->mode == MODE_SYMB || st->mode == MODE_TABLE)) {
        // Errors must stay visible above modal forms without closing them.
        disp->resetClip();
        disp->draw_round_rect(8, 16, LCD_PIX_W - 16, 13, UI_COL_WHITE, UI_COL_INK);
        disp->draw_text_centered(11, 19, LCD_PIX_W - 22, 8, UI_COL_WHITE, -1, st->toast_msg);
    }
    disp->endFrame();
}

/* ============================================================================
 * Keymap Translation for Editor Input (Calc Editor & Plot f(x) Editor)
 * ============================================================================ */

static char mapAlphaChar(uint32_t key, bool upper) {
    char ch = 0;
    switch (key) {
    case KEY_VARS:           ch = 'a'; break;
    case KEY_MATH:           ch = 'b'; break;
    case KEY_ABC:            ch = 'c'; break;
    case KEY_XTPHIN:         ch = 'd'; break;
    case KEY_SIN:            ch = 'e'; break;
    case KEY_COS:            ch = 'f'; break;
    case KEY_TAN:            ch = 'g'; break;
    case KEY_LN:             ch = 'h'; break;
    case KEY_LOG:            ch = 'i'; break;
    case KEY_X2:             ch = 'j'; break;
    case KEY_XY:             ch = 'k'; break;
    case KEY_LEFTBRACKET:    ch = 'l'; break;
    case KEY_RIGHTBRACKET:   ch = 'm'; break;
    case KEY_DIVISION:       ch = 'n'; break;
    case KEY_COMMA:          ch = 'o'; break;
    case KEY_7:              ch = 'p'; break;
    case KEY_8:              ch = 'q'; break;
    case KEY_9:              ch = 'r'; break;
    case KEY_MULTIPLICATION: ch = 's'; break;
    case KEY_4:              ch = 't'; break;
    case KEY_5:              ch = 'u'; break;
    case KEY_6:              ch = 'v'; break;
    case KEY_SUBTRACTION:    ch = 'w'; break;
    case KEY_1:              ch = 'x'; break;
    case KEY_2:              ch = 'y'; break;
    case KEY_3:              ch = 'z'; break;
    case KEY_PLUS:           return ' ';
    case KEY_0:              return '"';
    case KEY_DOT:            return ':';
    case KEY_NEGATIVE:       return ';';
    default:                 return 0;
    }
    if (upper && ch >= 'a' && ch <= 'z') {
        ch = (char)(ch - 'a' + 'A');
    }
    return ch;
}

static bool handleSimpleCellInput(CalcState *st, char *buf, size_t cap, uint32_t key) {
    int alpha = st->alpha;
    if (buf == NULL || cap < 2U) return false;
    bool shifted = st->shift != 0;
    size_t len = strlen(buf);

    if (key == KEY_BACKSPACE) {
        if (shifted) {
            buf[0] = '\0';
            st->shift = 0;
        } else if (len > 0U) {
            buf[len - 1U] = '\0';
        }
        return true;
    }

    if (!shifted && alpha != 0) {
        char ch = mapAlphaChar(key, (alpha == 1));
        if (ch != 0) {
            if (len + 1U >= cap) { setToast(st, "Field full"); return true; }
            buf[len] = ch;
            buf[len + 1U] = '\0';
            return true;
        }
    }

    const char *ins = NULL;
    if (shifted) {
        switch (key) {
        case KEY_3:      ins = "pi"; break;
        case KEY_XTPHIN: ins = "e"; break;
        case KEY_X2:     ins = "sqrt("; break;
        case KEY_2:      ins = "i"; break;
        default:         break;
        }
        if (ins != NULL) {
            st->shift = 0;
        } else {
            return false;
        }
    } else {
        switch (key) {
        case KEY_0:              ins = "0"; break;
        case KEY_1:              ins = "1"; break;
        case KEY_2:              ins = "2"; break;
        case KEY_3:              ins = "3"; break;
        case KEY_4:              ins = "4"; break;
        case KEY_5:              ins = "5"; break;
        case KEY_6:              ins = "6"; break;
        case KEY_7:              ins = "7"; break;
        case KEY_8:              ins = "8"; break;
        case KEY_9:              ins = "9"; break;
        case KEY_DOT:            ins = "."; break;
        case KEY_NEGATIVE:       ins = "-"; break;
        case KEY_SUBTRACTION:    ins = "-"; break;
        case KEY_PLUS:           ins = "+"; break;
        case KEY_MULTIPLICATION: ins = "*"; break;
        case KEY_DIVISION:       ins = "/"; break;
        case KEY_ABC:            ins = "/"; break;
        case KEY_XY:             ins = "^"; break;
        case KEY_LEFTBRACKET:    ins = "("; break;
        case KEY_RIGHTBRACKET:   ins = ")"; break;
        case KEY_XTPHIN:         ins = "x"; break;
        default:                 return false;
        }
    }

    size_t add = strlen(ins);
    if (len + add < cap) {
        memcpy(buf + len, ins, add + 1U);
    } else {
        setToast(st, "Field full");
    }
    return true;
}

/* Returns true if key was handled as text/editing input */
static bool handleEditorKey(CalcState *st, CalcEditor *ed, int vis_chars,
                            uint32_t key, bool allow_auto_ans) {
    bool shifted = (st->shift != 0);

    if (key == KEY_LEFT) {
        if (shifted) {
            ed->cursor = 0;
            editorUpdateScroll(ed, vis_chars);
            st->shift = 0;
        } else {
            editorMoveCursor(ed, -1, vis_chars);
        }
        return true;
    }
    if (key == KEY_RIGHT) {
        if (shifted) {
            ed->cursor = ed->len;
            editorUpdateScroll(ed, vis_chars);
            st->shift = 0;
        } else {
            editorMoveCursor(ed, 1, vis_chars);
        }
        return true;
    }
    if (key == KEY_BACKSPACE) {
        if (shifted) {
            editorClear(ed);
            st->shift = 0;
        } else {
            editorBackspace(ed, vis_chars);
        }
        return true;
    }

    /* Sticky ALPHA mode (when not overridden by one-shot SHIFT) */
    if (!shifted && st->alpha != 0) {
        char ch = mapAlphaChar(key, (st->alpha == 1));
        if (ch != 0) {
            char tmp[2] = { ch, '\0' };
            if (!editorInsert(ed, tmp, 0, vis_chars)) setToast(st, "Editor full");
            return true;
        }
    }

    const char *ins = NULL;
    int back = 0;
    bool auto_ans = false;

    if (shifted) {
        if (key == KEY_VARS) {
            openCharsPopup(st);
            return true;
        }
        if (key == KEY_MATH) {
            st->shift = 0;
            st->popup = POPUP_CAS;
            st->popup_sel = 0;
            st->dirty_mask = CALC_DIRTY_FULL;
            return true;
        }
        if (key == KEY_4 && ed == &st->editor) {
            openGrid(st, true);
            return true;
        }
        if (key == KEY_7 && ed == &st->editor) {
            openGrid(st, false);
            return true;
        }
        if (key == KEY_0 && ed == &st->editor) {
            openHelpPopup(st);
            return true;
        }
        if (key == KEY_LEFTBRACKET) { /* SHIFT+( = Copy */
            st->shift = 0;
            if (ed->len > 0) {
                copyStrSafe(st->clipboard, sizeof(st->clipboard), ed->buf);
                setToast(st, "Copied editor");
            } else if (st->hist_count > 0 && !st->hist[st->hist_count - 1].is_error) {
                const char *res = st->hist[st->hist_count - 1].result;
                if (strlen(res) >= sizeof(st->clipboard)) {
                    setToast(st, "Result too long - use ans");
                } else {
                    copyStrSafe(st->clipboard, sizeof(st->clipboard), res);
                    setToast(st, "Copied last result");
                }
            } else {
                setToast(st, "Nothing to copy");
            }
            st->dirty_mask |= CALC_DIRTY_TOP;
            return true;
        }
        if (key == KEY_RIGHTBRACKET) { /* SHIFT+) = Paste */
            st->shift = 0;
            if (st->clipboard[0] != '\0') {
                if (!editorInsert(ed, st->clipboard, 0, vis_chars)) setToast(st, "Editor full");
            } else {
                setToast(st, "Clipboard empty");
            }
            st->dirty_mask |= CALC_DIRTY_TOP;
            return true;
        }
        if (key == KEY_COMMA) { /* SHIFT+, = Mem */
            st->shift = 0;
            uint32_t used_kb = getHeapAllocateSize() / 1024U;
            uint32_t tot_kb = (uint32_t)(getTotalHeapCapacity() / 1024U);
            uint32_t free_kb = (tot_kb > used_kb) ? (tot_kb - used_kb) : 0U;
            snprintf(st->scratch, sizeof(st->scratch), "RAM free: %lu/%lu KB",
                     (unsigned long)free_kb, (unsigned long)tot_kb);
            setToast(st, st->scratch);
            st->dirty_mask |= CALC_DIRTY_TOP;
            return true;
        }

        switch (key) {
        case KEY_X2:             ins = "sqrt()";      back = 1; break;
        case KEY_XY:             ins = "^(1/)";       back = 1; break;
        case KEY_SIN:            ins = "asin()";      back = 1; break;
        case KEY_COS:            ins = "acos()";      back = 1; break;
        case KEY_TAN:            ins = "atan()";      back = 1; break;
        case KEY_LN:             ins = "exp()";       back = 1; break;
        case KEY_LOG:            ins = "10^()";       back = 1; break;
        case KEY_XTPHIN:         ins = "e";           break;
        case KEY_ABC:            ins = "*pi/180";     break;
        case KEY_NEGATIVE:       ins = "abs()";       back = 1; break;
        case KEY_DOT:            ins = "=";           break;
        case KEY_PLUS:           ins = "sum(,k,1,n)"; back = 7; break;
        case KEY_SUBTRACTION:    ins = "|_";          break;
        case KEY_MULTIPLICATION: ins = "!";           break;
        case KEY_DIVISION:       ins = "^(-1)";       break;
        case KEY_1:              ins = ":=";          break;
        case KEY_2:              ins = "i";           break;
        case KEY_3:              ins = "pi";          break;
        case KEY_5:              ins = "[";           break;
        case KEY_6:              ins = "]";           break;
        case KEY_8:              ins = "{";           break;
        case KEY_9:              ins = "}";           break;
        case KEY_ENTER:          ins = "ans";         break;
        default:                 break;
        }
        if (ins != NULL) {
            st->shift = 0;
            if (!editorInsert(ed, ins, back, vis_chars)) setToast(st, "Editor full");
            return true;
        }
        return false;
    }

    if (key == KEY_ABC && ed == &st->editor && ed->len == 0 && allow_auto_ans) {
        handleToggleSD(st);
        return true;
    }

    switch (key) {
    case KEY_0:              ins = "0"; break;
    case KEY_1:              ins = "1"; break;
    case KEY_2:              ins = "2"; break;
    case KEY_3:              ins = "3"; break;
    case KEY_4:              ins = "4"; break;
    case KEY_5:              ins = "5"; break;
    case KEY_6:              ins = "6"; break;
    case KEY_7:              ins = "7"; break;
    case KEY_8:              ins = "8"; break;
    case KEY_9:              ins = "9"; break;
    case KEY_DOT:            ins = "."; break;
    case KEY_COMMA:          ins = ","; break;
    case KEY_LEFTBRACKET:    ins = "("; break;
    case KEY_RIGHTBRACKET:   ins = ")"; break;
    case KEY_PLUS:           ins = "+"; auto_ans = true; break;
    case KEY_SUBTRACTION:    ins = "-"; auto_ans = true; break;
    case KEY_MULTIPLICATION: ins = "*"; auto_ans = true; break;
    case KEY_DIVISION:       ins = "/"; auto_ans = true; break;
    case KEY_ABC:            ins = "/"; break;
    case KEY_X2:             ins = "^2"; auto_ans = true; break;
    case KEY_XY:             ins = "^";  auto_ans = true; break;
    case KEY_SIN:            ins = "sin()";   back = 1; break;
    case KEY_COS:            ins = "cos()";   back = 1; break;
    case KEY_TAN:            ins = "tan()";   back = 1; break;
    case KEY_LN:             ins = "ln()";    back = 1; break;
    case KEY_LOG:            ins = "log10()"; back = 1; break;
    case KEY_XTPHIN:         ins = "x"; break;
    case KEY_NEGATIVE:       ins = "-"; break;
    default:                 return false;
    }

    if (auto_ans && allow_auto_ans && ed->len == 0 && st->engine.hasAnswer()) {
        editorInsert(ed, "ans", 0, vis_chars);
    }
    if (!editorInsert(ed, ins, back, vis_chars)) setToast(st, "Editor full");
    return true;
}

/* ============================================================================
 * Popup Action & Key Handling
 * ============================================================================ */

static void applyTemplatePopup(CalcState *st, int idx) {
    const CalcTemplateItem *items =
        (st->popup == POPUP_CAS) ? kCasTemplates : kFuncTemplates;
    int count = (st->popup == POPUP_CAS) ? CAS_TEMPLATE_COUNT : FUNC_TEMPLATE_COUNT;
    if (idx < 0 || idx >= count) return;

    int vis_chars = CALC_ED_VIS_CHARS;
    CalcEditor *ed = activeEditor(st, &vis_chars);
    closePopup(st);
    st->hist_focus = -1;
    if (!editorInsert(ed, items[idx].text, items[idx].cursor_back, vis_chars))
        setToast(st, "Editor full");
    resetCursorBlink(st);
    st->dirty_mask = CALC_DIRTY_FULL;
}

static void applyMenuAction(CalcState *st, int idx) {
    if ((idx == 7 || idx == 8) && st->popup != POPUP_CONFIRM) {
        st->popup = POPUP_CONFIRM;
        st->popup_sel = idx;
        st->dirty_mask = CALC_DIRTY_FULL;
        return;
    }
    closePopup(st);
    switch (idx) {
    case 0: /* CAS Catalog */
        openCatalogPopup(st);
        return;
    case 1: /* Variables (VARS) */
        openVarsPopup(st);
        return;
    case 2: /* Matrix Editor */
        openGrid(st, true);
        return;
    case 3: /* List Editor */
        openGrid(st, false);
        return;
    case 4: /* Plot f1..f4 (SYMB) */
        enterSymbMode(st);
        return;
    case 5: /* 2D Math View */
        openPrettyPopup(st, (st->hist_focus >= 0) ? st->hist_focus : (st->hist_count - 1));
        return;
    case 6: /* Modes */
        openModesPopup(st);
        return;
    case 7: /* Clear History */
        st->hist_count = 0;
        st->hist_focus = -1;
        st->hist_scroll = 0;
        st->hist_hscroll = 0;
        st->history_dirty = true;
        setToast(st, "History cleared");
        break;
    case 8: /* Restart CAS */
        if (st->engine.isBusy()) {
            setToast(st, "Wait for CAS");
        } else if (st->engine.beginReset()) {
            st->reset_pending = true;
            setToast(st, "Resetting CAS...");
        } else setToast(st, "CAS not ready");
        break;
    default:
        break;
    }
    st->dirty_mask = CALC_DIRTY_FULL;
}

static int keyToDigitIndex(uint32_t key) {
    switch (key) {
    case KEY_1: return 0;
    case KEY_2: return 1;
    case KEY_3: return 2;
    case KEY_4: return 3;
    case KEY_5: return 4;
    case KEY_6: return 5;
    case KEY_7: return 6;
    case KEY_8: return 7;
    case KEY_9: return 8;
    case KEY_0: return 9;
    default:    return -1;
    }
}

static void useGrid(CalcState *st, uint32_t key) {
    GridEditor &ed = st->grid;
    const CalcGrid &g = ed.data;
    const char *op = g.matrix ? kMatOpPrefix[ed.op] : kListOpPrefix[ed.op];
    char name[3], expr[24];
    g.name(name);
    snprintf(expr, sizeof(expr), "%s%s%s", op, name, *op ? ")" : "");
    if (key == KEY_F4 && st->editor.len + strlen(expr) >= sizeof(st->editor.buf)) {
        setToast(st, "Editor full");
        return;
    }
    if (ed.editing && (ed.dirty || !g.sizes[g.slot])) {
        ed.after_save = key;
        requestGrid(st, GRID_SAVE);
        return;
    }
    if (!g.sizes[g.slot]) { setToast(st, "Empty slot"); return; }
    if (key == KEY_F4) {
        if (!editorInsert(&st->editor, expr, 0, CALC_ED_VIS_CHARS)) {
            setToast(st, "Editor full");
            return;
        }
    } else if (!startEval(st, expr, st->approx_mode)) return;
    closePopup(st);
    st->hist_focus = -1;
    resetCursorBlink(st);
}

static bool finishGrid(CalcState *st) {
    GridEditor &ed = st->grid;
    CalcGrid &g = ed.data;
    ed.pending = false;
    st->dirty_mask = CALC_DIRTY_FULL;
    refreshIndicators(st, false);
    if (g.error != GRID_OK) {
        if (g.cmd == GRID_INDEX) closePopup(st);
        setToast(st, g.error == GRID_IO ? "Save failed - check storage" :
                     g.error == GRID_CANCELLED ? "Cancelled" :
                     g.error == GRID_BAD_SHAPE ? "Cannot edit - use VARS" :
                     g.error == GRID_TOO_LONG ? "Cell result too large" : "Check cell values");
        return false;
    }
    st->toast_until_ms = 0;
    if (g.cmd == GRID_READ) {
        ed.editing = true;
        ed.r = ed.c = ed.scroll = 0;
    }
    if (g.cmd != GRID_SAVE && g.cmd != GRID_CLEAR) return false;
    ed.dirty = ed.editing = false;
    if (g.cmd == GRID_SAVE && ed.after_save) useGrid(st, ed.after_save);
    return true;
}

static void gridKey(CalcState *st, uint32_t key) {
    GridEditor &ed = st->grid;
    CalcGrid &g = ed.data;
    if (ed.pending) return;
    st->dirty_mask = CALC_DIRTY_FULL;
    st->toast_until_ms = 0;
    if (ed.confirm) {
        if (key == KEY_F6) ed.confirm = false;
        if (key == KEY_F5 || key == KEY_ENTER) {
            ed.confirm = false;
            if (ed.editing) ed.dirty = ed.editing = false;
            else requestGrid(st, GRID_CLEAR);
        }
        return;
    }
    if (key == KEY_F6) {
        if (!ed.editing) closePopup(st);
        else if (ed.dirty) ed.confirm = true;
        else ed.editing = false;
        return;
    }
    if (key == KEY_F3) {
        ed.op = (ed.op + 1) % (g.matrix ? MAT_OP_COUNT : LIST_OP_COUNT);
        return;
    }
    if (key == KEY_F4 || (key == KEY_F5 && (!ed.editing || st->shift))) {
        useGrid(st, key);
        return;
    }
    if (!ed.editing) {
        int digit = keyToDigitIndex(key);
        bool direct = digit >= 0 && digit < 9;
        if (direct) g.slot = digit;
        if (key == KEY_LEFT) g.slot = (g.slot+8)%9;
        if (key == KEY_RIGHT) g.slot = (g.slot+1)%9;
        if (key == KEY_UP) g.slot = (g.slot+6)%9;
        if (key == KEY_DOWN) g.slot = (g.slot+3)%9;
        st->last_slot[g.matrix] = g.slot;
        if (key == KEY_F2 || key == KEY_BACKSPACE) {
            if (g.sizes[g.slot]) ed.confirm = true;
            else setToast(st, "Empty slot");
        } else if (direct || key == KEY_ENTER || key == KEY_F1) {
            if (g.sizes[g.slot] == 255) setToast(st, "Cannot edit - use VARS");
            else if (g.sizes[g.slot]) requestGrid(st, GRID_READ);
            else {
                memset(g.cells, 0, sizeof(g.cells));
                g.rows = g.cols = g.matrix ? 2 : 1;
                ed.editing = true;
                ed.r = ed.c = ed.scroll = 0;
            }
        }
        return;
    }
    if (key == KEY_F5) {
        ed.after_save = 0;
        if (ed.dirty || !g.sizes[g.slot]) requestGrid(st, GRID_SAVE);
        else ed.editing = false;
        return;
    }
    if (g.matrix && (key == KEY_F1 || key == KEY_F2)) {
        uint8_t &n = key == KEY_F1 ? g.rows : g.cols;
        if (st->shift ? n == 1 : n == 5) {
            setToast(st, st->shift ? "Minimum 1" : "Max 5 - SHIFT to shrink");
            return;
        }
        n += st->shift ? -1 : 1;
        if (ed.r >= g.rows) ed.r = g.rows - 1;
        if (ed.c >= g.cols) ed.c = g.cols - 1;
        ed.dirty = true;
    } else if (!g.matrix && (key == KEY_F1 || (key == KEY_ENTER && ed.r == g.rows-1))) {
        if (g.rows == 24) { setToast(st, "Max 24 items"); return; }
        g.cells[g.rows][0] = 0;
        ed.r = g.rows++;
    } else if (!g.matrix && key == KEY_F2) {
        if (g.rows > 1) {
            --g.rows;
            memmove(g.cells[ed.r], g.cells[ed.r+1], (g.rows-ed.r)*sizeof(g.cells[0]));
            if (ed.r == g.rows) --ed.r;
            if (ed.scroll && ed.scroll+5 > g.rows) --ed.scroll;
        } else g.cells[0][0] = 0;
        ed.dirty = true;
    } else if (key == KEY_ENTER) {
        if (++ed.c >= g.cols) { ed.c = 0; ed.r = (ed.r+1)%g.rows; }
    } else if (key == KEY_RIGHT) ed.c = (ed.c+1)%g.cols;
    else if (key == KEY_LEFT) ed.c = (ed.c+g.cols-1)%g.cols;
    else if (key == KEY_UP) ed.r = (ed.r+g.rows-1)%g.rows;
    else if (key == KEY_DOWN) ed.r = (ed.r+1)%g.rows;
    else {
        char *cell = g.cell(ed.r, ed.c);
        size_t before = strlen(cell);
        if (handleSimpleCellInput(st, cell, sizeof(g.cells[0]), key) && strlen(cell) != before)
            ed.dirty = true;
    }
    if (ed.r < ed.scroll) ed.scroll = ed.r;
    if (ed.r >= ed.scroll+5) ed.scroll = ed.r-4;
}

static void handlePopupKey(CalcState *st, uint32_t key) {
    if (gridPopup(st->popup)) {
        gridKey(st, key);
        return;
    }
    if (key == KEY_F6) {
        closePopup(st);
        return;
    }

    if (st->popup == POPUP_CONFIRM) {
        if (key == KEY_ENTER || key == KEY_F5) applyMenuAction(st, st->popup_sel);
        return;
    }

    if (st->popup == POPUP_CHARS) {
        const int cols = 6;
        if (key == KEY_LEFT) {
            st->popup_sel = (st->popup_sel + CHARS_COUNT - 1) % CHARS_COUNT;
            st->dirty_mask = CALC_DIRTY_FULL;
        } else if (key == KEY_RIGHT) {
            st->popup_sel = (st->popup_sel + 1) % CHARS_COUNT;
            st->dirty_mask = CALC_DIRTY_FULL;
        } else if (key == KEY_UP) {
            st->popup_sel = (st->popup_sel + CHARS_COUNT - cols) % CHARS_COUNT;
            st->dirty_mask = CALC_DIRTY_FULL;
        } else if (key == KEY_DOWN) {
            st->popup_sel = (st->popup_sel + cols) % CHARS_COUNT;
            st->dirty_mask = CALC_DIRTY_FULL;
        } else if (key == KEY_ENTER || key == KEY_F5) {
            const char *tok = kCharsItems[st->popup_sel % CHARS_COUNT].token;
            int vis_chars = CALC_ED_VIS_CHARS;
            CalcEditor *ed = activeEditor(st, &vis_chars);
            closePopup(st);
            st->hist_focus = -1;
            if (!editorInsert(ed, tok, 0, vis_chars)) setToast(st, "Editor full");
            resetCursorBlink(st);
        }
        return;
    }

    if (st->popup == POPUP_PLOT_SETUP) {
        if (key == KEY_UP) {
            st->form_sel = (st->form_sel + 3) % 4;
            st->dirty_mask = CALC_DIRTY_FULL;
        } else if (key == KEY_DOWN) {
            st->form_sel = (st->form_sel + 1) % 4;
            st->dirty_mask = CALC_DIRTY_FULL;
        } else if (key == KEY_F1) { /* Std [-10,10] */
            copyStrSafe(st->form_buf[0], sizeof(st->form_buf[0]), "-10");
            copyStrSafe(st->form_buf[1], sizeof(st->form_buf[1]), "10");
            copyStrSafe(st->form_buf[2], sizeof(st->form_buf[2]), "-10");
            copyStrSafe(st->form_buf[3], sizeof(st->form_buf[3]), "10");
            st->dirty_mask = CALC_DIRTY_FULL;
        } else if (key == KEY_F2) { /* Trig [-2*pi, 2*pi] */
            copyStrSafe(st->form_buf[0], sizeof(st->form_buf[0]), "-2*pi");
            copyStrSafe(st->form_buf[1], sizeof(st->form_buf[1]), "2*pi");
            copyStrSafe(st->form_buf[2], sizeof(st->form_buf[2]), "-2");
            copyStrSafe(st->form_buf[3], sizeof(st->form_buf[3]), "2");
            st->dirty_mask = CALC_DIRTY_FULL;
        } else if (key == KEY_F3) { /* 1:1 from Xmin..Xmax */
            double x0 = PLOT_DEFAULT_XMIN, x1 = PLOT_DEFAULT_XMAX;
            if (calcEvalSimpleNumeric(st->form_buf[0], st->deg_mode, &x0) &&
                calcEvalSimpleNumeric(st->form_buf[1], st->deg_mode, &x1) && x1 > x0) {
                double hy = 0.5 * (x1 - x0) * PLOT_PIXEL_ASPECT;
                formatSetupValue(-hy, st->form_buf[2], sizeof(st->form_buf[2]));
                formatSetupValue(hy, st->form_buf[3], sizeof(st->form_buf[3]));
            }
            st->dirty_mask = CALC_DIRTY_FULL;
        } else if (key == KEY_F4) {
            st->form_buf[st->form_sel][0] = '\0';
            st->dirty_mask = CALC_DIRTY_FULL;
        } else if (key == KEY_ENTER || key == KEY_F5) {
            double v[4];
            bool ok = true;
            for (int i = 0; i < 4; i++) {
                if (!calcEvalSimpleNumeric(st->form_buf[i], st->deg_mode, &v[i])) ok = false;
            }
            if (!ok || !usableAxis(v[0], v[1]) || !usableAxis(v[2], v[3])) {
                setToast(st, "Invalid window range");
                return;
            }
            st->plot_x_min = v[0];
            st->plot_x_max = v[1];
            st->plot_y_min = v[2];
            st->plot_y_max = v[3];
            st->plot_y_fitted = true;
            st->plot_autocenter_pending = false;
            st->trace_px = PLOT_W / 2;
            st->trace_exact_x = NAN;
            closePopup(st);
            if (!requirePlotSlot(st)) return;
            st->mode = MODE_PLOT;
            resamplePlot(st, false);
        } else if (handleSimpleCellInput(st, st->form_buf[st->form_sel], sizeof(st->form_buf[0]),
                                         key)) {
            st->dirty_mask = CALC_DIRTY_FULL;
        }
        return;
    }

    if (st->popup == POPUP_NUM_SETUP) {
        if (key == KEY_UP || key == KEY_DOWN) {
            st->form_sel = 1 - st->form_sel;
            st->dirty_mask = CALC_DIRTY_FULL;
        } else if (key == KEY_F1) {
            st->form_buf[st->form_sel][0] = '\0';
            st->dirty_mask = CALC_DIRTY_FULL;
        } else if (key == KEY_ENTER || key == KEY_F5) {
            double x0 = 0.0, dx = 0.0;
            if (!calcEvalSimpleNumeric(st->form_buf[0], st->deg_mode, &x0) ||
                !calcEvalSimpleNumeric(st->form_buf[1], st->deg_mode, &dx) || !usableTable(x0, dx)) {
                setToast(st, "Invalid table setup");
                return;
            }
            st->table_x0 = x0;
            st->table_custom_step = dx;
            enterTableMode(st);
        } else if (handleSimpleCellInput(st, st->form_buf[st->form_sel], sizeof(st->form_buf[0]),
                                         key)) {
            st->dirty_mask = CALC_DIRTY_FULL;
        }
        return;
    }

    if (st->popup == POPUP_JUMP_X) {
        if (key == KEY_F1) {
            st->form_buf[0][0] = '\0';
            st->dirty_mask = CALC_DIRTY_FULL;
        } else if (key == KEY_ENTER || key == KEY_F5) {
            double tx = 0.0;
            if (!calcEvalSimpleNumeric(st->form_buf[0], st->deg_mode, &tx)) {
                setToast(st, "Invalid x value");
                return;
            }
            double hx = 0.5 * (st->plot_x_max - st->plot_x_min);
            if (!usableAxis(tx - hx, tx + hx)) { setToast(st, "X out of range"); return; }
            closePopup(st);
            if (tx < st->plot_x_min || tx > st->plot_x_max) {
                st->plot_x_min = tx - hx;
                st->plot_x_max = tx + hx;
                resamplePlot(st, false);
            }
            plotJumpTraceToX(st, tx);
            st->dirty_mask = CALC_DIRTY_FULL;
        } else if (handleSimpleCellInput(st, st->form_buf[0], sizeof(st->form_buf[0]),
                                         key)) {
            st->dirty_mask = CALC_DIRTY_FULL;
        }
        return;
    }

    if (st->popup == POPUP_MODES) {
        if (key == KEY_UP) {
            st->popup_sel = (st->popup_sel + 4) % 5;
            st->dirty_mask = CALC_DIRTY_FULL;
        } else if (key == KEY_DOWN) {
            st->popup_sel = (st->popup_sel + 1) % 5;
            st->dirty_mask = CALC_DIRTY_FULL;
        } else if (key == KEY_ENTER || key == KEY_F5 || key == KEY_LEFT || key == KEY_RIGHT) {
            switch (st->popup_sel) {
            case 0:
                st->deg_mode = !st->deg_mode;
                config_set_calc_deg(st->deg_mode);
                if (st->mode == MODE_TABLE || st->mode == MODE_PLOT) resamplePlot(st, false);
                break;
            case 1:
                st->approx_mode = !st->approx_mode;
                config_set_calc_approx(st->approx_mode);
                break;
            case 2:
                st->pretty_mode = !st->pretty_mode;
                config_set_calc_pretty(st->pretty_mode);
                break;
            case 3:
                config_set_language((config_get_language() == UI_LANG_CN) ? UI_LANG_EN : UI_LANG_CN);
                break;
            case 4: {
                int c = config_get_contrast();
                if (key == KEY_LEFT) c -= 5;
                else if (key == KEY_RIGHT) c += 5;
                else c = (c >= 100) ? 40 : (c + 10);
                if (c < 20) c = 20;
                if (c > 110) c = 110;
                config_set_contrast(c);
                ll_disp_set_contrast((uint32_t)c);
                break;
            }
            default:
                break;
            }
            st->dirty_mask = CALC_DIRTY_FULL;
        }
        return;
    }

    if (st->popup == POPUP_HELP) {
        if (key == KEY_LEFT || key == KEY_RIGHT || key == KEY_F1) {
            st->help_page ^= 1;
            st->dirty_mask = CALC_DIRTY_FULL;
        } else if (key == KEY_ENTER) {
            closePopup(st);
        }
        return;
    }

    if (st->popup == POPUP_PLOT_CALC) {
        int d = keyToDigitIndex(key);
        if (d >= 0 && d < PLOT_CALC_COUNT) {
            closePopup(st);
            runPlotAnalysis(st, d);
            return;
        }
        if (key == KEY_UP) {
            st->popup_sel = (st->popup_sel + PLOT_CALC_COUNT - 1) % PLOT_CALC_COUNT;
            st->dirty_mask = CALC_DIRTY_FULL;
        } else if (key == KEY_DOWN) {
            st->popup_sel = (st->popup_sel + 1) % PLOT_CALC_COUNT;
            st->dirty_mask = CALC_DIRTY_FULL;
        } else if (key == KEY_ENTER || key == KEY_F5) {
            int sel = st->popup_sel;
            closePopup(st);
            runPlotAnalysis(st, sel);
        }
        return;
    }

    if (st->popup == POPUP_PRETTY) {
        const int vw = 236;
        const int vh = (st->pretty_last_res_h > 0) ? st->pretty_last_res_h : 44;
        int max_px = (st->pretty_bounds.width > vw) ? (st->pretty_bounds.width - vw + 8) : 0;
        int max_py = (st->pretty_bounds.height > vh) ? (st->pretty_bounds.height - vh + 8) : 0;
        if (key == KEY_LEFT) {
            st->pretty_pan_x -= 16;
            if (st->pretty_pan_x < 0) st->pretty_pan_x = 0;
            st->dirty_mask |= CALC_DIRTY_HIST;
        } else if (key == KEY_RIGHT) {
            st->pretty_pan_x += 16;
            if (st->pretty_pan_x > max_px) st->pretty_pan_x = max_px;
            st->dirty_mask |= CALC_DIRTY_HIST;
        } else if (key == KEY_UP) {
            st->pretty_pan_y -= 12;
            if (st->pretty_pan_y < 0) st->pretty_pan_y = 0;
            st->dirty_mask |= CALC_DIRTY_HIST;
        } else if (key == KEY_DOWN) {
            st->pretty_pan_y += 12;
            if (st->pretty_pan_y > max_py) st->pretty_pan_y = max_py;
            st->dirty_mask |= CALC_DIRTY_HIST;
        } else if (key == KEY_F2) {
            st->pretty_view_mode = (st->pretty_view_mode + 1) % 3;
            st->pretty_pan_x = 0;
            st->pretty_pan_y = 0;
            st->dirty_mask = CALC_DIRTY_FULL;
        } else if (key == KEY_F4) {
            if (st->pretty_hist_idx > 0) {
                st->pretty_hist_idx--;
                st->pretty_pan_x = 0;
                st->pretty_pan_y = 0;
                st->dirty_mask = CALC_DIRTY_FULL;
            }
        } else if (key == KEY_F5) {
            if (st->pretty_hist_idx + 1 < st->hist_count) {
                st->pretty_hist_idx++;
                st->pretty_pan_x = 0;
                st->pretty_pan_y = 0;
                st->dirty_mask = CALC_DIRTY_FULL;
            }
        } else if (key == KEY_F1 || key == KEY_ENTER) {
            if (st->pretty_hist_idx >= 0 && st->pretty_hist_idx < st->hist_count &&
                !st->hist[st->pretty_hist_idx].is_error) {
                if (!insertEditorResult(st, st->hist[st->pretty_hist_idx].result)) return;
            }
            closePopup(st);
            st->hist_focus = -1;
            resetCursorBlink(st);
        } else if (key == KEY_F3) {
            if (st->pretty_hist_idx >= 0 && st->pretty_hist_idx < st->hist_count) {
                st->hist_focus = st->pretty_hist_idx;
                handleToggleSD(st);
            }
        }
        return;
    }

    if (st->popup == POPUP_VARS) {
        if (st->vars_pending || st->purge_pending) return;
        const int vis = 5;
        if ((key == KEY_ENTER || key == KEY_F1 || key == KEY_BACKSPACE || key == KEY_F4) &&
            st->popup_sel >= 0 && st->popup_sel < st->vars_list.count &&
            st->vars_list.items[st->popup_sel].truncated_name) {
            // A displayed prefix can name a different, shorter CAS variable.
            closePopup(st);
            setToast(st, "Name too long for VARS");
            return;
        }
        if (key == KEY_UP && st->vars_list.count > 0) {
            if (st->popup_sel > 0) st->popup_sel--;
            if (st->popup_sel < st->vars_scroll) st->vars_scroll = st->popup_sel;
            st->dirty_mask |= CALC_DIRTY_HIST;
        } else if (key == KEY_DOWN && st->vars_list.count > 0) {
            if (st->popup_sel + 1 < st->vars_list.count) st->popup_sel++;
            if (st->popup_sel >= st->vars_scroll + vis) st->vars_scroll = st->popup_sel - vis + 1;
            st->dirty_mask |= CALC_DIRTY_HIST;
        } else if ((key == KEY_ENTER || key == KEY_F1) &&
                   st->vars_list.count > 0 && st->popup_sel < st->vars_list.count) {
            int vis_chars = CALC_ED_VIS_CHARS;
            CalcEditor *ed = activeEditor(st, &vis_chars);
            if (!editorInsert(ed, st->vars_list.items[st->popup_sel].name, 0, vis_chars))
                setToast(st, "Editor full");
            closePopup(st);
            st->hist_focus = -1;
            resetCursorBlink(st);
        } else if ((key == KEY_BACKSPACE || key == KEY_F4) &&
                   st->vars_list.count > 0 && st->popup_sel < st->vars_list.count &&
                   !st->engine.isBusy()) {
            if (st->engine.beginPurgeVar(st->vars_list.items[st->popup_sel].name)) {
                st->purge_pending = true;
                st->dirty_mask |= CALC_DIRTY_HIST;
            }
        }
        return;
    }

    if (st->popup == POPUP_CATALOG) {
        const int vis = 5;
        if (key == KEY_LEFT || key == KEY_F1) {
            st->cat_id = (uint8_t)((st->cat_id + CAT_COUNT - 1) % CAT_COUNT);
            refreshCatalogFilter(st);
            st->dirty_mask |= CALC_DIRTY_HIST;
            return;
        }
        if (key == KEY_RIGHT || key == KEY_F2) {
            st->cat_id = (uint8_t)((st->cat_id + 1) % CAT_COUNT);
            refreshCatalogFilter(st);
            st->dirty_mask |= CALC_DIRTY_HIST;
            return;
        }
        if (key == KEY_F3) {
            st->cat_query[0] = '\0';
            st->cat_query_len = 0;
            refreshCatalogFilter(st);
            st->dirty_mask |= CALC_DIRTY_HIST;
            return;
        }
        if (key == KEY_UP && st->cat_match_count > 0) {
            if (st->popup_sel > 0) st->popup_sel--;
            if (st->popup_sel < st->cat_scroll) st->cat_scroll = st->popup_sel;
            st->dirty_mask |= CALC_DIRTY_HIST;
            return;
        }
        if (key == KEY_DOWN && st->cat_match_count > 0) {
            if (st->popup_sel + 1 < st->cat_match_count) st->popup_sel++;
            if (st->popup_sel >= st->cat_scroll + vis) st->cat_scroll = st->popup_sel - vis + 1;
            st->dirty_mask |= CALC_DIRTY_HIST;
            return;
        }
        if ((key == KEY_ENTER || key == KEY_F5) &&
            st->cat_match_count > 0 && st->popup_sel < st->cat_match_count) {
            const CalcCatalogEntry *e = calcCatalogGet((int)st->cat_matches[st->popup_sel]);
            int vis_chars = CALC_ED_VIS_CHARS;
            CalcEditor *ed = activeEditor(st, &vis_chars);
            closePopup(st);
            st->hist_focus = -1;
            if (e != NULL) {
                if (!editorInsert(ed, e->tmpl, e->cursor_back, vis_chars))
                    setToast(st, "Editor full");
            }
            resetCursorBlink(st);
            return;
        }
        if (key == KEY_BACKSPACE) {
            if (st->cat_query_len > 0) {
                st->cat_query[--st->cat_query_len] = '\0';
                refreshCatalogFilter(st);
                st->dirty_mask |= CALC_DIRTY_HIST;
            }
            return;
        }
        /* Direct letter typing filters catalog without needing ALPHA toggle */
        char ch = mapAlphaChar(key, false);
        if (ch >= 'a' && ch <= 'z' && st->cat_query_len + 1 < (int)sizeof(st->cat_query)) {
            st->cat_query[st->cat_query_len++] = ch;
            st->cat_query[st->cat_query_len] = '\0';
            refreshCatalogFilter(st);
            st->dirty_mask |= CALC_DIRTY_HIST;
        }
        return;
    }

    if (key == KEY_F1) {
        st->popup = (st->popup == POPUP_CAS) ? POPUP_NONE : POPUP_CAS;
        st->popup_sel = 0;
        st->dirty_mask = CALC_DIRTY_FULL;
        return;
    }
    if (key == KEY_F2) {
        openCatalogPopup(st);
        return;
    }
    if (key == KEY_F5 && st->plot_editing_fx) {
        applyTemplatePopup(st, st->popup_sel);
        return;
    }
    if (key == KEY_F5) {
        st->popup = (st->popup == POPUP_MENU) ? POPUP_NONE : POPUP_MENU;
        st->popup_sel = 0;
        st->dirty_mask = CALC_DIRTY_FULL;
        return;
    }

    if (st->popup == POPUP_MENU) {
        int d = keyToDigitIndex(key);
        if (d >= 0 && d < MENU_ITEM_COUNT) {
            applyMenuAction(st, d);
            return;
        }
        if (key == KEY_UP) {
            st->popup_sel = (st->popup_sel + MENU_ITEM_COUNT - 1) % MENU_ITEM_COUNT;
            st->dirty_mask |= CALC_DIRTY_HIST;
        } else if (key == KEY_DOWN) {
            st->popup_sel = (st->popup_sel + 1) % MENU_ITEM_COUNT;
            st->dirty_mask |= CALC_DIRTY_HIST;
        } else if (key == KEY_ENTER) {
            applyMenuAction(st, st->popup_sel);
        }
        return;
    }

    /* 2-column grid (POPUP_CAS / POPUP_FUNC) */
    int count = (st->popup == POPUP_CAS) ? CAS_TEMPLATE_COUNT : FUNC_TEMPLATE_COUNT;
    int d = keyToDigitIndex(key);
    if (d >= 0 && d < count) {
        applyTemplatePopup(st, d);
        return;
    }
    if (key == KEY_LEFT) {
        st->popup_sel = (st->popup_sel + count - 1) % count;
        st->dirty_mask |= CALC_DIRTY_HIST;
    } else if (key == KEY_RIGHT) {
        st->popup_sel = (st->popup_sel + 1) % count;
        st->dirty_mask |= CALC_DIRTY_HIST;
    } else if (key == KEY_UP) {
        st->popup_sel = (st->popup_sel + count - 2) % count;
        st->dirty_mask |= CALC_DIRTY_HIST;
    } else if (key == KEY_DOWN) {
        st->popup_sel = (st->popup_sel + 2) % count;
        st->dirty_mask |= CALC_DIRTY_HIST;
    } else if (key == KEY_ENTER) {
        applyTemplatePopup(st, st->popup_sel);
    }
}

/* ============================================================================
 * Plot Mode Key Handling
 * ============================================================================ */

static void switchSymbToPlot(CalcState *st) {
    closePopup(st);
    st->shift = 0;
    st->alpha = 0;
    st->plot_editing_fx = false;
    st->mode = MODE_PLOT;
    st->plot_trace_mode = true;
    st->plot_trace_branch = 0;
    if (requirePlotSlot(st)) resamplePlot(st, false);
}

static void handleSymbKey(CalcState *st, uint32_t key) {
    if (st->popup != POPUP_NONE) {
        handlePopupKey(st, key);
        return;
    }

    if (st->plot_editing_fx) {
        if (key == KEY_F6) {
            st->plot_editing_fx = false;
            st->dirty_mask = CALC_DIRTY_FULL;
            return;
        }
        if (key == KEY_F1) {
            editorClear(&st->plot_edit);
            resetCursorBlink(st);
            st->dirty_mask = CALC_DIRTY_FULL;
            return;
        }
        if (key == KEY_F2) {
            st->shift = 0;
            st->popup = POPUP_FUNC;
            st->popup_sel = 0;
            st->dirty_mask = CALC_DIRTY_FULL;
            return;
        }
        if (key == KEY_F3) {
            if (!editorInsert(&st->plot_edit, "y", 0, 36)) setToast(st, "Editor full");
            resetCursorBlink(st);
            st->dirty_mask = CALC_DIRTY_FULL;
            return;
        }
        if (key == KEY_F4) {
            if (!editorInsert(&st->plot_edit, "=", 0, 36)) setToast(st, "Editor full");
            resetCursorBlink(st);
            st->dirty_mask = CALC_DIRTY_FULL;
            return;
        }
        if (st->alpha == 0 && st->shift == 0) {
            if (key == KEY_MATH) {
                openCatalogPopup(st);
                return;
            }
            if (key == KEY_VARS) {
                openVarsPopup(st);
                return;
            }
        }
        if ((key == KEY_ENTER && st->shift == 0) || key == KEY_F5) {
            int slot = st->plot_edit_slot;
            const char *s = st->plot_edit.buf;
            while (*s == ' ') s++;
            st->plot_editing_fx = false;
            if (strcmp(st->plot_expr[slot], s) != 0 || (*s != '\0' && !st->plot_enabled[slot])) {
                copyStrSafe(st->plot_expr[slot], sizeof(st->plot_expr[slot]), s);
                bool non_empty = (*s != '\0');
                st->plot_enabled[slot] = non_empty;
                invalidatePlotSlot(st, slot);
                if (non_empty) {
                    st->plot_trace_fn = slot;
                    queuePlotCompile(st, slot, false);
                    startQueuedPlotCompile(st);
                } else {
                    st->plot_compile_queue &= (uint8_t)~(1U << slot);
                    if (!plotSlotEnabled(st, st->plot_trace_fn)) {
                        st->plot_trace_fn = firstActivePlotSlot(st);
                    }
                }
            }
            st->dirty_mask = CALC_DIRTY_FULL;
            return;
        }
        if (handleEditorKey(st, &st->plot_edit, 36, key, false)) {
            resetCursorBlink(st);
            st->dirty_mask = CALC_DIRTY_FULL;
        } else if (st->shift != 0) {
            st->shift = 0;
            st->dirty_mask |= CALC_DIRTY_TOP;
        }
        return;
    }

    bool shifted = (st->shift != 0);
    if (shifted) st->shift = 0;

    if (shifted) {
        if (key == KEY_PLOT) { openPlotSetupPopup(st); return; }
        if (key == KEY_NUM)  { openNumSetupPopup(st); return; }
        if (key == KEY_SYMB) { openModesPopup(st); return; }
    }

    switch (key) {
    case KEY_UP:
        st->symb_sel = (st->symb_sel + CALC_PLOT_SLOTS - 1) % CALC_PLOT_SLOTS;
        st->dirty_mask = CALC_DIRTY_FULL;
        return;
    case KEY_DOWN:
        st->symb_sel = (st->symb_sel + 1) % CALC_PLOT_SLOTS;
        st->dirty_mask = CALC_DIRTY_FULL;
        return;
    case KEY_F1:
    case KEY_ENTER:
        st->plot_edit_slot = st->symb_sel;
        editorSetText(&st->plot_edit, st->plot_expr[st->symb_sel], 36);
        st->plot_editing_fx = true;
        resetCursorBlink(st);
        st->dirty_mask = CALC_DIRTY_FULL;
        return;
    case KEY_F2: {
        int s = st->symb_sel;
        if (st->plot_expr[s][0] != '\0') {
            st->plot_enabled[s] = !st->plot_enabled[s];
            if (st->plot_enabled[s] && !plotSamplesMatchView(st, s)) {
                queuePlotCompile(st, s, false);
                startQueuedPlotCompile(st);
            } else if (!st->plot_enabled[s]) {
                st->plot_compile_queue &= (uint8_t)~(1U << s);
                if (st->plot_trace_fn == s) st->plot_trace_fn = firstActivePlotSlot(st);
            }
            st->dirty_mask = CALC_DIRTY_FULL;
        }
        return;
    }
    case KEY_F3:
    case KEY_BACKSPACE: {
        int s = st->symb_sel;
        st->plot_expr[s][0] = '\0';
        st->plot_enabled[s] = false;
        st->plot_compile_queue &= (uint8_t)~(1U << s);
        invalidatePlotSlot(st, s);
        if (st->plot_trace_fn == s) st->plot_trace_fn = firstActivePlotSlot(st);
        st->dirty_mask = CALC_DIRTY_FULL;
        return;
    }
    case KEY_F4:
        openPlotSetupPopup(st);
        return;
    case KEY_F5:
    case KEY_PLOT:
        switchSymbToPlot(st);
        return;
    case KEY_NUM:
        enterTableMode(st);
        return;
    case KEY_F6:
        st->mode = MODE_CALC;
        resetCursorBlink(st);
        st->dirty_mask = CALC_DIRTY_FULL;
        return;
    default:
        /* Direct typing starts inline editing of the selected slot */
        st->plot_edit_slot = st->symb_sel;
        editorClear(&st->plot_edit);
        if (shifted) st->shift = 1;
        if (handleEditorKey(st, &st->plot_edit, 36, key, false)) {
            st->plot_editing_fx = true;
            resetCursorBlink(st);
            st->dirty_mask = CALC_DIRTY_FULL;
        } else {
            st->shift = 0;
            st->dirty_mask |= CALC_DIRTY_TOP;
        }
        return;
    }
}

static void handleTableKey(CalcState *st, uint32_t key) {
    if (st->popup != POPUP_NONE) {
        handlePopupKey(st, key);
        return;
    }

    bool shifted = (st->shift != 0);
    if (shifted) {
        st->shift = 0;
        if (key == KEY_NUM)  { openNumSetupPopup(st); return; }
        if (key == KEY_PLOT) { openPlotSetupPopup(st); return; }
        if (key == KEY_SYMB) { openModesPopup(st); return; }
        st->dirty_mask |= CALC_DIRTY_TOP;
    }

    double step = (st->table_custom_step > 0.0)
                      ? st->table_custom_step
                      : kTableSteps[st->table_step_idx % TABLE_STEP_COUNT];
    double prev_x = st->table_x0;
    switch (key) {
    case KEY_UP:
        st->table_x0 -= step;
        st->dirty_mask = CALC_DIRTY_FULL;
        break;
    case KEY_DOWN:
        st->table_x0 += step;
        st->dirty_mask = CALC_DIRTY_FULL;
        break;
    case KEY_F1:
        st->table_x0 -= step * 6.0;
        st->dirty_mask = CALC_DIRTY_FULL;
        break;
    case KEY_F2:
        st->table_x0 += step * 6.0;
        st->dirty_mask = CALC_DIRTY_FULL;
        break;
    case KEY_F3:
        st->table_x0 = 0.0;
        st->dirty_mask = CALC_DIRTY_FULL;
        break;
    case KEY_LEFT:
        st->table_custom_step = 0.0;
        st->table_step_idx = (st->table_step_idx + TABLE_STEP_COUNT - 1) % TABLE_STEP_COUNT;
        st->dirty_mask = CALC_DIRTY_FULL;
        break;
    case KEY_RIGHT:
    case KEY_F4:
        st->table_custom_step = 0.0;
        st->table_step_idx = (st->table_step_idx + 1) % TABLE_STEP_COUNT;
        st->dirty_mask = CALC_DIRTY_FULL;
        break;
    case KEY_F5: {
        int n = activePlotCount(st);
        if (n > 2) {
            st->table_col_offset = (st->table_col_offset + 1) % (n - 1);
            st->dirty_mask = CALC_DIRTY_FULL;
        } else {
            switchSymbToPlot(st);
        }
        break;
    }
    case KEY_SYMB:
        enterSymbMode(st);
        break;
    case KEY_F6:
    case KEY_PLOT:
        switchSymbToPlot(st);
        break;
    default:
        break;
    }
    if ((key == KEY_UP || key == KEY_DOWN || key == KEY_F1 || key == KEY_F2) &&
        (!usableTable(st->table_x0, step) || st->table_x0 == prev_x)) {
        st->table_x0 = prev_x;
        setToast(st, "Table limit");
    }
}

static void handlePlotKey(CalcState *st, uint32_t key, bool is_repeat) {
    if (st->popup != POPUP_NONE) {
        handlePopupKey(st, key);
        return;
    }

    /* Normal Plot navigation / controls */
    bool shifted = (st->shift != 0) || (is_repeat && ll_vm_is_key_down(KEY_SHIFT) != 0U);
    if (st->shift != 0) {
        st->shift = 0;
    }

    if (shifted) {
        if (key == KEY_PLOT) { openPlotSetupPopup(st); return; }
        if (key == KEY_NUM)  { openNumSetupPopup(st); return; }
        if (key == KEY_SYMB) { openModesPopup(st); return; }
    }

    /* Quick jump Trace to f1..f4 via keys 1..4 */
    if (!shifted && (key == KEY_1 || key == KEY_2 || key == KEY_3 || key == KEY_4)) {
        int s = (key == KEY_1) ? 0 : ((key == KEY_2) ? 1 : ((key == KEY_3) ? 2 : 3));
        if (plotSlotEnabled(st, s)) {
            st->plot_trace_fn = s;
            st->plot_trace_branch = 0;
            st->plot_trace_mode = true;
            st->dirty_mask = CALC_DIRTY_FULL;
        } else {
            snprintf(st->scratch, sizeof(st->scratch), "f%d empty/off (SYMB)", s + 1);
            setToast(st, st->scratch);
            st->dirty_mask = CALC_DIRTY_FULL;
        }
        return;
    }

    switch (key) {
    case KEY_F1:
        st->plot_trace_mode = !st->plot_trace_mode;
        st->dirty_mask = CALC_DIRTY_FULL;
        break;

    case KEY_F2:
    case KEY_PLUS:
        zoomPlot(st, 0.65);
        break;

    case KEY_F3:
    case KEY_SUBTRACTION:
        zoomPlot(st, 1.54);
        break;

    case KEY_F4:
        if (shifted) {
            st->popup = POPUP_PLOT_CALC;
            st->popup_sel = 0;
            st->dirty_mask = CALC_DIRTY_FULL;
        } else if (st->plot_y_fitted) {
            double cy = (st->plot_y_min <= 0.0 && st->plot_y_max >= 0.0)
                            ? 0.0
                            : 0.5 * (st->plot_y_min + st->plot_y_max);
            applySquareYRange(st, cy);
            st->plot_autocenter_pending = false;
            ensureSquareCurveVisible(st);
            if (anyPlotImplicit(st)) {
                resamplePlot(st, false);
            } else {
                st->dirty_mask = CALC_DIRTY_FULL;
            }
        } else {
            st->plot_y_fitted = true;
            st->plot_autocenter_pending = false;
            bool all_ready = true;
            for (int s = 0; s < CALC_PLOT_SLOTS; s++) {
                if (plotSlotEnabled(st, s) && !st->plot_data[s].is_implicit && !plotSamplesMatchView(st, s)) {
                    all_ready = false;
                    break;
                }
            }
            if (all_ready && applyMergedAutoYRange(st)) {
                if (anyPlotImplicit(st)) {
                    resamplePlot(st, false);
                } else {
                    st->dirty_mask = CALC_DIRTY_FULL;
                }
            } else {
                resamplePlot(st, true);
            }
        }
        break;

    case KEY_BACKSPACE:
        st->plot_x_min = PLOT_DEFAULT_XMIN;
        st->plot_x_max = PLOT_DEFAULT_XMAX;
        st->plot_y_fitted = false;
        applySquareYRange(st, 0.0);
        st->trace_px = PLOT_W / 2;
        st->trace_exact_x = NAN;
        st->plot_autocenter_pending = true;
        resamplePlot(st, false);
        break;

    case KEY_MATH:
        st->popup = POPUP_PLOT_CALC;
        st->popup_sel = 0;
        st->dirty_mask = CALC_DIRTY_FULL;
        break;

    case KEY_NUM:
        enterTableMode(st);
        break;

    case KEY_F5:
    case KEY_SYMB:
        enterSymbMode(st);
        break;

    case KEY_F6:
        st->mode = MODE_CALC;
        resetCursorBlink(st);
        st->dirty_mask = CALC_DIRTY_FULL;
        break;

    case KEY_LEFT:
        if (st->plot_trace_mode) {
            st->trace_exact_x = NAN;
            int step = shifted ? 10 : 1;
            st->trace_px -= step;
            if (st->trace_px < 0) st->trace_px = 0;
            st->dirty_mask |= CALC_DIRTY_TRACE;
        } else {
            st->trace_exact_x = NAN;
            double dx = 0.15 * (st->plot_x_max - st->plot_x_min);
            st->plot_x_min -= dx;
            st->plot_x_max -= dx;
            st->plot_y_fitted = false;
            resamplePlot(st, false);
        }
        break;

    case KEY_RIGHT:
        if (st->plot_trace_mode) {
            st->trace_exact_x = NAN;
            int step = shifted ? 10 : 1;
            st->trace_px += step;
            if (st->trace_px >= PLOT_W) st->trace_px = PLOT_W - 1;
            st->dirty_mask |= CALC_DIRTY_TRACE;
        } else {
            st->trace_exact_x = NAN;
            double dx = 0.15 * (st->plot_x_max - st->plot_x_min);
            st->plot_x_min += dx;
            st->plot_x_max += dx;
            st->plot_y_fitted = false;
            resamplePlot(st, false);
        }
        break;

    case KEY_UP:
    case KEY_DOWN: {
        int dir = (key == KEY_UP) ? -1 : 1;
        int cur = plotSlotEnabled(st, st->plot_trace_fn) ? st->plot_trace_fn : firstActivePlotSlot(st);
        if (!shifted && st->plot_trace_mode && cur >= 0) {
            int branches = st->plot_data[cur].is_implicit
                               ? plotGetImplicitBranchCount(st, cur, st->trace_px)
                               : 0;
            if (branches > 1) {
                int b = ((st->plot_trace_branch % branches) + branches) % branches;
                int nb = b + dir;
                if (nb >= 0 && nb < branches) {
                    st->plot_trace_branch = nb;
                    st->dirty_mask = CALC_DIRTY_FULL;
                    break;
                }
            }
            if (activePlotCount(st) > 1) {
                int nxt = nextActivePlotSlot(st, cur, dir);
                if (nxt >= 0) {
                    st->plot_trace_fn = nxt;
                    st->plot_trace_branch = 0;
                    st->dirty_mask = CALC_DIRTY_FULL;
                    break;
                }
            } else if (branches > 1) {
                st->plot_trace_branch += dir;
                st->dirty_mask = CALC_DIRTY_FULL;
                break;
            }
        }
        double dy = 0.15 * (st->plot_y_max - st->plot_y_min);
        st->plot_y_min += (key == KEY_UP) ? dy : -dy;
        st->plot_y_max += (key == KEY_UP) ? dy : -dy;
        st->plot_y_fitted = false;
        if (anyPlotImplicit(st)) {
            resamplePlot(st, false);
            break;
        }
        st->dirty_mask = CALC_DIRTY_FULL;
        break;
    }

    default:
        if (shifted) {
            st->dirty_mask |= CALC_DIRTY_TOP;
        }
        break;
    }
}

/* ============================================================================
 * Calc Mode Key Handling
 * ============================================================================ */

static void handleHistoryBrowseKey(CalcState *st, uint32_t key) {
    bool shifted = (st->shift != 0);

    switch (key) {
    case KEY_UP:
        if (shifted) { st->shift = 0; st->dirty_mask |= CALC_DIRTY_TOP; }
        if (st->hist_focus > 0) {
            st->hist_focus--;
            st->hist_hscroll = 0;
            histEnsureVisible(st);
            st->dirty_mask |= CALC_DIRTY_HIST;
        }
        return;

    case KEY_DOWN:
        if (shifted) { st->shift = 0; st->dirty_mask |= CALC_DIRTY_TOP; }
        if (st->hist_focus + 1 < st->hist_count) {
            st->hist_focus++;
            st->hist_hscroll = 0;
            histEnsureVisible(st);
            st->dirty_mask |= CALC_DIRTY_HIST;
        } else {
            st->hist_focus = -1;
            st->hist_hscroll = 0;
            resetCursorBlink(st);
            st->dirty_mask = CALC_DIRTY_FULL;
        }
        return;

    case KEY_LEFT: {
        int step = shifted ? 10 : 3;
        if (shifted) { st->shift = 0; st->dirty_mask |= CALC_DIRTY_TOP; }
        st->hist_hscroll -= step;
        if (st->hist_hscroll < 0) st->hist_hscroll = 0;
        st->dirty_mask |= CALC_DIRTY_HIST;
        return;
    }

    case KEY_RIGHT: {
        int step = shifted ? 10 : 3;
        if (shifted) { st->shift = 0; st->dirty_mask |= CALC_DIRTY_TOP; }
        st->hist_hscroll += step;
        st->dirty_mask |= CALC_DIRTY_HIST;
        return;
    }

    case KEY_F1: /* CopyE */
        st->shift = 0;
        editorSetText(&st->editor, st->hist[st->hist_focus].expr, CALC_ED_VIS_CHARS);
        st->hist_focus = -1;
        st->hist_hscroll = 0;
        resetCursorBlink(st);
        st->dirty_mask = CALC_DIRTY_FULL;
        return;

    case KEY_F2: /* CopyR */
        st->shift = 0;
        if (!st->hist[st->hist_focus].is_error) {
            if (!insertEditorResult(st, st->hist[st->hist_focus].result)) return;
        }
        st->hist_focus = -1;
        st->hist_hscroll = 0;
        resetCursorBlink(st);
        st->dirty_mask = CALC_DIRTY_FULL;
        return;

    case KEY_F3:
        st->shift = 0;
        handleToggleSD(st);
        return;

    case KEY_F4: /* 2D Pretty-Print View */
        st->shift = 0;
        openPrettyPopup(st, st->hist_focus);
        return;

    case KEY_F5:
    case KEY_BACKSPACE: {
        st->shift = 0;
        int idx = st->hist_focus;
        if (idx >= 0 && idx < st->hist_count) {
            st->hist.erase(idx, st->hist_count);
            st->hist_count--;
            st->history_dirty = true;
            st->hist_hscroll = 0;
            if (st->hist_count == 0) {
                st->hist_focus = -1;
                st->dirty_mask = CALC_DIRTY_FULL;
            } else {
                if (st->hist_focus >= st->hist_count) {
                    st->hist_focus = st->hist_count - 1;
                }
                st->dirty_mask |= CALC_DIRTY_HIST;
            }
            histEnsureVisible(st);
        }
        return;
    }

    case KEY_F6: /* Edit */
        st->shift = 0;
        st->hist_focus = -1;
        st->hist_hscroll = 0;
        resetCursorBlink(st);
        st->dirty_mask = CALC_DIRTY_FULL;
        return;

    case KEY_ENTER:
        if (shifted) {
            st->shift = 0;
            if (!st->hist[st->hist_focus].is_error) {
                if (!insertEditorResult(st, st->hist[st->hist_focus].result)) return;
            }
        } else {
            editorSetText(&st->editor, st->hist[st->hist_focus].expr, CALC_ED_VIS_CHARS);
        }
        st->hist_focus = -1;
        st->hist_hscroll = 0;
        resetCursorBlink(st);
        st->dirty_mask = CALC_DIRTY_FULL;
        return;

    case KEY_SYMB:
        st->shift = 0;
        enterSymbMode(st);
        return;

    case KEY_PLOT:
        st->shift = 0;
        enterPlotMode(st);
        return;

    case KEY_NUM:
        st->shift = 0;
        st->hist_focus = -1;
        enterTableMode(st);
        return;

    default:
        break;
    }

    /* Seamless return to editor if user starts typing while browsing history */
    st->hist_focus = -1;
    st->hist_hscroll = 0;
    if (handleEditorKey(st, &st->editor, CALC_ED_VIS_CHARS, key, true)) {
        resetCursorBlink(st);
        st->dirty_mask = CALC_DIRTY_FULL;
    } else if (shifted) {
        st->shift = 0;
        st->dirty_mask = CALC_DIRTY_FULL;
    }
}

static void autoCloseParens(CalcEditor *ed, int vis_chars) {
    if (ed == NULL || ed->len <= 0) return;
    char stk[8];
    int sp = 0;
    for (int i = 0; i < ed->len; i++) {
        char c = ed->buf[i];
        if (c == '(' || c == '[' || c == '{') {
            if (sp < 8) stk[sp++] = c;
        } else if (c == ')' || c == ']' || c == '}') {
            char need = (c == ')') ? '(' : ((c == ']') ? '[' : '{');
            if (sp > 0 && stk[sp - 1] == need) sp--;
        }
    }
    if (sp > 0) {
        ed->cursor = ed->len;
        while (sp > 0) {
            char open = stk[--sp];
            const char *close = (open == '(') ? ")" : ((open == '[') ? "]" : "}");
            editorInsert(ed, close, 0, vis_chars);
        }
    }
}

static void handleCalcKey(CalcState *st, uint32_t key) {
    if (st->popup != POPUP_NONE) {
        handlePopupKey(st, key);
        return;
    }

    if (st->hist_focus >= 0 && st->hist_focus < st->hist_count) {
        handleHistoryBrowseKey(st, key);
        return;
    }

    /* Softkeys in Calc editor mode */
    if (key == KEY_F1) {
        st->shift = 0;
        st->popup = POPUP_CAS;
        st->popup_sel = 0;
        st->dirty_mask = CALC_DIRTY_FULL;
        return;
    }
    if (key == KEY_F2) {
        st->shift = 0;
        st->popup = POPUP_FUNC;
        st->popup_sel = 0;
        st->dirty_mask = CALC_DIRTY_FULL;
        return;
    }
    if (key == KEY_F3) {
        st->shift = 0;
        handleToggleSD(st);
        return;
    }
    if (key == KEY_F4) {
        if (st->shift != 0) {
            st->shift = 0;
            openPrettyPopup(st, st->hist_count - 1);
            return;
        }
        st->deg_mode = !st->deg_mode;
        config_set_calc_deg(st->deg_mode);
        st->dirty_mask |= (CALC_DIRTY_TOP | CALC_DIRTY_SOFT);
        return;
    }
    if (key == KEY_F5) {
        st->shift = 0;
        st->popup = POPUP_MENU;
        st->popup_sel = 0;
        st->dirty_mask = CALC_DIRTY_FULL;
        return;
    }
    if (key == KEY_F6) {
        st->shift = 0;
        enterPlotMode(st);
        return;
    }

    /* HP 39gII View Trinity (SYMB/PLOT/NUM) works even if ALPHA is active */
    if (key == KEY_SYMB) {
        if (st->shift != 0) {
            openModesPopup(st);
        } else {
            enterSymbMode(st);
        }
        return;
    }
    if (key == KEY_PLOT) {
        if (st->shift != 0) {
            openPlotSetupPopup(st);
        } else {
            enterPlotMode(st);
        }
        return;
    }
    if (key == KEY_NUM) {
        if (st->shift != 0) {
            openNumSetupPopup(st);
        } else {
            enterTableMode(st);
        }
        return;
    }

    /* Hardware shortcut keys (when not in ALPHA letter entry) */
    if (st->alpha == 0 && st->shift == 0) {
        if (key == KEY_MATH) {
            openCatalogPopup(st);
            return;
        }
        if (key == KEY_VARS) {
            openVarsPopup(st);
            return;
        }
    }

    if (key == KEY_UP) {
        if (st->hist_count > 0) {
            st->hist_focus = st->hist_count - 1;
            st->hist_hscroll = 0;
            histEnsureVisible(st);
            st->dirty_mask = CALC_DIRTY_FULL;
        }
        return;
    }
    if (key == KEY_DOWN) {
        st->editor.cursor = st->editor.len;
        editorUpdateScroll(&st->editor, CALC_ED_VIS_CHARS);
        resetCursorBlink(st);
        st->dirty_mask |= CALC_DIRTY_ED;
        return;
    }

    if (key == KEY_ENTER && st->shift == 0) {
        if (st->editor.len > 0) {
            autoCloseParens(&st->editor, CALC_ED_VIS_CHARS);
            startEval(st, st->editor.buf, st->approx_mode);
        }
        return;
    }

    int prev_shift = st->shift;
    if (handleEditorKey(st, &st->editor, CALC_ED_VIS_CHARS, key, true)) {
        resetCursorBlink(st);
        /* Partial 16-row editor redraw only! */
        st->dirty_mask |= CALC_DIRTY_ED;
        if (st->shift != prev_shift) {
            st->dirty_mask |= CALC_DIRTY_TOP;
        }
    } else if (st->shift != 0) {
        st->shift = 0;
        st->dirty_mask |= CALC_DIRTY_TOP;
    }
}

/* ============================================================================
 * Global Key Dispatch
 * ============================================================================ */

static void dispatchKey(CalcState *st, uint32_t key, bool is_repeat) {
    if (st == NULL) return;
    SystemNotifyUserActivity();

    // Pending I/O owns the mailbox. A key must not replace the active
    // editor or cause a second save before the first reply is consumed.
    if (gridPopup(st->popup) && st->grid.pending) {
        if (key == KEY_ON && !st->shift && st->grid.data.cmd == GRID_SAVE)
            st->engine.abortCurrent();
        st->shift = 0;
        return;
    }
    if (gridPopup(st->popup) && st->grid.editing && st->grid.dirty &&
        (key == KEY_APPS || key == KEY_HOME || (key == KEY_ON && st->shift))) {
        st->shift = 0;
        setToast(st, "F5: Save    F6: Back");
        refreshIndicators(st, false);
        st->dirty_mask |= CALC_DIRTY_TOP | CALC_DIRTY_SOFT;
        return;
    }
    if (gridPopup(st->popup) && !st->shift && (key == KEY_ON || key == KEY_VIEWS)) {
        gridKey(st, KEY_F6);
        return;
    }

    /* Global SHIFT + ON -> Shutdown */
    if (!is_repeat && key == KEY_ON && st->shift != 0) {
        st->shift = 0;
        st->exit_code = CALC_EXIT_SHUTDOWN;
        st->running = false;
        return;
    }

    /* Modifiers */
    if (!is_repeat && key == KEY_SHIFT) {
        st->shift = (st->shift == 0) ? 1 : 0;
        if (gridPopup(st->popup)) st->dirty_mask |= CALC_DIRTY_SOFT;
        refreshIndicators(st, false);
        st->dirty_mask |= CALC_DIRTY_TOP;
        return;
    }
    if (!is_repeat && key == KEY_ALPHA) {
        if (st->shift != 0) {
            /* SHIFT+ALPHA = lowercase alpha toggle */
            st->shift = 0;
            st->alpha = (st->alpha == 2) ? 0 : 2;
        } else {
            /* ALPHA cycles off -> a..z -> A..Z -> off */
            if (st->alpha == 0) st->alpha = 2;
            else if (st->alpha == 2) st->alpha = 1;
            else st->alpha = 0;
        }
        refreshIndicators(st, false);
        st->dirty_mask |= CALC_DIRTY_TOP;
        return;
    }

    // A late solver result must not move the cursor after navigation.
    if (key != KEY_ON) st->follow_root = false;

    // Never let an auxiliary shortcut free a draft behind the user's back.
    if (st->shift && (key == KEY_HOME || key == KEY_VIEWS) &&
        (st->popup == POPUP_MATRIX || st->popup == POPUP_LIST ||
         st->popup == POPUP_PLOT_SETUP || st->popup == POPUP_NUM_SETUP || st->popup == POPUP_JUMP_X)) {
        st->shift = 0;
        setToast(st, "Finish editing or press F6");
        refreshIndicators(st, false);
        st->dirty_mask |= CALC_DIRTY_TOP;
        return;
    }

    /* HOME always selects the calculator. APPS is the desktop exit. */
    if (!is_repeat && key == KEY_HOME) {
        if (st->shift != 0) {
            openModesPopup(st);
            refreshIndicators(st, false);
            return;
        }
        st->alpha = 0;
        closePopup(st);
        st->plot_editing_fx = false;
        st->mode = MODE_CALC;
        st->hist_focus = -1;
        st->hist_hscroll = 0;
        resetCursorBlink(st);
        refreshIndicators(st, false);
        return;
    }

    /* Global SHIFT + APPS -> Info toast; unshifted APPS -> Exit to Desktop */
    if (!is_repeat && key == KEY_APPS) {
        if (st->shift != 0) {
            st->shift = 0;
            setToast(st, "ExistOS HP39gII | Giac CAS");
            refreshIndicators(st, false);
            st->dirty_mask |= CALC_DIRTY_TOP;
            return;
        }
        st->exit_code = CALC_EXIT_HOME;
        st->running = false;
        return;
    }

    /* Global ON (unshifted) -> Cancel / Close / Clear / Back to Calc */
    if (!is_repeat && key == KEY_ON) {
        if (st->engine.isBusy()) {
            st->plot_compile_queue = 0U;
            st->plot_autocenter_pending = st->plot_autofit_pending = st->plot_autofit_queued = false;
            st->engine.abortCurrent();
            setToast(st, "Cancelling...");
        } else if (st->popup != POPUP_NONE) {
            closePopup(st);
        } else if (st->plot_editing_fx) {
            st->plot_editing_fx = false;
            st->dirty_mask = CALC_DIRTY_FULL;
        } else if (st->mode == MODE_CALC && st->hist_focus >= 0) {
            st->hist_focus = -1;
            st->hist_hscroll = 0;
            resetCursorBlink(st);
            st->dirty_mask = CALC_DIRTY_FULL;
        } else if (st->mode == MODE_CALC && st->editor.len > 0) {
            editorClear(&st->editor);
            resetCursorBlink(st);
            st->dirty_mask |= CALC_DIRTY_ED;
        } else if (st->mode != MODE_CALC) {
            st->mode = MODE_CALC;
            resetCursorBlink(st);
            st->dirty_mask = CALC_DIRTY_FULL;
        }
        return;
    }

    /* Global SHIFT + VIEWS -> Help; unshifted VIEWS -> step back views */
    if (!is_repeat && key == KEY_VIEWS) {
        if (st->shift != 0) {
            openHelpPopup(st);
            refreshIndicators(st, false);
            return;
        }
        if (st->popup != POPUP_NONE) {
            closePopup(st);
        } else if (st->plot_editing_fx) {
            st->plot_editing_fx = false;
            st->dirty_mask = CALC_DIRTY_FULL;
        } else if (st->mode == MODE_TABLE) {
            switchSymbToPlot(st);
        } else if (st->mode == MODE_PLOT) {
            enterSymbMode(st);
        } else if (st->mode == MODE_SYMB) {
            st->mode = MODE_CALC;
            resetCursorBlink(st);
            st->dirty_mask = CALC_DIRTY_FULL;
        } else {
            enterSymbMode(st);
        }
        return;
    }

    if (is_repeat && key == KEY_BACKSPACE &&
        (st->hist_focus >= 0 || st->popup == POPUP_VARS ||
         (st->mode == MODE_SYMB && !st->plot_editing_fx))) return;

    const bool consume_shift = st->shift != 0;
    if (st->mode == MODE_SYMB) {
        handleSymbKey(st, key);
    } else if (st->mode == MODE_TABLE) {
        handleTableKey(st, key);
    } else if (st->mode == MODE_PLOT) {
        handlePlotKey(st, key, is_repeat);
    } else {
        handleCalcKey(st, key);
    }
    if (consume_shift && gridPopup(st->popup)) st->dirty_mask |= CALC_DIRTY_SOFT;
    // SHIFT is one-shot even if the popup ignores this key. Otherwise
    // pressing ON to dismiss the popup can unexpectedly power off.
    if (consume_shift) {
        st->shift = 0;
        st->dirty_mask |= CALC_DIRTY_TOP;
    }

    refreshIndicators(st, false);
}

/* ============================================================================
 * Engine Result Polling
 * ============================================================================ */

static void pollEngineResults(CalcState *st) {
    if (st == NULL) return;

    bool context_changed = false;
    if (gridPopup(st->popup) && st->grid.pending && st->engine.takeGrid(&st->grid.data))
        context_changed = finishGrid(st);
    if (st->engine.takeEvalResult(&st->tmp_eval)) {
        context_changed = true;
        st->eval_pending = false;
        if (st->tmp_eval.status == CALC_ERR_ABORTED) {
            setToast(st, "Cancelled");
        } else {
            bool is_err = (st->tmp_eval.status != CALC_OK);
            const char *out_str = st->tmp_eval.output;
            if (out_str[0] == '\0') {
                if (st->tmp_eval.status == CALC_ERR_SYNTAX) out_str = "Syntax error";
                else if (st->tmp_eval.status == CALC_ERR_MEMORY) out_str = "Out of memory";
                else if (st->tmp_eval.status == CALC_ERR_EVAL) out_str = "Eval error";
                else out_str = "0";
            }

            histAppend(st, st->pending_expr, out_str, st->tmp_eval.alternate,
                       is_err, st->tmp_eval.is_approx);
            st->history_dirty = true;
            const char *current = st->editor.buf;
            while (*current == ' ') current++;
            if (st->eval_from_editor && !is_err && strcmp(current, st->pending_expr) == 0) {
                editorClear(&st->editor);
            }
        }
        resetCursorBlink(st);
        refreshIndicators(st, false);
        st->dirty_mask |= (CALC_DIRTY_TOP | CALC_DIRTY_HIST | CALC_DIRTY_ED);
    }

    /* Detect async CAS context init completion */
    if (!st->cas_was_ready && st->engine.isReady()) {
        st->cas_was_ready = true;
        st->dirty_mask |= CALC_DIRTY_TOP;
    }

    if (st->engine.takeVarsList(&st->vars_list)) {
        st->vars_pending = false;
        refreshIndicators(st, false);
        if (st->popup == POPUP_VARS && st->popup_sel >= st->vars_list.count) {
            st->popup_sel = (st->vars_list.count > 0) ? (st->vars_list.count - 1) : 0;
            if (st->vars_scroll > st->popup_sel) st->vars_scroll = st->popup_sel;
        }
        st->dirty_mask |= CALC_DIRTY_HIST;
    }

    if (st->engine.takePurgeDone()) {
        context_changed = true;
        st->purge_pending = false;
        refreshIndicators(st, false);
        st->vars_list.count = 0;
        if (st->popup == POPUP_VARS && st->engine.beginListVars()) {
            st->vars_pending = true;
        }
        st->dirty_mask |= CALC_DIRTY_HIST;
    }

    if (CalcPlotData *result = st->engine.takePlotResult()) {
        st->plot_pending = false;
        int slot = (result->slot >= 0 && result->slot < CALC_PLOT_SLOTS) ? result->slot : 0;
        if (plotSlotEnabled(st, slot) && !plotSlotPending(st, slot) &&
            st->plot_pending_revision == st->plot_revision[slot]) {
            if (result->aborted) {
                setToast(st, "Plot cancelled");
            } else if (st->plot_pending_deg == st->deg_mode &&
                       result->x_min == st->plot_x_min && result->x_max == st->plot_x_max &&
                       (!result->is_implicit ||
                        (result->y_min == st->plot_y_min && result->y_max == st->plot_y_max))) {
                st->plot_data[slot].adoptResult(*result);
                st->plot_deg_compiled[slot] = st->plot_pending_deg;
                if (!st->plot_data[slot].valid && st->plot_data[slot].err_msg[0] != '\0' &&
                    activePlotCount(st) > 1) {
                    snprintf(st->scratch, sizeof(st->scratch), "f%d: %s",
                             slot + 1, st->plot_data[slot].err_msg);
                    setToast(st, st->scratch);
                }
                if (st->plot_data[slot].valid && st->plot_compile_queue == 0U) {
                    if (st->plot_autofit_pending && st->plot_y_fitted) {
                        st->plot_autofit_pending = false;
                        if (applyMergedAutoYRange(st) && anyPlotImplicit(st)) {
                            resamplePlot(st, false);
                        }
                    } else if (st->plot_autocenter_pending && !st->plot_y_fitted) {
                        ensureSquareCurveVisible(st);
                        st->plot_autocenter_pending = false;
                        for (int s = 0; s < CALC_PLOT_SLOTS; s++) {
                            if (plotSlotEnabled(st, s) && st->plot_data[s].is_implicit &&
                                !plotSamplesMatchView(st, s)) {
                                queuePlotCompile(st, s, false);
                            }
                        }
                    }
                }
            } else if (st->plot_pending_deg == st->deg_mode) {
                /* Viewport changed while compiling (e.g. vertical pan on implicit plot) */
                queuePlotCompile(st, slot, st->plot_autofit_pending);
            }
        }
        refreshIndicators(st, false);
        st->dirty_mask = CALC_DIRTY_FULL;
    }

    CalcRootResult root;
    const bool got_root = st->engine.takePlotRoot(&root);
    if (got_root) {
        refreshIndicators(st, false);
        st->dirty_mask = CALC_DIRTY_FULL;
    }
    if (got_root && st->follow_root && st->mode == MODE_PLOT &&
        !st->plot_pending && st->plot_compile_queue == 0U &&
        plotSlotEnabled(st, st->plot_root_slot1) &&
        (!root.intersection || plotSlotEnabled(st, st->plot_root_slot2))) {
        if (root.aborted) {
            setToast(st, "Cancelled");
        } else if (root.found) {
            st->plot_trace_fn = st->plot_root_slot1;
            plotJumpTraceToX(st, root.x);
            char sx[16], sy[16];
            formatCompactNum(root.x, sx, sizeof(sx));
            formatCompactNum(root.y, sy, sizeof(sy));
            snprintf(st->scratch, sizeof(st->scratch), "%s x=%s y=%s",
                     root.intersection ? "Isect" : "Root", sx, sy);
            setToast(st, st->scratch);
        } else {
            setToast(st, root.intersection ? "No intersect in view" : "No root in view");
        }
        st->dirty_mask = CALC_DIRTY_FULL;
    }

    if (context_changed) {
        // Even a fast RPN program may contain folded values of CAS variables.
        for (int slot = 0; slot < CALC_PLOT_SLOTS; ++slot) {
            if (st->engine.plotUsesCas(slot))
                invalidatePlotSlot(st, slot);
        }
    }
    if (st->engine.takeResetDone()) {
        context_changed = true;
        st->reset_pending = false;
        for (int slot = 0; slot < CALC_PLOT_SLOTS; ++slot) invalidatePlotSlot(st, slot);
        setToast(st, "CAS restarted");
        refreshIndicators(st, false);
        st->dirty_mask |= (CALC_DIRTY_TOP | CALC_DIRTY_HIST);
    }

    if (context_changed && (st->mode == MODE_PLOT || st->mode == MODE_TABLE))
        resamplePlot(st, false);
    else
        startQueuedPlotCompile(st);
}

} /* namespace */

/* ============================================================================
 * Public Entry Point
 * ============================================================================ */

extern "C" int RunNativeCalc(UI_Display *disp) {
    if (disp == NULL || !disp->hasBuffer()) {
        return CALC_EXIT_HOME;
    }

    /* Non-fatal malloc: avoids triggering fatal vApplicationMallocFailedHook if heap is tight */
    void *raw = malloc(sizeof(CalcState));
    if (raw == NULL) {
        UI_Modal::drawCard(disp, "Calculator", "Out of memory", "Returning...");
        vTaskDelay(pdMS_TO_TICKS(1000));
        return CALC_EXIT_HOME;
    }

    CalcState *st = new (raw) CalcState();
    st->deg_mode = config_get_calc_deg();
    st->approx_mode = config_get_calc_approx();
    st->pretty_mode = config_get_calc_pretty();

    if (!st->engine.start()) {
        UI_Modal::drawCard(disp, "Calculator", "CAS worker failed to start", "Returning...");
        vTaskDelay(pdMS_TO_TICKS(1200));
        st->~CalcState();
        free(st);
        return CALC_EXIT_HOME;
    }

    loadHistory(st);
    drainKeyFifo();

    st->last_sec = ll_rtc_get_sec();
    st->last_hm = (st->last_sec / 60U) % 1440U;
    {
        uint32_t mv = ll_get_bat_voltage();
        st->last_batt_dv = (mv < 400U) ? 0U : (mv / 100U);
    }
    st->last_blink_ms = ll_get_time_ms();
    st->last_busy_ms = st->last_blink_ms;

    refreshIndicators(st, true);
    renderScreen(disp, st);

    uint32_t held_key = 0xFFFFU;
    uint32_t next_repeat_ms = 0U;

    while (st->running) {
        SystemUICheckSuspendPoint();
        if (!st->engine.isRunning()) {
            UI_Modal::drawCard(disp, "Calculator", "CAS unavailable", "Returning...");
            vTaskDelay(pdMS_TO_TICKS(1200));
            break;
        }

        /* Drain FIFO key events */
        uint32_t ev;
        while (st->running && (ev = ll_vm_pop_key()) != 0xFFFFFFFFU) {
            uint32_t press = ev >> 16;
            uint32_t key = ev & 0xFFFFU;
            if (press != 0U) {
                if (gridPopup(st->popup) && st->grid.pending && !st->engine.isBusy())
                    pollEngineResults(st);
                CalcMode prev_mode = st->mode;
                CalcPopup prev_popup = st->popup;
                bool prev_plot_ed = st->plot_editing_fx;

                dispatchKey(st, key, false);

                if (st->running && isRepeatableKey(key) &&
                    st->mode == prev_mode &&
                    st->popup == prev_popup &&
                    st->plot_editing_fx == prev_plot_ed) {
                    held_key = key;
                    next_repeat_ms = ll_get_time_ms() + KEY_REPEAT_DELAY_MS;
                } else {
                    held_key = 0xFFFFU;
                }
            } else {
                if (key == held_key) {
                    held_key = 0xFFFFU;
                }
            }
        }

        if (!st->running) break;

        /* Smooth key-repeat (260 ms initial delay, 45 ms repeat cadence) */
        if (held_key != 0xFFFFU) {
            if (ll_vm_is_key_down(held_key) != 0U) {
                uint32_t now = ll_get_time_ms();
                if ((int32_t)(now - next_repeat_ms) >= 0) {
                    next_repeat_ms = now + KEY_REPEAT_RATE_MS;
                    dispatchKey(st, held_key, true);
                }
            } else {
                held_key = 0xFFFFU;
            }
        }

        if (!st->running) break;

        /* Poll async CAS / Plot worker results */
        pollEngineResults(st);

        uint32_t now_ms = ll_get_time_ms();

        /* Expire transient toast */
        if (st->toast_until_ms != 0U && (int32_t)(now_ms - st->toast_until_ms) >= 0) {
            st->toast_until_ms = 0U;
            st->dirty_mask |= CALC_DIRTY_HIST;
        }

        /* Busy indicator animation (4 Hz, TopBar-only 14-row redraw to avoid VRAM thrashing) */
        if (st->engine.isBusy()) {
            if ((uint32_t)(now_ms - st->last_busy_ms) >= BUSY_ANIM_MS) {
                st->last_busy_ms = now_ms;
                st->busy_anim = (uint8_t)((st->busy_anim + 1U) % 3U);
                st->dirty_mask |= CALC_DIRTY_TOP;
            }
        }

        /* Cursor blink at 500 ms: partial 16-row editor-box-only redraw avoids full-screen
         * DMA and eliminates idle VRAM page-fault churn while saving battery power. */
        bool has_cursor =
            ((st->mode == MODE_CALC && st->hist_focus < 0 && st->popup == POPUP_NONE &&
              !st->engine.isBusy()) ||
             (st->mode == MODE_SYMB && st->plot_editing_fx && st->popup == POPUP_NONE));
        if (has_cursor && (uint32_t)(now_ms - st->last_blink_ms) >= CURSOR_BLINK_MS) {
            st->last_blink_ms = now_ms;
            st->cursor_visible = !st->cursor_visible;
            if (st->dirty_mask == 0U) {
                disp->beginFrame();
                if (st->mode == MODE_CALC) {
                    drawEditorBox(disp, &st->editor,
                                  CALC_ED_BOX_X, CALC_ED_BOX_Y, CALC_ED_BOX_W, CALC_ED_BOX_H,
                                  CALC_ED_TEXT_X, CALC_ED_TEXT_Y, CALC_ED_VIS_CHARS,
                                  true, st->cursor_visible);
                } else {
                    drawEditorBox(disp, &st->plot_edit,
                                  14, 50, 228, 16,
                                  18, 52, 36,
                                  true, st->cursor_visible);
                }
                disp->endFrame();
            }
        }

        /* 1 Hz check: only redraw TopBar when HH:MM or 0.1V battery changes, and check Auto-Off */
        uint32_t cur_sec = ll_rtc_get_sec();
        if (cur_sec != st->last_sec) {
            st->last_sec = cur_sec;
            if (!st->engine.isBusy() && SystemCheckAutoPowerOff()) {
                st->exit_code = CALC_EXIT_SHUTDOWN;
                st->running = false;
                break;
            }
            if (st->mode == MODE_CALC) {
                uint32_t cur_hm = (cur_sec / 60U) % 1440U;
                uint32_t mv = ll_get_bat_voltage();
                uint32_t cur_dv = (mv < 400U) ? 0U : (mv / 100U);
                if (cur_hm != st->last_hm || cur_dv != st->last_batt_dv) {
                    st->last_hm = cur_hm;
                    st->last_batt_dv = cur_dv;
                    st->dirty_mask |= CALC_DIRTY_TOP;
                }
            }
        }

        if (st->dirty_mask != 0U) {
            renderScreen(disp, st);
        }

        vTaskDelay(pdMS_TO_TICKS(10));
    }

    /* Clean teardown: stop worker, persist history & config, reset LCD indicators, free heap */
    st->engine.stop();
    saveHistory(st);
    config_flush_if_dirty();
    ll_disp_set_indicator(0, -1);
    drainKeyFifo();

    int ret = st->exit_code;
    st->~CalcState();
    free(st);
    calcPrettyReleaseCache();
    return ret;
}

// Exercise the firmware's key dispatcher and actual 4bpp renderer without a scheduler.
#include <cassert>
#include <cstring>
#include <cstdint>
#include <cstdio>
#include <initializer_list>

#define LCD_PIX_W 256
#define LCD_PIX_H 127
enum { INDICATE_LEFT=1, INDICATE_A__Z=2, INDICATE_a__z=4, INDICATE_BUSY=8 };
static uint8_t framebuffer[LCD_PIX_W * LCD_PIX_H / 2];
extern "C" uint8_t *SystemGetSharedUiBuffer() { return framebuffer; }
extern "C" void SystemNotifyUserActivity() {}
extern "C" uint32_t getHeapAllocateSize() { return 0; }
extern "C" size_t getTotalHeapCapacity() { return 0; }
uint8_t fonts_hzk_start[94*94*32], fonts_hzk_end[1];
static void ll_disp_set_indicator(int,int) {}
static void ll_disp_set_contrast(uint32_t) {}
static uint32_t ll_get_bat_voltage() { return 4000; }
static uint32_t ll_rtc_get_sec() { return 0; }
static uint32_t ll_get_time_ms() { return 1; }
static bool ll_vm_is_key_down(int) { return false; }
static uint32_t ll_vm_pop_key() { return ~0u; }
static bool SystemFSIsMounted() { return false; }
static void SystemUICheckSuspendPoint() {}
static void vTaskDelay(int) {}
#define pdMS_TO_TICKS(x) (x)

#include "CalcApp.cpp"
#include "vgafont.c"
#include "ui_hanzi12.c"
#include "CalcPlotRpn.h"

int config_get_language() { return UI_LANG_EN; }
void config_set_language(int) {}
void config_set_calc_deg(bool) {}
void config_set_calc_pretty(bool) {}
void config_set_calc_approx(bool) {}
int config_get_contrast() { return 62; }
void config_set_contrast(int) {}
bool calcEvalSimpleNumeric(const char *s, bool deg, double *v) { return evalSimpleNumericExpr(s, deg, v); }

static int requests;
static bool accept = true;
CalcEngine::CalcEngine() : m_ready(true), m_has_answer(false), m_busy(false),
    m_rpn_valid{}, m_rpn_is_implicit{} {}
CalcEngine::~CalcEngine() {}
bool CalcEngine::beginPlotCompile(const char *,bool,double,double,double,double,int,int,bool) {
    ++requests;
    return accept;
}
bool CalcEngine::beginEval(const char *,bool,bool) { return accept; }
bool CalcEngine::evalPlotFast(double,double,int,bool,CalcPlotData *,int,float *) const { return false; }
bool CalcEngine::evalPlotPointFast(double,bool,double *,int) const { return false; }
bool CalcEngine::evalImplicitPointFast(double,double,bool,double *,int) const { return false; }
bool CalcEngine::beginPlotRootForSlots(bool,int,int,bool,double,double,double) { return false; }
static CalcGrid grid_reply;
static bool grid_ready;
static uint8_t grid_sizes[2][9];
bool CalcEngine::beginGrid(const CalcGrid &g, bool) {
    if (!accept) return false;
    grid_reply = g;
    grid_reply.error = GRID_OK;
    if (g.cmd == GRID_INDEX) {
        memcpy(grid_reply.sizes, grid_sizes[g.matrix ? 1 : 0], sizeof(grid_reply.sizes));
    } else if (g.cmd == GRID_READ) {
        uint8_t sz = grid_sizes[g.matrix ? 1 : 0][g.slot];
        grid_reply.rows = g.matrix ? (uint8_t)(sz / 8U) : sz;
        grid_reply.cols = g.matrix ? (uint8_t)(sz % 8U) : 1U;
    } else if (g.cmd == GRID_SAVE) {
        size_t est = 4;
        int n = g.matrix ? g.rows * g.cols : g.rows;
        for (int i = 0; i < (g.matrix ? 5 : 1); ++i) {
            for (int j = 0; j < (g.matrix ? 5 : g.rows); ++j) {
                if (g.matrix && (i >= g.rows || j >= g.cols)) continue;
                const char *c = g.matrix ? g.cells[5 * i + j] : g.cells[j];
                est += (c[0] ? strlen(c) : 1) + 2;
            }
        }
        (void)n;
        if (est >= CALC_EXPR_MAX) {
            grid_reply.error = GRID_TOO_LONG;
        } else {
            uint8_t sz = g.matrix ? (uint8_t)(g.rows * 8 + g.cols) : g.rows;
            grid_sizes[g.matrix ? 1 : 0][g.slot] = sz;
            grid_reply.sizes[g.slot] = sz;
        }
    } else if (g.cmd == GRID_CLEAR) {
        grid_sizes[g.matrix ? 1 : 0][g.slot] = 0;
        grid_reply.sizes[g.slot] = 0;
    }
    grid_ready = true;
    return true;
}
bool CalcEngine::takeGrid(CalcGrid *out) {
    if (!grid_ready || !out) return false;
    *out = grid_reply;
    grid_ready = false;
    return true;
}
bool CalcEngine::beginListVars() { return false; }
bool CalcEngine::beginPurgeVar(const char *) { return false; }
bool CalcEngine::beginReset() { return false; }
void CalcEngine::abortCurrent() {}

static void keys(CalcState &s, std::initializer_list<Keys_t> seq) {
    for (auto k : seq) dispatchKey(&s, k, false);
}
static int area, frames;
static void flush(const uint8_t *, uint32_t x, uint32_t y, uint32_t right, uint32_t bottom) {
    area += (right-x+1)*(bottom-y+1);
    ++frames;
}
// Complete mocked jobs only at explicit polling boundaries.
static CalcPlotData *ready_plot;
static bool purged;
CalcPlotData *CalcEngine::takePlotResult() {
    auto p = ready_plot;
    ready_plot = nullptr;
    return p;
}
bool CalcEngine::takeEvalResult(CalcEvalResult *) { return false; }
bool CalcEngine::takePurgeDone() { bool done = purged; purged = false; return done; }
bool CalcEngine::takeVarsList(CalcVarList *) { return false; }
bool CalcEngine::takePlotRoot(CalcRootResult *) { return false; }
bool CalcEngine::takeResetDone() { return false; }

static void navigation(UI_Display &d) {
    CalcState s;
    keys(s, {KEY_SYMB, KEY_PLOT, KEY_NUM});
    renderScreen(&d, &s);
    assert(requests == 1 && !s.plot_compile_queue);
    keys(s, {KEY_SYMB, KEY_F2, KEY_NUM});
    assert(s.mode == MODE_SYMB && !s.plot_enabled[0]);
    keys(s, {KEY_PLOT});
    assert(s.mode == MODE_SYMB);
    for (int i = 1; i < 4; ++i) keys(s, {KEY_DOWN, KEY_XTPHIN, KEY_2, KEY_ENTER});
    keys(s, {KEY_HOME, KEY_8, KEY_PLOT});
    assert(!strcmp(s.plot_expr[0], "sin(x)") && !s.plot_enabled[0] && s.mode == MODE_SYMB);
    assert(!strcmp(s.editor.buf, "8"));
    keys(s, {KEY_F3, KEY_HOME, KEY_PLOT});
    assert(!strcmp(s.plot_expr[3], "8") && s.plot_trace_fn == 3);

    CalcState t;
    keys(t, {KEY_SHIFT, KEY_NUM, KEY_DOWN, KEY_F1, KEY_0, KEY_F5});
    assert(t.popup == POPUP_NUM_SETUP);
    keys(t, {KEY_F1, KEY_SHIFT, KEY_3, KEY_F5});
    assert(t.mode == MODE_TABLE && fabs(t.table_custom_step - M_PI) < 1e-14);
    keys(t, {KEY_SHIFT, KEY_PLOT, KEY_F4, KEY_F5});
    assert(t.popup == POPUP_PLOT_SETUP && t.form_buf[0][0] == 0);
    strcpy(t.form_buf[0], "-1e308");
    strcpy(t.form_buf[1], "1e308");
    keys(t, {KEY_F5});
    assert(t.popup == POPUP_PLOT_SETUP);
    keys(t, {KEY_F2, KEY_F5, KEY_SHIFT, KEY_PLOT, KEY_F5});
    assert(t.mode == MODE_PLOT && t.plot_x_max == 2*M_PI);
    keys(t, {KEY_MATH, KEY_6, KEY_0, KEY_ENTER});
    assert(traceX(&t) == 0);
    keys(t, {KEY_RIGHT});
    assert(traceX(&t) > 0);
    keys(t, {KEY_SHIFT, KEY_HOME, KEY_ENTER, KEY_F6});
    assert(t.deg_mode && t.plot_compile_queue);
}

static void drafts(UI_Display &d) {
    CalcState s;
    char text[200];
    memset(text, '7', sizeof(text)-1);
    text[sizeof(text)-1] = 0;
    strcpy(s.clipboard, "previous");
    histAppend(&s, "120!", text, "", false, false);
    keys(s, {KEY_SHIFT, KEY_LEFTBRACKET});
    assert(!strcmp(s.clipboard, "previous"));
    keys(s, {KEY_SHIFT, KEY_7});
    pollEngineResults(&s);
    keys(s, {KEY_1, KEY_2, KEY_ENTER, KEY_4, KEY_F3, KEY_F4});
    pollEngineResults(&s);
    assert(!strcmp(s.editor.buf, "mean(L1)"));
    keys(s, {KEY_SHIFT, KEY_F4, KEY_SHIFT, KEY_RIGHT, KEY_ON});
    assert(s.running && s.popup == POPUP_NONE && !s.shift);
    keys(s, {KEY_SHIFT, KEY_4});
    pollEngineResults(&s);
    keys(s, {KEY_1, KEY_1, KEY_ENTER, KEY_2, KEY_SHIFT, KEY_HOME});
    assert(s.popup == POPUP_MATRIX);
    renderScreen(&d, &s);
    accept = false;
    keys(s, {KEY_F5});
    assert(s.grid.editing && s.grid.data.cell(0, 1)[0] == '2');
    accept = true;
    text[191] = 0;
    editorSetText(&s.editor, text, 40);
    keys(s, {KEY_F4});
    assert(s.grid.editing && !strcmp(s.editor.buf, text));
    editorClear(&s.editor);
    keys(s, {KEY_F4});
    pollEngineResults(&s);
    assert(!strcmp(s.editor.buf, "M1"));
    keys(s, {KEY_SHIFT, KEY_4});
    pollEngineResults(&s);
    keys(s, {KEY_1});
    pollEngineResults(&s);
    keys(s, {KEY_F1, KEY_F1, KEY_F1, KEY_F2, KEY_F2, KEY_F2});
    for (int r = 0; r < 5; ++r)
        for (int c = 0; c < 5; ++c) strcpy(s.grid.data.cell(r, c), "1234567890");
    keys(s, {KEY_F5});
    pollEngineResults(&s);
    assert(s.grid.editing && s.toast_until_ms);
    keys(s, {KEY_ON, KEY_F5, KEY_ON, KEY_F5, KEY_8});
    assert(s.popup == POPUP_CONFIRM && s.hist_count == 1);
    keys(s, {KEY_ON});
    assert(s.hist_count == 1);
    histAppend(&s, "2", "2", "", false, false);
    keys(s, {KEY_UP, KEY_BACKSPACE});
    dispatchKey(&s, KEY_BACKSPACE, true);
    assert(s.hist_count == 1);
    keys(s, {KEY_F6, KEY_F5, KEY_8, KEY_ENTER});
    assert(!s.hist_count);
    editorClear(&s.editor);
    keys(s, {KEY_SHIFT, KEY_VARS, KEY_ENTER});
    assert(!strcmp(s.editor.buf, "_"));
}

static void adoption() {
    CalcState s;
    keys(s, {KEY_PLOT});
    CalcPlotData result;
    result.is_implicit = result.valid = true;
    result.x_min = s.plot_x_min;
    result.x_max = s.plot_x_max;
    result.y_min = s.plot_y_min;
    result.y_max = s.plot_y_max;
    assert(result.ensureImplicitBits());
    auto bits = result.implicit_bits;
    memset(bits, 0xa5, CALC_PLOT_IMPL_BYTES);
    ready_plot = &result;
    pollEngineResults(&s);
    assert(!result.implicit_bits && s.plot_data[0].implicit_bits == bits);
    keys(s, {KEY_SYMB, KEY_F3});
    assert(!s.plot_data[0].implicit_bits);
    // An edit supersedes a pending compile even if the window is unchanged.
    keys(s, {KEY_2, KEY_ENTER, KEY_3, KEY_ENTER});
    assert(s.plot_compile_queue == 1);
    result.valid = true;
    result.is_implicit = false;
    ready_plot = &result;
    pollEngineResults(&s);
    assert(!s.plot_data[0].valid && s.plot_pending && !s.plot_compile_queue);
    assert(s.plot_pending_revision == s.plot_revision[0]);
    keys(s, {KEY_ENTER, KEY_F1, KEY_F2, KEY_F5});
    assert(s.plot_editing_fx && !s.popup && s.plot_edit.len > 0 && !s.editor.len);
}

// A full paint of the same state is the oracle, including clipped edges,
// missing points, corner labels and offscreen trace indicators.
static void trace(UI_Display &d) {
    CalcState s;
    s.mode = MODE_PLOT;
    s.trace_px = 0;
    for (int i=0; i<4; ++i) {
        auto &p = s.plot_data[i];
        s.plot_enabled[i] = true;
        strcpy(s.plot_expr[i], "x");
        p.x_min = s.plot_x_min;
        p.x_max = s.plot_x_max;
        p.valid = true;
        p.count = 256;
        for (int x=0; x<256; ++x)
            p.samples.y[x] = x % 47 ? 3*sin(x*0.04+i) : NAN;
    }
    renderScreen(&d, &s);
    // Multi-curve bottom-left legend must stay tight and not erase the Y-axis at x=128.
    assert((framebuffer[(PLOT_Y1 - 5) * (LCD_PIX_W / 2) + (128 / 2)] >> 4) != 0x0F);
    int partial = 0, full = 0;
    for (int n=0; n<510; ++n) {
        keys(s, {n<255 ? KEY_RIGHT : KEY_LEFT});
        area = 0;
        renderScreen(&d, &s);
        partial += area;
        uint8_t saved[sizeof(framebuffer)];
        memcpy(saved, framebuffer, sizeof(saved));
        s.dirty_mask = CALC_DIRTY_FULL;
        area = 0;
        renderScreen(&d, &s);
        full += area;
        assert(!memcmp(saved, framebuffer, sizeof(saved)));
    }
    assert(partial < full/5);
    printf("Trace 510 moves, identical frames, submitted pixels %d -> %d\n", full, partial);
}
static void terminal(UI_Display &d) {
    SimpShell term(&d);
    term.prompt();
    uint8_t original[sizeof(framebuffer)];
    term.refresh();
    memcpy(original, framebuffer, sizeof(original));
    char cmd[80];
    memset(cmd, '7', 79);
    cmd[79] = 0;
    frames = 0;
    term.handleInput(cmd);
    assert(term.cmd_len == 79 && frames == 1);
    term.clearInput();
    assert(!term.cmd_len && frames == 2);
    assert(!memcmp(original, framebuffer, sizeof(original)));
}
int main() {
    UI_Display d(256,127,flush);
    (void)refineRpnPlotEdges;
    navigation(d);
    drafts(d);
    adoption();
    trace(d);
    terminal(d);
    calcPrettyReleaseCache();
    puts("UI OK");
}

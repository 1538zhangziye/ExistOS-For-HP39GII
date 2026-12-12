#include "../../System/applications/user/calc/CalcPlotRpn.h"
#include <cassert>
#include <chrono>
#include <string>

struct Program {
    uint8_t op[128];
    uint8_t arg[128];
    double consts[24];
    int len;
    bool parse(const char *raw, bool implicit) {
        char work[CALC_EXPR_MAX + 5];
        bool mode;
        if (!preparePlotEquation(raw, work, sizeof(work), &mode) || mode != implicit)
            return false;
        RpnCompiler compiler{};
        compiler.p = work;
        compiler.out_op = op;
        compiler.out_arg = arg;
        compiler.out_consts = consts;
        compiler.max_ops = 128;
        compiler.max_consts = 24;
        compiler.allow_y = mode;
        bool ok = compiler.parseAll();
        len = compiler.len;
        return ok;
    }
};

static volatile unsigned checksum;
static double bench(const CalcRpnImplEvalFn &eval, bool cached) {
    CalcPlotData out;
    auto t = std::chrono::steady_clock::now();
    for (int i = 0; i < 300; ++i) {
        double xmax = 6.5 + 0.001*i;
        if (cached) rasterizeRpnField(eval, CalcNeverAbortFn{}, -6.5, xmax, -2.5, 2.5, &out);
        else rasterizeImplicitField(eval, CalcNeverAbortFn{}, -6.5, xmax, -2.5, 2.5, 64, 24, &out);
        checksum += out.implicit_bits[i];
    }
    return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now()-t).count()/300;
}

int main(int argc, char **) {
    Program p;
    assert(!p.parse("y=x=2", true));
    assert(!p.parse("y=", true));
    assert(!p.parse((std::string(80, '-')+"x").c_str(), false));
    assert(!p.parse((std::string(95, '(')+"x"+std::string(95, ')')).c_str(), false));
    assert(p.parse("y=-2**2+2^-1+x", false));
    double v;
    assert(evalRpnProgram(p.op, p.arg, p.consts, p.len, 1, 0, false, &v) && v == -2.5);
    assert(evalSimpleNumericExpr("-2*pi", false, &v) && fabs(v + 2.0 * M_PI) < 1e-12);
    assert(evalSimpleNumericExpr("pi/4", false, &v) && fabs(v - 0.25 * M_PI) < 1e-12);
    assert(evalSimpleNumericExpr("sqrt(2)", false, &v) && fabs(v - sqrt(2.0)) < 1e-12);
    assert(!evalSimpleNumericExpr("x+1", false, &v));
    assert(!evalSimpleNumericExpr("1.2.3", false, &v));
    assert(!evalSimpleNumericExpr("0^0", false, &v));
    assert(!evalSimpleNumericExpr("sign(exp(1000))", false, &v));
    assert(!evalSimpleNumericExpr("1/(1e300*1e300)", false, &v));
    assert(evalSimpleNumericExpr("1e155^-2", false, &v) && v > 0 && v < 1e-309);
    assert(evalSimpleNumericExpr("asin(sin(30))", true, &v) && fabs(v - 30.0) < 1e-12);
    std::string many = "1";
    for (int i = 2; i <= 24; ++i) many += "+" + std::to_string(i);
    assert(p.parse((many + "+1").c_str(), false));
    assert(evalRpnProgram(p.op, p.arg, p.consts, p.len, 0, 0, false, &v) && v == 301);
    assert(!p.parse((many + "+25").c_str(), false));
    assert(p.parse("x^2+y^2=1", true));
    CalcRpnImplEvalFn circle{p.op, p.arg, p.consts, p.len, false};
    CalcPlotData out, reference;
    assert(!rasterizeRpnField(circle, [](){ return true; }, -2, 2, -2, 2, &out));
    assert(out.aborted && !out.valid && !out.implicit_bits);
    assert(rasterizeRpnField(circle, CalcNeverAbortFn{}, -2, 2, -2, 2, &out));
    auto bits = out.implicit_bits;
    reference.adoptResult(out);
    assert(reference.valid && bits && reference.implicit_bits == bits);
    assert(!out.valid && !out.implicit_bits);
    reference.adoptResult(reference);
    assert(reference.implicit_bits == bits);
    out.resetMetadata();
    out.valid = true;
    out.samples.y[0] = 2.0f;
    reference.adoptResult(out);
    assert(reference.valid && !reference.implicit_bits && reference.samples.y[0] == 2.0f);
    out.samples.y[0] = NAN;
    out.samples.y[1] = 1;
    assert(p.parse("sqrt(x)", false));
    refineRpnPlotEdges(p.op, p.arg, p.consts, p.len, -1, 2, 2, false, &out);
    assert(out.edge_count == 1 && out.samples.edges[0].x1 == 0);
    int checked = 0;
    for (const char *raw : {"x^2+y^2=1","sin(x)+cos(y)=0.5","x=2","y^2=1",
                            "y^2-x^2=1","x^2/y=1","sqrt(x)+y=1","y=x+sin(y)",
                            "sin(x*y)=0.2","tan(x)+y=0","exp(y)*cos(x)=1","1/x+y=2",
                            "sqrt(x*y)-x=1", "sqrt(y-x)+y=0"}) {
        assert(p.parse(raw, true));
        for (bool deg : {false, true}) {
            CalcRpnImplEvalFn fn{p.op,p.arg,p.consts,p.len,deg};
            for (int i = 0; i < 12; ++i) {
                double x1 = -6.5 + i*0.1, y1 = -2.5 + i*0.07;
                assert(rasterizeImplicitField(fn, CalcNeverAbortFn{}, x1, 6.5, y1, 2.5, 64, 24, &reference));
                assert(rasterizeRpnField(fn, CalcNeverAbortFn{}, x1, 6.5, y1, 2.5, &out));
                assert(out.valid == reference.valid);
                assert(out.y_min_auto == reference.y_min_auto && out.y_max_auto == reference.y_max_auto);
                assert(!memcmp(out.implicit_bits, reference.implicit_bits, CALC_PLOT_IMPL_BYTES));
                ++checked;
            }
            int remaining = 10;
            assert(!rasterizeRpnField(fn, [&](){ return --remaining <= 0; }, -6, 6, -2, 2, &out));
            assert(out.aborted && !out.valid);
            if (argc > 1 && !deg) {
                double base = bench(fn, false), fast = bench(fn, true);
                printf("%s %.1f -> %.1f us, %.2fx\n", raw, base, fast, base/fast);
            }
        }
    }
    printf("PASS plot %d bitmap/range comparisons and cancellation\n", checked);
}

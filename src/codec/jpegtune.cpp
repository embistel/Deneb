// How many strips a JPEG without restart markers is best decoded in (jpeg.cpp's DecodeStrips8), learned for each power
// state: on battery or not, and the Windows power mode.
//
// Each strip Huffman-decodes the rows above it again, so more strips repeat more work, and past a few of them a laptop
// pays for that in clock speed: its cores share a power limit, which each power state sets differently and no
// specification gives. On an i9-14900HX on battery the best count was 4 (best power efficiency, balanced) or 5 (best
// performance), on AC 6 to 8; a CPU with a lower limit is best at fewer. So the count is found by trying:
// - A decode's cost is its time per million samples (pixels times the components the subsampling keeps), divided by
//   StripModel at the file's Huffman share h and by 1 / (1 - h), the one-pass decode's work per sample: what is left
//   depends on the computer and the power state, little on the file.
// - Each state keeps a best count and tries its neighbours (best -+ best / 4, at least 1; never under 2). A trial is
//   weighed against the decodes at the best count just before and after it (within 20 s): their mean cost over its
//   cost, put back at the trial file's h for the two counts, is how much faster or slower the neighbour is. Pairs, not
//   averages over time: a CPU warming up, a laptop heating, another program's load change all decodes around a trial
//   alike.
// - Trials go on every other decode until each neighbour has 4 pairs; then the median of each one's last 6 decides. A
//   smaller count takes over when it is at most 1% slower (less CPU time, less power; steps down add up to 1% at most),
//   a larger one when it is 3% faster. When neither does the state is settled, and tries a neighbour on one decode in
//   8 only, to follow a change.
// - A decode counts only when it ran alone: the rest of the process took less than a sixth of its CPU cycles (not
//   the viewer's read-ahead decoding the next image at the same time), its thread had no limit of its own, and it is
//   not the process's first (the thread pool starting).
// - A state not seen yet starts at the fixed rule (one strip a fastest-kind core, 12 at most), on battery at half of
//   it. The viewer keeps the settled counts in Deneb.ini for the next run, with a tag of the CPU they were learned on.
#include "codec/jpegtune.h"

#include "arch.h"
#include "codec/codec.h"
#include "util.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <sstream>

namespace deneb {

namespace jpegtune {
namespace {
constexpr int kMost = 12;           // strips at most
constexpr int kKeep = 6;            // pairs kept for each neighbour
constexpr int kNeed = 4;            // pairs a neighbour needs before it is compared
constexpr int kSlowEvery = 8;       // settled: one decode in this many tries a neighbour
constexpr double kPairMs = 20000;   // a trial and a decode at the best count further apart are not paired
constexpr int kStates = 16;         // on battery or not, times the power mode -1..6

struct Ratios {
    float v[kKeep] = {};
    int n = 0, at = 0;
    void Add(double x)
    {
        v[at] = float(x);
        at = (at + 1) % kKeep;
        n = std::min(n + 1, kKeep);
    }
    double Median() const
    {
        float s[kKeep];
        std::copy(v, v + n, s);
        std::sort(s, s + n);
        return n % 2 ? s[n / 2] : 0.5 * (double(s[n / 2 - 1]) + s[n / 2]);
    }
};

struct State {
    int best = 0;            // 0: not seen yet
    int most = kMost;        // the most strips allowed at the last decode
    bool settled = false;    // both neighbours weighed against the best: a trial now and then only
    bool learned = false;    // settled or moved in this run: worth keeping
    int decodes = 0;
    int side = 0;            // the neighbour the next settled trial goes to
    double slack = 1;        // how much slower the best is than the fastest count it stepped down from
    double bestCost = 0, bestAt = 0;  // the last decode at the best count: its cost, when (NowMs)
    struct Trial {
        int strips = 0;      // 0: none waiting
        double cost = 0, h = 0, at = 0, before = 0;  // before: the best count's cost before it (0: none near)
    } trial;                 // waiting for the next decode at the best count
    Ratios ratio[kMost + 1]; // by neighbour: its time over the best's
};

std::mutex g_m;
std::atomic<bool> g_on{false};
std::atomic<int> g_finished{0};
State g_states[kStates];
thread_local JpegStripDecode t_last;

int Index(const PowerState& p) { return (p.battery ? 8 : 0) + std::clamp(p.mode, -1, 6) + 1; }
PowerState StateOf(int index) { return {index >= 8, index % 8 - 1}; }

void Neighbours(int best, int most, int& lo, int& hi)
{
    const int d = std::max(1, best / 4);
    lo = best - d >= 2 ? best - d : 0;
    hi = best + d <= most ? best + d : 0;
}

// After a new pair: moves the best count, or settles the state.
void Weigh(State& s, const std::string& name)
{
    int lo, hi;
    Neighbours(s.best, s.most, lo, hi);
    auto ready = [&](int n) { return n > 0 && s.ratio[n].n >= kNeed; };
    const double rlo = ready(lo) ? s.ratio[lo].Median() : 0, rhi = ready(hi) ? s.ratio[hi].Median() : 0;
    int to = 0;
    double r = 1;
    if (ready(lo) && s.slack * rlo <= 1.01) to = lo, r = rlo;
    else if (ready(hi) && rhi < 0.97) to = hi, r = rhi;
    if (to) {
        Log("jpeg strips: %s now %d (%.3f the time of %d)", name.c_str(), to, r, s.best);
        s.best = to;
        s.slack = std::max(1.0, s.slack * r);
        s.settled = false;
        s.learned = true;
        s.bestCost = 0;
        s.trial = {};
        for (Ratios& x : s.ratio) x = {};
    } else if (!s.settled && (!lo || ready(lo)) && (!hi || ready(hi))) {
        Log("jpeg strips: %s settled at %d (%d: %.3f the time, %d: %.3f)", name.c_str(), s.best, lo, rlo, hi, rhi);
        s.settled = true;
        s.learned = true;
    }
}

// The CPU the counts were learned on: its brand string and thread count, hashed.
std::string CpuTag()
{
    char brand[49] = {};
#if DENEB_NEON
    // (no CPUID: the name Windows shows)
    DWORD size = sizeof(brand) - 1;
    RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString", RRF_RT_REG_SZ, nullptr,
                 brand, &size);
#else
    int r[4];
    __cpuid(r, int(0x80000000));
    if (unsigned(r[0]) >= 0x80000004u)
        for (int i = 0; i < 3; ++i) {
            __cpuid(r, int(0x80000002u + i));
            std::memcpy(brand + 16 * i, r, 16);
        }
#endif
    uint32_t h = 2166136261u;
    for (const char* p = brand; *p; ++p) h = (h ^ uint8_t(*p)) * 16777619u;
    h = (h ^ HardwareThreads()) * 16777619u;
    return Format("cpu:%08x", h);
}

// "cpu:1a2b3c4d ac.performance:8 battery.balanced:4": the counts, when the tag is this CPU's.
std::map<std::string, int> Parse(const std::string& text)
{
    std::map<std::string, int> out;
    std::istringstream in(text);
    std::string token;
    if (!(in >> token) || token != CpuTag()) return out;
    while (in >> token) {
        const size_t colon = token.rfind(':');
        if (colon == std::string::npos) continue;
        const int n = std::atoi(token.c_str() + colon + 1);
        if (n >= 2 && n <= kMost) out[token.substr(0, colon)] = n;
    }
    return out;
}
}  // namespace

double StripModel(double h, int n) { return n <= 1 ? 1.0 : h / (1.0 - std::pow(1.0 - h, n)); }

Choice Choose(int rule, int most, bool limited)
{
    Choice c;
    c.strips = std::min(rule, most);
    if (!g_on.load(std::memory_order_acquire) || most < 2) return c;
    const PowerState p = CurrentPowerState();
    if (p.mode < 0) return c;
    const int index = Index(p);
    std::lock_guard lk(g_m);
    State& s = g_states[index];
    if (!s.best) s.best = std::clamp(p.battery ? (rule + 1) / 2 : rule, 2, kMost);
    if (s.best > most) {  // fewer threads allowed now (max-threads): start again from there
        s.best = most;
        s.settled = false;
    }
    c.strips = s.best;
    if (limited) return c;
    s.most = most;
    c.state = index;
    int lo, hi;
    Neighbours(s.best, most, lo, hi);
    ++s.decodes;
    int pick = s.best;
    if (!s.settled) {
        if (s.decodes % 2 == 0) {  // every other decode, a neighbour still short of pairs, the smaller first
            if (lo && s.ratio[lo].n < kNeed) pick = lo;
            else if (hi && s.ratio[hi].n < kNeed) pick = hi;
        }
    } else if (s.decodes % kSlowEvery == 0) {
        s.side ^= 1;
        pick = s.side ? (lo ? lo : hi) : (hi ? hi : lo);
        if (!pick) pick = s.best;
    }
    c.strips = pick;
    c.trial = pick != s.best;
    return c;
}

void Finish(const Choice& c, double ms, double msamples, double h, bool alone)
{
    JpegStripDecode& last = t_last;
    last = JpegStripDecode{};
    last.strips = c.strips;
    last.trial = c.trial;
    if (c.state < 0) return;
    const bool first = g_finished.fetch_add(1) == 0;
    std::lock_guard lk(g_m);
    State& s = g_states[c.state];
    const std::string name = PowerStateName(StateOf(c.state));
    last.state = name;
    last.counted = alone && !first && ms > 0 && msamples > 0 && c.strips >= 1 && c.strips <= kMost;
    if (last.counted) {
        const double cost = ms * (1.0 - h) / (msamples * StripModel(h, c.strips)), now = NowMs();
        if (c.strips == s.best) {
            State::Trial& t = s.trial;
            if (t.strips && now - t.at < kPairMs) {  // the trial before it, between this and the one before that
                const double around = t.before > 0 ? 0.5 * (t.before + cost) : cost;
                s.ratio[t.strips].Add(t.cost * StripModel(t.h, t.strips) / (around * StripModel(t.h, s.best)));
                t = {};
                Weigh(s, name);
            }
            if (c.strips == s.best) {  // (unless it moved)
                s.bestCost = cost;
                s.bestAt = now;
            }
        } else {
            s.trial = {c.strips, cost, h, now, s.bestCost > 0 && now - s.bestAt < kPairMs ? s.bestCost : 0};
        }
    }
    last.best = s.best;
}

}  // namespace jpegtune

void EnableJpegStripTuning(const std::string& stored)
{
    using namespace jpegtune;
    {
        std::lock_guard lk(g_m);
        for (const auto& [name, n] : Parse(stored))
            for (int i = 0; i < kStates; ++i)
                if (PowerStateName(StateOf(i)) == name) {
                    g_states[i].best = n;
                    g_states[i].settled = true;
                }
    }
    g_on.store(true, std::memory_order_release);
    Log("jpeg strips: learned for each power state%s%s", stored.empty() ? "" : ", from ", stored.c_str());
}

std::string JpegStripTuning(const std::string& stored)
{
    using namespace jpegtune;
    std::map<std::string, int> counts = Parse(stored);
    bool any = false;
    {
        std::lock_guard lk(g_m);
        for (int i = 0; i < kStates; ++i)
            if (g_states[i].learned) {
                counts[PowerStateName(StateOf(i))] = g_states[i].best;
                any = true;
            }
    }
    if (!any) return stored;
    std::string text = CpuTag();
    for (const auto& [name, n] : counts) text += " " + name + ":" + std::to_string(n);
    return text;
}

JpegStripDecode LastJpegStripDecode() { return jpegtune::t_last; }

}  // namespace deneb

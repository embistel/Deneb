// Band maths (bandmath.h): a formula parsed once into postfix steps, run over blocks of samples.
#include "codec/bandmath.h"
#include "codec/codec.h"
#include "util.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>

namespace deneb {

namespace {
constexpr size_t kBlock = 256;    // samples a step is run over at once
constexpr size_t kMostDepth = 32;
constexpr BandIndexInfo kIndices[kBandIndexCount] = {
    {"NDVI", "vegetation", BandRole::Nir, BandRole::Red},
    {"NDWI", "open water", BandRole::Green, BandRole::Nir},
    {"NDMI", "moisture", BandRole::Nir, BandRole::Swir1},
    {"MNDWI", "water; snow, as NDSI", BandRole::Green, BandRole::Swir1},
    {"NBR", "burnt ground", BandRole::Nir, BandRole::Swir2},
};
}  // namespace

const BandIndexInfo& IndexInfo(BandIndex i) { return kIndices[std::min(uint32_t(i), kBandIndexCount - 1)]; }

const char* RoleName(BandRole r)
{
    static const char* const kNames[kBandRoles] = {"blue", "green", "red", "near infrared", "shortwave infrared 1", "shortwave infrared 2"};
    return kNames[std::min(uint32_t(r), kBandRoles - 1)];
}

// sum: product (+|- product)*; product: signed (*|/ signed)*; signed: -signed | power; power: atom (^ signed)?
struct BandParser {
    const std::string& s;
    BandFormula& f;
    std::string& err;
    size_t at = 0, depth = 0, nest = 0;

    void Space() { while (at < s.size() && std::isspace(uint8_t(s[at]))) ++at; }
    bool Take(char c)
    {
        Space();
        if (at >= s.size() || s[at] != c) return false;
        ++at;
        return true;
    }
    bool Fail(const std::string& why)
    {
        if (err.empty()) err = why;
        return false;
    }
    bool Put(BandFormula::Op op, int pops, uint32_t band = 0, float number = 0)
    {
        f.steps_.push_back({op, band, number});
        depth = depth + 1 - size_t(pops);
        f.depth_ = std::max(f.depth_, depth);
        return f.depth_ <= kMostDepth && f.steps_.size() <= 1000 ? true : Fail("the formula is too long");
    }
    bool Sum()
    {
        if (!Product()) return false;
        for (;;) {
            if (Take('+')) { if (!Product() || !Put(BandFormula::Op::Add, 2)) return false; }
            else if (Take('-')) { if (!Product() || !Put(BandFormula::Op::Sub, 2)) return false; }
            else return true;
        }
    }
    bool Product()
    {
        if (!Signed()) return false;
        for (;;) {
            if (Take('*')) {
                const bool power = at < s.size() && s[at] == '*';  // (** as Python has it)
                if (power) return Fail("use ^ for a power");
                if (!Signed() || !Put(BandFormula::Op::Mul, 2)) return false;
            } else if (Take('/')) { if (!Signed() || !Put(BandFormula::Op::Div, 2)) return false; }
            else return true;
        }
    }
    bool Signed()
    {
        if (++nest > 200) return Fail("the formula is too long");
        bool ok;
        if (Take('-')) ok = Signed() && Put(BandFormula::Op::Neg, 1);
        else if (Take('+')) ok = Signed();
        else ok = Atom() && (!Take('^') || (Signed() && Put(BandFormula::Op::Pow, 2)));
        --nest;
        return ok;
    }
    bool Atom()
    {
        Space();
        if (at >= s.size()) return Fail("something is missing at the end");
        if (Take('(')) return Sum() && (Take(')') || Fail("a ) is missing"));
        const char c = s[at];
        if (std::isdigit(uint8_t(c)) || c == '.') {
            char* end = nullptr;
            const double v = std::strtod(s.c_str() + at, &end);
            if (end == s.c_str() + at) return Fail(std::string("not understood at \"") + s.substr(at, 12) + "\"");
            at = size_t(end - s.c_str());
            return Put(BandFormula::Op::Number, 0, 0, float(v));
        }
        if (!std::isalpha(uint8_t(c))) return Fail(std::string("not understood at \"") + s.substr(at, 12) + "\"");
        std::string word;
        while (at < s.size() && (std::isalnum(uint8_t(s[at])) || s[at] == '_')) word += char(std::tolower(uint8_t(s[at++])));
        if (word[0] == 'b' && word.size() > 1 && word.size() <= 4 && std::all_of(word.begin() + 1, word.end(), [](char d) { return std::isdigit(uint8_t(d)); })) {
            const uint32_t b = uint32_t(std::atoi(word.c_str() + 1));
            if (!b || b > 255) return Fail("bands are b1 to b255");
            auto it = std::find(f.bands_.begin(), f.bands_.end(), b - 1);
            const uint32_t k = uint32_t(it - f.bands_.begin());
            if (it == f.bands_.end()) f.bands_.push_back(b - 1);
            return Put(BandFormula::Op::Band, 0, k);
        }
        static const struct { const char* name; BandFormula::Op op; int args; } kFunctions[] = {
            {"sqrt", BandFormula::Op::Sqrt, 1}, {"abs", BandFormula::Op::Abs, 1}, {"ln", BandFormula::Op::Ln, 1}, {"log", BandFormula::Op::Ln, 1},
            {"log10", BandFormula::Op::Log10, 1}, {"exp", BandFormula::Op::Exp, 1}, {"sin", BandFormula::Op::Sin, 1}, {"cos", BandFormula::Op::Cos, 1},
            {"atan", BandFormula::Op::Atan, 1}, {"min", BandFormula::Op::Min, 2}, {"max", BandFormula::Op::Max, 2}, {"pow", BandFormula::Op::Pow, 2},
            {"atan2", BandFormula::Op::Atan2, 2}};
        for (const auto& fn : kFunctions) {
            if (word != fn.name) continue;
            if (!Take('(')) return Fail(word + " takes its values in ( )");
            if (!Sum()) return false;
            if (fn.args == 2 && (!Take(',') || !Sum())) return Fail(word + " takes two values: " + word + "(a, b)");
            return (Take(')') || Fail("a ) is missing")) && Put(fn.op, fn.args);
        }
        return Fail("\"" + word + "\" is not known: bands are b1, b2 ...");
    }
};

std::shared_ptr<const BandFormula> BandFormula::Parse(const std::string& text, std::string& err)
{
    err.clear();
    auto f = std::make_shared<BandFormula>();
    for (const char c : text)
        if (!std::isspace(uint8_t(c))) f->text_ += c;
    BandParser p{f->text_, *f, err};
    if (f->text_.empty()) { err = "no formula"; return nullptr; }
    if (!p.Sum()) return nullptr;
    p.Space();
    if (p.at < f->text_.size()) { err = "not understood at \"" + f->text_.substr(p.at, 12) + "\""; return nullptr; }
    if (f->bands_.empty()) { err = "no band in it: b1, b2 ..."; return nullptr; }
    return f;
}

void BandFormula::Run(const float* const* in, size_t n, float* out) const
{
    float stack[kMostDepth][kBlock];
    for (size_t at = 0; at < n; at += kBlock) {
        const size_t m = std::min(kBlock, n - at);
        size_t top = 0;  // values on the stack
        for (const Step& s : steps_) {
            if (s.op == Op::Band) { std::memcpy(stack[top++], in[s.band] + at, m * sizeof(float)); continue; }
            if (s.op == Op::Number) { std::fill_n(stack[top++], m, s.number); continue; }
            const bool two = s.op == Op::Add || s.op == Op::Sub || s.op == Op::Mul || s.op == Op::Div || s.op == Op::Pow || s.op == Op::Min ||
                             s.op == Op::Max || s.op == Op::Atan2;
            const float* b = stack[top - 1];
            float* a = stack[top - (two ? 2 : 1)];
            switch (s.op) {
            case Op::Add: for (size_t i = 0; i < m; ++i) a[i] += b[i]; break;
            case Op::Sub: for (size_t i = 0; i < m; ++i) a[i] -= b[i]; break;
            case Op::Mul: for (size_t i = 0; i < m; ++i) a[i] *= b[i]; break;
            case Op::Div: for (size_t i = 0; i < m; ++i) a[i] /= b[i]; break;
            case Op::Pow: for (size_t i = 0; i < m; ++i) a[i] = std::pow(a[i], b[i]); break;
            case Op::Neg: for (size_t i = 0; i < m; ++i) a[i] = -a[i]; break;
            case Op::Sqrt: for (size_t i = 0; i < m; ++i) a[i] = std::sqrt(a[i]); break;
            case Op::Abs: for (size_t i = 0; i < m; ++i) a[i] = std::fabs(a[i]); break;
            case Op::Ln: for (size_t i = 0; i < m; ++i) a[i] = std::log(a[i]); break;
            case Op::Log10: for (size_t i = 0; i < m; ++i) a[i] = std::log10(a[i]); break;
            case Op::Exp: for (size_t i = 0; i < m; ++i) a[i] = std::exp(a[i]); break;
            case Op::Sin: for (size_t i = 0; i < m; ++i) a[i] = std::sin(a[i]); break;
            case Op::Cos: for (size_t i = 0; i < m; ++i) a[i] = std::cos(a[i]); break;
            case Op::Atan: for (size_t i = 0; i < m; ++i) a[i] = std::atan(a[i]); break;
            // (an undefined one makes them undefined, not the other one)
            case Op::Min: for (size_t i = 0; i < m; ++i) a[i] = std::isnan(a[i]) || a[i] < b[i] ? a[i] : b[i]; break;
            case Op::Max: for (size_t i = 0; i < m; ++i) a[i] = std::isnan(a[i]) || a[i] > b[i] ? a[i] : b[i]; break;
            case Op::Atan2: for (size_t i = 0; i < m; ++i) a[i] = std::atan2(a[i], b[i]); break;
            default: break;
            }
            if (two) --top;
        }
        // (an infinity, a number over 0, would leave the display no window: undefined too)
        const float* r = stack[0];
        for (size_t i = 0; i < m; ++i) out[at + i] = std::isfinite(r[i]) ? r[i] : std::numeric_limits<float>::quiet_NaN();
    }
}

namespace {
std::mutex g_formulas;
std::vector<std::shared_ptr<const BandFormula>>& Formulas()
{
    static std::vector<std::shared_ptr<const BandFormula>> list;
    return list;
}
}  // namespace

uint32_t BandFormulaPick(const std::string& text, std::string& err, const std::string& name)
{
    const std::shared_ptr<const BandFormula> f = BandFormula::Parse(text, err);
    if (!f) return 0;
    const_cast<BandFormula&>(*f).name_ = name;  // (nobody else has it yet)
    std::lock_guard lk(g_formulas);
    auto& list = Formulas();
    for (size_t i = 0; i < list.size(); ++i)
        if (list[i]->Text() == f->Text() && list[i]->Name() == name) return PackOp(BandOp::Formula, uint32_t(i));
    list.push_back(f);
    return PackOp(BandOp::Formula, uint32_t(list.size() - 1));
}

std::shared_ptr<const BandFormula> BandFormulaOf(uint32_t pick)
{
    if (BandOpOf(pick) != BandOp::Formula) return nullptr;
    std::lock_guard lk(g_formulas);
    const uint32_t i = pick & 0xFFFFFF;
    return i < Formulas().size() ? Formulas()[i] : nullptr;
}

uint32_t IndexPick(BandIndex i, uint32_t a, uint32_t b)
{
    std::string err;
    return BandFormulaPick(Format("(b%u-b%u)/(b%u+b%u)", a, b, a, b), err, IndexInfo(i).name);
}

bool ParseBandPick(const std::string& text, uint32_t& pick, std::string& err)
{
    std::string t;
    for (const char c : text)
        if (!std::isspace(uint8_t(c))) t += char(std::tolower(uint8_t(c)));
    pick = 0;
    if (t == "0" || t.empty()) return true;
    if (t == "db" || t == "phase" || t == "intensity") {
        pick = PackOp(t == "db" ? BandOp::Db : t == "phase" ? BandOp::Phase : BandOp::Intensity);
        return true;
    }
    for (uint32_t i = 0; i < kBandIndexCount; ++i)
        if (_stricmp(t.c_str(), kIndices[i].name) == 0) { pick = PackOp(BandOp::Index, i + 1); return true; }
    if (std::all_of(t.begin(), t.end(), [](char c) { return std::isdigit(uint8_t(c)) || c == ','; })) {
        uint32_t b[3] = {};
        const int n = std::sscanf(t.c_str(), "%u,%u,%u", &b[0], &b[1], &b[2]);
        if ((n != 1 && n != 3) || !b[0] || b[0] > 255 || b[1] > 255 || b[2] > 255 || (n == 3 && (!b[1] || !b[2]))) { err = "a band, or three: 4 or 5,3,2"; return false; }
        pick = PackBands(b[0], b[1], b[2]);
        return true;
    }
    pick = BandFormulaPick(t, err);
    return pick != 0;
}

std::string BandPickText(uint32_t pick)
{
    const std::string of = pick & 0xFF ? Format(" of band %u", pick & 0xFF) : std::string();
    switch (BandOpOf(pick)) {
    case BandOp::Db: return "dB" + of;
    case BandOp::Phase: return "phase" + of;
    case BandOp::Intensity: return "intensity" + of;
    case BandOp::Index: return (pick & 0xFF) && (pick & 0xFF) <= kBandIndexCount ? kIndices[(pick & 0xFF) - 1].name : "";
    case BandOp::Formula: {
        const auto f = BandFormulaOf(pick);
        return !f ? "" : f->Name().empty() ? f->Text() : f->Name() + " = " + f->Text();
    }
    default: return {};
    }
}

} // namespace deneb

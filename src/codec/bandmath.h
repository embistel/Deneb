#pragma once
// What of a multi-band or complex TIFF page is shown: DecodeOptions::bands and Image::bandPick, 32 bits. The top 8 say
// how (BandOp), the others of what:
//   Pick       b1 | b2 << 8 | b3 << 16, 1-based (PackBands): one band grey (b2, b3 0), or three as R, G, B; 0 the file's own way
//   Db, Phase, Intensity   of a complex page's samples z: 20 log10 |z|, arg z (radians), |z|² (else |z|); b1: the band
//   Index      an index by its name, b1 a BandIndex: which bands it takes is each file's own (TiffBandsFor)
//   Formula    band maths, the lower 24 bits the number the formula has in this process (BandFormulaPick)
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace deneb {

enum class BandOp : uint8_t { Pick, Db, Phase, Intensity, Index, Formula };
inline BandOp BandOpOf(uint32_t pick) { return BandOp(pick >> 24); }
inline uint32_t PackOp(BandOp op, uint32_t what = 0) { return uint32_t(op) << 24 | (what & 0xFFFFFF); }

// Normalized differences (a - b) / (a + b) known by a name.
enum class BandIndex : uint32_t { Ndvi, Ndwi, Ndmi, Mndwi, Nbr };
constexpr uint32_t kBandIndexCount = 5;
enum class BandRole : uint32_t { Blue, Green, Red, Nir, Swir1, Swir2 };
constexpr uint32_t kBandRoles = 6;
struct BandIndexInfo {
    const char* name;  // "NDVI"
    const char* what;  // "vegetation"
    BandRole a, b;
};
const BandIndexInfo& IndexInfo(BandIndex i);
const char* RoleName(BandRole r);  // "near infrared"

// Band maths: b1, b2 ... (the samples as stored), numbers, + - * / ^ ( ), sqrt abs ln log10 exp sin cos atan, and
// min max pow atan2 of two. Undefined (NaN) where a band is, or where the sum is (0 / 0).
class BandFormula {
public:
    static std::shared_ptr<const BandFormula> Parse(const std::string& text, std::string& err);
    // in[k]: n samples of band Bands()[k]; out: n results.
    void Run(const float* const* in, size_t n, float* out) const;
    const std::vector<uint32_t>& Bands() const { return bands_; }  // 0-based, in order
    const std::string& Text() const { return text_; }
    const std::string& Name() const { return name_; }  // "NDVI"; empty: one typed in

private:
    friend uint32_t BandFormulaPick(const std::string&, std::string&, const std::string&);
    enum class Op : uint8_t { Band, Number, Add, Sub, Mul, Div, Pow, Neg, Sqrt, Abs, Ln, Log10, Exp, Sin, Cos, Atan, Min, Max, Atan2 };
    struct Step {
        Op op;
        uint32_t band = 0;  // of in
        float number = 0;
    };
    friend struct BandParser;
    std::vector<Step> steps_;  // postfix
    std::vector<uint32_t> bands_;
    size_t depth_ = 0;
    std::string text_, name_;
};

// The pick of a formula (the same one for the same text and name), or 0 with err. Any thread.
uint32_t BandFormulaPick(const std::string& text, std::string& err, const std::string& name = {});
std::shared_ptr<const BandFormula> BandFormulaOf(uint32_t pick);  // null: not a formula's
uint32_t IndexPick(BandIndex i, uint32_t a, uint32_t b);  // the index of these bands (1-based), as a formula's pick
// "4", "5,3,2", "db", "phase", "intensity", "ndvi" ..., "(b4-b1)/(b4+b1)" (--bands); "0": the file's own way.
bool ParseBandPick(const std::string& text, uint32_t& pick, std::string& err);
// What a pick is, for the image's details: "NDVI = (b4-b1)/(b4+b1)", "dB of band 2"; empty for Pick.
std::string BandPickText(uint32_t pick);

} // namespace deneb

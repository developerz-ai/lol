#include "lol/ui/text.hpp"

#include "lol/simd/simd.hpp"
#include "lol/ui/style.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <utility>
#include <vector>

namespace lol::ui::text {

namespace {

constexpr std::string_view kReset = "\x1b[0m";

struct Range {
    constexpr Range(char32_t first, char32_t last) : lo(first), hi(last) {}

    char32_t lo;
    char32_t hi;
};

// Zero-width: every nonspacing and enclosing mark (Mn, Me) of Unicode 17, and what is invisible:
// joiners, directions, skin tones behind their emoji. Made with Python's unicodedata, as kWide.
// Its size is written: Clang 19 counts at most 256 elements by itself.
constexpr std::array<Range, 367> kZeroWidth{
    Range{0x0300, 0x036F},   Range{0x0483, 0x0489},   Range{0x0591, 0x05BD},
    Range{0x05BF, 0x05BF},   Range{0x05C1, 0x05C2},   Range{0x05C4, 0x05C5},
    Range{0x05C7, 0x05C7},   Range{0x0610, 0x061A},   Range{0x064B, 0x065F},
    Range{0x0670, 0x0670},   Range{0x06D6, 0x06DC},   Range{0x06DF, 0x06E4},
    Range{0x06E7, 0x06E8},   Range{0x06EA, 0x06ED},   Range{0x0711, 0x0711},
    Range{0x0730, 0x074A},   Range{0x07A6, 0x07B0},   Range{0x07EB, 0x07F3},
    Range{0x07FD, 0x07FD},   Range{0x0816, 0x0819},   Range{0x081B, 0x0823},
    Range{0x0825, 0x0827},   Range{0x0829, 0x082D},   Range{0x0859, 0x085B},
    Range{0x0897, 0x089F},   Range{0x08CA, 0x08E1},   Range{0x08E3, 0x0902},
    Range{0x093A, 0x093A},   Range{0x093C, 0x093C},   Range{0x0941, 0x0948},
    Range{0x094D, 0x094D},   Range{0x0951, 0x0957},   Range{0x0962, 0x0963},
    Range{0x0981, 0x0981},   Range{0x09BC, 0x09BC},   Range{0x09C1, 0x09C4},
    Range{0x09CD, 0x09CD},   Range{0x09E2, 0x09E3},   Range{0x09FE, 0x09FE},
    Range{0x0A01, 0x0A02},   Range{0x0A3C, 0x0A3C},   Range{0x0A41, 0x0A42},
    Range{0x0A47, 0x0A48},   Range{0x0A4B, 0x0A4D},   Range{0x0A51, 0x0A51},
    Range{0x0A70, 0x0A71},   Range{0x0A75, 0x0A75},   Range{0x0A81, 0x0A82},
    Range{0x0ABC, 0x0ABC},   Range{0x0AC1, 0x0AC5},   Range{0x0AC7, 0x0AC8},
    Range{0x0ACD, 0x0ACD},   Range{0x0AE2, 0x0AE3},   Range{0x0AFA, 0x0AFF},
    Range{0x0B01, 0x0B01},   Range{0x0B3C, 0x0B3C},   Range{0x0B3F, 0x0B3F},
    Range{0x0B41, 0x0B44},   Range{0x0B4D, 0x0B4D},   Range{0x0B55, 0x0B56},
    Range{0x0B62, 0x0B63},   Range{0x0B82, 0x0B82},   Range{0x0BC0, 0x0BC0},
    Range{0x0BCD, 0x0BCD},   Range{0x0C00, 0x0C00},   Range{0x0C04, 0x0C04},
    Range{0x0C3C, 0x0C3C},   Range{0x0C3E, 0x0C40},   Range{0x0C46, 0x0C48},
    Range{0x0C4A, 0x0C4D},   Range{0x0C55, 0x0C56},   Range{0x0C62, 0x0C63},
    Range{0x0C81, 0x0C81},   Range{0x0CBC, 0x0CBC},   Range{0x0CBF, 0x0CBF},
    Range{0x0CC6, 0x0CC6},   Range{0x0CCC, 0x0CCD},   Range{0x0CE2, 0x0CE3},
    Range{0x0D00, 0x0D01},   Range{0x0D3B, 0x0D3C},   Range{0x0D41, 0x0D44},
    Range{0x0D4D, 0x0D4D},   Range{0x0D62, 0x0D63},   Range{0x0D81, 0x0D81},
    Range{0x0DCA, 0x0DCA},   Range{0x0DD2, 0x0DD4},   Range{0x0DD6, 0x0DD6},
    Range{0x0E31, 0x0E31},   Range{0x0E34, 0x0E3A},   Range{0x0E47, 0x0E4E},
    Range{0x0EB1, 0x0EB1},   Range{0x0EB4, 0x0EBC},   Range{0x0EC8, 0x0ECE},
    Range{0x0F18, 0x0F19},   Range{0x0F35, 0x0F35},   Range{0x0F37, 0x0F37},
    Range{0x0F39, 0x0F39},   Range{0x0F71, 0x0F7E},   Range{0x0F80, 0x0F84},
    Range{0x0F86, 0x0F87},   Range{0x0F8D, 0x0F97},   Range{0x0F99, 0x0FBC},
    Range{0x0FC6, 0x0FC6},   Range{0x102D, 0x1030},   Range{0x1032, 0x1037},
    Range{0x1039, 0x103A},   Range{0x103D, 0x103E},   Range{0x1058, 0x1059},
    Range{0x105E, 0x1060},   Range{0x1071, 0x1074},   Range{0x1082, 0x1082},
    Range{0x1085, 0x1086},   Range{0x108D, 0x108D},   Range{0x109D, 0x109D},
    Range{0x135D, 0x135F},   Range{0x1712, 0x1714},   Range{0x1732, 0x1733},
    Range{0x1752, 0x1753},   Range{0x1772, 0x1773},   Range{0x17B4, 0x17B5},
    Range{0x17B7, 0x17BD},   Range{0x17C6, 0x17C6},   Range{0x17C9, 0x17D3},
    Range{0x17DD, 0x17DD},   Range{0x180B, 0x180D},   Range{0x180F, 0x180F},
    Range{0x1885, 0x1886},   Range{0x18A9, 0x18A9},   Range{0x1920, 0x1922},
    Range{0x1927, 0x1928},   Range{0x1932, 0x1932},   Range{0x1939, 0x193B},
    Range{0x1A17, 0x1A18},   Range{0x1A1B, 0x1A1B},   Range{0x1A56, 0x1A56},
    Range{0x1A58, 0x1A5E},   Range{0x1A60, 0x1A60},   Range{0x1A62, 0x1A62},
    Range{0x1A65, 0x1A6C},   Range{0x1A73, 0x1A7C},   Range{0x1A7F, 0x1A7F},
    Range{0x1AB0, 0x1ADD},   Range{0x1AE0, 0x1AEB},   Range{0x1B00, 0x1B03},
    Range{0x1B34, 0x1B34},   Range{0x1B36, 0x1B3A},   Range{0x1B3C, 0x1B3C},
    Range{0x1B42, 0x1B42},   Range{0x1B6B, 0x1B73},   Range{0x1B80, 0x1B81},
    Range{0x1BA2, 0x1BA5},   Range{0x1BA8, 0x1BA9},   Range{0x1BAB, 0x1BAD},
    Range{0x1BE6, 0x1BE6},   Range{0x1BE8, 0x1BE9},   Range{0x1BED, 0x1BED},
    Range{0x1BEF, 0x1BF1},   Range{0x1C2C, 0x1C33},   Range{0x1C36, 0x1C37},
    Range{0x1CD0, 0x1CD2},   Range{0x1CD4, 0x1CE0},   Range{0x1CE2, 0x1CE8},
    Range{0x1CED, 0x1CED},   Range{0x1CF4, 0x1CF4},   Range{0x1CF8, 0x1CF9},
    Range{0x1DC0, 0x1DFF},   Range{0x200B, 0x200F},   Range{0x2028, 0x202E},
    Range{0x2060, 0x2064},   Range{0x20D0, 0x20F0},   Range{0x2CEF, 0x2CF1},
    Range{0x2D7F, 0x2D7F},   Range{0x2DE0, 0x2DFF},   Range{0x302A, 0x302D},
    Range{0x3099, 0x309A},   Range{0xA66F, 0xA672},   Range{0xA674, 0xA67D},
    Range{0xA69E, 0xA69F},   Range{0xA6F0, 0xA6F1},   Range{0xA802, 0xA802},
    Range{0xA806, 0xA806},   Range{0xA80B, 0xA80B},   Range{0xA825, 0xA826},
    Range{0xA82C, 0xA82C},   Range{0xA8C4, 0xA8C5},   Range{0xA8E0, 0xA8F1},
    Range{0xA8FF, 0xA8FF},   Range{0xA926, 0xA92D},   Range{0xA947, 0xA951},
    Range{0xA980, 0xA982},   Range{0xA9B3, 0xA9B3},   Range{0xA9B6, 0xA9B9},
    Range{0xA9BC, 0xA9BD},   Range{0xA9E5, 0xA9E5},   Range{0xAA29, 0xAA2E},
    Range{0xAA31, 0xAA32},   Range{0xAA35, 0xAA36},   Range{0xAA43, 0xAA43},
    Range{0xAA4C, 0xAA4C},   Range{0xAA7C, 0xAA7C},   Range{0xAAB0, 0xAAB0},
    Range{0xAAB2, 0xAAB4},   Range{0xAAB7, 0xAAB8},   Range{0xAABE, 0xAABF},
    Range{0xAAC1, 0xAAC1},   Range{0xAAEC, 0xAAED},   Range{0xAAF6, 0xAAF6},
    Range{0xABE5, 0xABE5},   Range{0xABE8, 0xABE8},   Range{0xABED, 0xABED},
    Range{0xFB1E, 0xFB1E},   Range{0xFE00, 0xFE0F},   Range{0xFE20, 0xFE2F},
    Range{0xFEFF, 0xFEFF},   Range{0x101FD, 0x101FD}, Range{0x102E0, 0x102E0},
    Range{0x10376, 0x1037A}, Range{0x10A01, 0x10A03}, Range{0x10A05, 0x10A06},
    Range{0x10A0C, 0x10A0F}, Range{0x10A38, 0x10A3A}, Range{0x10A3F, 0x10A3F},
    Range{0x10AE5, 0x10AE6}, Range{0x10D24, 0x10D27}, Range{0x10D69, 0x10D6D},
    Range{0x10EAB, 0x10EAC}, Range{0x10EFA, 0x10EFF}, Range{0x10F46, 0x10F50},
    Range{0x10F82, 0x10F85}, Range{0x11001, 0x11001}, Range{0x11038, 0x11046},
    Range{0x11070, 0x11070}, Range{0x11073, 0x11074}, Range{0x1107F, 0x11081},
    Range{0x110B3, 0x110B6}, Range{0x110B9, 0x110BA}, Range{0x110C2, 0x110C2},
    Range{0x11100, 0x11102}, Range{0x11127, 0x1112B}, Range{0x1112D, 0x11134},
    Range{0x11173, 0x11173}, Range{0x11180, 0x11181}, Range{0x111B6, 0x111BE},
    Range{0x111C9, 0x111CC}, Range{0x111CF, 0x111CF}, Range{0x1122F, 0x11231},
    Range{0x11234, 0x11234}, Range{0x11236, 0x11237}, Range{0x1123E, 0x1123E},
    Range{0x11241, 0x11241}, Range{0x112DF, 0x112DF}, Range{0x112E3, 0x112EA},
    Range{0x11300, 0x11301}, Range{0x1133B, 0x1133C}, Range{0x11340, 0x11340},
    Range{0x11366, 0x1136C}, Range{0x11370, 0x11374}, Range{0x113BB, 0x113C0},
    Range{0x113CE, 0x113CE}, Range{0x113D0, 0x113D0}, Range{0x113D2, 0x113D2},
    Range{0x113E1, 0x113E2}, Range{0x11438, 0x1143F}, Range{0x11442, 0x11444},
    Range{0x11446, 0x11446}, Range{0x1145E, 0x1145E}, Range{0x114B3, 0x114B8},
    Range{0x114BA, 0x114BA}, Range{0x114BF, 0x114C0}, Range{0x114C2, 0x114C3},
    Range{0x115B2, 0x115B5}, Range{0x115BC, 0x115BD}, Range{0x115BF, 0x115C0},
    Range{0x115DC, 0x115DD}, Range{0x11633, 0x1163A}, Range{0x1163D, 0x1163D},
    Range{0x1163F, 0x11640}, Range{0x116AB, 0x116AB}, Range{0x116AD, 0x116AD},
    Range{0x116B0, 0x116B5}, Range{0x116B7, 0x116B7}, Range{0x1171D, 0x1171D},
    Range{0x1171F, 0x1171F}, Range{0x11722, 0x11725}, Range{0x11727, 0x1172B},
    Range{0x1182F, 0x11837}, Range{0x11839, 0x1183A}, Range{0x1193B, 0x1193C},
    Range{0x1193E, 0x1193E}, Range{0x11943, 0x11943}, Range{0x119D4, 0x119D7},
    Range{0x119DA, 0x119DB}, Range{0x119E0, 0x119E0}, Range{0x11A01, 0x11A0A},
    Range{0x11A33, 0x11A38}, Range{0x11A3B, 0x11A3E}, Range{0x11A47, 0x11A47},
    Range{0x11A51, 0x11A56}, Range{0x11A59, 0x11A5B}, Range{0x11A8A, 0x11A96},
    Range{0x11A98, 0x11A99}, Range{0x11B60, 0x11B60}, Range{0x11B62, 0x11B64},
    Range{0x11B66, 0x11B66}, Range{0x11C30, 0x11C36}, Range{0x11C38, 0x11C3D},
    Range{0x11C3F, 0x11C3F}, Range{0x11C92, 0x11CA7}, Range{0x11CAA, 0x11CB0},
    Range{0x11CB2, 0x11CB3}, Range{0x11CB5, 0x11CB6}, Range{0x11D31, 0x11D36},
    Range{0x11D3A, 0x11D3A}, Range{0x11D3C, 0x11D3D}, Range{0x11D3F, 0x11D45},
    Range{0x11D47, 0x11D47}, Range{0x11D90, 0x11D91}, Range{0x11D95, 0x11D95},
    Range{0x11D97, 0x11D97}, Range{0x11EF3, 0x11EF4}, Range{0x11F00, 0x11F01},
    Range{0x11F36, 0x11F3A}, Range{0x11F40, 0x11F40}, Range{0x11F42, 0x11F42},
    Range{0x11F5A, 0x11F5A}, Range{0x13440, 0x13440}, Range{0x13447, 0x13455},
    Range{0x1611E, 0x16129}, Range{0x1612D, 0x1612F}, Range{0x16AF0, 0x16AF4},
    Range{0x16B30, 0x16B36}, Range{0x16F4F, 0x16F4F}, Range{0x16F8F, 0x16F92},
    Range{0x16FE4, 0x16FE4}, Range{0x1BC9D, 0x1BC9E}, Range{0x1CF00, 0x1CF2D},
    Range{0x1CF30, 0x1CF46}, Range{0x1D167, 0x1D169}, Range{0x1D17B, 0x1D182},
    Range{0x1D185, 0x1D18B}, Range{0x1D1AA, 0x1D1AD}, Range{0x1D242, 0x1D244},
    Range{0x1DA00, 0x1DA36}, Range{0x1DA3B, 0x1DA6C}, Range{0x1DA75, 0x1DA75},
    Range{0x1DA84, 0x1DA84}, Range{0x1DA9B, 0x1DA9F}, Range{0x1DAA1, 0x1DAAF},
    Range{0x1E000, 0x1E006}, Range{0x1E008, 0x1E018}, Range{0x1E01B, 0x1E021},
    Range{0x1E023, 0x1E024}, Range{0x1E026, 0x1E02A}, Range{0x1E08F, 0x1E08F},
    Range{0x1E130, 0x1E136}, Range{0x1E2AE, 0x1E2AE}, Range{0x1E2EC, 0x1E2EF},
    Range{0x1E4EC, 0x1E4EF}, Range{0x1E5EE, 0x1E5EF}, Range{0x1E6E3, 0x1E6E3},
    Range{0x1E6E6, 0x1E6E6}, Range{0x1E6EE, 0x1E6EF}, Range{0x1E6F5, 0x1E6F5},
    Range{0x1E8D0, 0x1E8D6}, Range{0x1E944, 0x1E94A}, Range{0x1F3FB, 0x1F3FF},
    Range{0xE0100, 0xE01EF},
};

// Wide: every East Asian Wide or Fullwidth code point of Unicode 17 (EastAsianWidth.txt), and the
// unassigned ones of the CJK blocks, which default to wide. The terminal and isocline (its port's
// wcwidth patch holds the same list) draw these in two cells; one count off leaves a stale copy of
// the row. Made with Python's unicodedata: east_asian_width(c) in ('W', 'F').
constexpr std::array kWide{
    Range{0x1100, 0x115F},   Range{0x231A, 0x231B},   Range{0x2329, 0x232A},
    Range{0x23E9, 0x23EC},   Range{0x23F0, 0x23F0},   Range{0x23F3, 0x23F3},
    Range{0x25FD, 0x25FE},   Range{0x2614, 0x2615},   Range{0x2630, 0x2637},
    Range{0x2648, 0x2653},   Range{0x267F, 0x267F},   Range{0x268A, 0x268F},
    Range{0x2693, 0x2693},   Range{0x26A1, 0x26A1},   Range{0x26AA, 0x26AB},
    Range{0x26BD, 0x26BE},   Range{0x26C4, 0x26C5},   Range{0x26CE, 0x26CE},
    Range{0x26D4, 0x26D4},   Range{0x26EA, 0x26EA},   Range{0x26F2, 0x26F3},
    Range{0x26F5, 0x26F5},   Range{0x26FA, 0x26FA},   Range{0x26FD, 0x26FD},
    Range{0x2705, 0x2705},   Range{0x270A, 0x270B},   Range{0x2728, 0x2728},
    Range{0x274C, 0x274C},   Range{0x274E, 0x274E},   Range{0x2753, 0x2755},
    Range{0x2757, 0x2757},   Range{0x2795, 0x2797},   Range{0x27B0, 0x27B0},
    Range{0x27BF, 0x27BF},   Range{0x2B1B, 0x2B1C},   Range{0x2B50, 0x2B50},
    Range{0x2B55, 0x2B55},   Range{0x2E80, 0x2E99},   Range{0x2E9B, 0x2EF3},
    Range{0x2F00, 0x2FD5},   Range{0x2FF0, 0x303E},   Range{0x3041, 0x3096},
    Range{0x3099, 0x30FF},   Range{0x3105, 0x312F},   Range{0x3131, 0x318E},
    Range{0x3190, 0x31E5},   Range{0x31EF, 0x321E},   Range{0x3220, 0x3247},
    Range{0x3250, 0xA48C},   Range{0xA490, 0xA4C6},   Range{0xA960, 0xA97C},
    Range{0xAC00, 0xD7A3},   Range{0xF900, 0xFAFF},   Range{0xFE10, 0xFE19},
    Range{0xFE30, 0xFE52},   Range{0xFE54, 0xFE66},   Range{0xFE68, 0xFE6B},
    Range{0xFF01, 0xFF60},   Range{0xFFE0, 0xFFE6},   Range{0x16FE0, 0x16FE4},
    Range{0x16FF0, 0x16FF6}, Range{0x17000, 0x18CD5}, Range{0x18CFF, 0x18D1E},
    Range{0x18D80, 0x18DF2}, Range{0x1AFF0, 0x1AFF3}, Range{0x1AFF5, 0x1AFFB},
    Range{0x1AFFD, 0x1AFFE}, Range{0x1B000, 0x1B122}, Range{0x1B132, 0x1B132},
    Range{0x1B150, 0x1B152}, Range{0x1B155, 0x1B155}, Range{0x1B164, 0x1B167},
    Range{0x1B170, 0x1B2FB}, Range{0x1D300, 0x1D356}, Range{0x1D360, 0x1D376},
    Range{0x1F004, 0x1F004}, Range{0x1F0CF, 0x1F0CF}, Range{0x1F18E, 0x1F18E},
    Range{0x1F191, 0x1F19A}, Range{0x1F200, 0x1F202}, Range{0x1F210, 0x1F23B},
    Range{0x1F240, 0x1F248}, Range{0x1F250, 0x1F251}, Range{0x1F260, 0x1F265},
    Range{0x1F300, 0x1F320}, Range{0x1F32D, 0x1F335}, Range{0x1F337, 0x1F37C},
    Range{0x1F37E, 0x1F393}, Range{0x1F3A0, 0x1F3CA}, Range{0x1F3CF, 0x1F3D3},
    Range{0x1F3E0, 0x1F3F0}, Range{0x1F3F4, 0x1F3F4}, Range{0x1F3F8, 0x1F43E},
    Range{0x1F440, 0x1F440}, Range{0x1F442, 0x1F4FC}, Range{0x1F4FF, 0x1F53D},
    Range{0x1F54B, 0x1F54E}, Range{0x1F550, 0x1F567}, Range{0x1F57A, 0x1F57A},
    Range{0x1F595, 0x1F596}, Range{0x1F5A4, 0x1F5A4}, Range{0x1F5FB, 0x1F64F},
    Range{0x1F680, 0x1F6C5}, Range{0x1F6CC, 0x1F6CC}, Range{0x1F6D0, 0x1F6D2},
    Range{0x1F6D5, 0x1F6D8}, Range{0x1F6DC, 0x1F6DF}, Range{0x1F6EB, 0x1F6EC},
    Range{0x1F6F4, 0x1F6FC}, Range{0x1F7E0, 0x1F7EB}, Range{0x1F7F0, 0x1F7F0},
    Range{0x1F90C, 0x1F93A}, Range{0x1F93C, 0x1F945}, Range{0x1F947, 0x1F9FF},
    Range{0x1FA70, 0x1FA7C}, Range{0x1FA80, 0x1FA8A}, Range{0x1FA8E, 0x1FAC6},
    Range{0x1FAC8, 0x1FAC8}, Range{0x1FACD, 0x1FADC}, Range{0x1FADF, 0x1FAEA},
    Range{0x1FAEF, 0x1FAF8}, Range{0x20000, 0x2FFFD}, Range{0x30000, 0x3FFFD},
};

template <std::size_t N>
bool in(const std::array<Range, N>& table, char32_t cp) noexcept {
    const auto* it = std::ranges::lower_bound(table, cp, {}, &Range::hi);
    return it != table.end() && it->lo <= cp;
}

struct Decoded {
    char32_t cp;
    std::size_t len;
};

// One code point at `s[i]`; an invalid or truncated sequence decodes as one byte U+FFFD.
Decoded decode(std::string_view s, std::size_t i) noexcept {
    const auto b0 = static_cast<unsigned char>(s[i]);
    if (b0 < 0x80) {
        return {.cp = b0, .len = 1};
    }
    std::size_t len = 0;
    char32_t cp = 0;
    if ((b0 & 0xE0U) == 0xC0U) {
        len = 2;
        cp = b0 & 0x1FU;
    } else if ((b0 & 0xF0U) == 0xE0U) {
        len = 3;
        cp = b0 & 0x0FU;
    } else if ((b0 & 0xF8U) == 0xF0U) {
        len = 4;
        cp = b0 & 0x07U;
    } else {
        return {.cp = 0xFFFD, .len = 1};
    }
    if (i + len > s.size()) {
        return {.cp = 0xFFFD, .len = 1};
    }
    for (std::size_t k = 1; k < len; ++k) {
        const auto b = static_cast<unsigned char>(s[i + k]);
        if ((b & 0xC0U) != 0x80U) {
            return {.cp = 0xFFFD, .len = 1};
        }
        cp = (cp << 6U) | (b & 0x3FU);
    }
    return {.cp = cp, .len = len};
}

// Embeddings, overrides and isolates: invisible, and a terminal that obeys them shows the text
// around them in another order than it has.
bool reorders(char32_t cp) noexcept {
    return (cp >= 0x202A && cp <= 0x202E) || (cp >= 0x2066 && cp <= 0x2069);
}

// `(` in `ESC ( B`: more of the sequence follows.
bool intermediate(char c) noexcept {
    return c >= 0x20 && c <= 0x2F;
}

// Length of the escape sequence starting at `s[i]` (s[i] == ESC).
std::size_t escape_len(std::string_view s, std::size_t i) noexcept {
    if (i + 1 >= s.size()) {
        return 1;
    }
    const char kind = s[i + 1];
    if (kind == '[') {
        std::size_t j = i + 2;
        while (j < s.size()) {
            const auto c = static_cast<unsigned char>(s[j]);
            ++j;
            if (c >= 0x40 && c <= 0x7E) {
                break;
            }
        }
        return j - i;
    }
    if (kind == ']') {
        std::size_t j = i + 2;
        while (j < s.size()) {
            if (s[j] == '\a') {
                return j + 1 - i;
            }
            if (s[j] == '\x1b' && j + 1 < s.size() && s[j + 1] == '\\') {
                return j + 2 - i;
            }
            ++j;
        }
        return j - i;
    }
    if (intermediate(kind)) {
        auto j = i + 2;
        while (j < s.size() && intermediate(s[j])) {
            ++j;
        }
        const bool ends = j < s.size() && s[j] >= 0x30 && s[j] < 0x7F;
        return j + (ends ? 1 : 0) - i;
    }
    return 2;
}

bool plain(char c) noexcept {
    const auto b = static_cast<unsigned char>(c);
    return b >= 0x20 && b < 0x7F;
}

// Length of the printable-ASCII run at `s[i]`. A run right after a multi-byte character is often
// a byte or two long (CJK, box drawing), so the SIMD scan starts only once a run is under way.
std::size_t plain_run(std::string_view s, std::size_t i) noexcept {
    if (i == s.size() || !plain(s[i])) {
        return 0;
    }
    const auto rest = s.substr(i + 1);
    const auto end = simd::find_non_text(rest);
    return 1 + (end == simd::kNpos ? rest.size() : end);
}

constexpr char32_t kJoiner = 0x200D;
constexpr char32_t kAsEmoji = 0xFE0F;

// Whether the selector after `cp` makes a picture of it, two columns wide: `⚠️`, `1️⃣`.
bool can_be_emoji(char32_t cp) noexcept {
    return cp >= 0xA9 || (cp >= '0' && cp <= '9') || cp == '#' || cp == '*';
}

// Whether a joiner between two of these makes one picture: signs, dingbats, arrows and emoji.
bool pictographic(char32_t cp) noexcept {
    return (cp >= 0x2194 && cp <= 0x2199) || (cp >= 0x2600 && cp <= 0x27BF) ||
           (cp >= 0x2B00 && cp <= 0x2BFF) || (cp >= 0x1F000 && cp <= 0x1FAFF);
}

struct Cluster {
    std::size_t len = 0;
    std::size_t cols = 0;
};

// What of `s` a terminal draws as one character from `s[i]` on, no escape: a code point with its
// marks. A selector makes a picture of a sign, and pictures that are joined are one
// (`👩‍💻`), as in tmux, kitty, Ghostty, WezTerm, iTerm2 and Windows Terminal; see
// `uncertain`.
Cluster cluster(std::string_view s, std::size_t i) noexcept {
    const auto [base, len] = decode(s, i);
    Cluster out{.len = len, .cols = static_cast<std::size_t>(codepoint_width(base))};
    if (out.cols == 0) {
        return out;
    }
    while (i + out.len < s.size() && static_cast<unsigned char>(s[i + out.len]) >= 0x80) {
        const auto mark = decode(s, i + out.len);
        if (codepoint_width(mark.cp) != 0 || mark.cp < 0xA0) {
            break;
        }
        out.len += mark.len;
        if (mark.cp == kAsEmoji && can_be_emoji(base)) {
            out.cols = 2;
        } else if (mark.cp == kJoiner && out.cols == 2 && pictographic(base) &&
                   i + out.len < s.size()) {
            const auto joined = decode(s, i + out.len);
            out.len += pictographic(joined.cp) ? joined.len : 0;
        }
    }
    return out;
}

// Bytes of the longest prefix of plain `s` that fits in `max` columns, and its width.
std::pair<std::size_t, std::size_t> prefix_fitting(std::string_view s, std::size_t max) noexcept {
    std::size_t i = 0;
    std::size_t cols = 0;
    while (i < s.size()) {
        const auto one = cluster(s, i);
        if (cols + one.cols > max) {
            break;
        }
        cols += one.cols;
        i += one.len;
    }
    return {i, cols};
}

} // namespace

void append(std::string& out, char32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0U | (cp >> 6U));
        out += static_cast<char>(0x80U | (cp & 0x3FU));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0U | (cp >> 12U));
        out += static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU));
        out += static_cast<char>(0x80U | (cp & 0x3FU));
    } else {
        out += static_cast<char>(0xF0U | (cp >> 18U));
        out += static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU));
        out += static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU));
        out += static_cast<char>(0x80U | (cp & 0x3FU));
    }
}

int codepoint_width(char32_t cp) noexcept {
    if (cp == 0 || in(kZeroWidth, cp)) {
        return 0;
    }
    if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0)) {
        return 0;
    }
    return in(kWide, cp) ? 2 : 1;
}

std::size_t width(std::string_view s) noexcept {
    std::size_t cols = 0;
    std::size_t i = 0;
    while (i < s.size()) {
        const auto run = plain_run(s, i); // printable ASCII: one column a byte
        cols += run;
        i += run;
        if (i == s.size()) {
            break;
        }
        if (s[i] == '\x1b') {
            i += escape_len(s, i);
            continue;
        }
        const auto one = cluster(s, i);
        // `1️⃣`: its digit ended the run, a column of it.
        cols += run > 0 && decode(s, i).cp == kAsEmoji &&
                        can_be_emoji(static_cast<unsigned char>(s[i - 1]))
                    ? 1
                    : one.cols;
        i += one.len;
    }
    return cols;
}

bool uncertain(std::string_view s) noexcept {
    return s.contains("\uFE0F") || s.contains("\u200D");
}

bool same_everywhere(std::string_view glyph) noexcept {
    const auto [cp, len] = decode(glyph, 0);
    const auto between = [cp](char32_t from, char32_t to) { return cp >= from && cp < to; };
    if (len != glyph.size()) {
        return false; // a mark is on it
    }
    switch (codepoint_width(cp)) {
    case 1: // up to Armenian, and signs: not the scripts whose letters join
        return cp < 0x0590 || between(0x1E00, 0x2E80);
    case 2: // kana, han, hangul and full-width forms
        return between(0x3000, 0x3248) || between(0x3400, 0x4DC0) || between(0x4E00, 0xA000) ||
               between(0xAC00, 0xD7A4) || between(0xFF01, 0xFF61);
    default:
        return false;
    }
}

std::string_view first_row(std::string_view s, std::size_t cols) noexcept {
    const auto bytes = prefix_fitting(s, cols).first;
    return s.substr(0, bytes == 0 && !s.empty() ? cluster(s, 0).len : bytes);
}

std::string truncate(std::string_view s, std::size_t max) {
    if (width(s) <= max) {
        return std::string{s};
    }
    if (max == 0) {
        return {};
    }
    const auto [bytes, cols] = prefix_fitting(s, max - 1);
    std::string out{s.substr(0, bytes)};
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    out += "…";
    return out;
}

std::string truncate_path(std::string_view s, std::size_t max) {
    const auto path = s.rfind(' ') + 1; // 0 without a space
    const auto name = s.rfind('/');
    if (width(s) <= max || name == std::string_view::npos || name < path || name + 1 == s.size()) {
        return truncate(s, max);
    }
    const auto lead = std::string{s.substr(0, path)} + "…";
    for (auto at = s.find('/', path); at < name; at = s.find('/', at + 1)) {
        if (width(lead) + width(s.substr(at)) <= max) {
            return lead + std::string{s.substr(at)};
        }
    }
    // Its name does not fit either: its start does, unless that is only a few letters.
    return width(lead) + 8 <= max ? truncate(lead + std::string{s.substr(name)}, max)
                                  : truncate(s, max);
}

std::string fit(std::string_view s, std::size_t cols) {
    auto out = truncate(s, cols);
    out.append(cols - width(out), ' ');
    return out;
}

std::string fit_right(std::string_view s, std::size_t cols) {
    auto cut = truncate(s, cols);
    std::string out(cols - width(cut), ' ');
    out += cut;
    return out;
}

std::string repeat(std::string_view s, std::size_t n) {
    std::string out;
    out.reserve(s.size() * n);
    for (std::size_t k = 0; k < n; ++k) {
        out += s;
    }
    return out;
}

std::vector<std::string> wrap(std::string_view s, std::size_t cols) {
    std::vector<std::string> out;
    if (cols == 0) {
        return out;
    }
    std::string line;
    std::size_t line_cols = 0;
    const auto flush = [&] {
        out.push_back(std::move(line));
        line.clear();
        line_cols = 0;
    };
    std::size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && s[i] == ' ') {
            ++i;
        }
        std::size_t j = i;
        while (j < s.size() && s[j] != ' ') {
            ++j;
        }
        std::string_view word = s.substr(i, j - i);
        i = j;
        if (word.empty()) {
            break;
        }
        auto word_cols = width(word);
        if (line_cols > 0 && line_cols + 1 + word_cols > cols) {
            flush();
        }
        if (word_cols > cols) {
            if (line_cols > 0) {
                flush();
            }
            while (word_cols > cols) {
                const auto row = first_row(word, cols);
                out.emplace_back(row);
                word.remove_prefix(row.size());
                word_cols -= std::min(width(row), word_cols);
            }
        }
        if (word.empty()) {
            continue;
        }
        if (line_cols > 0) {
            line += ' ';
            ++line_cols;
        }
        line += word;
        line_cols += word_cols;
    }
    if (!line.empty() || out.empty()) {
        flush();
    }
    return out;
}

std::vector<std::string> wrap_line(std::string_view s, std::size_t cols, std::size_t indent) {
    std::vector<std::string> out(1);
    std::size_t used = 0; // columns of the open row
    for (std::size_t from = 0; from < s.size();) {
        // The spaces before a word go with it, unless it opens a row.
        const auto word = std::min(s.find_first_not_of(' ', from), s.size());
        if (word == s.size()) {
            break;
        }
        const auto end = std::min(s.find(' ', word), s.size());
        const auto gap = word - from;
        const auto wide = width(s.substr(word, end - word));
        if (from > 0 && used + gap + wide > cols) {
            out.emplace_back(indent, ' ');
            used = indent + wide;
        } else {
            out.back().append(gap, ' ');
            used += gap + wide;
        }
        out.back() += s.substr(word, end - word);
        from = end;
    }
    return out;
}

std::string soft_rows(std::span<const std::string> rows, std::size_t cols) {
    std::string out;
    std::size_t used = 0; // columns of the window's row the last one ends in
    bool sure = true;     // the terminal counts as many
    for (const auto& row : rows) {
        std::size_t lead = 0;
        if (!std::exchange(sure, !uncertain(row))) {
            out += '\n';
        } else if (&row != &rows.front()) {
            const auto left =
                cols - std::min(cols, used); // a wide character can be wider than cols
            lead = left == 0 && !strip_ansi(row).starts_with(' ') ? 1 : 0;
            out.append(left + lead, ' ');
        }
        out += row;
        used = lead + width(row);
        if (used > cols) { // the terminal wraps it, and cuts no wide character in two
            used = width(split_cols(std::string(lead, ' ') + row, cols).back());
        }
    }
    return out;
}

std::vector<std::string> split_cols(std::string_view s, std::size_t cols) {
    std::vector<std::string> rows(1);
    if (cols == 0) {
        rows.front() = s;
        return rows;
    }
    std::size_t used = 0;
    std::size_t i = 0;
    while (i < s.size()) {
        if (s[i] == '\x1b') {
            const auto n = escape_len(s, i);
            rows.back() += s.substr(i, n);
            i += n;
            continue;
        }
        const auto one = cluster(s, i);
        if (used + one.cols > cols && used > 0) {
            rows.emplace_back();
            used = 0;
        }
        rows.back() += s.substr(i, one.len);
        used += one.cols;
        i += one.len;
    }
    return rows;
}

std::vector<std::string> styled_rows(std::string_view line, std::size_t cols) {
    auto rows = split_cols(line, cols);
    if (rows.size() == 1) {
        return rows;
    }
    Look look; // of the rows so far at their end
    for (auto& row : rows) {
        const auto open = look;
        bool known = true;
        for (std::size_t i = row.find('\x1b'); i != std::string::npos; i = row.find('\x1b', i)) {
            const auto seq = std::string_view{row}.substr(i, escape_len(row, i));
            known = seq.ends_with('m') && look.apply(seq) && known;
            i += seq.size();
        }
        row.insert(0, open == Look{} ? "" : open.sgr());
        row += look == Look{} && known ? "" : kReset;
    }
    return rows;
}

std::string without_end_blanks(std::string_view row) {
    std::string escapes;
    while (!row.empty()) {
        const auto escape = std::min(row.rfind('\x1b'), row.size());
        if (row.ends_with(' ')) {
            row.remove_suffix(1);
        } else if (escape < row.size() && width(row.substr(escape)) == 0) {
            escapes.insert(0, row.substr(escape));
            row = row.substr(0, escape);
        } else {
            break;
        }
    }
    return std::string{row} + escapes;
}

namespace {

// Bytes of the character starting at `s[i]` (UTF-8; a stray byte is one).
std::size_t char_len(std::string_view s, std::size_t i) noexcept {
    auto len = std::size_t{1};
    while (i + len < s.size() && (static_cast<unsigned char>(s[i + len]) & 0xC0U) == 0x80U) {
        ++len;
    }
    return len;
}

// One line of output as the terminal leaves it: a row of cells and a cursor. `\r` puts the cursor
// at the start, a character overwrites the cell under it (or is appended), an escape sequence goes
// with the next character and takes no cell, ESC[K drops the cells from the cursor on. Each byte
// is handled once.
std::string overprint_line(std::string_view line) {
    if (!line.contains('\r')) {
        return std::string{line};
    }
    std::vector<std::string> cells;
    std::string pending; // escapes waiting for the character they come before
    std::size_t cursor = 0;
    for (std::size_t i = 0; i < line.size();) {
        if (line[i] == '\r') {
            cursor = 0;
            ++i;
            continue;
        }
        const auto len = line[i] == '\x1b' ? escape_len(line, i) : char_len(line, i);
        const auto piece = line.substr(i, len);
        i += len;
        if (piece == "\x1b[K" || piece == "\x1b[0K") {
            cells.resize(std::min(cells.size(), cursor));
        } else if (piece.starts_with('\x1b')) {
            pending += piece;
        } else if (cursor < cells.size()) {
            cells[cursor++] = std::exchange(pending, {}) + std::string{piece};
        } else {
            cells.push_back(std::exchange(pending, {}) + std::string{piece});
            ++cursor;
        }
    }
    if (cursor < cells.size()) {
        cells[cursor].insert(0, pending);
    } else if (!pending.empty()) {
        cells.push_back(std::move(pending));
    }
    std::string out;
    for (const auto& cell : cells) {
        out += cell;
    }
    return out;
}

} // namespace

std::string overprinted(std::string_view s) {
    if (!s.contains('\r')) {
        return std::string{s};
    }
    std::string out;
    out.reserve(s.size());
    while (!s.empty()) {
        const auto nl = s.find('\n');
        auto line = s.substr(0, nl);
        while (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        out += overprint_line(line);
        if (nl == std::string_view::npos) {
            break;
        }
        out += '\n';
        s.remove_prefix(nl + 1);
    }
    return out;
}

std::vector<std::string_view> lines(std::string_view s) {
    std::vector<std::string_view> out;
    std::size_t start = 0;
    while (start < s.size()) {
        const auto nl = s.find('\n', start);
        if (nl == std::string_view::npos) {
            out.push_back(s.substr(start));
            break;
        }
        out.push_back(s.substr(start, nl - start));
        start = nl + 1;
    }
    return out;
}

std::string strip_ansi(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    std::size_t i = 0;
    while (i < s.size()) {
        const auto esc = simd::find_byte(s.substr(i), '\x1b');
        if (esc == simd::kNpos) {
            out.append(s.substr(i));
            break;
        }
        out.append(s.substr(i, esc));
        i += esc;
        i += escape_len(s, i);
    }
    return out;
}

namespace {

// `\x1b[…m` with nothing but numbers in it.
bool is_sgr(std::string_view seq) noexcept {
    return seq.size() >= 3 && seq[1] == '[' && seq.back() == 'm' &&
           seq.substr(2, seq.size() - 3).find_first_not_of("0123456789;:") ==
               std::string_view::npos;
}

std::string cleaned(std::string_view s, bool keep_sgr) {
    std::string out;
    out.reserve(s.size());
    std::size_t i = 0;
    while (i < s.size()) {
        const auto run = plain_run(s, i); // printable ASCII is copied as is, in bulk
        out.append(s.substr(i, run));
        i += run;
        if (i == s.size()) {
            break;
        }
        if (s[i] == '\x1b') {
            const auto seq = s.substr(i, escape_len(s, i));
            if (keep_sgr && is_sgr(seq)) {
                out += seq;
            }
            i += seq.size();
            continue;
        }
        const auto [cp, len] = decode(s, i);
        const bool control = (cp < 0x20 && cp != '\n') || (cp >= 0x7F && cp < 0xA0);
        if (cp == '\t') {
            out += "    ";
        } else if (control || reorders(cp) || (cp == 0xFFFD && len == 1)) {
            out += "\uFFFD";
        } else {
            out += s.substr(i, len);
        }
        i += len;
    }
    return out;
}

} // namespace

std::size_t open_escape(std::string_view s) noexcept {
    constexpr std::size_t kLongest = 4096; // one that never ends must not hold a stream back
    for (auto i = s.find('\x1b'); i != std::string_view::npos;) {
        const auto seq = s.substr(i, escape_len(s, i));
        if (i + seq.size() < s.size()) {
            i = s.find('\x1b', i + seq.size());
            continue;
        }
        const char kind = seq.size() > 1 ? seq[1] : '\0';
        const bool ended = kind == '['
                               ? seq.size() > 2 && seq.back() >= '\x40' && seq.back() != '\x7f'
                           : kind == ']' ? seq.back() == '\a' || seq.ends_with("\x1b\\")
                                         : seq.size() > 1 && !intermediate(seq.back());
        return ended || seq.size() > kLongest ? s.size() : i;
    }
    return s.size();
}

std::size_t find_reordering(std::string_view s) noexcept {
    auto at = s.find('\xE2'); // the first byte of each
    while (at != std::string_view::npos && !reorders(decode(s, at).cp)) {
        at = s.find('\xE2', at + 1);
    }
    return at;
}

std::string sanitize(std::string_view s) {
    return cleaned(s, false);
}

std::string printable(std::string_view s) {
    return cleaned(s, true);
}

} // namespace lol::ui::text

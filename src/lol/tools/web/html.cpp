#include "lol/tools/web/html.hpp"

#include "lol/tools/web/host.hpp"

#include <boost/url/parse.hpp>
#include <boost/url/url.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <format>
#include <functional>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace lol::tools::web {

namespace {

constexpr std::size_t kMaxDepth = 256;
// A table wider than this is cut (and says so): one huge row must not make every short row pay
// for it.
constexpr std::size_t kMaxTableColumns = 64;
// Lists and quotes nested deeper than this are not indented further: every line would hold, and
// every level copy, one mark more.
constexpr int kMaxIndents = 16;
// A longer link is a prefilled form, a longer picture URL a proxy's: neither is read or followed.
constexpr std::size_t kMaxLink = 300;
constexpr std::size_t kMaxPictureUrl = 200;

bool is_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

bool is_alnum(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0;
}

bool is_xdigit(char c) {
    return std::isxdigit(static_cast<unsigned char>(c)) != 0;
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && is_space(s.front())) {
        s.remove_prefix(1);
    }
    while (!s.empty() && is_space(s.back())) {
        s.remove_suffix(1);
    }
    return s;
}

std::string lower(std::string_view s) {
    std::string out(s);
    std::ranges::transform(
        out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

bool ieq_prefix(std::string_view text, std::size_t at, std::string_view word) {
    if (at + word.size() > text.size()) {
        return false;
    }
    for (std::size_t i = 0; i < word.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(text[at + i])) != word[i]) {
            return false;
        }
    }
    return true;
}

template <std::size_t N>
bool in(std::string_view tag, const std::array<std::string_view, N>& set) {
    return std::ranges::find(set, tag) != set.end();
}

constexpr std::array<std::string_view, 14> kVoid{"area",
                                                 "base",
                                                 "br",
                                                 "col",
                                                 "embed",
                                                 "hr",
                                                 "img",
                                                 "input",
                                                 "link",
                                                 "meta",
                                                 "param",
                                                 "source",
                                                 "track",
                                                 "wbr"};

// Content kept as text (title, textarea) or dropped (script, style …) without parsing tags inside.
constexpr std::array<std::string_view, 9> kRaw{
    "script", "style", "title", "textarea", "xmp", "noscript", "iframe", "noembed", "noframes"};

constexpr std::array<std::string_view, 41> kBlock{
    "address", "article", "aside", "blockquote", "body",     "center",     "dd",
    "details", "div",     "dl",    "dt",         "fieldset", "figcaption", "figure",
    "footer",  "form",    "h1",    "h2",         "h3",       "h4",         "h5",
    "h6",      "header",  "hr",    "html",       "li",       "main",       "nav",
    "ol",      "p",       "pre",   "section",    "summary",  "table",      "tbody",
    "td",      "tfoot",   "th",    "thead",      "tr",       "ul"};

constexpr std::array<std::string_view, 8> kTableParts{
    "table", "thead", "tbody", "tfoot", "tr", "td", "th", "caption"};

// Page chrome, never content.
constexpr std::array<std::string_view, 21> kDrop{"script",
                                                 "style",
                                                 "nav",
                                                 "footer",
                                                 "aside",
                                                 "header",
                                                 "noscript",
                                                 "svg",
                                                 "form",
                                                 "iframe",
                                                 "button",
                                                 "template",
                                                 "select",
                                                 "dialog",
                                                 "canvas",
                                                 // GitHub's own elements: menus, copy buttons, tips
                                                 "clipboard-copy",
                                                 "tool-tip",
                                                 "action-menu",
                                                 "details-menu",
                                                 "details-dialog",
                                                 "include-fragment"};

// Inline markup: what stands in it stays in the line. Any other tag with a block inside (a <span>,
// a page's own <app-root>) is a container.
constexpr std::array<std::string_view, 10> kInline{
    "a", "b", "strong", "i", "em", "code", "kbd", "samp", "tt", "label"};

// class/id tokens that mark boilerplate blocks.
constexpr std::array<std::string_view, 25> kBoilerplate{"cookie",
                                                        "cookies",
                                                        "sidebar",
                                                        "share",
                                                        "social",
                                                        "advert",
                                                        "ads",
                                                        "promo",
                                                        "newsletter",
                                                        "breadcrumb",
                                                        "breadcrumbs",
                                                        "popup",
                                                        "modal",
                                                        "subscribe",
                                                        "related",
                                                        // Wikipedia and other MediaWiki sites
                                                        "navbar",
                                                        "navbox",
                                                        "toc",
                                                        "catlinks",
                                                        "interlanguage",
                                                        "t-navbar",
                                                        "mw-portlet",
                                                        "mw-portlet-lang",
                                                        "mw-editsection",
                                                        "noprint"};

struct Entity {
    std::string_view name;
    std::uint16_t code;
};

// HTML 4's named characters, and the ones of HTML 5 that documentation generators write for
// punctuation. In byte order, for a binary search.
constexpr std::array<Entity, 297> kEntities{{
    {"AElig", 0xC6},     {"AMP", 0x26},       {"Aacute", 0xC1},   {"Acirc", 0xC2},
    {"Agrave", 0xC0},    {"Alpha", 0x391},    {"Aring", 0xC5},    {"Atilde", 0xC3},
    {"Auml", 0xC4},      {"Beta", 0x392},     {"COPY", 0xA9},     {"Ccedil", 0xC7},
    {"Chi", 0x3A7},      {"Dagger", 0x2021},  {"Delta", 0x394},   {"ETH", 0xD0},
    {"Eacute", 0xC9},    {"Ecirc", 0xCA},     {"Egrave", 0xC8},   {"Epsilon", 0x395},
    {"Eta", 0x397},      {"Euml", 0xCB},      {"GT", 0x3E},       {"Gamma", 0x393},
    {"Hat", 0x5E},       {"Iacute", 0xCD},    {"Icirc", 0xCE},    {"Igrave", 0xCC},
    {"Iota", 0x399},     {"Iuml", 0xCF},      {"Kappa", 0x39A},   {"LT", 0x3C},
    {"Lambda", 0x39B},   {"Mu", 0x39C},       {"NewLine", 0xA},   {"Ntilde", 0xD1},
    {"Nu", 0x39D},       {"OElig", 0x152},    {"Oacute", 0xD3},   {"Ocirc", 0xD4},
    {"Ograve", 0xD2},    {"Omega", 0x3A9},    {"Omicron", 0x39F}, {"Oslash", 0xD8},
    {"Otilde", 0xD5},    {"Ouml", 0xD6},      {"Phi", 0x3A6},     {"Pi", 0x3A0},
    {"Prime", 0x2033},   {"Psi", 0x3A8},      {"QUOT", 0x22},     {"REG", 0xAE},
    {"Rho", 0x3A1},      {"Scaron", 0x160},   {"Sigma", 0x3A3},   {"THORN", 0xDE},
    {"Tab", 0x9},        {"Tau", 0x3A4},      {"Theta", 0x398},   {"Uacute", 0xDA},
    {"Ucirc", 0xDB},     {"Ugrave", 0xD9},    {"Upsilon", 0x3A5}, {"Uuml", 0xDC},
    {"Xi", 0x39E},       {"Yacute", 0xDD},    {"Yuml", 0x178},    {"Zeta", 0x396},
    {"aacute", 0xE1},    {"acirc", 0xE2},     {"acute", 0xB4},    {"aelig", 0xE6},
    {"agrave", 0xE0},    {"alefsym", 0x2135}, {"alpha", 0x3B1},   {"amp", 0x26},
    {"and", 0x2227},     {"ang", 0x2220},     {"apos", 0x27},     {"aring", 0xE5},
    {"ast", 0x2A},       {"asymp", 0x2248},   {"atilde", 0xE3},   {"auml", 0xE4},
    {"bdquo", 0x201E},   {"beta", 0x3B2},     {"brvbar", 0xA6},   {"bsol", 0x5C},
    {"bull", 0x2022},    {"cap", 0x2229},     {"ccedil", 0xE7},   {"cedil", 0xB8},
    {"cent", 0xA2},      {"check", 0x2713},   {"chi", 0x3C7},     {"circ", 0x2C6},
    {"clubs", 0x2663},   {"colon", 0x3A},     {"comma", 0x2C},    {"commat", 0x40},
    {"cong", 0x2245},    {"copy", 0xA9},      {"crarr", 0x21B5},  {"cross", 0x2717},
    {"cup", 0x222A},     {"curren", 0xA4},    {"dArr", 0x21D3},   {"dagger", 0x2020},
    {"darr", 0x2193},    {"deg", 0xB0},       {"delta", 0x3B4},   {"diams", 0x2666},
    {"divide", 0xF7},    {"dollar", 0x24},    {"eacute", 0xE9},   {"ecirc", 0xEA},
    {"egrave", 0xE8},    {"empty", 0x2205},   {"emsp", 0x2003},   {"ensp", 0x2002},
    {"epsilon", 0x3B5},  {"equals", 0x3D},    {"equiv", 0x2261},  {"eta", 0x3B7},
    {"eth", 0xF0},       {"euml", 0xEB},      {"euro", 0x20AC},   {"excl", 0x21},
    {"exist", 0x2203},   {"fnof", 0x192},     {"forall", 0x2200}, {"frac12", 0xBD},
    {"frac14", 0xBC},    {"frac34", 0xBE},    {"frasl", 0x2044},  {"gamma", 0x3B3},
    {"ge", 0x2265},      {"geq", 0x2265},     {"grave", 0x60},    {"gt", 0x3E},
    {"hArr", 0x21D4},    {"harr", 0x2194},    {"hearts", 0x2665}, {"hellip", 0x2026},
    {"iacute", 0xED},    {"icirc", 0xEE},     {"iexcl", 0xA1},    {"igrave", 0xEC},
    {"image", 0x2111},   {"infin", 0x221E},   {"int", 0x222B},    {"iota", 0x3B9},
    {"iquest", 0xBF},    {"isin", 0x2208},    {"iuml", 0xEF},     {"kappa", 0x3BA},
    {"lArr", 0x21D0},    {"lambda", 0x3BB},   {"lang", 0x27E8},   {"laquo", 0xAB},
    {"larr", 0x2190},    {"lbrace", 0x7B},    {"lbrack", 0x5B},   {"lceil", 0x2308},
    {"lcub", 0x7B},      {"ldquo", 0x201C},   {"le", 0x2264},     {"leq", 0x2264},
    {"lfloor", 0x230A},  {"lowast", 0x2217},  {"lowbar", 0x5F},   {"loz", 0x25CA},
    {"lpar", 0x28},      {"lrm", 0x200E},     {"lsaquo", 0x2039}, {"lsqb", 0x5B},
    {"lsquo", 0x2018},   {"lt", 0x3C},        {"macr", 0xAF},     {"mdash", 0x2014},
    {"micro", 0xB5},     {"middot", 0xB7},    {"minus", 0x2212},  {"mu", 0x3BC},
    {"nabla", 0x2207},   {"nbsp", 0xA0},      {"ndash", 0x2013},  {"ne", 0x2260},
    {"ni", 0x220B},      {"not", 0xAC},       {"notin", 0x2209},  {"nsub", 0x2284},
    {"ntilde", 0xF1},    {"nu", 0x3BD},       {"num", 0x23},      {"oacute", 0xF3},
    {"ocirc", 0xF4},     {"oelig", 0x153},    {"ograve", 0xF2},   {"oline", 0x203E},
    {"omega", 0x3C9},    {"omicron", 0x3BF},  {"oplus", 0x2295},  {"or", 0x2228},
    {"ordf", 0xAA},      {"ordm", 0xBA},      {"oslash", 0xF8},   {"otilde", 0xF5},
    {"otimes", 0x2297},  {"ouml", 0xF6},      {"para", 0xB6},     {"part", 0x2202},
    {"percnt", 0x25},    {"period", 0x2E},    {"permil", 0x2030}, {"perp", 0x22A5},
    {"phi", 0x3C6},      {"pi", 0x3C0},       {"piv", 0x3D6},     {"plus", 0x2B},
    {"plusmn", 0xB1},    {"pound", 0xA3},     {"prime", 0x2032},  {"prod", 0x220F},
    {"prop", 0x221D},    {"psi", 0x3C8},      {"quest", 0x3F},    {"quot", 0x22},
    {"rArr", 0x21D2},    {"radic", 0x221A},   {"rang", 0x27E9},   {"raquo", 0xBB},
    {"rarr", 0x2192},    {"rbrace", 0x7D},    {"rbrack", 0x5D},   {"rceil", 0x2309},
    {"rcub", 0x7D},      {"rdquo", 0x201D},   {"real", 0x211C},   {"reg", 0xAE},
    {"rfloor", 0x230B},  {"rho", 0x3C1},      {"rlm", 0x200F},    {"rpar", 0x29},
    {"rsaquo", 0x203A},  {"rsqb", 0x5D},      {"rsquo", 0x2019},  {"sbquo", 0x201A},
    {"scaron", 0x161},   {"sdot", 0x22C5},    {"sect", 0xA7},     {"semi", 0x3B},
    {"shy", 0xAD},       {"sigma", 0x3C3},    {"sigmaf", 0x3C2},  {"sim", 0x223C},
    {"sol", 0x2F},       {"spades", 0x2660},  {"star", 0x2606},   {"starf", 0x2605},
    {"sub", 0x2282},     {"sube", 0x2286},    {"sum", 0x2211},    {"sup", 0x2283},
    {"sup1", 0xB9},      {"sup2", 0xB2},      {"sup3", 0xB3},     {"supe", 0x2287},
    {"szlig", 0xDF},     {"tau", 0x3C4},      {"there4", 0x2234}, {"theta", 0x3B8},
    {"thetasym", 0x3D1}, {"thinsp", 0x2009},  {"thorn", 0xFE},    {"tilde", 0x2DC},
    {"times", 0xD7},     {"trade", 0x2122},   {"uArr", 0x21D1},   {"uacute", 0xFA},
    {"uarr", 0x2191},    {"ucirc", 0xFB},     {"ugrave", 0xF9},   {"uml", 0xA8},
    {"upsih", 0x3D2},    {"upsilon", 0x3C5},  {"uuml", 0xFC},     {"verbar", 0x7C},
    {"vert", 0x7C},      {"weierp", 0x2118},  {"xi", 0x3BE},      {"yacute", 0xFD},
    {"yen", 0xA5},       {"yuml", 0xFF},      {"zeta", 0x3B6},    {"zwj", 0x200D},
    {"zwnj", 0x200C},
}};
static_assert(std::ranges::is_sorted(kEntities, {}, &Entity::name));

// Windows-1252's 0x80–0x9F; the five holes keep their C1 code point, as browsers do.
constexpr std::array<std::uint16_t, 32> kHigh{
    0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
    0x2039, 0x0152, 0x008D, 0x017D, 0x008F, 0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
    0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178};

void append_utf8(std::string& out, unsigned cp) {
    if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
        cp = 0xFFFD;
    }
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

// A character reference's character: 0x80–0x9F mean Windows-1252 (WHATWG), a fixed-width or
// no-break space is a space, a soft hyphen nothing.
void append_reference(std::string& out, unsigned code) {
    if (code >= 0x80 && code < 0xA0) {
        append_utf8(out, kHigh.at(code - 0x80U));
    } else if (code == 0xA0 || code == 0x2002 || code == 0x2003 || code == 0x2009) {
        out.push_back(' ');
    } else if (code != 0xAD) {
        append_utf8(out, code);
    }
}

// The characters browsers read from their name also without its `;`: Latin-1's, and `& < > "`.
bool ends_itself(unsigned code) {
    return (code >= 0xA0 && code <= 0xFF) || code == '&' || code == '<' || code == '>' ||
           code == '"';
}

class Builder {
public:
    explicit Builder(std::string_view html) : html_(html) {
        root_ = std::make_unique<Node>();
        root_->tag = "#document";
        stack_.push_back(root_.get());
    }

    std::unique_ptr<Node> run() {
        while (pos_ < html_.size()) {
            next();
        }
        return std::move(root_);
    }

private:
    void next() {
        if (html_[pos_] == '<') {
            tag();
        } else {
            text();
        }
    }

    Node* top() { return stack_.back(); }

    void add_text(std::string s) {
        if (s.empty()) {
            return;
        }
        auto& kids = top()->children;
        if (!kids.empty() && kids.back()->is_text()) {
            kids.back()->text += s;
            return;
        }
        auto n = std::make_unique<Node>();
        n->text = std::move(s);
        n->parent = top();
        kids.push_back(std::move(n));
    }

    void text() {
        const auto end = html_.find('<', pos_);
        const auto stop = end == std::string_view::npos ? html_.size() : end;
        add_text(decode_entities(html_.substr(pos_, stop - pos_)));
        pos_ = stop;
    }

    void skip_past(std::string_view token) {
        const auto at = html_.find(token, pos_);
        pos_ = at == std::string_view::npos ? html_.size() : at + token.size();
    }

    // A comment, from its `<!--`: `<!-->` is a whole one, and `--!>` ends one too.
    void skip_comment() {
        for (auto at = html_.find("--", pos_ + 2); at != std::string_view::npos;
             at = html_.find("--", at + 1)) {
            const auto after = html_.substr(at + 2, 2);
            // The opening `--` may be the closing one only in `<!-->`.
            if (after.starts_with('>') || (after == "!>" && at >= pos_ + 4)) {
                pos_ = at + (after.starts_with('>') ? 3UZ : 4UZ);
                return;
            }
        }
        pos_ = html_.size();
    }

    std::string name() {
        const auto start = pos_;
        while (pos_ < html_.size() && (is_alnum(html_[pos_]) || html_[pos_] == '-' ||
                                       html_[pos_] == ':' || html_[pos_] == '_')) {
            ++pos_;
        }
        return lower(html_.substr(start, pos_ - start));
    }

    void tag() {
        if (html_.substr(pos_).starts_with("<!--")) {
            skip_comment();
            return;
        }
        if (pos_ + 1 < html_.size() && (html_[pos_ + 1] == '!' || html_[pos_ + 1] == '?')) {
            skip_past(">");
            return;
        }
        if (pos_ + 1 < html_.size() && html_[pos_ + 1] == '/') {
            pos_ += 2;
            const auto n = name();
            skip_past(">");
            close(n);
            return;
        }
        if (pos_ + 1 >= html_.size() ||
            std::isalpha(static_cast<unsigned char>(html_[pos_ + 1])) == 0) {
            add_text("<");
            ++pos_;
            return;
        }
        ++pos_;
        auto node = std::make_unique<Node>();
        node->tag = name();
        bool self_closing = false;
        while (pos_ < html_.size()) {
            while (pos_ < html_.size() && is_space(html_[pos_])) {
                ++pos_;
            }
            if (pos_ >= html_.size()) {
                break;
            }
            if (html_[pos_] == '>') {
                ++pos_;
                break;
            }
            if (html_[pos_] == '/') {
                self_closing = true;
                ++pos_;
                continue;
            }
            const auto start = pos_;
            while (pos_ < html_.size() && !is_space(html_[pos_]) && html_[pos_] != '=' &&
                   html_[pos_] != '>' && html_[pos_] != '/') {
                ++pos_;
            }
            auto key = lower(html_.substr(start, pos_ - start));
            if (key.empty()) {
                ++pos_; // a stray character: skip it
                continue;
            }
            std::string value;
            while (pos_ < html_.size() && is_space(html_[pos_])) {
                ++pos_;
            }
            if (pos_ < html_.size() && html_[pos_] == '=') {
                ++pos_;
                while (pos_ < html_.size() && is_space(html_[pos_])) {
                    ++pos_;
                }
                if (pos_ < html_.size() && (html_[pos_] == '"' || html_[pos_] == '\'')) {
                    const char q = html_[pos_++];
                    const auto end = html_.find(q, pos_);
                    const auto stop = end == std::string_view::npos ? html_.size() : end;
                    value = decode_entities(html_.substr(pos_, stop - pos_));
                    pos_ = std::min(html_.size(), stop + 1);
                } else {
                    const auto vs = pos_;
                    while (pos_ < html_.size() && !is_space(html_[pos_]) && html_[pos_] != '>') {
                        ++pos_;
                    }
                    value = decode_entities(html_.substr(vs, pos_ - vs));
                }
            }
            self_closing = false;
            node->attrs.emplace_back(std::move(key), std::move(value));
        }
        open(std::move(node), self_closing);
    }

    void implicit_close(std::string_view tag) {
        const auto close_upto = [this](std::initializer_list<std::string_view> targets,
                                       std::initializer_list<std::string_view> barriers) {
            for (auto i = stack_.size(); i-- > 1;) {
                const auto& t = stack_[i]->tag;
                if (std::ranges::find(barriers, t) != barriers.end()) {
                    return;
                }
                if (std::ranges::find(targets, t) != targets.end()) {
                    stack_.resize(i);
                    return;
                }
            }
        };
        if (in(tag, kBlock) && top()->tag == "p") {
            stack_.pop_back();
        }
        if (tag == "a") { // links do not nest: one left open ends here, within its own block
            for (auto i = stack_.size() - 1; i > 0; --i) {
                const auto& around = stack_[i]->tag;
                if (around == "a") {
                    stack_.resize(i);
                }
                if (around == "a" || in(around, kBlock)) {
                    break;
                }
            }
        }
        if (tag == "li") {
            close_upto({"li"}, {"ul", "ol", "table"});
        } else if (tag == "dt" || tag == "dd") {
            close_upto({"dt", "dd"}, {"dl", "table"});
        } else if (tag == "tr") {
            close_upto({"tr"}, {"table", "tbody", "thead", "tfoot"});
        } else if (tag == "td" || tag == "th") {
            close_upto({"td", "th"}, {"tr", "table"});
        } else if (tag == "tbody" || tag == "thead" || tag == "tfoot") {
            close_upto({"tbody", "thead", "tfoot"}, {"table"});
        } else if (tag == "option") {
            close_upto({"option"}, {"select"});
        }
    }

    void open(std::unique_ptr<Node> node, bool self_closing) {
        implicit_close(node->tag);
        node->parent = top();
        Node* raw = node.get();
        top()->children.push_back(std::move(node));
        const auto& tag = raw->tag;
        if (in(tag, kRaw)) {
            const auto end = find_close(tag);
            const auto content = html_.substr(pos_, end - pos_);
            if (tag == "title" || tag == "textarea" || tag == "xmp") {
                auto t = std::make_unique<Node>();
                t->text = tag == "xmp" ? std::string(content) : decode_entities(content);
                t->parent = raw;
                raw->children.push_back(std::move(t));
            }
            pos_ = end;
            if (pos_ < html_.size()) {
                skip_past(">");
            }
            return;
        }
        if (tag == "template") {
            skip_template();
            return;
        }
        if (self_closing || in(tag, kVoid) || stack_.size() >= kMaxDepth) {
            return;
        }
        stack_.push_back(raw);
    }

    // A template is inert: its content is parsed like any other, so that only real tags nest or
    // end it, into a tree of its own that is dropped.
    void skip_template() {
        if (templates_++ > 0) {
            return; // nested: the loop below is already running
        }
        Node inert;
        auto outer = std::exchange(stack_, {&inert});
        while (pos_ < html_.size() && templates_ > 0) {
            next();
        }
        templates_ = 0;
        stack_ = std::move(outer);
    }

    // `</script>` closes it; `</scripture>` or `</script-x>` inside a string does not: only a
    // space, a slash or `>` ends the name.
    [[nodiscard]] bool names_tag(std::size_t at, std::string_view tag) const {
        const auto after = at + tag.size();
        return ieq_prefix(html_, at, tag) && (after >= html_.size() || is_space(html_[after]) ||
                                              html_[after] == '/' || html_[after] == '>');
    }

    [[nodiscard]] std::size_t find_close(std::string_view tag) const {
        for (auto at = html_.find("</", pos_); at != std::string_view::npos;
             at = html_.find("</", at + 2)) {
            if (names_tag(at + 2, tag)) {
                return at;
            }
        }
        return html_.size();
    }

    void close(std::string_view tag) {
        if (tag == "template") {
            templates_ -= templates_ > 0 ? 1 : 0;
            return;
        }
        if (tag == "body" || tag == "html") {
            return; // what comes after them is still the page
        }
        // An end tag does not reach out of its table, nor out of its cell but for the table's
        // parts.
        const bool part = in(tag, kTableParts);
        for (auto i = stack_.size(); i-- > 1;) {
            const auto& around = stack_[i]->tag;
            if (around == tag) {
                stack_.resize(i);
                return;
            }
            if (around == "table" || (!part && in(around, kTableParts))) {
                break;
            }
        }
        if (tag == "br" || tag == "p") { // a stray one still breaks the line
            auto node = std::make_unique<Node>();
            node->tag = tag;
            open(std::move(node), true);
        }
    }

    std::string_view html_;
    std::size_t pos_ = 0;
    std::unique_ptr<Node> root_;
    std::vector<Node*> stack_;
    std::size_t templates_ = 0; // open templates around pos_
};

void collect(const Node& n, std::string_view tag, std::vector<const Node*>& out) {
    for (const auto& c : n.children) {
        if (!c->is_text()) {
            if (tag.empty() || c->tag == tag) {
                out.push_back(c.get());
            }
            collect(*c, tag, out);
        }
    }
}

void raw_text(const Node& n, std::string& out) {
    if (n.is_text()) {
        out += n.text;
        return;
    }
    if (n.tag == "br") {
        out += '\n';
    }
    for (const auto& c : n.children) {
        raw_text(*c, out);
    }
}

std::string collapse(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    bool space = false;
    for (const char c : s) {
        if (is_space(c)) {
            space = true;
            continue;
        }
        if (space && !out.empty()) {
            out.push_back(' ');
        }
        space = false;
        out.push_back(c);
    }
    return out;
}

// The longest run of backticks in s: a code delimiter must be longer.
std::size_t backtick_run(std::string_view s) {
    std::size_t best = 0;
    std::size_t run = 0;
    for (const char c : s) {
        run = c == '`' ? run + 1 : 0;
        best = std::max(best, run);
    }
    return best;
}

// A <header> inside <article> or <main> is that content's own header (its headline, byline,
// lede), not the site banner.
bool content_header(const Node& n) {
    if (n.tag != "header") {
        return false;
    }
    for (const Node* at = n.parent; at != nullptr; at = at->parent) {
        if (at->tag == "article" || at->tag == "main") {
            return true;
        }
    }
    return false;
}

// Bootstrap's and GitHub's `d-none`, unless another class shows it at some width (`d-md-block`).
bool hidden_by_class(const Node& n) {
    const auto cls = n.attr("class");
    if (cls.find("d-none") == std::string_view::npos || !n.has_class("d-none")) {
        return false;
    }
    return cls.find("-block") == std::string_view::npos &&
           cls.find("-flex") == std::string_view::npos &&
           cls.find("-inline") == std::string_view::npos &&
           cls.find("-table") == std::string_view::npos;
}

// Not laid out at all: it takes no space, not even a table column.
bool not_rendered(const Node& n) {
    const auto style = lower(n.attr("style"));
    return n.has_attr("hidden") || style.find("display:none") != std::string::npos ||
           style.find("display: none") != std::string::npos || hidden_by_class(n);
}

// Never shown, or page chrome by its tag alone: dropped inside lists, tables and code too, where a
// class name says nothing (a highlighter's token, a menu-like list that is the content).
bool unseen(const Node& n) {
    return !n.is_text() && ((in(n.tag, kDrop) && !content_header(n)) ||
                            n.attr("aria-hidden") == "true" || not_rendered(n));
}

// A class name or id that is a boilerplate word, whole or as its first part: `sidebar`,
// `share-buttons`, `cookie_banner`; never a later part (`has-sidebar`, a layout class on the page
// around the content, or `no-ads`).
bool boilerplate_word(std::string_view name) {
    const auto low = lower(name);
    const auto first = std::string_view(low).substr(0, low.find_first_of("-_"));
    return in(first, kBoilerplate) || in(std::string_view(low), kBoilerplate);
}

bool boilerplate_name(const Node& n) {
    for (auto c = n.attr("class"); !c.empty();) {
        const auto sp = c.find_first_of(" \t\n\r\f");
        if (boilerplate_word(c.substr(0, sp))) {
            return true;
        }
        if (sp == std::string_view::npos) {
            break;
        }
        c.remove_prefix(sp + 1);
    }
    return boilerplate_word(n.attr("id"));
}

// Page chrome by its markup. What holds the page's main content (a page inside one <form>, a body
// with a `sidebar` class) is never chrome by its tag or name, only when it is not shown at all.
bool chrome_by_markup(const Node& n) {
    if (n.attr("aria-hidden") == "true" || not_rendered(n)) {
        return true;
    }
    if (n.facts.holds_main || n.tag == "body" || n.tag == "html") {
        return false;
    }
    if (in(n.tag, kDrop) && !content_header(n)) {
        return true;
    }
    const auto role = n.attr("role");
    return role == "navigation" || role == "banner" || role == "contentinfo" ||
           role == "complementary" || boilerplate_name(n);
}

// After measure(): chrome by markup.
bool boilerplate(const Node& n) {
    return n.facts.chrome;
}

// After measure(): n or any ancestor is chrome, so a candidate inside it is never the content.
bool pruned(const Node& n) {
    return n.facts.pruned;
}

std::size_t content_length(const Node& n) {
    return n.facts.text;
}

std::size_t link_length(const Node& n) {
    return n.facts.links;
}

std::size_t collapsed_size(std::string_view s) {
    std::size_t n = 0;
    bool space = false;
    for (const char c : s) {
        if (is_space(c)) {
            space = true;
            continue;
        }
        n += space && n > 0 ? 2 : 1;
        space = false;
    }
    return n;
}

bool is_link(const Node& n) {
    return n.tag == "a" && n.has_attr("href");
}

bool content_root(const Node& n) {
    return n.tag == "main" || n.attr("role") == "main";
}

void each_element(Node& n, const std::function<void(Node&)>& f) {
    for (auto& c : n.children) {
        if (!c->is_text()) {
            f(*c);
            each_element(*c, f);
        }
    }
}

// The text bytes below every node, hidden or not (measure() replaces them with what it finds).
std::size_t weigh(Node& n) {
    n.facts.text = collapsed_size(n.text);
    for (auto& c : n.children) {
        n.facts.text += weigh(*c);
    }
    return n.facts.text;
}

// Marks the ancestors of the page's main content: of <main> (or role=main) when there is one, else
// of every <article>, else of what is in a <form> that holds most of the page (ASP.NET wraps every
// page in one).
void mark_content(Node& root) {
    std::vector<Node*> mains;
    std::vector<Node*> articles;
    std::vector<Node*> forms;
    const auto all = weigh(root);
    each_element(root, [&](Node& n) {
        if (content_root(n)) {
            mains.push_back(&n);
        } else if (n.tag == "article") {
            articles.push_back(&n);
        } else if (n.tag == "form" && n.facts.text > all / 2 && !n.children.empty()) {
            forms.push_back(n.children.front().get());
        }
    });
    for (Node* n : !mains.empty() ? mains : !articles.empty() ? articles : forms) {
        for (Node* p = n->parent; p != nullptr && !p->facts.holds_main; p = p->parent) {
            p->facts.holds_main = true;
        }
    }
}

void append_kept(const Node& n, bool (*dropped)(const Node&), std::string& out) {
    if (n.is_text()) {
        out += n.text;
        return;
    }
    out += n.tag == "br" ? "\n" : "";
    for (const auto& c : n.children) {
        if (!dropped(*c)) {
            append_kept(*c, dropped, out);
        }
    }
}

// The text of n without the parts `dropped` names.
std::string kept_text(const Node& n, bool (*dropped)(const Node&)) {
    std::string out;
    append_kept(n, dropped, out);
    return out;
}

// A <code> that holds several lines and is all its block shows: a code block some highlighters
// write without <pre>. Within a sentence, a cell or an item a line break in it is only a wrap.
bool code_sample(const Node& n) {
    if (n.tag != "code" || n.parent == nullptr ||
        (n.parent->tag != "div" && n.parent->tag != "figure" && n.parent->tag != "section")) {
        return false;
    }
    const bool alone = std::ranges::all_of(n.parent->children, [&n](const auto& c) {
        return c.get() == &n || (c->is_text() && collapsed_size(c->text) == 0);
    });
    if (!alone) {
        return false;
    }
    const auto text = kept_text(n, unseen);
    const auto first = text.find_first_not_of(" \t\r\n");
    const auto last = text.find_last_not_of(" \t\r\n");
    return first != std::string::npos && text.find('\n', first) < last;
}

// One pass over the tree: chrome, pruned, text and link lengths for every node. Every later
// question (densest, largest, the 30 % rule) reads these instead of walking a subtree again.
void measure(Node& n, bool inside_chrome) {
    if (n.is_text()) {
        n.facts.pruned = inside_chrome;
        n.facts.text = collapsed_size(n.text);
        n.facts.commas = static_cast<std::size_t>(std::ranges::count(n.text, ','));
        return;
    }
    n.facts.chrome = n.parent != nullptr && chrome_by_markup(n);
    n.facts.pruned = inside_chrome || n.facts.chrome;
    n.facts.sample = code_sample(n);
    std::size_t text = 0;
    std::size_t links = 0;
    for (auto& c : n.children) {
        measure(*c, n.facts.pruned);
        if (c->facts.chrome) {
            continue;
        }
        const auto& f = c->facts;
        n.facts.holds_block = n.facts.holds_block || f.holds_block || f.sample ||
                              (!c->is_text() && in(c->tag, kBlock));
        n.facts.holds_code =
            n.facts.holds_code || f.holds_code || c->tag == "table" || c->tag == "pre" || f.sample;
        text += c->facts.text;
        n.facts.commas += c->facts.commas;
        links += is_link(*c) ? c->facts.text : c->facts.links;
    }
    n.facts.text = n.facts.chrome ? 0 : text;
    n.facts.links = n.facts.chrome ? 0 : links;
}

// Readability-style: paragraphs vote for their parent (full) and grandparent (half).
const Node* densest(const Node& root) {
    // Insertion order breaks ties; the index keeps each vote O(1) on pages with many containers.
    std::vector<std::pair<const Node*, double>> scores;
    std::unordered_map<const Node*, std::size_t> index;
    auto add = [&scores, &index](const Node* n, double s) {
        const auto [it, fresh] = index.try_emplace(n, scores.size());
        if (fresh) {
            scores.emplace_back(n, s);
        } else {
            scores[it->second].second += s;
        }
    };
    for (const auto* tag : {"p", "pre", "td", "li"}) {
        for (const auto* p : find_all(root, tag)) {
            if (p->parent == nullptr || pruned(*p)) {
                continue;
            }
            const auto size = content_length(*p); // measured: nested items are not read per level
            if (size < 25) {
                continue;
            }
            const double s = 1.0 + static_cast<double>(p->facts.commas) +
                             std::min(3.0, static_cast<double>(size) / 100.0);
            add(p->parent, s);
            if (p->parent->parent != nullptr) {
                add(p->parent->parent, s / 2);
            }
        }
    }
    const Node* best = nullptr;
    double best_score = 0;
    for (const auto& [n, s] : scores) {
        if (pruned(*n)) {
            continue;
        }
        const auto len = static_cast<double>(content_length(*n));
        const double link_density = len > 0 ? static_cast<double>(link_length(*n)) / len : 1.0;
        const double score = s * (1.0 - link_density);
        if (score > best_score) {
            best_score = score;
            best = n;
        }
    }
    return best;
}

const Node* first_or_largest(const Node& root, std::string_view tag) {
    const Node* best = nullptr;
    std::size_t best_len = 0;
    for (const auto* n : find_all(root, tag)) {
        if (pruned(*n)) {
            continue;
        }
        const auto len = content_length(*n);
        if (len > best_len) {
            best_len = len;
            best = n;
        }
    }
    return best;
}

// The text of a code sample as shown: no copy button, no hidden line-number gutter.
std::string code_text(const Node& n) {
    return kept_text(n, unseen);
}

// The number an attribute holds, else `otherwise`.
template <typename T>
T number(const Node& n, std::string_view name, T otherwise) {
    const auto text = n.attr(name);
    (void)std::from_chars(text.data(), text.data() + text.size(), otherwise); // unchanged on error
    return otherwise;
}

// Shown on lines of its own. An <a> that leads nowhere marks a place, often without an end tag:
// what comes after it is no part of a line.
bool stands_alone(const Node& n) {
    return !n.is_text() &&
           (in(n.tag, kBlock) || n.facts.sample ||
            (n.facts.holds_block && (!in(n.tag, kInline) || (n.tag == "a" && !is_link(n)))));
}

// The mark a heading's link to itself shows on hover; any other text may be a footnote's.
constexpr std::array<std::string_view, 4> kAnchorMarks{"#", "\u00B6", "\u00A7", "\U0001F517"};

// Zero-width spaces and marks are no text.
std::string without_zero_width(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto three = text.substr(i, 3);
        if (three == "\u200B" || three == "\uFEFF") {
            i += 2;
        } else {
            out.push_back(text[i]);
        }
    }
    return out;
}

class Markdown {
public:
    // `page` is where the page is, `base` what its relative links count from (<base href>).
    Markdown(std::string_view page, std::string base)
        : base_(std::move(base)), page_(page.substr(0, page.find('#'))) {
        const auto host = page_.find("://");
        if (host != std::string::npos) {
            origin_ = page_.substr(0, page_.find_first_of("/?", host + 3));
        }
    }

    std::string blocks(const Node& n, std::string_view sep = "\n\n") {
        std::vector<std::string> parts;
        std::string run;
        auto flush = [&] {
            auto p = tidy(run);
            if (!p.empty()) {
                parts.push_back(std::move(p));
            }
            run.clear();
        };
        for (const auto& c : n.children) {
            if (!c->is_text() && boilerplate(*c)) {
                continue;
            }
            if (stands_alone(*c)) {
                flush();
                auto b = block(*c);
                if (!b.empty()) {
                    parts.push_back(std::move(b));
                }
            } else {
                run += inline_text(*c);
            }
        }
        flush();
        std::string out;
        for (const auto& p : parts) {
            if (!out.empty()) {
                out += sep;
            }
            out += p;
        }
        return out;
    }

private:
    // Trims every line and drops blank-only content.
    static std::string tidy(std::string_view s) {
        std::string out;
        std::size_t i = 0;
        while (i <= s.size()) {
            const auto nl = s.find('\n', i);
            const auto end = nl == std::string_view::npos ? s.size() : nl;
            auto line = collapse(s.substr(i, end - i));
            if (!line.empty()) {
                if (!out.empty()) {
                    out += '\n';
                }
                out += line;
            }
            if (nl == std::string_view::npos) {
                break;
            }
            i = nl + 1;
        }
        return out;
    }

    // The link as it is written: a path when it stays on the page's host. Empty for one that leads
    // nowhere: within the page, a script, a form's worth of query.
    [[nodiscard]] std::string href(std::string_view raw) const {
        raw = trim(raw);
        // Its start as a browser reads it: a tab or a line end in the middle is not there.
        std::string start;
        for (std::size_t i = 0; i < raw.size() && start.size() < 11; ++i) {
            if (raw[i] != '\t' && raw[i] != '\n' && raw[i] != '\r') {
                start += raw[i];
            }
        }
        start = lower(start);
        if (start.empty() || start.front() == '#' || start == "javascript:" ||
            start.starts_with("data:")) {
            return {};
        }
        auto url = resolve_url(base_, raw).value_or(std::string(raw));
        if (const auto fragment = url.find('#');
            fragment != std::string::npos && std::string_view(url).substr(0, fragment) == page_) {
            return {};
        }
        if (!origin_.empty() && url.starts_with(origin_)) {
            const auto path = std::string_view(url).substr(origin_.size());
            // `//x`, and to a browser `/\x`, is the host x.
            if (path.starts_with('/') && !path.starts_with("//") && !path.starts_with("/\\")) {
                url.erase(0, origin_.size());
            }
        }
        return url;
    }

    // The link once: later ones to the same place are their text.
    std::string link(const std::string& text, std::string_view raw) {
        const auto url = href(raw);
        if (url.empty() || url.size() > kMaxLink || !linked_.insert(url).second) {
            return text;
        }
        return url == text ? url : std::format("[{}]({})", text, url);
    }

    static bool in_link(const Node& n) {
        for (const auto* p = n.parent; p != nullptr && !in(p->tag, kBlock); p = p->parent) {
            if (p->tag == "a") {
                return true;
            }
        }
        return false;
    }

    // A picture by its alternative text: a badge or an avatar in a link is that link's text.
    [[nodiscard]] std::string picture(const Node& n) const {
        const auto alt = collapse(n.attr("alt"));
        if (alt.empty() || in_link(n)) {
            return alt;
        }
        const auto src = href(n.attr("src"));
        return src.empty() || src.size() > kMaxPictureUrl ? std::format("[picture: {}]", alt)
                                                          : std::format("![{}]({})", alt, src);
    }

    // `marked` with a space where `inner`, what it was made of, has one at its ends: the marks
    // stand around the words alone (`<b>Note: </b>text`).
    static std::string spaced(std::string_view inner, std::string_view marked) {
        return std::format("{}{}{}",
                           is_space(inner.front()) ? " " : "",
                           marked,
                           is_space(inner.back()) ? " " : "");
    }

    std::string inline_text(const Node& n) {
        if (n.is_text()) {
            const auto text = without_zero_width(n.text);
            std::string out;
            if (!text.empty() && is_space(text.front())) {
                out += ' ';
            }
            out += collapse(text);
            if (!text.empty() && is_space(text.back()) && !out.ends_with(' ')) {
                out += ' ';
            }
            return out;
        }
        if (boilerplate(n)) {
            return {};
        }
        if (in(n.tag, kBlock) && n.tag != "pre") {
            return "\n" + block(n) + "\n";
        }
        if (n.tag == "br") {
            return "\n";
        }
        if (n.tag == "img") {
            return n.has_class("avatar") ? std::string() : picture(n); // its owner's name is by it
        }
        if (n.tag == "code" || n.tag == "pre" || n.tag == "kbd" || n.tag == "samp" ||
            n.tag == "tt") {
            // A delimiter longer than any backtick run inside, padded when the code touches one.
            const auto raw = code_text(n);
            const auto code = collapse(raw);
            if (code.empty()) {
                return raw.empty() ? raw : " ";
            }
            const std::string ticks(backtick_run(code) + 1, '`');
            const auto pad = code.starts_with('`') || code.ends_with('`') ? " " : "";
            return spaced(raw, std::format("{}{}{}{}{}", ticks, pad, code, pad, ticks));
        }
        // Marks do not nest: bold within bold is bold, a link within a link its text. So a text is
        // looked at once per kind of mark, not once per level.
        const bool bold = n.tag == "strong" || n.tag == "b";
        const bool italic = n.tag == "em" || n.tag == "i";
        int* const open = is_link(n) ? &links_open_
                          : bold     ? &bold_open_
                          : italic   ? &italic_open_
                                     : nullptr;
        if (open != nullptr) {
            ++*open;
        }
        std::string inner;
        for (const auto& c : n.children) {
            inner += inline_text(*c);
        }
        if (open != nullptr) {
            --*open;
        }
        constexpr std::size_t kPower = 16; // a longer <sup> is no number
        if (n.tag == "sup" && inner.size() < kPower) {
            const auto power = trim(inner);
            const bool number = !power.empty() &&
                                power.find_first_not_of("0123456789+-n") == std::string_view::npos;
            return (number ? "^" : "") + inner; // 10^6 is not 106
        }
        if (open == nullptr || *open > 0) {
            return inner;
        }
        const auto trimmed = collapse(inner);
        if (is_link(n)) {
            const auto raw = n.attr("href");
            if (trimmed.empty() || (in(trimmed, kAnchorMarks) && raw.starts_with('#'))) {
                return {};
            }
            const auto shown = link(trimmed, raw);
            return shown == trimmed ? inner : spaced(inner, shown);
        }
        if (trimmed.empty()) {
            return inner;
        }
        return spaced(inner, std::format("{0}{1}{0}", bold ? "**" : "*", trimmed));
    }

    // `text` with `indent` before each of its lines but the first.
    static void append_indented(std::string& out, std::string_view text, std::string_view indent) {
        for (auto nl = text.find('\n'); !indent.empty() && nl != std::string_view::npos;
             nl = text.find('\n')) {
            out += text.substr(0, nl + 1);
            out += indent;
            text.remove_prefix(nl + 1);
        }
        out += text;
    }

    struct List {
        bool ordered = false;
        std::int64_t next = 1; // the next item's number
        std::size_t width = 0; // of the last item's marker
        std::string out{};
    };

    // The items below n, those in a wrapper (a <div>, a page's own element) included. Anything else
    // there, as a list written beside its item, goes below the item before it.
    void items(const Node& n, List& list) {
        for (const auto& c : n.children) {
            if (unseen(*c)) {
                continue;
            }
            std::string marker;
            std::string body;
            if (c->tag == "li") {
                body = blocks(*c, "\n");
                if (body.empty()) {
                    continue;
                }
                list.next = c->has_attr("value") ? number(*c, "value", 0) : list.next;
                marker = list.ordered ? std::format("{}. ", list.next++) : "- ";
                list.width = indents_ > kMaxIndents ? 0 : marker.size();
            } else if (c->tag != "ul" && c->tag != "ol" &&
                       std::ranges::any_of(c->children,
                                           [](const auto& k) { return k->tag == "li"; })) {
                items(*c, list);
                continue;
            } else {
                body = stands_alone(*c) ? block(*c) : tidy(inline_text(*c));
                if (body.empty()) {
                    continue;
                }
                marker.assign(list.width, ' ');
            }
            list.out += list.out.empty() ? "" : "\n";
            list.out += marker;
            append_indented(list.out, body, std::string(list.width, ' '));
        }
    }

    std::string list(const Node& n) {
        List all{.ordered = n.tag == "ol", .next = number(n, "start", 1)};
        ++indents_;
        items(n, all);
        --indents_;
        return std::move(all.out);
    }

    // GitHub's diff table: one line of code a row, the sign in a class name.
    static std::string diff(const std::vector<const Node*>& trs) {
        std::string out;
        for (const auto* tr : trs) {
            for (const auto& td : tr->children) {
                if (!td->has_class("blob-code") || unseen(*td)) {
                    continue;
                }
                std::string line;
                for (const auto& c : td->children) {
                    const auto text = code_text(*c);
                    // A line break in the cell's own text, and the indentation after it, is markup.
                    for (std::size_t at = 0; c->is_text() && at < text.size();) {
                        const auto nl = std::min(text.find('\n', at), text.size());
                        line.append(text, at, nl - at);
                        at = text.find_first_not_of(" \t\r\n", nl);
                    }
                    line += c->is_text() ? "" : text;
                }
                std::erase(line, '\n');
                out += td->has_class("blob-code-addition")   ? '+'
                       : td->has_class("blob-code-deletion") ? '-'
                                                             : ' ';
                out += line + "\n";
            }
        }
        return out.empty() ? out : std::format("```diff\n{}```", out);
    }

    // How many lines the longest code block that `n` shows has, 2 for more than one; 0 without one.
    // A table counts as 2: neither fits a row.
    static int code_lines(const Node& n) {
        if (unseen(n)) {
            return 0;
        }
        if (n.tag == "pre" || n.facts.sample) {
            const auto code = code_text(n);
            const auto end = code.find_last_not_of(" \t\r\n");
            return code.find('\n', code.find_first_not_of(" \t\r\n")) < end ? 2 : 1;
        }
        int most = n.tag == "table" ? 2 : 0;
        for (const auto& c : n.children) {
            most = most > 1 ? most : std::max(most, code_lines(*c));
        }
        return most;
    }

    std::string table(const Node& n) {
        std::vector<std::vector<std::string>> rows;
        std::vector<const Node*> trs;
        for (const auto& c : n.children) {
            if (c->tag == "tr" && !unseen(*c)) {
                trs.push_back(c.get());
            } else if ((c->tag == "thead" || c->tag == "tbody" || c->tag == "tfoot") &&
                       !unseen(*c)) {
                for (const auto& r : c->children) {
                    if (r->tag == "tr" && !unseen(*r)) {
                        trs.push_back(r.get());
                    }
                }
            }
        }
        if (auto code = diff(trs); !code.empty()) {
            return code;
        }
        if (n.facts.holds_code) {
            int lines = 0;
            bool headers = false;
            for (const auto* tr : trs) {
                lines = std::max(lines, code_lines(*tr));
                headers = headers || std::ranges::any_of(tr->children, [](const auto& c) {
                              return c->tag == "th" && !unseen(*c);
                          });
            }
            if (lines > 1 || (lines == 1 && !headers)) {
                return layout(trs);
            }
        }
        std::size_t width = 0;
        bool cut = false;
        // How many more rows the cell above reaches into, per column: its place there stays blank,
        // so the cells beside it stay under their headers.
        std::array<std::size_t, kMaxTableColumns> held{};
        for (const auto* tr : trs) {
            std::vector<std::string> cells;
            const auto skip_held = [&] {
                while (cells.size() < held.size() && held[cells.size()] > 0) {
                    --held[cells.size()];
                    cells.emplace_back();
                }
            };
            for (const auto& td : tr->children) {
                if ((td->tag != "td" && td->tag != "th") || not_rendered(*td)) {
                    continue;
                }
                skip_held();
                if (cells.size() >= kMaxTableColumns) {
                    cut = true; // the row is full: the rest is never rendered
                    break;
                }
                std::string cell;
                if (!unseen(*td)) { // else (aria-hidden) it is blank but keeps its column
                    for (const auto& k : td->children) {
                        cell += inline_text(*k);
                    }
                }
                cell = collapse(cell);
                std::string escaped;
                for (const char ch : cell) {
                    if (ch == '|') {
                        escaped += '\\';
                    }
                    escaped += ch;
                }
                const auto first = cells.size();
                cells.push_back(std::move(escaped));
                // colspan=N fills N columns, so the cells after it stay under their headers.
                cells.resize(
                    std::min(first + std::clamp(number(*td, "colspan", 1UZ), 1UZ, kMaxTableColumns),
                             kMaxTableColumns));
                const auto rows_down = number(*td, "rowspan", 1UZ); // 0: to the last one
                std::fill(held.begin() + static_cast<std::ptrdiff_t>(first),
                          held.begin() + static_cast<std::ptrdiff_t>(cells.size()),
                          rows_down == 0 ? trs.size() : rows_down - 1);
            }
            for (auto k = cells.size(); k < held.size(); ++k) {
                if (held[k] > 0) {
                    --held[k];
                    cells.resize(k + 1);
                }
            }
            if (!cells.empty()) {
                width = std::max(width, cells.size());
                rows.push_back(std::move(cells));
            }
        }
        std::erase_if(rows, [](const auto& row) {
            return std::ranges::all_of(row, [](const std::string& cell) { return cell.empty(); });
        });
        // A column nothing stands in is spacing.
        std::vector<bool> used(width);
        for (const auto& row : rows) {
            for (std::size_t k = 0; k < row.size(); ++k) {
                used[k] = used[k] || !row[k].empty();
            }
        }
        if (rows.empty()) {
            return {};
        }
        std::string out;
        for (std::size_t r = 0; r < rows.size(); ++r) {
            out += '|';
            for (std::size_t k = 0; k < width; ++k) { // a short row pads without allocating
                if (!used[k]) {
                    continue;
                }
                out += ' ';
                out += k < rows[r].size() ? rows[r][k] : std::string_view{};
                out += " |";
            }
            out += '\n';
            if (r == 0) {
                out += '|';
                for (std::size_t k = 0; k < width; ++k) {
                    out += used[k] ? " --- |" : "";
                }
                out += '\n';
            }
        }
        out.pop_back();
        if (cut) {
            out += std::format("\n[table cut at {} columns]", kMaxTableColumns);
        }
        return out;
    }

    // A table around other tables or code blocks places them on the page: its cells one after the
    // other, a gutter of line numbers left out.
    std::string layout(const std::vector<const Node*>& trs) {
        std::string out;
        for (const auto* tr : trs) {
            for (const auto& td : tr->children) {
                if (td->is_text() || unseen(*td) || td->has_class("linenos") ||
                    td->has_class("gutter") || td->has_class("rouge-gutter")) {
                    continue;
                }
                if (const auto cell = blocks(*td); !cell.empty()) {
                    out += out.empty() ? "" : "\n\n";
                    out += cell;
                }
            }
        }
        return out;
    }

    static std::string code_language(const Node& n) {
        const std::array<const Node*, 2> candidates{
            &n, n.children.empty() ? nullptr : n.children.front().get()};
        for (const Node* x : candidates) {
            if (x == nullptr) {
                continue;
            }
            const auto cls = x->attr("class");
            for (const std::string_view prefix : {"language-", "lang-"}) {
                if (const auto at = cls.find(prefix); at != std::string_view::npos) {
                    const auto rest = cls.substr(at + prefix.size());
                    return std::string(rest.substr(0, rest.find_first_of(" \t\r\n\f`")));
                }
            }
        }
        return {};
    }

    std::string block(const Node& n) {
        const auto& t = n.tag;
        if (t.size() == 2 && t[0] == 'h' && t[1] >= '1' && t[1] <= '6') {
            auto text = collapse(blocks(n, " "));
            if (text.empty() || links_open_ > 0) { // in a link it is the link's text
                return text;
            }
            return std::string(static_cast<std::size_t>(t[1] - '0'), '#') + " " + text;
        }
        if (t == "ul" || t == "ol") {
            return list(n);
        }
        if (t == "pre" || n.facts.sample) {
            auto raw = code_text(n);
            std::erase(raw, '\r');
            raw.erase(raw.find_last_not_of('\n') + 1);
            raw.erase(0, raw.find_first_not_of('\n'));
            // A fence longer than any backtick run in the sample, so ``` inside cannot close it.
            const std::string fence(std::max(3UZ, backtick_run(raw) + 1), '`');
            return raw.empty() ? std::string()
                               : std::format("{}{}\n{}\n{}", fence, code_language(n), raw, fence);
        }
        if (t == "blockquote") {
            ++indents_;
            const auto inner = blocks(n);
            const bool deep = --indents_ >= kMaxIndents;
            if (inner.empty() || deep) {
                return inner;
            }
            std::string out;
            for (std::size_t at = 0; at <= inner.size();) {
                const auto end = std::min(inner.find('\n', at), inner.size());
                out += out.empty() ? "" : "\n";
                out += end == at ? ">" : "> ";
                out.append(inner, at, end - at);
                at = end + 1;
            }
            return out;
        }
        if (t == "table") {
            std::string caption;
            for (const auto& c : n.children) {
                caption += c->tag == "caption" && !unseen(*c) ? collapse(blocks(*c, " ")) : "";
            }
            const auto rows = table(n);
            return caption + (caption.empty() || rows.empty() ? "" : "\n\n") + rows;
        }
        if (t == "hr") {
            return "---";
        }
        if (t == "dt") {
            const auto text = collapse(blocks(n, " "));
            return text.empty() ? text : std::format("**{}**", text);
        }
        if (t == "dl") {
            return blocks(n, "\n");
        }
        return blocks(n);
    }

    std::string base_;
    std::string page_;   // without its fragment
    std::string origin_; // scheme://host[:port] of the page
    std::unordered_set<std::string> linked_;
    int links_open_ = 0; // links around what is being written
    int bold_open_ = 0;
    int italic_open_ = 0;
    int indents_ = 0; // lists and quotes around it
};

// At most one blank line between blocks, but never inside a fenced code block: a sample's blank
// lines are part of its value (a triple-quoted string, a heredoc).
std::string squeeze_blank_lines(std::string_view s) {
    std::string out;
    int newlines = 0;
    std::size_t fence = 0; // the open fence's length, 0 outside code
    bool line_start = true;
    for (std::size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (line_start && c == '`') {
            const auto eol = s.find('\n', i);
            const auto line = s.substr(i, eol == std::string_view::npos ? s.npos : eol - i);
            const auto ticks = line.find_first_not_of('`');
            const auto run = ticks == std::string_view::npos ? line.size() : ticks;
            if (run >= 3 && (fence == 0 || (run >= fence && ticks == std::string_view::npos))) {
                fence = fence == 0 ? run : 0;
            }
        }
        line_start = c == '\n';
        if (c == '\n') {
            if (++newlines > 2 && fence == 0) {
                continue;
            }
        } else {
            newlines = 0;
        }
        out.push_back(c);
    }
    while (!out.empty() && (out.back() == '\n' || out.back() == ' ')) {
        out.pop_back();
    }
    return out;
}

} // namespace

std::string_view Node::attr(std::string_view name) const noexcept {
    for (const auto& [k, v] : attrs) {
        if (k == name) {
            return v;
        }
    }
    return {};
}

bool Node::has_attr(std::string_view name) const noexcept {
    return std::ranges::any_of(attrs, [name](const auto& kv) { return kv.first == name; });
}

bool Node::has_class(std::string_view cls) const noexcept {
    auto c = attr("class");
    while (!c.empty()) {
        const auto sp = c.find_first_of(" \t\n");
        if (c.substr(0, sp) == cls) {
            return true;
        }
        if (sp == std::string_view::npos) {
            break;
        }
        c.remove_prefix(sp + 1);
    }
    return false;
}

std::unique_ptr<Node> parse_html(std::string_view html) {
    return Builder(html).run();
}

std::vector<const Node*> find_all(const Node& root, std::string_view tag) {
    std::vector<const Node*> out;
    collect(root, tag, out);
    return out;
}

std::string text_of(const Node& node) {
    std::string raw;
    raw_text(node, raw);
    return collapse(raw);
}

std::string decode_entities(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    std::size_t i = 0;
    while (i < text.size()) {
        const auto amp = text.find('&', i);
        if (amp == std::string_view::npos) {
            out.append(text.substr(i));
            break;
        }
        out.append(text.substr(i, amp - i));
        i = amp + 1;
        const bool numeric = text.substr(i).starts_with('#');
        const bool hex =
            numeric && i + 1 < text.size() && (text[i + 1] == 'x' || text[i + 1] == 'X');
        const auto start = i + (hex ? 2UZ : numeric ? 1UZ : 0UZ);
        if (numeric) {
            unsigned code = 0;
            const auto* first = text.data() + start;
            const auto r = std::from_chars(first, text.data() + text.size(), code, hex ? 16 : 10);
            if (r.ptr == first) {
                out.push_back('&');
                continue;
            }
            append_reference(out, r.ec == std::errc{} ? code : 0); // 0: U+FFFD
            i = start + static_cast<std::size_t>(r.ptr - first);
        } else {
            // No name is longer than the window: a text full of bare '&' stays linear.
            const auto window = text.substr(start, 16);
            const auto name =
                window.substr(0,
                              static_cast<std::size_t>(std::ranges::find_if_not(window, is_alnum) -
                                                       window.begin()));
            const auto* e = std::ranges::lower_bound(kEntities, name, {}, &Entity::name);
            const char after = start + name.size() < text.size() ? text[start + name.size()] : ' ';
            // Without its `;`, never before a `=`: a query's `&copy=2`.
            if (e == kEntities.end() || e->name != name ||
                (after != ';' && (after == '=' || !ends_itself(e->code)))) {
                out.push_back('&');
                continue;
            }
            append_reference(out, e->code);
            i = start + name.size();
        }
        i += i < text.size() && text[i] == ';' ? 1UZ : 0UZ;
    }
    return out;
}

std::string windows1252_to_utf8(std::string_view text) {
    std::string out;
    out.reserve(text.size() + text.size() / 8);
    for (const char ch : text) {
        const auto c = static_cast<unsigned char>(ch);
        if (c < 0x80) {
            out.push_back(ch);
        } else if (c < 0xA0) {
            append_utf8(out, kHigh.at(c - 0x80U));
        } else {
            append_utf8(out, c);
        }
    }
    return out;
}

std::string encode_url(std::string_view url) {
    url = trim(url);
    const auto scheme = url.find("://");
    const auto host = url.starts_with("//")               ? 2UZ
                      : scheme < url.find_first_of("/?#") ? scheme + 3
                                                          : std::string_view::npos;
    // Brackets are an IPv6 host's; anywhere else they are data.
    const auto path =
        host == std::string_view::npos ? 0 : std::min(url.find_first_of("/?#", host), url.size());
    // The host's name: behind the login, in front of the port.
    auto name = host == std::string_view::npos ? url.substr(0, 0) : url.substr(host, path - host);
    name.remove_prefix(name.rfind('@') + 1); // none: npos + 1 is 0
    name = name.substr(0, name.starts_with('[') ? name.size() : name.find(':'));
    const auto named_at = static_cast<std::size_t>(name.data() - url.data());
    const auto ascii = ascii_host(name);
    constexpr std::string_view kNever = "\"<>\\^`{|}";
    std::string out;
    out.reserve(url.size());
    bool fragment = false;
    for (std::size_t i = 0; i < url.size(); ++i) {
        if (ascii && i == named_at) {
            out += *ascii;
            i += name.size() - 1;
            continue;
        }
        const auto c = static_cast<unsigned char>(url[i]);
        if (c == '\t' || c == '\n' || c == '\r') {
            continue; // as browsers do: a URL wrapped over lines
        }
        const bool escape =
            c == '%' && i + 2 < url.size() && is_xdigit(url[i + 1]) && is_xdigit(url[i + 2]);
        if (c <= 0x20 || c >= 0x7F || kNever.contains(url[i]) || (c == '%' && !escape) ||
            ((c == '[' || c == ']') && i >= path) || (c == '#' && std::exchange(fragment, true))) {
            out += std::format("%{:02X}", c);
        } else {
            out += url[i];
        }
    }
    return out;
}

std::optional<std::string> resolve_url(std::string_view base, std::string_view ref) {
    const auto from = encode_url(base);
    const auto to = encode_url(ref);
    auto b = boost::urls::parse_uri(from);
    auto r = boost::urls::parse_uri_reference(to);
    if (!r) {
        return std::nullopt;
    }
    if (r->has_scheme()) {
        return std::string(r->buffer());
    }
    if (!b) {
        return std::nullopt;
    }
    boost::urls::url dest;
    if (auto ok = boost::urls::resolve(*b, *r, dest); !ok) {
        return std::nullopt;
    }
    // Nothing is above the root (RFC 3986 § 5.2.4), where Boost keeps the `..`.
    const std::string resolved(dest.encoded_path());
    std::string_view path = resolved;
    while (path.starts_with("/../")) {
        path.remove_prefix(3);
    }
    dest.set_encoded_path(path == "/.." ? "/" : path);
    return std::string(dest.buffer());
}

Page extract(std::string_view html,
             std::string_view base_url,
             bool main_only,
             std::stop_token stop) {
    std::string clean;
    if (html.contains('\0')) { // as browsers drop it
        clean = html;
        std::erase(clean, '\0');
        html = clean;
    }
    const auto doc = parse_html(html);
    Page page;
    if (stop.stop_requested()) {
        return page;
    }
    mark_content(*doc);
    measure(*doc, false);
    std::string base(base_url);
    for (const auto* b : find_all(*doc, "base")) {
        if (const auto h = b->attr("href"); !h.empty()) {
            if (auto r = resolve_url(base_url, h)) {
                base = *r;
            }
            break;
        }
    }
    if (const auto titles = find_all(*doc, "title"); !titles.empty()) {
        page.title = text_of(*titles.front());
    }
    if (page.title.empty()) {
        for (const auto* m : find_all(*doc, "meta")) {
            if (m->attr("property") == "og:title") {
                page.title = collapse(m->attr("content"));
                break;
            }
        }
    }
    if (page.title.empty()) {
        if (const auto h1 = find_all(*doc, "h1"); !h1.empty()) {
            page.title = text_of(*h1.front());
        }
    }
    const Node* root = nullptr;
    if (main_only) {
        root = first_or_largest(*doc, "article");
        if (root == nullptr) {
            root = first_or_largest(*doc, "main");
        }
        if (root == nullptr) {
            for (const auto* n : find_all(*doc, "")) {
                if (n->attr("role") == "main" && !pruned(*n)) {
                    root = n;
                    break;
                }
            }
        }
        if (root == nullptr) {
            root = densest(*doc);
        }
    }
    const auto bodies = find_all(*doc, "body");
    const Node* body = bodies.empty() ? doc.get() : bodies.front();
    // A pick that holds under 30 % of the page's visible text missed the page (rows of divs, a
    // layout the votes do not see): the whole body, chrome still dropped, says more.
    constexpr std::size_t kShareOfTen = 3;
    if (root == nullptr || content_length(*root) * 10 < content_length(*body) * kShareOfTen) {
        root = body;
    }
    if (stop.stop_requested()) {
        return page;
    }
    Markdown md(base_url, std::move(base));
    page.markdown = squeeze_blank_lines(md.blocks(*root));
    return page;
}

std::optional<std::string> meta_refresh(std::string_view html) {
    // It stands in the head. The tree of a whole page of megabytes would hold the caller's strand.
    constexpr std::size_t kHead = 64UZ * 1024;
    const auto doc = parse_html(html.substr(0, html.find('<', kHead)));
    for (const auto* m : find_all(*doc, "meta")) {
        if (lower(m->attr("http-equiv")) != "refresh") {
            continue;
        }
        // `delay[;|,] [url=]target` (HTML § 4.2.5.3): the delay and its separator first, then
        // an optional `url=`; never a search for "url" that could land inside the target.
        const auto content = m->attr("content");
        auto rest = std::string_view(content);
        while (!rest.empty() && (is_space(rest.front()) ||
                                 std::isdigit(static_cast<unsigned char>(rest.front())) != 0 ||
                                 rest.front() == '.')) {
            rest.remove_prefix(1);
        }
        auto number = std::string_view(content);
        while (!number.empty() && is_space(number.front())) {
            number.remove_prefix(1);
        }
        double delay = 0;
        (void)std::from_chars(number.data(), number.data() + number.size(), delay);
        constexpr double kSoon = 5; // seconds: later is a page that reloads itself, not a redirect
        if (rest.empty() || (rest.front() != ';' && rest.front() != ',') || delay > kSoon) {
            continue; // a bare delay reloads the same page
        }
        rest.remove_prefix(1);
        while (!rest.empty() && is_space(rest.front())) {
            rest.remove_prefix(1);
        }
        if (rest.size() >= 3 && lower(rest.substr(0, 3)) == "url") {
            auto after = rest.substr(3);
            while (!after.empty() && is_space(after.front())) {
                after.remove_prefix(1);
            }
            if (!after.empty() && after.front() == '=') {
                after.remove_prefix(1);
                while (!after.empty() && is_space(after.front())) {
                    after.remove_prefix(1);
                }
                rest = after;
            }
        }
        if (!rest.empty() && (rest.front() == '\'' || rest.front() == '"')) {
            const char q = rest.front();
            rest.remove_prefix(1);
            rest = rest.substr(0, rest.find(q));
        }
        while (!rest.empty() && is_space(rest.back())) {
            rest.remove_suffix(1);
        }
        if (!rest.empty()) {
            return std::string(rest);
        }
    }
    return std::nullopt;
}

} // namespace lol::tools::web

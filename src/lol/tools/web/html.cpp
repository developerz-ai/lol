#include "lol/tools/web/html.hpp"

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
// A longer link is a prefilled form, a longer picture URL a proxy's: neither is read or followed.
constexpr std::size_t kMaxLink = 300;
constexpr std::size_t kMaxPictureUrl = 200;

bool is_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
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
    std::string_view utf8;
};

constexpr std::array<Entity, 32> kEntities{{
    {"amp", "&"},   {"lt", "<"},     {"gt", ">"},    {"quot", "\""},  {"apos", "'"},
    {"nbsp", " "},  {"mdash", "—"},  {"ndash", "–"}, {"hellip", "…"}, {"copy", "©"},
    {"reg", "®"},   {"trade", "™"},  {"laquo", "«"}, {"raquo", "»"},  {"lsquo", "‘"},
    {"rsquo", "’"}, {"ldquo", "“"},  {"rdquo", "”"}, {"middot", "·"}, {"bull", "•"},
    {"times", "×"}, {"divide", "÷"}, {"deg", "°"},   {"euro", "€"},   {"pound", "£"},
    {"yen", "¥"},   {"cent", "¢"},   {"sect", "§"},  {"para", "¶"},   {"larr", "←"},
    {"rarr", "→"},  {"shy", ""},
}};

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

    std::string name() {
        const auto start = pos_;
        while (pos_ < html_.size() &&
               (std::isalnum(static_cast<unsigned char>(html_[pos_])) != 0 || html_[pos_] == '-' ||
                html_[pos_] == ':' || html_[pos_] == '_')) {
            ++pos_;
        }
        return lower(html_.substr(start, pos_ - start));
    }

    void tag() {
        if (html_.substr(pos_).starts_with("<!--")) {
            pos_ += 4;
            skip_past("-->");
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
        for (auto i = stack_.size(); i-- > 1;) {
            if (stack_[i]->tag == tag) {
                stack_.resize(i);
                return;
            }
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

// Marks the ancestors of the page's main content: of <main> (or role=main) when there is one, else
// of every <article>.
void mark_content(Node& root) {
    std::vector<Node*> mains;
    std::vector<Node*> articles;
    each_element(root, [&](Node& n) {
        if (content_root(n)) {
            mains.push_back(&n);
        } else if (n.tag == "article") {
            articles.push_back(&n);
        }
    });
    for (Node* n : mains.empty() ? articles : mains) {
        for (Node* p = n->parent; p != nullptr && !p->facts.holds_main; p = p->parent) {
            p->facts.holds_main = true;
        }
    }
}

// The text of n without the parts `dropped` names.
std::string kept_text(const Node& n, bool (*dropped)(const Node&)) {
    if (n.is_text()) {
        return n.text;
    }
    std::string out = n.tag == "br" ? "\n" : "";
    for (const auto& c : n.children) {
        if (!dropped(*c)) {
            out += kept_text(*c, dropped);
        }
    }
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
        links += c->tag == "a" ? c->facts.text : c->facts.links;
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
            const auto text = collapse(kept_text(*p, boilerplate));
            if (text.size() < 25) {
                continue;
            }
            const double s = 1.0 + static_cast<double>(std::ranges::count(text, ',')) +
                             std::min(3.0, static_cast<double>(text.size()) / 100.0);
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

// Shown on lines of its own.
bool stands_alone(const Node& n) {
    return !n.is_text() &&
           (in(n.tag, kBlock) || n.facts.sample || (n.facts.holds_block && !in(n.tag, kInline)));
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
        if (raw.empty() || raw.front() == '#' || lower(raw.substr(0, 11)) == "javascript:" ||
            raw.starts_with("data:")) {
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
        std::string inner;
        for (const auto& c : n.children) {
            inner += inline_text(*c);
        }
        const auto trimmed = collapse(inner);
        if (n.tag == "a") {
            const auto raw = n.attr("href");
            if (trimmed.empty() || (in(trimmed, kAnchorMarks) && raw.starts_with('#'))) {
                return {};
            }
            auto shown = link(trimmed, raw);
            return shown == trimmed ? inner : shown;
        }
        if (trimmed.empty()) {
            return inner;
        }
        if (n.tag == "strong" || n.tag == "b") {
            return std::format("**{}**", trimmed);
        }
        if (n.tag == "em" || n.tag == "i") {
            return std::format("*{}*", trimmed);
        }
        if (n.tag == "code" || n.tag == "pre" || n.tag == "kbd" || n.tag == "samp" ||
            n.tag == "tt") {
            const auto raw = code_text(n);
            // A delimiter longer than any backtick run inside, padded when the code touches one.
            const auto code = collapse(raw);
            const std::string ticks(backtick_run(code) + 1, '`');
            const auto pad = code.starts_with('`') || code.ends_with('`') ? " " : "";
            return std::format("{}{}{}{}{}", ticks, pad, code, pad, ticks);
        }
        return inner;
    }

    std::string list(const Node& n) {
        std::string out;
        int index = 1;
        const bool ordered = n.tag == "ol";
        for (const auto& c : n.children) {
            if (c->is_text() || c->tag != "li" || unseen(*c)) {
                continue;
            }
            const auto marker = ordered ? std::format("{}. ", index++) : std::string("- ");
            const auto body = blocks(*c, "\n");
            if (body.empty()) {
                continue;
            }
            const std::string indent(marker.size(), ' ');
            bool first = true;
            std::size_t i = 0;
            while (i <= body.size()) {
                const auto nl = body.find('\n', i);
                const auto line = std::string_view(body).substr(
                    i, nl == std::string::npos ? std::string::npos : nl - i);
                if (!out.empty()) {
                    out += '\n';
                }
                out += first ? marker : indent;
                out += line;
                first = false;
                if (nl == std::string::npos) {
                    break;
                }
                i = nl + 1;
            }
        }
        return out;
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
                    auto text = code_text(*c);
                    // A line break in the cell's own text, and the indentation after it, is markup.
                    for (auto nl = text.find('\n'); c->is_text() && nl != std::string::npos;
                         nl = text.find('\n')) {
                        text.erase(nl, text.find_first_not_of(" \t\r\n", nl) - nl);
                    }
                    line += text;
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
        for (const auto* tr : trs) {
            std::vector<std::string> cells;
            for (const auto& td : tr->children) {
                if ((td->tag != "td" && td->tag != "th") || not_rendered(*td)) {
                    continue;
                }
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
                cells.push_back(std::move(escaped));
                // colspan=N fills N columns, so the cells after it stay under their headers.
                std::size_t span = 1;
                const auto cs = td->attr("colspan");
                (void)std::from_chars(cs.data(), cs.data() + cs.size(), span);
                for (std::size_t k = 1;
                     k < std::clamp(span, 1UZ, kMaxTableColumns) && cells.size() < kMaxTableColumns;
                     ++k) {
                    cells.emplace_back();
                }
            }
            if (!cells.empty()) {
                if (cells.size() > kMaxTableColumns) {
                    cells.resize(kMaxTableColumns);
                    cut = true;
                }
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
                    auto rest = cls.substr(at + prefix.size());
                    return std::string(rest.substr(0, rest.find(' ')));
                }
            }
        }
        return {};
    }

    std::string block(const Node& n) {
        const auto& t = n.tag;
        if (t.size() == 2 && t[0] == 'h' && t[1] >= '1' && t[1] <= '6') {
            const auto text = tidy(blocks(n, " "));
            return text.empty() ? std::string()
                                : std::string(static_cast<std::size_t>(t[1] - '0'), '#') + " " +
                                      collapse(text);
        }
        if (t == "ul" || t == "ol") {
            return list(n);
        }
        if (t == "pre" || n.facts.sample) {
            auto raw = code_text(n);
            while (!raw.empty() && (raw.back() == '\n' || raw.back() == '\r')) {
                raw.pop_back();
            }
            while (!raw.empty() && raw.front() == '\n') {
                raw.erase(0, 1);
            }
            // A fence longer than any backtick run in the sample, so ``` inside cannot close it.
            const std::string fence(std::max(3UZ, backtick_run(raw) + 1), '`');
            return raw.empty() ? std::string()
                               : std::format("{}{}\n{}\n{}", fence, code_language(n), raw, fence);
        }
        if (t == "blockquote") {
            const auto inner = blocks(n);
            std::string out;
            std::size_t i = 0;
            while (i <= inner.size()) {
                const auto nl = inner.find('\n', i);
                const auto line = std::string_view(inner).substr(
                    i, nl == std::string::npos ? std::string::npos : nl - i);
                if (!out.empty()) {
                    out += '\n';
                }
                out += line.empty() ? std::string(">") : "> " + std::string(line);
                if (nl == std::string::npos) {
                    break;
                }
                i = nl + 1;
            }
            return inner.empty() ? std::string() : out;
        }
        if (t == "table") {
            return table(n);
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
        // Look for the ';' only inside the 32-byte entity window: a text full of bare '&' stays
        // linear.
        const auto window = text.substr(amp, 33);
        const auto rel = window.find(';');
        const auto semi = rel == std::string_view::npos ? rel : amp + rel;
        if (semi == std::string_view::npos) {
            out.push_back('&');
            i = amp + 1;
            continue;
        }
        const auto name = text.substr(amp + 1, semi - amp - 1);
        bool done = false;
        if (!name.empty() && name.front() == '#') {
            unsigned cp = 0;
            const bool hex = name.size() > 1 && (name[1] == 'x' || name[1] == 'X');
            const auto digits = name.substr(hex ? 2 : 1);
            const auto r =
                std::from_chars(digits.data(), digits.data() + digits.size(), cp, hex ? 16 : 10);
            if (!digits.empty() && r.ec == std::errc{} && r.ptr == digits.data() + digits.size()) {
                append_utf8(out, cp);
                done = true;
            }
        } else {
            for (const auto& e : kEntities) {
                if (e.name == name) {
                    out.append(e.utf8);
                    done = true;
                    break;
                }
            }
        }
        if (done) {
            i = semi + 1;
        } else {
            out.push_back('&');
            i = amp + 1;
        }
    }
    return out;
}

std::string windows1252_to_utf8(std::string_view text) {
    // 0x80–0x9F; the five holes keep their C1 code point, as browsers do.
    static constexpr std::array<std::uint16_t, 32> kHigh{
        0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
        0x2039, 0x0152, 0x008D, 0x017D, 0x008F, 0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
        0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178};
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

std::optional<std::string> resolve_url(std::string_view base, std::string_view ref) {
    auto b = boost::urls::parse_uri(base);
    std::string trimmed(ref);
    while (!trimmed.empty() && is_space(trimmed.front())) {
        trimmed.erase(0, 1);
    }
    while (!trimmed.empty() && is_space(trimmed.back())) {
        trimmed.pop_back();
    }
    auto r = boost::urls::parse_uri_reference(trimmed);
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
    return std::string(dest.buffer());
}

Page extract(std::string_view html,
             std::string_view base_url,
             bool main_only,
             std::stop_token stop) {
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
    const auto doc = parse_html(html);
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

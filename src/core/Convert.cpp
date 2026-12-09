// core/Convert -- the model, EPUB -> model, and the driver (s014).
// The writers live beside it: ConvertOdt.cpp (and RTF / DOCX after).
#include "core/Convert.hpp"
#include "core/Proof.hpp"
#include "core/Library.hpp"

#include <pugixml.hpp>
#include <json.hpp>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <strings.h>
#include <filesystem>
#include <fstream>
#include <cstdlib>
#include <map>
#include <set>

namespace kaflip::core::convert {

namespace fs = std::filesystem;

// ── Small text helpers ─────────────────────────────────────────────────────
namespace {

std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string trim(const std::string& s) {
    std::size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}
const char* local(const char* name) {
    const char* colon = std::strrchr(name, ':');
    return colon ? colon + 1 : name;
}
bool is_ws(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

// The HTML entities a hand-made or OCR'd EPUB uses that XML does not define.
// pugixml leaves an unknown "&name;" as literal text; turn the common ones into
// their characters before parsing. (&amp; &lt; &gt; &quot; &apos; are XML's.)
std::string fix_entities(const std::string& in) {
    static const std::map<std::string, std::string> kEnt = {
        {"nbsp", "\xC2\xA0"},  {"mdash", "\xE2\x80\x94"}, {"ndash", "\xE2\x80\x93"},
        {"hellip", "\xE2\x80\xA6"}, {"lsquo", "\xE2\x80\x98"}, {"rsquo", "\xE2\x80\x99"},
        {"ldquo", "\xE2\x80\x9C"}, {"rdquo", "\xE2\x80\x9D"}, {"copy", "\xC2\xA9"},
        {"reg", "\xC2\xAE"}, {"trade", "\xE2\x84\xA2"}, {"shy", "\xC2\xAD"},
        {"thinsp", "\xE2\x80\x89"}, {"emsp", "\xE2\x80\x83"}, {"ensp", "\xE2\x80\x82"},
        {"middot", "\xC2\xB7"}, {"bull", "\xE2\x80\xA2"}, {"deg", "\xC2\xB0"},
        {"eacute", "\xC3\xA9"}, {"egrave", "\xC3\xA8"}, {"aacute", "\xC3\xA1"},
        {"ntilde", "\xC3\xB1"}, {"uuml", "\xC3\xBC"}, {"ouml", "\xC3\xB6"},
        {"auml", "\xC3\xA4"}, {"ccedil", "\xC3\xA7"}, {"laquo", "\xC2\xAB"},
        {"raquo", "\xC2\xBB"}, {"sect", "\xC2\xA7"}, {"para", "\xC2\xB6"},
    };
    if (in.find('&') == std::string::npos) return in;
    std::string out;
    out.reserve(in.size());
    for (std::size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '&') {
            const std::size_t semi = in.find(';', i + 1);
            if (semi != std::string::npos && semi - i <= 8) {
                auto it = kEnt.find(in.substr(i + 1, semi - i - 1));
                if (it != kEnt.end()) { out += it->second; i = semi; continue; }
            }
        }
        out += in[i];
    }
    return out;
}

// ── What the book's CSS says about emphasis and alignment ─────────────────
struct Says {
    unsigned set = 0, clear = 0;       // RunStyle bits turned on / off
    Align    align = Align::Default;
};

void read_decls(const std::string& decls, Says& s) {
    std::size_t p = 0;
    while (p < decls.size()) {
        std::size_t semi = decls.find(';', p);
        if (semi == std::string::npos) semi = decls.size();
        const std::string d = decls.substr(p, semi - p);
        p = semi + 1;
        const std::size_t colon = d.find(':');
        if (colon == std::string::npos) continue;
        const std::string prop = lower(trim(d.substr(0, colon)));
        std::string val = lower(trim(d.substr(colon + 1)));
        if (auto bang = val.find("!important"); bang != std::string::npos) val = trim(val.substr(0, bang));
        auto on  = [&](unsigned b) { s.set |= b; s.clear &= ~b; };
        auto off = [&](unsigned b) { s.clear |= b; s.set &= ~b; };
        if (prop == "font-style") {
            (val == "italic" || val == "oblique") ? on(kItalic) : off(kItalic);
        } else if (prop == "font-weight") {
            const bool bold = val == "bold" || val == "bolder" ||
                              (val.size() == 3 && val[1] == '0' && val[2] == '0' && val[0] >= '6');
            bold ? on(kBold) : off(kBold);
        } else if (prop == "text-decoration" || prop == "text-decoration-line") {
            if (val.find("underline") != std::string::npos) on(kUnderline);
            if (val.find("line-through") != std::string::npos) on(kStrike);
            if (val == "none") off(kUnderline | kStrike);
        } else if (prop == "font-variant" || prop == "font-variant-caps") {
            val.find("small-caps") != std::string::npos ? on(kSmallCaps) : off(kSmallCaps);
        } else if (prop == "vertical-align") {
            if (val == "super") on(kSuper);
            else if (val == "sub") on(kSub);
        } else if (prop == "font") {    // the shorthand: only its keywords
            if (val.find("italic") != std::string::npos) on(kItalic);
            if (val.find("bold") != std::string::npos) on(kBold);
            if (val.find("small-caps") != std::string::npos) on(kSmallCaps);
        } else if (prop == "text-align") {
            if (val == "center") s.align = Align::Center;
            else if (val == "right" || val == "end") s.align = Align::Right;
            else if (val == "justify") s.align = Align::Justify;
            else if (val == "left" || val == "start") s.align = Align::Left;
        }
    }
}

// class name -> what it says. Only selectors whose last part is a single
// class (".x" or "p.x") are read -- that is how converters write emphasis;
// descendant rules ("div.a p") are not modelled.
using ClassMap = std::map<std::string, Says>;

ClassMap read_css(const std::string& css_in) {
    // Drop comments.
    std::string css;
    for (std::size_t i = 0; i < css_in.size(); ++i) {
        if (css_in.compare(i, 2, "/*") == 0) {
            const std::size_t e = css_in.find("*/", i + 2);
            if (e == std::string::npos) break;
            i = e + 1;
            continue;
        }
        css += css_in[i];
    }
    ClassMap m;
    std::size_t p = 0;
    while (p < css.size()) {
        const std::size_t open = css.find('{', p);
        if (open == std::string::npos) break;
        const std::size_t close = css.find('}', open);
        if (close == std::string::npos) break;
        const std::string sels = css.substr(p, open - p);
        const std::string decls = css.substr(open + 1, close - open - 1);
        p = close + 1;
        if (sels.find('@') != std::string::npos) {
            // @media / @font-face: skip the block (and any nested one).
            if (decls.find('{') != std::string::npos) {
                int depth = 1;
                std::size_t q = open + 1;
                for (; q < css.size() && depth > 0; ++q) {
                    if (css[q] == '{') ++depth;
                    else if (css[q] == '}') --depth;
                }
                p = q;
            }
            continue;
        }
        Says s;
        read_decls(decls, s);
        if (!s.set && !s.clear && s.align == Align::Default) continue;
        std::size_t a = 0;
        while (a <= sels.size()) {
            std::size_t comma = sels.find(',', a);
            if (comma == std::string::npos) comma = sels.size();
            std::string sel = trim(sels.substr(a, comma - a));
            a = comma + 1;
            const std::size_t sp = sel.find_last_of(" >+~");
            if (sp != std::string::npos) sel = sel.substr(sp + 1);
            const std::size_t dot = sel.find('.');
            if (dot == std::string::npos || sel.find('.', dot + 1) != std::string::npos ||
                sel.find_first_of(":[#", dot) != std::string::npos)
                continue;
            Says& t = m[sel.substr(dot + 1)];
            t.set = (t.set & ~s.clear) | s.set;
            t.clear = (t.clear & ~s.set) | s.clear;
            if (s.align != Align::Default) t.align = s.align;
        }
    }
    return m;
}

// ── The chapter walker ────────────────────────────────────────────────────
struct Ctx {
    unsigned style = 0;
    Align    align = Align::Default;
    int      indent = 0;
    int      heading = 0;
    bool     pre = false;
    std::string hint;   // classes / ids from the enclosing block down (lower case)
};

class Walker {
public:
    Walker(const ClassMap& cls, const std::string& base, int chapter, std::vector<Block>& out)
        : m_cls(cls), m_base(base), m_chapter(chapter), m_out(out), m_first(out.size()) {}

    void walk(const pugi::xml_node& n, const Ctx& ctx) {
        for (auto c : n.children()) {
            if (c.type() == pugi::node_pcdata || c.type() == pugi::node_cdata) {
                text(c.value(), ctx);
                continue;
            }
            if (c.type() != pugi::node_element) continue;
            element(c, ctx);
        }
    }

    void finish() {
        flush();
        // Ids after the last text (an empty <a id> at the end) land on the
        // chapter's last block.
        if (!m_pending.empty() && m_first < m_out.size())
            for (auto& a : m_pending) m_out.back().anchors.push_back(std::move(a));
        m_pending.clear();
    }

private:
    void element(const pugi::xml_node& el, const Ctx& parent) {
        const std::string name = lower(local(el.name()));
        if (name == "head" || name == "script" || name == "style" || name == "title" ||
            name == "noscript" || name == "template")
            return;

        Ctx ctx = parent;
        apply_tag(name, ctx);
        apply_says(el, ctx);
        const bool block = is_block(name);
        if (block) ctx.hint.clear();   // a block's hint starts with itself
        // s014 m2: ids (and old <a name>) are where links and the TOC land.
        std::string id = el.attribute("id").value();
        if (id.empty() && name == "a") id = el.attribute("name").value();
        if (!id.empty()) {
            if (block) flush();
            if (m_open) m_cur.anchors.push_back(id);
            else m_pending.push_back(id);
        }
        for (const char* a : {"class", "id"})
            if (const char* v = el.attribute(a).value(); *v) { ctx.hint += ' '; ctx.hint += lower(v); }

        if (name.size() == 2 && name[0] == 'h' && name[1] >= '1' && name[1] <= '6') {
            flush();
            ctx.heading = name[1] - '0';
            walk(el, ctx);
            flush();
            return;
        }
        if (name == "br") { if (m_open) m_cur.runs.push_back(Run{"", ctx.style, true, ""}); return; }
        if (name == "hr") {
            flush();
            Block b;
            b.kind = BlockKind::SceneBreak;
            b.runs.push_back(Run{"* * *", 0, false, ""});
            b.align = Align::Center;
            emit(std::move(b));
            return;
        }
        if (name == "img" || name == "image") {
            std::string href = el.attribute("src").value();
            if (href.empty()) href = el.attribute("xlink:href").value();
            if (href.empty()) href = el.attribute("href").value();
            const std::string path = resolve_href(m_base, href);
            if (!path.empty()) {
                open(ctx);
                Run r{"", 0, false, path, ctx.hint};
                r.hint += ' ';
                r.hint += lower(el.attribute("alt").value());
                r.hint += ' ';
                r.hint += lower(path.substr(path.find_last_of('/') + 1));
                m_cur.runs.push_back(std::move(r));
            }
            return;
        }
        if (name == "svg") {   // a cover wrapper: only its <image> matters
            walk(el, ctx);
            return;
        }
        if (block) {
            flush();
            // s014 m1b: an empty divider the book styles into a break.
            if (name != "body" && name != "html" && hints_break(ctx.hint) && !has_content(el)) {
                Block b;
                b.kind = BlockKind::SceneBreak;
                b.runs.push_back(Run{"* * *", 0, false, ""});
                b.align = Align::Center;
                emit(std::move(b));
                return;
            }
            if (name == "blockquote") ++ctx.indent;
            if (name == "pre") ctx.pre = true;
            if (name == "ul" || name == "ol") {
                m_lists.push_back({name == "ol", 0});
                walk(el, ctx);
                m_lists.pop_back();
                flush();
                return;
            }
            if (name == "li") {
                open(ctx);
                std::string mark = "\xE2\x80\xA2 ";   // bullet
                if (!m_lists.empty() && m_lists.back().ordered)
                    mark = std::to_string(++m_lists.back().n) + ". ";
                m_cur.runs.push_back(Run{mark, 0, false, ""});
            }
            walk(el, ctx);
            flush();
            return;
        }
        // Inline: its style is already in ctx.
        walk(el, ctx);
    }

    // Any text that is not white space (NBSP counts as white), or an image.
    static bool has_content(const pugi::xml_node& n) {
        for (auto c : n.children()) {
            if (c.type() == pugi::node_pcdata || c.type() == pugi::node_cdata) {
                std::string t = c.value();
                for (std::size_t i = 0; i < t.size(); ++i) {
                    if (is_ws(t[i])) continue;
                    if (t.compare(i, 2, "\xC2\xA0") == 0) { ++i; continue; }
                    if (t.compare(i, 6, "&nbsp;") == 0) { i += 5; continue; }
                    return true;
                }
            } else if (c.type() == pugi::node_element) {
                const std::string nm = lower(local(c.name()));
                if (nm == "img" || nm == "image" || nm == "svg") return true;
                if (has_content(c)) return true;
            }
        }
        return false;
    }

    static bool is_block(const std::string& n) {
        static const char* kBlocks[] = {
            "p", "div", "body", "html", "section", "article", "main", "header", "footer",
            "aside", "nav", "blockquote", "pre", "center", "figure", "figcaption",
            "ul", "ol", "li", "dl", "dt", "dd", "table", "thead", "tbody", "tfoot", "tr",
            "td", "th", "caption", "address", "hgroup", "details", "summary",
        };
        for (const char* b : kBlocks) if (n == b) return true;
        return false;
    }

    static void apply_tag(const std::string& n, Ctx& c) {
        if (n == "b" || n == "strong") c.style |= kBold;
        else if (n == "i" || n == "em" || n == "cite" || n == "dfn" || n == "var") c.style |= kItalic;
        else if (n == "u" || n == "ins") c.style |= kUnderline;
        else if (n == "s" || n == "strike" || n == "del") c.style |= kStrike;
        else if (n == "sup") c.style |= kSuper;
        else if (n == "sub") c.style |= kSub;
        else if (n == "center") c.align = Align::Center;
        else if (n == "th") c.style |= kBold;
    }

    void apply_says(const pugi::xml_node& el, Ctx& c) const {
        auto take = [&](const Says& s) {
            c.style = (c.style & ~s.clear) | s.set;
            if (s.align != Align::Default) c.align = s.align;
        };
        if (const char* cls = el.attribute("class").value(); *cls) {
            std::string all = cls;
            std::size_t p = 0;
            while (p < all.size()) {
                while (p < all.size() && is_ws(all[p])) ++p;
                std::size_t e = p;
                while (e < all.size() && !is_ws(all[e])) ++e;
                if (e > p) {
                    auto it = m_cls.find(all.substr(p, e - p));
                    if (it != m_cls.end()) take(it->second);
                }
                p = e;
            }
        }
        if (const char* st = el.attribute("style").value(); *st) {
            Says s;
            read_decls(st, s);
            take(s);
        }
        if (const char* al = el.attribute("align").value(); *al) {
            const std::string a = lower(al);
            if (a == "center") c.align = Align::Center;
            else if (a == "right") c.align = Align::Right;
            else if (a == "justify") c.align = Align::Justify;
        }
    }

    void open(const Ctx& ctx) {
        if (m_open) return;
        m_open = true;
        m_cur = Block{};
        m_cur.kind = ctx.heading ? BlockKind::Heading : BlockKind::Para;
        m_cur.level = ctx.heading;
        m_cur.align = ctx.align;
        m_cur.indent = ctx.indent;
        m_cur.pre = ctx.pre;
        m_cur.chapter = m_chapter;
        for (auto& a : m_pending) m_cur.anchors.push_back(std::move(a));
        m_pending.clear();
    }

    void text(const char* s, const Ctx& ctx) {
        std::string t;
        if (ctx.pre) {
            t = s;
            for (auto& ch : t) if (ch == '\r') ch = '\n';
        } else {
            bool space = m_open && !m_cur.runs.empty() ? ends_space() : true;
            for (const char* p = s; *p; ++p) {
                if (is_ws(*p)) {
                    if (!space) { t += ' '; space = true; }
                } else {
                    t += *p;
                    space = false;
                }
            }
            if (t.empty() || (t == " " && !m_open)) return;
        }
        if (t.empty()) return;
        open(ctx);
        if (!m_cur.runs.empty()) {
            Run& last = m_cur.runs.back();
            if (!last.line_break && last.image.empty() && last.style == ctx.style) {
                last.text += t;
                return;
            }
        }
        m_cur.runs.push_back(Run{t, ctx.style, false, ""});
    }

    bool ends_space() const {
        for (auto it = m_cur.runs.rbegin(); it != m_cur.runs.rend(); ++it) {
            if (it->line_break) return true;
            if (!it->image.empty()) return false;
            if (!it->text.empty()) return it->text.back() == ' ';
        }
        return true;
    }

    void flush() {
        if (!m_open) return;
        m_open = false;
        Block b = std::move(m_cur);
        m_cur = Block{};
        auto& r = b.runs;
        if (!b.pre) {
            // Trim: leading space of the first text, trailing of the last; a
            // break right after a break's space; drop empties and trailing breaks.
            for (auto& run : r)
                if (!run.line_break && run.image.empty()) {
                    if (!run.text.empty() && run.text.front() == ' ') run.text.erase(0, 1);
                    break;
                } else if (!run.image.empty()) break;
            for (std::size_t i = 1; i < r.size(); ++i)
                if (r[i - 1].line_break && !r[i].text.empty() && r[i].text.front() == ' ')
                    r[i].text.erase(0, 1);
            for (std::size_t i = 0; i + 1 < r.size(); ++i)
                if (r[i + 1].line_break && !r[i].text.empty() && r[i].text.back() == ' ')
                    r[i].text.pop_back();
            for (auto it = r.rbegin(); it != r.rend(); ++it)
                if (!it->line_break && it->image.empty() && !it->text.empty()) {
                    if (it->text.back() == ' ') it->text.pop_back();
                    break;
                } else if (!it->image.empty()) break;
        }
        r.erase(std::remove_if(r.begin(), r.end(),
                               [](const Run& x) { return !x.line_break && x.image.empty() && x.text.empty(); }),
                r.end());
        while (!r.empty() && r.back().line_break) r.pop_back();
        while (!r.empty() && r.front().line_break) r.erase(r.begin());
        if (r.empty()) return;

        bool has_text = false, has_img = false;
        for (const auto& run : r) {
            if (!run.image.empty()) has_img = true;
            else if (!run.line_break && !trim(run.text).empty()) has_text = true;
        }
        if (!has_text && !has_img) return;
        if (!has_text && has_img && b.kind == BlockKind::Para) {
            // Images alone: one Image block each.
            bool firstimg = true;
            for (const auto& run : r) {
                if (run.image.empty()) continue;
                Block ib = b;
                ib.kind = BlockKind::Image;
                ib.runs = {run};
                if (!firstimg) ib.anchors.clear();
                firstimg = false;
                emit(std::move(ib));
            }
            return;
        }
        if (b.kind == BlockKind::Para && !has_img && is_break_text(block_text(b))) {
            b.kind = BlockKind::SceneBreak;
            const std::string t = trim(block_text(b));
            b.runs = {Run{t, 0, false, ""}};
            b.align = Align::Center;
        }
        emit(std::move(b));
    }

    void emit(Block&& b) {
        b.chapter = m_chapter;
        for (auto& a : m_pending) b.anchors.push_back(std::move(a));
        m_pending.clear();
        m_out.push_back(std::move(b));
    }

    struct List { bool ordered; int n; };

    const ClassMap&    m_cls;
    std::string        m_base;
    int                m_chapter;
    std::vector<Block>& m_out;
    Block              m_cur;
    bool               m_open = false;
    std::vector<List>  m_lists;
    std::vector<std::string> m_pending;   // ids waiting for the next block
    std::size_t        m_first;           // m_out's size when this chapter began
};

pugi::xml_node find_body(const pugi::xml_node& n) {
    for (auto c : n.children()) {
        if (c.type() != pugi::node_element) continue;
        if (!strcasecmp(local(c.name()), "body")) return c;
        if (auto b = find_body(c)) return b;
    }
    return {};
}

}  // namespace


// ── s014 m1b: scene breaks, whatever the book drew ─────────────────────────
namespace {
char32_t cp_at(const std::string& s, std::size_t& i) {
    const auto b = static_cast<unsigned char>(s[i]);
    const int n = b < 0x80 ? 1 : (b >> 5) == 0x6 ? 2 : (b >> 4) == 0xE ? 3 : (b >> 3) == 0x1E ? 4 : 0;
    if (n == 0 || i + n > s.size()) { ++i; return 0xFFFD; }
    char32_t c = n == 1 ? b : n == 2 ? (b & 0x1F) : n == 3 ? (b & 0x0F) : (b & 0x07);
    for (int k = 1; k < n; ++k) c = (c << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
    i += n;
    return c;
}
bool break_space(char32_t c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == 0xA0 || c == 0x2002 ||
           c == 0x2003 || c == 0x2009 || c == 0x200A || c == 0x202F;
}
// Ornaments core/Proof does not know (the reader's page rule stays as it is).
bool extra_ornament(char32_t c) {
    switch (c) {
        case 0x2726: case 0x2727: case 0x2756: case 0x25C6: case 0x25C7: case 0x2605: case 0x2606:
        case 0x269C: case 0x274B: case 0x273B: case 0x273C: case 0x2742: case 0x25CB: case 0x25CF:
        case 0x2666: case 0x25CA: case 0x204E: case 0x2051: case 0x203B: case 0x22B9: case 0x2740:
        case 0x273F: case 0x2724: case 0x2725: case 0x2748: case 0x2749: case 0x274A: case 0x2619:
        case 0x2767: case 0x2766: case 0x2042: case 0x2217: case 0x2731: case 0x2734: case 0x2736:
        case 0x00B0: case 0x2218: case 0x2219: case 0x25AA: case 0x25AB: case 0x2023: case 0x2043:
            return true;
        default: return false;
    }
}
bool long_dash(char32_t c) { return c == 0x2014 || c == 0x2015 || c == 0x2E3A || c == 0x2E3B; }
}  // namespace

bool is_break_text(const std::string& t) {
    if (is_scene_break(t)) return true;
    int marks = 0, orn = 0, dashes = 0, very_long = 0;
    for (std::size_t i = 0; i < t.size();) {
        const char32_t c = cp_at(t, i);
        if (break_space(c)) continue;
        if (++marks > 24) return false;
        if (extra_ornament(c) || c == '*' || c == '#' || c == '~' || c == 0x2022 || c == 0x00B7) ++orn;
        else if (long_dash(c)) { ++dashes; if (c != 0x2014) ++very_long; }
        else if (c == '-' || c == '_' || c == '=' || c == 0x2013 || c == '.') continue;
        else return false;
    }
    return orn > 0 || dashes >= 2 || very_long >= 1;
}

bool hints_break(const std::string& hint) {
    if (hint.empty()) return false;
    for (const char* w : {"scene", "divider", "separator", "ornament", "fleuron", "dinkus",
                          "asterism", "sectionbreak", "section-break", "section_break",
                          "textbreak", "breakline", "flourish", "squiggle", "dingbat"})
        if (hint.find(w) != std::string::npos) return true;
    // Whole words only for the short ones, and never a page break.
    if (hint.find("page") != std::string::npos || hint.find("pb") != std::string::npos) return false;
    std::size_t p = 0;
    while (p < hint.size()) {
        while (p < hint.size() && !std::isalnum(static_cast<unsigned char>(hint[p]))) ++p;
        std::size_t e = p;
        while (e < hint.size() && std::isalpha(static_cast<unsigned char>(hint[e]))) ++e;
        const std::string w = hint.substr(p, e - p);
        if (w == "break" || w == "sep" || w == "hr" || w == "orn" || w == "transition" || w == "rule")
            return true;
        while (e < hint.size() && std::isalnum(static_cast<unsigned char>(hint[e]))) ++e;
        p = e > p ? e : p + 1;
    }
    return false;
}

Size image_size(const std::string& d) {
    auto u8 = [&](std::size_t i) { return static_cast<unsigned>(static_cast<unsigned char>(d[i])); };
    auto be16 = [&](std::size_t i) { return (u8(i) << 8) | u8(i + 1); };
    auto le16 = [&](std::size_t i) { return u8(i) | (u8(i + 1) << 8); };
    Size s;
    if (d.size() >= 24 && d.compare(0, 8, "\x89PNG\r\n\x1a\n", 8) == 0) {
        s.w = int((be16(16) << 16) | be16(18));
        s.h = int((be16(20) << 16) | be16(22));
    } else if (d.size() >= 10 && (d.compare(0, 6, "GIF87a") == 0 || d.compare(0, 6, "GIF89a") == 0)) {
        s.w = int(le16(6));
        s.h = int(le16(8));
    } else if (d.size() >= 4 && u8(0) == 0xFF && u8(1) == 0xD8) {
        std::size_t i = 2;
        while (i + 8 < d.size()) {
            if (u8(i) != 0xFF) { ++i; continue; }
            const unsigned m = u8(i + 1);
            if (m == 0xFF) { ++i; continue; }
            if (m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7)) { i += 2; continue; }
            if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
                s.h = int(be16(i + 5));
                s.w = int(be16(i + 7));
                break;
            }
            i += 2 + be16(i + 2);
        }
    } else if (d.size() >= 30 && d.compare(0, 4, "RIFF") == 0 && d.compare(8, 4, "WEBP") == 0) {
        if (d.compare(12, 4, "VP8X") == 0) {
            s.w = int(1 + (u8(24) | (u8(25) << 8) | (u8(26) << 16)));
            s.h = int(1 + (u8(27) | (u8(28) << 8) | (u8(29) << 16)));
        } else if (d.compare(12, 4, "VP8 ") == 0) {
            s.w = int(le16(26) & 0x3FFF);
            s.h = int(le16(28) & 0x3FFF);
        } else if (d.compare(12, 4, "VP8L") == 0 && d.size() >= 25) {
            const unsigned b = u8(21) | (u8(22) << 8) | (u8(23) << 16) | (u8(24) << 24);
            s.w = int((b & 0x3FFF) + 1);
            s.h = int(((b >> 14) & 0x3FFF) + 1);
        }
    }
    else if (d.find("<svg") != std::string::npos) {
        // width / height in px (or bare numbers), else the viewBox.
        const std::size_t at = d.find("<svg");
        const std::size_t end = d.find('>', at);
        const std::string tag = d.substr(at, end == std::string::npos ? 400 : end - at);
        auto attr = [&](const char* n) -> double {
            const std::string key = std::string(" ") + n + "=";
            const std::size_t k = tag.find(key);
            if (k == std::string::npos) return 0;
            const std::size_t v = k + key.size() + 1;
            char* stop = nullptr;
            const double x = std::strtod(tag.c_str() + v, &stop);
            if (stop && (*stop == '"' || *stop == '\'' || !std::strncmp(stop, "px", 2))) return x;
            return 0;
        };
        s.w = int(attr("width"));
        s.h = int(attr("height"));
        if (s.w <= 0 || s.h <= 0) {
            const std::size_t k = tag.find("viewBox=");
            if (k != std::string::npos) {
                double v[4] = {0, 0, 0, 0};
                const char* p = tag.c_str() + k + 9;
                for (double& x : v) {
                    char* stop = nullptr;
                    x = std::strtod(p, &stop);
                    if (stop == p) break;
                    p = stop;
                    while (*p == ',' || *p == ' ') ++p;
                }
                s.w = int(v[2]);
                s.h = int(v[3]);
            }
        }
    }
    if (s.w <= 0 || s.h <= 0) s = Size{};
    return s;
}

void normalize_breaks(Doc& doc, const std::function<Size(const std::string&)>& size_of) {
    auto& bl = doc.blocks;
    std::map<std::string, int> uses;
    for (const auto& b : bl)
        if (b.kind == BlockKind::Image && !b.runs.empty()) ++uses[b.runs[0].image];

    for (auto& b : bl) {
        if (b.kind == BlockKind::Image && !b.runs.empty()) {
            const Run& r = b.runs[0];
            if (r.image == doc.cover) continue;
            bool orn = hints_break(r.hint);
            if (!orn) {
                const Size s = size_of(r.image);
                if (s.w && s.h)
                    orn = (s.w <= 96 && s.h <= 96) || (s.h <= 150 && s.w >= 2 * s.h) ||
                          (uses[r.image] >= 2 && s.h <= 200);
            }
            if (orn) b.kind = BlockKind::SceneBreak;
        }
        if (b.kind == BlockKind::SceneBreak) {
            b.runs = {Run{"* * *", 0, false, ""}};
            b.align = Align::Center;
            b.indent = 0;
            b.pre = false;
        }
    }

    // Decoration, not a break: at a chapter's start, after a heading, after
    // another break, or at a chapter's end. A dropped first block hands its
    // page break to the next one.
    std::vector<Block> out;
    out.reserve(bl.size());
    bool carry = false;
    std::vector<std::string> carry_ids;
    for (std::size_t i = 0; i < bl.size(); ++i) {
        Block& b = bl[i];
        if (b.kind == BlockKind::SceneBreak) {
            const bool chapter_start = out.empty() || out.back().chapter != b.chapter || b.page_break;
            const bool after = !out.empty() && (out.back().kind == BlockKind::Heading ||
                                                out.back().kind == BlockKind::SceneBreak);
            const bool chapter_end = i + 1 == bl.size() || bl[i + 1].chapter != b.chapter ||
                                     bl[i + 1].page_break;
            if (chapter_start || after || chapter_end) {
                carry = carry || b.page_break;
                if (chapter_end && !out.empty() && out.back().chapter == b.chapter)
                    for (auto& a : b.anchors) out.back().anchors.push_back(std::move(a));
                else
                    for (auto& a : b.anchors) carry_ids.push_back(std::move(a));
                continue;
            }
        }
        if (carry) { b.page_break = true; carry = false; }
        if (!carry_ids.empty()) {
            b.anchors.insert(b.anchors.begin(), carry_ids.begin(), carry_ids.end());
            carry_ids.clear();
        }
        out.push_back(std::move(b));
    }
    // A break left just before a heading (the next scene is a new chapter
    // heading in the same file) is decoration too.
    std::vector<Block> fin;
    fin.reserve(out.size());
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (out[i].kind == BlockKind::SceneBreak && i + 1 < out.size() &&
            out[i + 1].kind == BlockKind::Heading) {
            for (auto& a : out[i].anchors) out[i + 1].anchors.push_back(std::move(a));
            continue;
        }
        fin.push_back(std::move(out[i]));
    }
    bl = std::move(fin);
}


// ── s014 m2: the cover and the TOC ─────────────────────────────────────────
void place_cover(Doc& doc) {
    if (doc.cover.empty()) return;
    for (auto& b : doc.blocks)
        for (const auto& r : b.runs)
            if (r.image == doc.cover) {
                if (b.kind == BlockKind::Image) b.cover = true;
                return;   // a chapter already shows it
            }
    Block c;
    c.kind = BlockKind::Image;
    c.runs = {Run{"", 0, false, doc.cover}};
    c.align = Align::Center;
    c.cover = true;
    if (!doc.blocks.empty()) doc.blocks.front().page_break = true;
    doc.blocks.insert(doc.blocks.begin(), std::move(c));
}

void apply_toc(Doc& doc) {
    for (const auto& e : doc.toc) {
        if (e.spine < 0) continue;
        Block* target = nullptr;
        for (auto& b : doc.blocks) {
            if (b.chapter != e.spine) continue;
            if (e.fragment.empty()) {
                if (b.kind == BlockKind::Image) continue;   // a picture above the title
                target = &b;
                break;
            }
            if (std::find(b.anchors.begin(), b.anchors.end(), e.fragment) != b.anchors.end()) {
                target = &b;
                break;
            }
        }
        if (!target || target->kind != BlockKind::Para || target->pre) continue;
        const std::string t = trim(block_text(*target));
        if (t.empty() || t.size() > 120) continue;   // a paragraph of prose, not a title
        target->kind = BlockKind::Heading;
        target->level = std::min(e.depth + 1, 6);
        target->indent = 0;
    }
}

Inches fit_inches(Size px, double max_w, double max_h) {
    Inches in;
    if (px.w <= 0 || px.h <= 0) { in.w = 4; in.h = 3; }
    else { in.w = px.w / 96.0; in.h = px.h / 96.0; }
    if (in.w > max_w) { in.h *= max_w / in.w; in.w = max_w; }
    if (in.h > max_h) { in.w *= max_h / in.h; in.h = max_h; }
    return in;
}

// ── Public ─────────────────────────────────────────────────────────────────
std::string block_text(const Block& b) {
    std::string s;
    for (const auto& r : b.runs) s += r.line_break ? std::string("\n") : r.text;
    return s;
}

bool build_chapter(const std::string& xhtml, const std::string& base,
                   const std::string& css, int chapter, std::vector<Block>& out) {
    pugi::xml_document doc;
    const std::string src = fix_entities(xhtml);
    const auto res = doc.load_buffer(src.data(), src.size(),
                                     pugi::parse_default | pugi::parse_ws_pcdata);
    pugi::xml_node root = find_body(doc);
    if (!root) root = doc;   // a fragment, or a body we could not find
    if (!res && !root.first_child()) return false;

    const ClassMap cls = read_css(css);
    Walker w(cls, base, chapter, out);
    w.walk(root, Ctx{});
    w.finish();
    return static_cast<bool>(res);
}

Doc build(const Book& book) {
    Doc d;
    d.meta = book.meta();
    d.cover = book.cover_path();

    std::string css;
    for (const auto& m : book.manifest())
        if (m.media_type == "text/css")
            if (auto bytes = book.read(m.path)) { css += *bytes; css += '\n'; }

    d.toc = book.toc();
    std::string nav;   // the EPUB 3 nav document: the Contents index replaces it
    for (const auto& m : book.manifest())
        if ((" " + m.properties + " ").find(" nav ") != std::string::npos) nav = m.path;

    const auto& spine = book.spine();
    for (std::size_t i = 0; i < spine.size(); ++i) {
        const auto& s = spine[i];
        if (s.path.empty() || s.path == nav) continue;
        const std::string mt = s.media_type;
        if (mt != "application/xhtml+xml" && mt != "text/html" && !mt.empty()) continue;
        auto bytes = book.read(s.path);
        if (!bytes) { d.warnings.push_back(s.path + ": " + book.error()); continue; }
        const std::size_t before = d.blocks.size();
        if (!build_chapter(*bytes, s.path, css, static_cast<int>(i), d.blocks))
            d.warnings.push_back(s.path + ": did not parse cleanly");
        if (d.blocks.size() > before && before > 0) d.blocks[before].page_break = true;
    }
    std::map<std::string, Size> sizes;
    normalize_breaks(d, [&](const std::string& path) {
        auto it = sizes.find(path);
        if (it != sizes.end()) return it->second;
        Size sz;
        if (auto bytes = book.read(path)) sz = image_size(*bytes);
        return sizes[path] = sz;
    });
    place_cover(d);
    apply_toc(d);
    return d;
}

const char* format_ext(Format f) {
    switch (f) {
        case Format::Odt:  return "odt";
        case Format::Rtf:  return "rtf";
        case Format::Docx: return "docx";
    }
    return "";
}

const char* format_label(Format f) {
    switch (f) {
        case Format::Odt:  return "OpenDocument Text (.odt)";
        case Format::Rtf:  return "Rich Text (.rtf)";
        case Format::Docx: return "Word (.docx)";
    }
    return "";
}

std::optional<Format> format_from_name(const std::string& s) {
    std::string n = lower(trim(s));
    if (!n.empty() && n[0] == '.') n.erase(0, 1);
    for (Format f : all_formats())
        if (n == format_ext(f)) return f;
    return std::nullopt;
}

std::vector<Format> all_formats() { return {Format::Odt, Format::Rtf, Format::Docx}; }

std::string output_path(const std::string& in, const std::string& out_dir, Format f) {
    const fs::path p(in);
    const fs::path dir = out_dir.empty() ? p.parent_path() : fs::path(out_dir);
    return (dir / (p.stem().string() + "." + format_ext(f))).string();
}

std::optional<std::vector<Format>> formats_from_list(const std::string& list) {
    std::vector<Format> out;
    if (lower(trim(list)) == "all") return all_formats();
    std::size_t p = 0;
    while (p <= list.size()) {
        std::size_t c = list.find(',', p);
        if (c == std::string::npos) c = list.size();
        const std::string one = trim(list.substr(p, c - p));
        p = c + 1;
        if (one.empty()) continue;
        auto f = format_from_name(one);
        if (!f) return std::nullopt;
        if (std::find(out.begin(), out.end(), *f) == out.end()) out.push_back(*f);
    }
    if (out.empty()) return std::nullopt;
    return out;
}

BatchPlan plan_batch(const std::vector<std::string>& inputs, const std::vector<Format>& formats,
                     const std::string& out_dir, bool force) {
    BatchPlan plan;
    // (epub, the folder it was found under -- "" when named on its own)
    std::vector<std::pair<std::string, std::string>> books;
    std::set<std::string> seen;
    for (const auto& in : inputs) {
        std::error_code ec;
        const fs::path p(in);
        if (fs::is_directory(p, ec)) {
            for (const auto& e : scan_epubs(in))
                if (seen.insert(fs::weakly_canonical(e, ec).string()).second) books.emplace_back(e, in);
        } else if (fs::is_regular_file(p, ec) && lower(p.extension().string()) == ".epub") {
            if (seen.insert(fs::weakly_canonical(p, ec).string()).second) books.emplace_back(in, "");
        } else if (!fs::exists(p, ec)) {
            plan.errors.push_back(in + ": no such file or folder");
        } else {
            plan.errors.push_back(in + ": not an .epub or a folder");
        }
    }
    std::set<std::string> outs;
    for (const auto& [book, root] : books) {
        for (Format f : formats) {
            std::string dir;
            if (out_dir.empty()) {
                dir = fs::path(book).parent_path().string();
            } else if (!root.empty()) {
                std::error_code ec;
                const fs::path rel = fs::relative(fs::path(book).parent_path(), root, ec);
                dir = (fs::path(out_dir) / (ec || rel == "." ? fs::path() : rel)).lexically_normal().string();
            } else {
                dir = out_dir;
            }
            std::string out = output_path(book, dir, f);
            for (int n = 2; outs.count(out); ++n) {
                const fs::path o(output_path(book, dir, f));
                out = (o.parent_path() / (o.stem().string() + "_" + std::to_string(n) + o.extension().string())).string();
            }
            outs.insert(out);
            Job j{book, out, f, false};
            if (!force) {
                std::error_code e1, e2;
                const auto tout = fs::last_write_time(out, e1);
                const auto tin = fs::last_write_time(book, e2);
                j.skip = !e1 && !e2 && tout >= tin;
            }
            plan.jobs.push_back(std::move(j));
        }
    }
    return plan;
}

std::string prefs_to_json(const Prefs& p) {
    nlohmann::json j;
    j["formats"] = nlohmann::json::array();
    for (Format f : p.formats) j["formats"].push_back(format_ext(f));
    j["american"] = p.american;
    j["to_folder"] = p.to_folder;
    j["folder"] = p.folder;
    j["force"] = p.force;
    return j.dump(2) + "\n";
}

bool prefs_from_json(const std::string& text, Prefs& p) {
    const auto j = nlohmann::json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return false;
    if (auto it = j.find("formats"); it != j.end() && it->is_array()) {
        std::vector<Format> fs;
        for (const auto& v : *it)
            if (v.is_string())
                if (auto f = format_from_name(v.get<std::string>()); f && std::find(fs.begin(), fs.end(), *f) == fs.end())
                    fs.push_back(*f);
        if (!fs.empty()) p.formats = fs;
    }
    auto flag = [&](const char* k, bool& out) {
        if (auto it = j.find(k); it != j.end() && it->is_boolean()) out = it->get<bool>();
    };
    flag("american", p.american);
    flag("to_folder", p.to_folder);
    flag("force", p.force);
    if (auto it = j.find("folder"); it != j.end() && it->is_string()) p.folder = it->get<std::string>();
    return true;
}

std::string xml_escape(const std::string& s) {
    std::string o;
    o.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '&': o += "&amp;"; break;
            case '<': o += "&lt;"; break;
            case '>': o += "&gt;"; break;
            case '"': o += "&quot;"; break;
            default:
                if (c < 0x20 && c != '\t' && c != '\n' && c != '\r') break;   // illegal in XML 1.0
                o += static_cast<char>(c);
        }
    }
    return o;
}

bool convert_file(const std::string& in, const std::string& out, Format f, std::string& err) {
    return convert_file(in, out, f, Options{}, err, nullptr);
}

bool convert_file(const std::string& in, const std::string& out, Format f, const Options& opt,
                  std::string& err, AmericanStats* stats) {
    Book book;
    if (!book.open(in)) { err = book.error(); return false; }
    Doc doc = build(book);
    if (opt.american) {
        const AmericanStats st = americanize(doc);
        if (stats) *stats = st;
    }
    std::string bytes;
    switch (f) {
        case Format::Odt:  bytes = to_odt(doc, book, err); break;
        case Format::Rtf:  bytes = to_rtf(doc, book, err); break;
        case Format::Docx: bytes = to_docx(doc, book, err); break;
    }
    if (bytes.empty()) { if (err.empty()) err = "nothing written"; return false; }

    std::error_code ec;
    const fs::path outp(out);
    if (outp.has_parent_path()) fs::create_directories(outp.parent_path(), ec);
    const std::string tmp = out + ".tmp";
    {
        std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
        if (!o) { err = "cannot write '" + tmp + "'"; return false; }
        o.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!o) { err = "write failed on '" + tmp + "'"; fs::remove(tmp, ec); return false; }
    }
    fs::rename(tmp, out, ec);
    if (ec) { err = "cannot rename to '" + out + "': " + ec.message(); fs::remove(tmp, ec); return false; }
    return true;
}

}  // namespace kaflip::core::convert

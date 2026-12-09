// core/Convert -- the RTF writer (s014 m3).
//
// The same plain manuscript as the ODT, in RTF 1.9 that Word and LibreOffice
// both read: a stylesheet with the same names (Text Body, First Paragraph,
// Heading 1-6 with outline levels, Scene Break, Quotations, Preformatted
// Text, Figure), every paragraph carrying its style's formatting too (RTF
// readers want both). A chapter starts with \pagebb. Text outside ASCII is
// \uN? (\uc1). Pictures: PNG and JPEG embed as \pngblip / \jpegblip, sized
// like the ODT's (the cover fills the page); GIF / WebP / SVG have no RTF
// form and are left out. The Contents is a Word TOC field whose result is
// filled with the headings (Word / LibreOffice refresh its page numbers).
#include "core/Convert.hpp"

#include <algorithm>
#include <cstdio>
#include <sstream>

namespace kaflip::core::convert {

namespace {

constexpr int kTwips = 1440;   // per inch

// Style numbers in the stylesheet.
enum : int {
    sNormal = 0, sBody = 1, sFirst = 2, sHead1 = 3 /* .. sHead1+5 */, sBreak = 9, sQuote = 10,
    sPre = 11, sFigure = 12, sTocHead = 13, sToc1 = 14 /* .. 16 */,
};

const char* kHeadSize[] = {"", "\\fs36", "\\fs32", "\\fs28", "\\fs26", "\\fs24", "\\fs24\\i"};

// The paragraph formatting of a style -- written in the stylesheet and again
// on every paragraph that uses it.
std::string style_fmt(int s) {
    switch (s) {
        case sBody:   return "\\s1\\fi432\\sl276\\slmult1\\widctlpar";
        case sFirst:  return "\\s2\\fi0\\sl276\\slmult1\\widctlpar";
        case sBreak:  return "\\s9\\qc\\sb240\\sa240\\keepn";
        case sQuote:  return "\\s10\\li576\\ri576\\sb86\\sa86\\sl276\\slmult1";
        case sPre:    return "\\s11";
        case sFigure: return "\\s12\\qc\\sb115\\sa115";
        case sTocHead: return "\\s13\\qc\\sb864\\sa432\\keepn";
        default: break;
    }
    if (s >= sHead1 && s < sHead1 + 6) {
        const int l = s - sHead1 + 1;
        return "\\s" + std::to_string(s) + "\\outlinelevel" + std::to_string(l - 1) + "\\keepn" +
               (l == 1 ? "\\qc\\sb864\\sa432" : "\\sb360\\sa173");
    }
    if (s >= sToc1 && s < sToc1 + 3) {
        const int l = s - sToc1;
        return "\\s" + std::to_string(s) + "\\li" + std::to_string(360 * l) + "\\sa58\\tqr\\tldot\\tx" +
               std::to_string(9360 - 360 * l);
    }
    return "\\s0";
}
// The character formatting of a style.
std::string style_chr(int s) {
    if (s >= sHead1 && s < sHead1 + 6) return std::string("\\b") + kHeadSize[s - sHead1 + 1];
    if (s == sTocHead) return "\\b\\fs32";
    if (s == sPre) return "\\f1\\fs20";
    return "";
}

// Text -> RTF: escapes, \uN? for everything past ASCII, tabs and newlines.
void put_text(std::ostringstream& o, const std::string& s) {
    for (std::size_t i = 0; i < s.size();) {
        const auto b = static_cast<unsigned char>(s[i]);
        const int n = b < 0x80 ? 1 : (b >> 5) == 0x6 ? 2 : (b >> 4) == 0xE ? 3 : (b >> 3) == 0x1E ? 4 : 1;
        char32_t c = n == 1 ? b : n == 2 ? (b & 0x1F) : n == 3 ? (b & 0x0F) : (b & 0x07);
        for (int k = 1; k < n && i + k < s.size(); ++k) c = (c << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
        i += static_cast<std::size_t>(n);
        if (c == '\\' || c == '{' || c == '}') { o << '\\' << char(c); continue; }
        if (c == '\t') { o << "\\tab "; continue; }
        if (c == '\n') { o << "\\line "; continue; }
        if (c == 0xA0) { o << "\\~"; continue; }
        if (c < 0x20) continue;
        if (c < 0x80) { o << char(c); continue; }
        auto u = [&](unsigned v) { o << "\\u" << static_cast<int>(static_cast<short>(v)) << '?'; };
        if (c >= 0x10000) {   // a surrogate pair
            const char32_t x = c - 0x10000;
            u(0xD800 + (x >> 10));
            u(0xDC00 + (x & 0x3FF));
        } else {
            u(static_cast<unsigned>(c));
        }
    }
}

std::string run_fmt(unsigned bits) {
    std::string f;
    if (bits & kBold) f += "\\b";
    if (bits & kItalic) f += "\\i";
    if (bits & kUnderline) f += "\\ul";
    if (bits & kStrike) f += "\\strike";
    if (bits & kSuper) f += "\\super";
    else if (bits & kSub) f += "\\sub";
    if (bits & kSmallCaps) f += "\\scaps";
    return f;
}

const char* align_word(Align a) {
    switch (a) {
        case Align::Left: return "\\ql";
        case Align::Center: return "\\qc";
        case Align::Right: return "\\qr";
        case Align::Justify: return "\\qj";
        case Align::Default: break;
    }
    return "";
}

class RtfWriter {
public:
    RtfWriter(const Doc& d, const Book& b) : m_doc(d), m_book(b) {}

    std::string write() {
        std::ostringstream o;
        o << "{\\rtf1\\ansi\\ansicpg1252\\deff0\\uc1\n"
             "{\\fonttbl{\\f0\\froman\\fprq2 Liberation Serif;}{\\f1\\fmodern\\fprq1 Liberation Mono;}}\n"
             "{\\colortbl;}\n{\\stylesheet\n";
        auto def = [&](int s, const char* name, int next) {
            o << "{" << style_fmt(s) << "\\f0\\fs24" << style_chr(s) << "\\snext" << next << " " << name << ";}\n";
        };
        def(sNormal, "Normal", sNormal);
        def(sBody, "Text Body", sBody);
        def(sFirst, "First Paragraph", sBody);
        for (int l = 1; l <= 6; ++l) def(sHead1 + l - 1, ("Heading " + std::to_string(l)).c_str(), sFirst);
        def(sBreak, "Scene Break", sFirst);
        def(sQuote, "Quotations", sQuote);
        def(sPre, "Preformatted Text", sPre);
        def(sFigure, "Figure", sFirst);
        def(sTocHead, "Contents Heading", sToc1);
        for (int l = 1; l <= 3; ++l) def(sToc1 + l - 1, ("toc " + std::to_string(l)).c_str(), sToc1 + l - 1);
        o << "}\n";
        info(o);
        // US Letter, 1 in margins.
        o << "\\paperw12240\\paperh15840\\margl1440\\margr1440\\margt1440\\margb1440\\widowctrl\\deflang1033\n";

        const std::size_t toc_at = (!m_doc.blocks.empty() && m_doc.blocks[0].cover) ? 1 : 0;
        bool want_toc = false;
        for (const auto& b : m_doc.blocks)
            if (b.kind == BlockKind::Heading && b.level <= 3) want_toc = true;

        bool first = true, force_break = false;
        for (std::size_t bi = 0; bi < m_doc.blocks.size(); ++bi) {
            if (want_toc && bi == toc_at) { toc(o, bi > 0); force_break = true; }
            const Block& b = m_doc.blocks[bi];
            const bool brk = b.page_break || force_break;
            force_break = false;
            if (brk) first = true;
            if (b.kind == BlockKind::Image) {
                const std::string pic = b.runs.empty() ? "" : picture(b.runs[0].image, b.cover);
                if (!pic.empty()) {
                    para_open(o, sFigure, brk, Align::Default, 0);
                    o << pic << "\\par}\n";
                } else if (brk) {
                    force_break = true;
                }
                first = true;
                continue;
            }
            int s = sBody;
            switch (b.kind) {
                case BlockKind::Heading: s = sHead1 + std::clamp(b.level, 1, 6) - 1; break;
                case BlockKind::SceneBreak: s = sBreak; break;
                default:
                    s = b.pre ? sPre : b.indent > 0 ? sQuote : first ? sFirst : sBody;
            }
            para_open(o, s, brk, b.kind == BlockKind::SceneBreak ? Align::Default : b.align,
                      b.kind == BlockKind::Para ? b.indent : 0);
            for (const auto& r : b.runs) {
                if (r.line_break) { o << "\\line "; continue; }
                if (!r.image.empty()) { o << picture(r.image, false); continue; }
                if (r.text.empty()) continue;
                const std::string f = run_fmt(r.style);
                if (!f.empty()) o << "{" << f << " ";
                put_text(o, r.text);
                if (!f.empty()) o << "}";
            }
            o << "\\par}\n";
            first = b.kind != BlockKind::Para || b.pre;
        }
        if (want_toc && toc_at >= m_doc.blocks.size()) toc(o, toc_at > 0);
        o << "}\n";
        return o.str();
    }

private:
    void para_open(std::ostringstream& o, int s, bool brk, Align al, int indent) {
        o << "{\\pard\\plain" << style_fmt(s);
        if (brk) o << "\\pagebb";
        o << align_word(al);
        if (indent > 1) o << "\\li" << 576 * indent << "\\ri576";
        o << "\\f0\\fs24" << style_chr(s) << " ";
    }

    void info(std::ostringstream& o) {
        const BookMeta& m = m_doc.meta;
        o << "{\\info";
        if (!m.title.empty()) { o << "{\\title "; put_text(o, m.title); o << "}"; }
        if (!m.creators.empty()) {
            std::string all;
            for (const auto& c : m.creators) all += (all.empty() ? "" : ", ") + c;
            o << "{\\author "; put_text(o, all); o << "}";
        }
        o << "{\\doccomm Converted by Ka-flip}}\n";
    }

    // A Word TOC field over headings 1-3, its result filled with them.
    void toc(std::ostringstream& o, bool after_cover) {
        para_open(o, sTocHead, after_cover, Align::Default, 0);
        o << "Contents\\par}\n";
        o << "{\\field{\\*\\fldinst { TOC \\\\o \"1-3\" \\\\h \\\\z \\\\u }}{\\fldrslt\n";
        for (const auto& b : m_doc.blocks) {
            if (b.kind != BlockKind::Heading || b.level > 3) continue;
            std::string t = block_text(b);
            for (auto& c : t) if (c == '\n') c = ' ';
            para_open(o, sToc1 + b.level - 1, false, Align::Default, 0);
            put_text(o, t);
            o << "\\tab\\par}\n";
        }
        o << "}}\n";
    }

    // \pict for a PNG / JPEG, "" otherwise.
    std::string picture(const std::string& path, bool cover) {
        auto bytes = m_book.read(path);
        if (!bytes || bytes->empty()) return "";
        std::string mt = m_book.media_type_of(path);
        if (mt.empty()) mt = media_type_for_ext(path);
        const char* blip = mt == "image/png" ? "\\pngblip" : mt == "image/jpeg" ? "\\jpegblip" : nullptr;
        if (!blip) { ++m_skipped; return ""; }
        const Size px = image_size(*bytes);
        Inches in = fit_inches(px, 6.5, cover ? 8.8 : 8.0);
        if (cover && px.w > 0 && px.h > 0) {
            const double k = std::min(6.5 / px.w, 8.8 / px.h);
            in = Inches{px.w * k, px.h * k};
        }
        std::ostringstream o;
        o << "{\\pict" << blip << "\\picw" << (px.w > 0 ? px.w : 384) << "\\pich" << (px.h > 0 ? px.h : 288)
          << "\\picwgoal" << int(in.w * kTwips + 0.5) << "\\pichgoal" << int(in.h * kTwips + 0.5) << "\n";
        static const char* hx = "0123456789abcdef";
        std::string line;
        for (std::size_t i = 0; i < bytes->size(); ++i) {
            const auto c = static_cast<unsigned char>((*bytes)[i]);
            line += hx[c >> 4];
            line += hx[c & 15];
            if (line.size() >= 128) { o << line << "\n"; line.clear(); }
        }
        o << line << "}";
        return o.str();
    }

    const Doc&  m_doc;
    const Book& m_book;

public:
    int m_skipped = 0;   // pictures with no RTF form
};

}  // namespace

std::string to_rtf(const Doc& doc, const Book& book, std::string& /*err*/) {
    RtfWriter w(doc, book);
    return w.write();
}

}  // namespace kaflip::core::convert

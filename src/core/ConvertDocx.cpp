// core/Convert -- the DOCX writer (s014 m4).
//
// The same plain manuscript as the ODT and RTF, as WordprocessingML:
//   [Content_Types].xml, _rels/.rels, docProps/core.xml + app.xml,
//   word/document.xml, word/styles.xml, word/settings.xml,
//   word/_rels/document.xml.rels, word/media/<n>_<name>.
// Styles use Word's own ids where Word has the style (Normal, BodyText,
// Heading1-6 with outline levels, Quote, HTMLPreformatted, TOCHeading,
// TOC1-3, Hyperlink) and ours for the rest (FirstParagraph, SceneBreak,
// Figure). A chapter starts with pageBreakBefore. Pictures: PNG / JPEG / GIF
// as inline drawings sized like the ODT (the cover fills the page); SVG and
// WebP are left out (older Word cannot show them without a fallback).
// The Contents is a TOC field whose result is filled with links to
// bookmarks on the headings; settings ask Word to update fields on open,
// which fills in the page numbers.
#include "core/Convert.hpp"
#include "core/ZipWrite.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <sstream>

namespace kaflip::core::convert {

namespace {

constexpr long kEmu = 914400;   // per inch

constexpr const char* kW =
    "xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
    "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" "
    "xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\" "
    "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
    "xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\"";

struct Media { std::string name, ext, bytes; Size px; };

// Text -> runs' inner XML: tabs and newlines as their elements.
void put_t(std::ostringstream& o, const std::string& t, const std::string& rpr) {
    std::string buf;
    auto flush = [&] {
        if (buf.empty()) return;
        o << "<w:r>" << rpr << "<w:t xml:space=\"preserve\">" << xml_escape(buf) << "</w:t></w:r>";
        buf.clear();
    };
    for (char c : t) {
        if (c == '\t') { flush(); o << "<w:r>" << rpr << "<w:tab/></w:r>"; }
        else if (c == '\n') { flush(); o << "<w:r>" << rpr << "<w:br/></w:r>"; }
        else buf += c;
    }
    flush();
}

std::string rpr(unsigned bits) {
    if (!bits) return "";
    std::string f = "<w:rPr>";
    if (bits & kBold) f += "<w:b/><w:bCs/>";
    if (bits & kItalic) f += "<w:i/><w:iCs/>";
    if (bits & kSmallCaps) f += "<w:smallCaps/>";
    if (bits & kStrike) f += "<w:strike/>";
    if (bits & kUnderline) f += "<w:u w:val=\"single\"/>";
    if (bits & kSuper) f += "<w:vertAlign w:val=\"superscript\"/>";
    else if (bits & kSub) f += "<w:vertAlign w:val=\"subscript\"/>";
    return f + "</w:rPr>";
}

const char* jc(Align a) {
    switch (a) {
        case Align::Left: return "left";
        case Align::Center: return "center";
        case Align::Right: return "right";
        case Align::Justify: return "both";
        case Align::Default: break;
    }
    return "";
}

class DocxWriter {
public:
    DocxWriter(const Doc& d, const Book& b) : m_doc(d), m_book(b) {}

    const std::vector<Media>& media() const { return m_media; }

    std::string document() {
        // Bookmarks for the headings the Contents lists.
        int bm = 0;
        for (const auto& b : m_doc.blocks)
            if (b.kind == BlockKind::Heading && b.level <= 3) m_bookmark[&b] = ++bm;

        std::ostringstream o;
        o << "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<w:document " << kW << "><w:body>\n";
        const std::size_t toc_at = (!m_doc.blocks.empty() && m_doc.blocks[0].cover) ? 1 : 0;
        const bool want_toc = bm > 0;
        bool first = true, force_break = false;
        for (std::size_t bi = 0; bi < m_doc.blocks.size(); ++bi) {
            if (want_toc && bi == toc_at) { toc(o, bi > 0); force_break = true; }
            const Block& b = m_doc.blocks[bi];
            const bool brk = b.page_break || force_break;
            force_break = false;
            if (brk) first = true;
            if (b.kind == BlockKind::Image) {
                const std::string pic = b.runs.empty() ? "" : drawing(b.runs[0].image, b.cover);
                if (!pic.empty()) {
                    ppr(o, "Figure", brk, Align::Default, 0);
                    o << pic << "</w:p>\n";
                } else if (brk) {
                    force_break = true;
                }
                first = true;
                continue;
            }
            std::string style;
            switch (b.kind) {
                case BlockKind::Heading: style = "Heading" + std::to_string(std::clamp(b.level, 1, 6)); break;
                case BlockKind::SceneBreak: style = "SceneBreak"; break;
                default: style = b.pre ? "HTMLPreformatted" : b.indent > 0 ? "Quote" : first ? "FirstParagraph" : "BodyText";
            }
            ppr(o, style, brk, b.kind == BlockKind::SceneBreak ? Align::Default : b.align,
                b.kind == BlockKind::Para ? b.indent : 0);
            auto mark = m_bookmark.find(&b);
            if (mark != m_bookmark.end())
                o << "<w:bookmarkStart w:id=\"" << mark->second << "\" w:name=\"_Toc" << mark->second << "\"/>";
            for (const auto& r : b.runs) {
                if (r.line_break) { o << "<w:r><w:br/></w:r>"; continue; }
                if (!r.image.empty()) { o << drawing(r.image, false); continue; }
                if (!r.text.empty()) put_t(o, r.text, rpr(r.style));
            }
            if (mark != m_bookmark.end()) o << "<w:bookmarkEnd w:id=\"" << mark->second << "\"/>";
            o << "</w:p>\n";
            first = b.kind != BlockKind::Para || b.pre;
        }
        if (want_toc && toc_at >= m_doc.blocks.size()) toc(o, toc_at > 0);
        o << "<w:sectPr><w:pgSz w:w=\"12240\" w:h=\"15840\"/><w:pgMar w:top=\"1440\" w:right=\"1440\" "
             "w:bottom=\"1440\" w:left=\"1440\" w:header=\"720\" w:footer=\"720\" w:gutter=\"0\"/></w:sectPr>\n";
        o << "</w:body></w:document>\n";
        return o.str();
    }

    std::string rels() const {
        std::ostringstream o;
        o << "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
             "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
             "<Relationship Id=\"rIdStyles\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>"
             "<Relationship Id=\"rIdSettings\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/settings\" Target=\"settings.xml\"/>";
        for (std::size_t i = 0; i < m_media.size(); ++i)
            o << "<Relationship Id=\"rIdImg" << i + 1
              << "\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/image\" Target=\"media/"
              << xml_escape(m_media[i].name) << "\"/>";
        o << "</Relationships>\n";
        return o.str();
    }

private:
    void ppr(std::ostringstream& o, const std::string& style, bool brk, Align al, int indent) {
        o << "<w:p><w:pPr><w:pStyle w:val=\"" << style << "\"/>";
        if (brk) o << "<w:pageBreakBefore/>";
        if (indent > 1) o << "<w:ind w:left=\"" << 576 * indent << "\" w:right=\"576\"/>";
        if (al != Align::Default) o << "<w:jc w:val=\"" << jc(al) << "\"/>";
        o << "</w:pPr>";
    }

    void toc(std::ostringstream& o, bool after_cover) {
        ppr(o, "TOCHeading", after_cover, Align::Default, 0);
        o << "<w:r><w:t>Contents</w:t></w:r></w:p>\n";
        bool opened = false;
        std::size_t left = m_bookmark.size();
        for (const auto& b : m_doc.blocks) {
            auto mark = m_bookmark.find(&b);
            if (mark == m_bookmark.end()) continue;
            --left;
            std::string t = block_text(b);
            for (auto& c : t) if (c == '\n') c = ' ';
            ppr(o, "TOC" + std::to_string(b.level), false, Align::Default, 0);
            if (!opened) {
                o << "<w:r><w:fldChar w:fldCharType=\"begin\"/></w:r><w:r><w:instrText xml:space=\"preserve\">"
                     " TOC \\o &quot;1-3&quot; \\h \\z \\u </w:instrText></w:r><w:r><w:fldChar w:fldCharType=\"separate\"/></w:r>";
                opened = true;
            }
            o << "<w:hyperlink w:anchor=\"_Toc" << mark->second << "\" w:history=\"1\">";
            put_t(o, t, "<w:rPr><w:rStyle w:val=\"Hyperlink\"/></w:rPr>");
            o << "<w:r><w:tab/></w:r></w:hyperlink>";
            if (left == 0) o << "<w:r><w:fldChar w:fldCharType=\"end\"/></w:r>";   // the field ends in its last entry
            o << "</w:p>\n";
        }
    }

    // An inline drawing for a PNG / JPEG / GIF, "" otherwise.
    std::string drawing(const std::string& path, bool cover) {
        auto it = m_index.find(path);
        if (it == m_index.end()) {
            auto bytes = m_book.read(path);
            std::string mt = m_book.media_type_of(path);
            if (mt.empty()) mt = media_type_for_ext(path);
            const char* ext = mt == "image/png" ? "png" : mt == "image/jpeg" ? "jpeg" : mt == "image/gif" ? "gif" : nullptr;
            if (!bytes || bytes->empty() || !ext) { m_index[path] = -1; return ""; }
            Media m;
            std::string base = path.substr(path.find_last_of('/') + 1);
            const auto dot = base.find_last_of('.');
            if (dot != std::string::npos) base.erase(dot);
            for (auto& c : base) if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_')) c = '_';
            m.ext = ext;
            m.name = std::to_string(m_media.size() + 1) + "_" + base + "." + ext;
            m.px = image_size(*bytes);
            m.bytes = std::move(*bytes);
            m_media.push_back(std::move(m));
            it = m_index.emplace(path, int(m_media.size()) - 1).first;
        }
        if (it->second < 0) return "";
        const Media& m = m_media[std::size_t(it->second)];
        Inches in = fit_inches(m.px, 6.5, cover ? 8.8 : 8.0);
        if (cover && m.px.w > 0 && m.px.h > 0) {
            const double k = std::min(6.5 / m.px.w, 8.8 / m.px.h);
            in = Inches{m.px.w * k, m.px.h * k};
        }
        const long cx = long(in.w * kEmu), cy = long(in.h * kEmu);
        const int id = ++m_drawings;
        std::ostringstream o;
        o << "<w:r><w:drawing><wp:inline distT=\"0\" distB=\"0\" distL=\"0\" distR=\"0\"><wp:extent cx=\"" << cx
          << "\" cy=\"" << cy << "\"/><wp:docPr id=\"" << id << "\" name=\"Picture " << id << "\"/>"
             "<wp:cNvGraphicFramePr><a:graphicFrameLocks noChangeAspect=\"1\"/></wp:cNvGraphicFramePr>"
             "<a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
             "<pic:pic><pic:nvPicPr><pic:cNvPr id=\"" << id << "\" name=\"" << xml_escape(m.name)
          << "\"/><pic:cNvPicPr/></pic:nvPicPr><pic:blipFill><a:blip r:embed=\"rIdImg" << it->second + 1
          << "\"/><a:stretch><a:fillRect/></a:stretch></pic:blipFill><pic:spPr><a:xfrm><a:off x=\"0\" y=\"0\"/>"
             "<a:ext cx=\"" << cx << "\" cy=\"" << cy << "\"/></a:xfrm><a:prstGeom prst=\"rect\"><a:avLst/>"
             "</a:prstGeom></pic:spPr></pic:pic></a:graphicData></a:graphic></wp:inline></w:drawing></w:r>";
        return o.str();
    }

    const Doc&                            m_doc;
    const Book&                           m_book;
    std::vector<Media>                    m_media;
    std::map<std::string, int>            m_index;     // zip path -> m_media slot, -1 = left out
    std::map<const Block*, int>           m_bookmark;  // heading -> bookmark id
    int                                   m_drawings = 0;
};

std::string styles_xml(const std::string& lang_in) {
    const std::string lang = xml_escape(lang_in.empty() ? "en-US" : lang_in);
    std::ostringstream o;
    o << "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<w:styles " << kW << ">"
         "<w:docDefaults><w:rPrDefault><w:rPr><w:rFonts w:ascii=\"Liberation Serif\" w:hAnsi=\"Liberation Serif\" "
         "w:eastAsia=\"Liberation Serif\" w:cs=\"Liberation Serif\"/><w:sz w:val=\"24\"/><w:szCs w:val=\"24\"/>"
         "<w:lang w:val=\"" << lang << "\"/></w:rPr></w:rPrDefault><w:pPrDefault><w:pPr><w:spacing w:after=\"0\" "
         "w:line=\"240\" w:lineRule=\"auto\"/></w:pPr></w:pPrDefault></w:docDefaults>\n";
    auto para = [&](const char* id, const char* name, const char* based, const char* next, const std::string& p,
                    const std::string& r, bool qf = true) {
        o << "<w:style w:type=\"paragraph\" w:styleId=\"" << id << "\"" << (std::string(id) == "Normal" ? " w:default=\"1\"" : "")
          << "><w:name w:val=\"" << name << "\"/>";
        if (*based) o << "<w:basedOn w:val=\"" << based << "\"/>";
        if (*next) o << "<w:next w:val=\"" << next << "\"/>";
        if (qf) o << "<w:qFormat/>";
        if (!p.empty()) o << "<w:pPr>" << p << "</w:pPr>";
        if (!r.empty()) o << "<w:rPr>" << r << "</w:rPr>";
        o << "</w:style>\n";
    };
    para("Normal", "Normal", "", "", "", "");
    para("BodyText", "Body Text", "Normal", "BodyText",
         "<w:widowControl/><w:spacing w:after=\"0\" w:line=\"276\" w:lineRule=\"auto\"/><w:ind w:firstLine=\"432\"/>", "");
    para("FirstParagraph", "First Paragraph", "BodyText", "BodyText", "<w:ind w:firstLine=\"0\"/>", "");
    static const int kSz[] = {0, 36, 32, 28, 26, 24, 24};
    for (int l = 1; l <= 6; ++l) {
        const std::string id = "Heading" + std::to_string(l);
        std::string p = "<w:keepNext/><w:spacing " + std::string(l == 1 ? "w:before=\"864\" w:after=\"432\"" : "w:before=\"360\" w:after=\"173\"") +
                        "/>" + (l == 1 ? "<w:jc w:val=\"center\"/>" : "") + "<w:outlineLvl w:val=\"" + std::to_string(l - 1) + "\"/>";
        std::string r = "<w:b/><w:bCs/><w:sz w:val=\"" + std::to_string(kSz[l]) + "\"/><w:szCs w:val=\"" + std::to_string(kSz[l]) + "\"/>" +
                        (l == 6 ? "<w:i/>" : "");
        para(id.c_str(), ("heading " + std::to_string(l)).c_str(), "Normal", "FirstParagraph", p, r);
    }
    para("SceneBreak", "Scene Break", "Normal", "FirstParagraph",
         "<w:keepNext/><w:spacing w:before=\"240\" w:after=\"240\"/><w:jc w:val=\"center\"/>", "");
    para("Quote", "Quote", "BodyText", "Quote",
         "<w:spacing w:before=\"86\" w:after=\"86\"/><w:ind w:left=\"576\" w:right=\"576\" w:firstLine=\"0\"/>", "");
    para("HTMLPreformatted", "HTML Preformatted", "Normal", "HTMLPreformatted", "",
         "<w:rFonts w:ascii=\"Liberation Mono\" w:hAnsi=\"Liberation Mono\" w:cs=\"Liberation Mono\"/><w:sz w:val=\"20\"/>");
    para("Figure", "Figure", "Normal", "FirstParagraph", "<w:spacing w:before=\"115\" w:after=\"115\"/><w:jc w:val=\"center\"/>", "");
    para("TOCHeading", "TOC Heading", "Heading1", "TOC1", "<w:outlineLvl w:val=\"9\"/>", "<w:sz w:val=\"32\"/>");
    for (int l = 1; l <= 3; ++l)
        para(("TOC" + std::to_string(l)).c_str(), ("toc " + std::to_string(l)).c_str(), "Normal", "Normal",
             "<w:tabs><w:tab w:val=\"right\" w:leader=\"dot\" w:pos=\"" + std::to_string(9360 - 360 * (l - 1)) +
             "\"/></w:tabs><w:spacing w:after=\"58\"/><w:ind w:left=\"" + std::to_string(360 * (l - 1)) + "\"/>", "", false);
    o << "<w:style w:type=\"character\" w:styleId=\"Hyperlink\"><w:name w:val=\"Hyperlink\"/></w:style>\n";
    o << "</w:styles>\n";
    return o.str();
}

std::string core_xml(const BookMeta& m) {
    std::ostringstream o;
    o << "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<cp:coreProperties "
         "xmlns:cp=\"http://schemas.openxmlformats.org/package/2006/metadata/core-properties\" "
         "xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:dcterms=\"http://purl.org/dc/terms/\" "
         "xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\">";
    if (!m.title.empty()) o << "<dc:title>" << xml_escape(m.title) << "</dc:title>";
    if (!m.creators.empty()) {
        std::string all;
        for (const auto& c : m.creators) all += (all.empty() ? "" : ", ") + c;
        o << "<dc:creator>" << xml_escape(all) << "</dc:creator>";
    }
    if (!m.language.empty()) o << "<dc:language>" << xml_escape(m.language) << "</dc:language>";
    o << "</cp:coreProperties>\n";
    return o.str();
}

}  // namespace

std::string to_docx(const Doc& doc, const Book& book, std::string& err) {
    DocxWriter w(doc, book);
    const std::string document = w.document();
    std::string types =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Default Extension=\"png\" ContentType=\"image/png\"/>"
        "<Default Extension=\"jpeg\" ContentType=\"image/jpeg\"/>"
        "<Default Extension=\"gif\" ContentType=\"image/gif\"/>"
        "<Override PartName=\"/word/document.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
        "<Override PartName=\"/word/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml\"/>"
        "<Override PartName=\"/word/settings.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.settings+xml\"/>"
        "<Override PartName=\"/docProps/core.xml\" ContentType=\"application/vnd.openxmlformats-package.core-properties+xml\"/>"
        "<Override PartName=\"/docProps/app.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.extended-properties+xml\"/>"
        "</Types>\n";
    const std::string root_rels =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/>"
        "<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/package/2006/relationships/metadata/core-properties\" Target=\"docProps/core.xml\"/>"
        "<Relationship Id=\"rId3\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/extended-properties\" Target=\"docProps/app.xml\"/>"
        "</Relationships>\n";
    const std::string settings =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<w:settings xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
        "<w:updateFields w:val=\"true\"/><w:defaultTabStop w:val=\"720\"/><w:compat><w:compatSetting "
        "w:name=\"compatibilityMode\" w:uri=\"http://schemas.microsoft.com/office/word\" w:val=\"15\"/></w:compat>"
        "</w:settings>\n";
    const std::string app =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Properties xmlns=\"http://schemas.openxmlformats.org/officeDocument/2006/extended-properties\">"
        "<Application>Ka-flip</Application></Properties>\n";

    ZipWriter z;
    bool ok = z.add("[Content_Types].xml", types) && z.add("_rels/.rels", root_rels) &&
              z.add("docProps/core.xml", core_xml(doc.meta)) && z.add("docProps/app.xml", app) &&
              z.add("word/document.xml", document) && z.add("word/styles.xml", styles_xml(doc.meta.language)) &&
              z.add("word/settings.xml", settings) && z.add("word/_rels/document.xml.rels", w.rels());
    for (const auto& m : w.media()) {
        if (!ok) break;
        ok = z.add("word/media/" + m.name, m.bytes, false);
    }
    if (!ok) { err = z.error(); return {}; }
    return z.finish();
}

}  // namespace kaflip::core::convert

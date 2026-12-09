// core/Convert -- the ODT writer (s014 m1).
//
// An ODT is a zip: `mimetype` (first, stored), META-INF/manifest.xml,
// content.xml (the text + its automatic styles), styles.xml (the named styles
// and the page), meta.xml (title, author, language).
//
// The named styles are a plain manuscript and the user's to restyle:
//   Text Body        serif 12 pt, first line indented 0.3 in
//   First Paragraph  no indent: after a heading, a scene break, an image, or
//                    at a chapter's start
//   Heading 1-6      bold, kept with the next paragraph
//   Scene Break      centred, a blank line above and below
//   Quotations       blockquote: indented both sides
//   Preformatted Text  monospace
// Alignment, blockquote depth and a chapter's page break are AUTOMATIC styles
// parented on those (P1, P2...), so the named ones stay clean. Run emphasis is
// T<bits> (T3 = bold + italic).
#include "core/Convert.hpp"
#include "core/ZipWrite.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <sstream>

namespace kaflip::core::convert {

namespace {

constexpr const char* kNs =
    " xmlns:office=\"urn:oasis:names:tc:opendocument:xmlns:office:1.0\""
    " xmlns:style=\"urn:oasis:names:tc:opendocument:xmlns:style:1.0\""
    " xmlns:text=\"urn:oasis:names:tc:opendocument:xmlns:text:1.0\""
    " xmlns:table=\"urn:oasis:names:tc:opendocument:xmlns:table:1.0\""
    " xmlns:draw=\"urn:oasis:names:tc:opendocument:xmlns:drawing:1.0\""
    " xmlns:fo=\"urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0\""
    " xmlns:xlink=\"http://www.w3.org/1999/xlink\""
    " xmlns:dc=\"http://purl.org/dc/elements/1.1/\""
    " xmlns:meta=\"urn:oasis:names:tc:opendocument:xmlns:meta:1.0\""
    " xmlns:svg=\"urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0\""
    " office:version=\"1.3\"";

// ODF style names: a space is written _20_ ("Text Body" -> Text_20_Body).
const char* named_style(const Block& b, bool first) {
    switch (b.kind) {
        case BlockKind::Heading: {
            static const char* kH[] = {"Heading_20_1", "Heading_20_1", "Heading_20_2", "Heading_20_3",
                                       "Heading_20_4", "Heading_20_5", "Heading_20_6"};
            return kH[(b.level >= 1 && b.level <= 6) ? b.level : 1];
        }
        case BlockKind::SceneBreak: return "Scene_20_Break";
        case BlockKind::Image:      return "Figure";
        case BlockKind::Para:
            if (b.pre) return "Preformatted_20_Text";
            if (b.indent > 0) return "Quotations";
            return first ? "First_20_Paragraph" : "Text_20_Body";
    }
    return "Text_20_Body";
}

const char* align_value(Align a) {
    switch (a) {
        case Align::Left:    return "start";
        case Align::Center:  return "center";
        case Align::Right:   return "end";
        case Align::Justify: return "justify";
        case Align::Default: break;
    }
    return "";
}

std::string text_props(unsigned bits) {
    std::string p;
    if (bits & kBold) p += " fo:font-weight=\"bold\" style:font-weight-asian=\"bold\" style:font-weight-complex=\"bold\"";
    if (bits & kItalic) p += " fo:font-style=\"italic\" style:font-style-asian=\"italic\" style:font-style-complex=\"italic\"";
    if (bits & kUnderline) p += " style:text-underline-style=\"solid\" style:text-underline-width=\"auto\" style:text-underline-color=\"font-color\"";
    if (bits & kStrike) p += " style:text-line-through-style=\"solid\"";
    if (bits & kSuper) p += " style:text-position=\"super 58%\"";
    else if (bits & kSub) p += " style:text-position=\"sub 58%\"";
    if (bits & kSmallCaps) p += " fo:font-variant=\"small-caps\"";
    return p;
}

// Text as ODF wants it: tabs and runs of spaces as elements (only preformatted
// text keeps runs of spaces -- the builder already collapsed the rest), a
// newline in pre as a line break.
void put_text(std::ostringstream& o, const std::string& t, bool pre) {
    std::string buf;
    auto flush = [&] { o << xml_escape(buf); buf.clear(); };
    for (std::size_t i = 0; i < t.size(); ++i) {
        const char c = t[i];
        if (c == '\t') { flush(); o << "<text:tab/>"; }
        else if (c == '\n') { flush(); o << "<text:line-break/>"; }
        else if (c == ' ' && pre) {
            std::size_t n = 1;
            while (i + n < t.size() && t[i + n] == ' ') ++n;
            // One space is plain; more (or one at the start) need text:s.
            if (n == 1 && i > 0 && t[i - 1] != ' ' && t[i - 1] != '\n') { buf += ' '; }
            else { flush(); o << "<text:s text:c=\"" << n << "\"/>"; }
            i += n - 1;
        } else buf += c;
    }
    flush();
}

// s014 m2: a picture written into the ODT.
struct Picture { std::string name, media, bytes; Size px; };

class OdtWriter {
public:
    OdtWriter(const Doc& d, const Book& book) : m_doc(d), m_book(book) {}

    const std::vector<Picture>& pictures() const { return m_pics; }

    std::string content() {
        std::ostringstream body;
        bool first = true;   // the next paragraph starts unindented
        // The Contents index goes after the cover (or at the top) when the
        // book has headings to list; the block after it starts a page.
        const std::size_t toc_at = (!m_doc.blocks.empty() && m_doc.blocks[0].cover) ? 1 : 0;
        const bool want_toc = has_toc_headings();
        bool force_break = false;
        for (std::size_t bi = 0; bi < m_doc.blocks.size(); ++bi) {
            if (want_toc && bi == toc_at) {
                write_toc(body, bi > 0);
                force_break = true;
            }
            Block b = m_doc.blocks[bi];
            if (force_break) { b.page_break = true; force_break = false; }
            if (b.page_break) first = true;
            if (b.kind == BlockKind::Image) {
                const std::string frame = b.runs.empty() ? "" : image_frame(b.runs[0].image, b.cover);
                if (!frame.empty()) {
                    Block fig = b;
                    fig.align = Align::Default;   // Figure is centred already
                    body << "<text:p text:style-name=\"" << para_style("Figure", fig) << "\">" << frame
                         << "</text:p>\n";
                } else if (b.page_break) {
                    force_break = true;   // the picture is missing: keep its page break
                }
                first = true;
                continue;
            }
            const char* named = named_style(b, first);
            const std::string sname = para_style(named, b);
            if (b.kind == BlockKind::Heading) {
                body << "<text:h text:style-name=\"" << sname << "\" text:outline-level=\""
                     << ((b.level >= 1 && b.level <= 6) ? b.level : 1) << "\">";
                runs(body, b);
                body << "</text:h>\n";
            } else {
                body << "<text:p text:style-name=\"" << sname << "\">";
                runs(body, b);
                body << "</text:p>\n";
            }
            first = b.kind != BlockKind::Para || b.pre;
        }
        if (want_toc && toc_at >= m_doc.blocks.size()) write_toc(body, toc_at > 0);

        std::ostringstream o;
        o << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<office:document-content" << kNs << ">\n";
        o << "<office:font-face-decls>" << fonts() << "</office:font-face-decls>\n";
        o << "<office:automatic-styles>\n";
        for (const auto& [key, name] : m_pstyles) {
            const auto& k = m_pkeys.at(name);
            o << "<style:style style:name=\"" << name << "\" style:family=\"paragraph\" "
                 "style:parent-style-name=\"" << k.parent << "\"><style:paragraph-properties";
            if (k.align != Align::Default) o << " fo:text-align=\"" << align_value(k.align) << "\"";
            if (k.indent > 1) o << " fo:margin-left=\"" << (0.4 * k.indent) << "in\"";
            if (k.brk) o << " fo:break-before=\"page\"";
            o << "/></style:style>\n";
        }
        if (m_toc_break)
            o << "<style:style style:name=\"PTocHead\" style:family=\"paragraph\" "
                 "style:parent-style-name=\"Contents_20_Heading\"><style:paragraph-properties "
                 "fo:break-before=\"page\"/></style:style>\n";
        for (unsigned bits : m_tstyles)
            o << "<style:style style:name=\"T" << bits << "\" style:family=\"text\">"
                 "<style:text-properties" << text_props(bits) << "/></style:style>\n";
        if (!m_pics.empty())
            o << "<style:style style:name=\"fr1\" style:family=\"graphic\"><style:graphic-properties "
                 "style:vertical-pos=\"top\" style:vertical-rel=\"baseline\" fo:margin-left=\"0in\" "
                 "fo:margin-right=\"0in\" fo:margin-top=\"0in\" fo:margin-bottom=\"0in\"/></style:style>\n";
        o << "</office:automatic-styles>\n<office:body><office:text>\n";
        o << body.str();
        o << "</office:text></office:body></office:document-content>\n";
        return o.str();
    }

private:
    struct PKey { std::string parent; Align align; int indent; bool brk; };

    std::string para_style(const char* named, const Block& b) {
        const Align al = b.kind == BlockKind::SceneBreak ? Align::Default : b.align;
        const int ind = b.kind == BlockKind::Para ? b.indent : 0;
        if (al == Align::Default && ind <= 1 && !b.page_break) return named;
        std::string key = std::string(named) + "|" + std::to_string(int(al)) + "|" +
                          std::to_string(ind) + "|" + (b.page_break ? "b" : "");
        auto it = m_pstyles.find(key);
        if (it != m_pstyles.end()) return it->second;
        const std::string name = "P" + std::to_string(m_pstyles.size() + 1);
        m_pstyles.emplace(key, name);
        m_pkeys.emplace(name, PKey{named, al, ind, b.page_break});
        return name;
    }

    bool has_toc_headings() const {
        for (const auto& b : m_doc.blocks)
            if (b.kind == BlockKind::Heading && b.level <= 3) return true;
        return false;
    }

    // A filled LibreOffice index: Contents, one line per heading 1-3, each a
    // link to its heading. Page numbers come with Tools > Update.
    void write_toc(std::ostringstream& o, bool after_cover) {
        o << "<text:table-of-content text:name=\"Contents\" text:protected=\"true\""
          << ">"
             "<text:table-of-content-source text:outline-level=\"3\" text:use-index-marks=\"false\">"
             "<text:index-title-template text:style-name=\"Contents_20_Heading\">Contents</text:index-title-template>";
        for (int l = 1; l <= 3; ++l)
            o << "<text:table-of-content-entry-template text:outline-level=\"" << l
              << "\" text:style-name=\"Contents_20_" << l << "\"><text:index-entry-link-start "
                 "text:style-name=\"Index_20_Link\"/><text:index-entry-text/><text:index-entry-tab-stop "
                 "style:type=\"right\" style:leader-char=\".\"/><text:index-entry-page-number/>"
                 "<text:index-entry-link-end/></text:table-of-content-entry-template>";
        o << "</text:table-of-content-source><text:index-body><text:index-title text:name=\"Contents_Head\">"
             "<text:p text:style-name=\"" << (after_cover ? "PTocHead" : "Contents_20_Heading")
          << "\">Contents</text:p></text:index-title>\n";
        if (after_cover) m_toc_break = true;
        for (const auto& b : m_doc.blocks) {
            if (b.kind != BlockKind::Heading || b.level > 3) continue;
            std::string t = block_text(b);
            for (auto& c : t) if (c == '\n') c = ' ';
            o << "<text:p text:style-name=\"Contents_20_" << b.level << "\"><text:a xlink:type=\"simple\" "
                 "xlink:href=\"#" << xml_escape(t) << "|outline\" text:style-name=\"Index_20_Link\" "
                 "text:visited-style-name=\"Index_20_Link\">" << xml_escape(t) << "<text:tab/></text:a></text:p>\n";
        }
        o << "</text:index-body></text:table-of-content>\n";
    }

    // A picture frame (as a character, so it flows with the text), or "" when
    // the book does not have the file.
    std::string image_frame(const std::string& path, bool cover) {
        auto it = m_pic_index.find(path);
        if (it == m_pic_index.end()) {
            auto bytes = m_book.read(path);
            if (!bytes || bytes->empty()) { m_pic_index[path] = -1; return ""; }
            Picture p;
            std::string base = path.substr(path.find_last_of('/') + 1);
            for (auto& c : base) if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_')) c = '_';
            p.name = "Pictures/" + std::to_string(m_pics.size() + 1) + "_" + base;
            p.media = m_book.media_type_of(path);
            if (p.media.empty()) p.media = media_type_for_ext(path);
            p.px = image_size(*bytes);
            p.bytes = std::move(*bytes);
            m_pics.push_back(std::move(p));
            it = m_pic_index.emplace(path, int(m_pics.size()) - 1).first;
        }
        if (it->second < 0) return "";
        const Picture& p = m_pics[std::size_t(it->second)];
        Inches in = fit_inches(p.px, 6.5, cover ? 8.8 : 8.0);
        if (cover && p.px.w > 0 && p.px.h > 0) {
            // The cover fills the page (up or down), keeping its shape.
            const double k = std::min(6.5 / p.px.w, 8.8 / p.px.h);
            in = Inches{p.px.w * k, p.px.h * k};
        }
        std::ostringstream o;
        o.setf(std::ios::fixed);
        o.precision(3);
        o << "<draw:frame draw:style-name=\"fr1\" draw:name=\"Image" << ++m_frames
          << "\" text:anchor-type=\"as-char\" svg:width=\"" << in.w << "in\" svg:height=\"" << in.h
          << "in\" draw:z-index=\"0\"><draw:image xlink:href=\"" << xml_escape(p.name)
          << "\" xlink:type=\"simple\" xlink:show=\"embed\" xlink:actuate=\"onLoad\" draw:mime-type=\""
          << xml_escape(p.media) << "\"/></draw:frame>";
        return o.str();
    }

    void runs(std::ostringstream& o, const Block& b) {
        for (const auto& r : b.runs) {
            if (r.line_break) { o << "<text:line-break/>"; continue; }
            if (!r.image.empty()) { o << image_frame(r.image, false); continue; }
            if (r.text.empty()) continue;
            // A heading or a scene break is already bold / plain by its style.
            const unsigned bits = r.style;
            if (bits) {
                m_tstyles.insert(bits);
                o << "<text:span text:style-name=\"T" << bits << "\">";
                put_text(o, r.text, b.pre);
                o << "</text:span>";
            } else {
                put_text(o, r.text, b.pre);
            }
        }
    }

public:
    static std::string fonts() {
        return "<style:font-face style:name=\"Liberation Serif\" svg:font-family=\"'Liberation Serif'\" "
               "style:font-family-generic=\"roman\" style:font-pitch=\"variable\"/>"
               "<style:font-face style:name=\"Liberation Mono\" svg:font-family=\"'Liberation Mono'\" "
               "style:font-family-generic=\"modern\" style:font-pitch=\"fixed\"/>";
    }

private:
    const Doc&                         m_doc;
    const Book&                        m_book;
    std::vector<Picture>               m_pics;
    std::map<std::string, int>         m_pic_index;   // zip path -> m_pics slot, -1 = missing
    int                                m_frames = 0;

public:
    bool                               m_toc_break = false;   // the index follows the cover: a page break before it
private:
    std::map<std::string, std::string> m_pstyles;   // key -> P<n>
    std::map<std::string, PKey>        m_pkeys;     // P<n> -> what it is
    std::set<unsigned>                 m_tstyles;
};

std::string styles_xml(const std::string& lang) {
    std::string language = "en", country = "US";
    if (!lang.empty()) {
        const auto dash = lang.find_first_of("-_");
        language = xml_escape(lang.substr(0, dash));
        country = dash == std::string::npos ? "" : xml_escape(lang.substr(dash + 1));
    }
    std::ostringstream o;
    o << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<office:document-styles" << kNs << ">\n";
    o << "<office:font-face-decls>" << OdtWriter::fonts() << "</office:font-face-decls>\n";
    o << "<office:styles>\n";
    o << "<style:default-style style:family=\"paragraph\"><style:paragraph-properties "
         "fo:hyphenation-ladder-count=\"no-limit\" style:writing-mode=\"page\"/>"
         "<style:text-properties style:font-name=\"Liberation Serif\" fo:font-size=\"12pt\" "
         "fo:language=\"" << language << "\"";
    if (!country.empty()) o << " fo:country=\"" << country << "\"";
    o << " fo:hyphenate=\"false\"/></style:default-style>\n";
    o << "<style:style style:name=\"Standard\" style:family=\"paragraph\" style:class=\"text\"/>\n";
    o << "<style:style style:name=\"Text_20_Body\" style:display-name=\"Text Body\" style:family=\"paragraph\" "
         "style:parent-style-name=\"Standard\" style:class=\"text\"><style:paragraph-properties "
         "fo:margin-top=\"0in\" fo:margin-bottom=\"0in\" fo:line-height=\"115%\" fo:text-indent=\"0.3in\" "
         "style:auto-text-indent=\"false\" fo:orphans=\"2\" fo:widows=\"2\"/></style:style>\n";
    o << "<style:style style:name=\"First_20_Paragraph\" style:display-name=\"First Paragraph\" "
         "style:family=\"paragraph\" style:parent-style-name=\"Text_20_Body\" style:next-style-name=\"Text_20_Body\" "
         "style:class=\"text\"><style:paragraph-properties fo:text-indent=\"0in\"/></style:style>\n";
    o << "<style:style style:name=\"Quotations\" style:family=\"paragraph\" style:parent-style-name=\"Text_20_Body\" "
         "style:class=\"html\"><style:paragraph-properties fo:margin-left=\"0.4in\" fo:margin-right=\"0.4in\" "
         "fo:text-indent=\"0in\" fo:margin-top=\"0.06in\" fo:margin-bottom=\"0.06in\"/></style:style>\n";
    o << "<style:style style:name=\"Preformatted_20_Text\" style:display-name=\"Preformatted Text\" "
         "style:family=\"paragraph\" style:parent-style-name=\"Standard\" style:class=\"html\">"
         "<style:paragraph-properties fo:margin-top=\"0in\" fo:margin-bottom=\"0in\"/>"
         "<style:text-properties style:font-name=\"Liberation Mono\" fo:font-size=\"10pt\"/></style:style>\n";
    o << "<style:style style:name=\"Scene_20_Break\" style:display-name=\"Scene Break\" style:family=\"paragraph\" "
         "style:parent-style-name=\"Standard\" style:next-style-name=\"First_20_Paragraph\" style:class=\"text\">"
         "<style:paragraph-properties fo:text-align=\"center\" fo:margin-top=\"0.17in\" "
         "fo:margin-bottom=\"0.17in\" fo:keep-with-next=\"always\"/></style:style>\n";
    o << "<style:style style:name=\"Figure\" style:family=\"paragraph\" style:parent-style-name=\"Standard\" "
         "style:class=\"extra\"><style:paragraph-properties fo:text-align=\"center\" fo:margin-top=\"0.08in\" "
         "fo:margin-bottom=\"0.08in\"/></style:style>\n";
    o << "<style:style style:name=\"Heading\" style:family=\"paragraph\" style:parent-style-name=\"Standard\" "
         "style:next-style-name=\"First_20_Paragraph\" style:class=\"text\"><style:paragraph-properties "
         "fo:margin-top=\"0.25in\" fo:margin-bottom=\"0.12in\" fo:keep-with-next=\"always\"/>"
         "<style:text-properties fo:font-weight=\"bold\" style:font-weight-asian=\"bold\" "
         "style:font-weight-complex=\"bold\"/></style:style>\n";
    static const char* kSize[] = {"", "18pt", "16pt", "14pt", "13pt", "12pt", "12pt"};
    for (int l = 1; l <= 6; ++l)
        o << "<style:style style:name=\"Heading_20_" << l << "\" style:display-name=\"Heading " << l
          << "\" style:family=\"paragraph\" style:parent-style-name=\"Heading\" "
             "style:next-style-name=\"First_20_Paragraph\" style:default-outline-level=\"" << l
          << "\" style:class=\"text\"><style:paragraph-properties"
          << (l == 1 ? " fo:text-align=\"center\" fo:margin-top=\"0.6in\" fo:margin-bottom=\"0.3in\"" : "")
          << "/><style:text-properties fo:font-size=\"" << kSize[l] << "\""
          << (l == 6 ? " fo:font-style=\"italic\"" : "") << "/></style:style>\n";
    // s014 m2: the Contents index.
    o << "<style:style style:name=\"Index\" style:family=\"paragraph\" style:parent-style-name=\"Standard\" "
         "style:class=\"index\"/>\n";
    o << "<style:style style:name=\"Contents_20_Heading\" style:display-name=\"Contents Heading\" "
         "style:family=\"paragraph\" style:parent-style-name=\"Heading\" style:class=\"index\">"
         "<style:paragraph-properties fo:text-align=\"center\" fo:margin-top=\"0.6in\" fo:margin-bottom=\"0.3in\"/>"
         "<style:text-properties fo:font-size=\"16pt\"/></style:style>\n";
    for (int l = 1; l <= 3; ++l)
        o << "<style:style style:name=\"Contents_20_" << l << "\" style:display-name=\"Contents " << l
          << "\" style:family=\"paragraph\" style:parent-style-name=\"Index\" style:class=\"index\">"
             "<style:paragraph-properties fo:margin-left=\"" << (0.25 * (l - 1)) << "in\" fo:margin-top=\"0in\" "
             "fo:margin-bottom=\"0.04in\"><style:tab-stops><style:tab-stop style:position=\""
          << (6.5 - 0.25 * (l - 1)) << "in\" style:type=\"right\" style:leader-style=\"dotted\" "
             "style:leader-text=\".\"/></style:tab-stops></style:paragraph-properties></style:style>\n";
    o << "<style:style style:name=\"Index_20_Link\" style:display-name=\"Index Link\" style:family=\"text\"/>\n";
    o << "</office:styles>\n";
    // The page: US Letter, 1 in margins (Scott's default; the user restyles it).
    o << "<office:automatic-styles><style:page-layout style:name=\"pm1\"><style:page-layout-properties "
         "fo:page-width=\"8.5in\" fo:page-height=\"11in\" style:print-orientation=\"portrait\" "
         "fo:margin-top=\"1in\" fo:margin-bottom=\"1in\" fo:margin-left=\"1in\" fo:margin-right=\"1in\"/>"
         "</style:page-layout></office:automatic-styles>\n";
    o << "<office:master-styles><style:master-page style:name=\"Standard\" style:page-layout-name=\"pm1\"/>"
         "</office:master-styles>\n</office:document-styles>\n";
    return o.str();
}

std::string meta_xml(const BookMeta& m) {
    std::ostringstream o;
    o << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<office:document-meta" << kNs << "><office:meta>"
         "<meta:generator>Ka-flip</meta:generator>";
    if (!m.title.empty()) o << "<dc:title>" << xml_escape(m.title) << "</dc:title>";
    if (!m.creators.empty()) {
        std::string all;
        for (const auto& c : m.creators) all += (all.empty() ? "" : ", ") + c;
        o << "<meta:initial-creator>" << xml_escape(all) << "</meta:initial-creator>"
          << "<dc:creator>" << xml_escape(all) << "</dc:creator>";
    }
    if (!m.language.empty()) o << "<dc:language>" << xml_escape(m.language) << "</dc:language>";
    o << "</office:meta></office:document-meta>\n";
    return o.str();
}

std::string manifest_xml(const std::vector<Picture>& pics) {
    std::string pic;
    for (const auto& p : pics)
        pic += " <manifest:file-entry manifest:full-path=\"" + xml_escape(p.name) +
               "\" manifest:media-type=\"" + xml_escape(p.media) + "\"/>\n";
    return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
           "<manifest:manifest xmlns:manifest=\"urn:oasis:names:tc:opendocument:xmlns:manifest:1.0\" "
           "manifest:version=\"1.3\">\n"
           " <manifest:file-entry manifest:full-path=\"/\" manifest:version=\"1.3\" "
           "manifest:media-type=\"application/vnd.oasis.opendocument.text\"/>\n"
           " <manifest:file-entry manifest:full-path=\"content.xml\" manifest:media-type=\"text/xml\"/>\n"
           " <manifest:file-entry manifest:full-path=\"styles.xml\" manifest:media-type=\"text/xml\"/>\n"
           " <manifest:file-entry manifest:full-path=\"meta.xml\" manifest:media-type=\"text/xml\"/>\n" +
           pic + "</manifest:manifest>\n";
}

}  // namespace

std::string to_odt(const Doc& doc, const Book& book, std::string& err) {
    OdtWriter w(doc, book);
    const std::string content = w.content();
    ZipWriter z;
    bool ok = z.add("mimetype", "application/vnd.oasis.opendocument.text", false) &&
              z.add("content.xml", content) &&
              z.add("styles.xml", styles_xml(doc.meta.language)) &&
              z.add("meta.xml", meta_xml(doc.meta));
    for (const auto& p : w.pictures()) {
        if (!ok) break;
        // JPEG / PNG / WebP are compressed already: store them.
        const bool packed = p.media == "image/jpeg" || p.media == "image/png" || p.media == "image/webp" ||
                            p.media == "image/gif";
        ok = z.add(p.name, p.bytes, !packed);
    }
    ok = ok && z.add("META-INF/manifest.xml", manifest_xml(w.pictures()));
    if (!ok) { err = z.error(); return {}; }
    return z.finish();
}

}  // namespace kaflip::core::convert

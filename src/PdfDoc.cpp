#include "PdfDoc.hpp"

#include <poppler.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>

namespace kaflip {

namespace {
std::string take(char* s) {   // a g_malloc'd string -> std::string
    std::string out = s ? s : "";
    g_free(s);
    return out;
}
struct Page {   // one poppler page, released with the scope
    PopplerPage* p;
    Page(PopplerDocument* d, int i) : p(d ? poppler_document_get_page(d, i) : nullptr) {}
    ~Page() { if (p) g_object_unref(p); }
    Page(const Page&) = delete;
    Page& operator=(const Page&) = delete;
    explicit operator bool() const { return p != nullptr; }
};

void walk_index(PopplerDocument* doc, PopplerIndexIter* it, int depth, std::vector<core::TocEntry>& out) {
    if (!it || depth > 12) return;
    do {
        if (PopplerAction* a = poppler_index_iter_get_action(it)) {
            core::TocEntry e;
            e.title = core::collapse_ws(a->any.title ? a->any.title : "");
            e.depth = depth;
            if (a->type == POPPLER_ACTION_GOTO_DEST && a->goto_dest.dest) {
                int page = a->goto_dest.dest->page_num;
                if (a->goto_dest.dest->type == POPPLER_DEST_NAMED && a->goto_dest.dest->named_dest) {
                    page = 0;
                    if (PopplerDest* d = poppler_document_find_dest(doc, a->goto_dest.dest->named_dest)) {
                        page = d->page_num;
                        poppler_dest_free(d);
                    }
                }
                if (page >= 1 && page <= poppler_document_get_n_pages(doc)) {
                    e.spine = page - 1;
                    e.path = core::page_path(page - 1);
                }
            }
            if (!e.title.empty() || e.spine >= 0) out.push_back(std::move(e));
            poppler_action_free(a);
        }
        if (PopplerIndexIter* kid = poppler_index_iter_get_child(it)) {
            walk_index(doc, kid, depth + 1, out);
            poppler_index_iter_free(kid);
        }
    } while (poppler_index_iter_next(it));
}
}  // namespace

PdfDoc::~PdfDoc() { if (m_doc) g_object_unref(m_doc); }

bool PdfDoc::looks_like(const std::string& file) {
    std::ifstream in(file, std::ios::binary);
    std::string head(1024, '\0');
    in.read(head.data(), std::streamsize(head.size()));
    head.resize(std::size_t(std::max<std::streamsize>(0, in.gcount())));
    return head.find("%PDF-") != std::string::npos;
}

bool PdfDoc::open(const std::string& file, std::string& error) {
    GError* err = nullptr;
    char* uri = g_filename_to_uri(std::filesystem::absolute(file).c_str(), nullptr, &err);
    PopplerDocument* doc = uri ? poppler_document_new_from_file(uri, nullptr, &err) : nullptr;
    g_free(uri);
    if (!doc) {
        if (err && err->domain == POPPLER_ERROR && err->code == POPPLER_ERROR_ENCRYPTED)
            error = "This PDF is locked with a password.";
        else
            error = err ? err->message : "Not a readable PDF.";
        g_clear_error(&err);
        return false;
    }
    const int n = poppler_document_get_n_pages(doc);
    if (n < 1) {
        g_object_unref(doc);
        error = "This PDF has no pages.";
        return false;
    }
    if (m_doc) g_object_unref(m_doc);
    m_doc = doc;
    m_file = file;
    m_pages = n;
    return true;
}

bool PdfDoc::first_left() const {
    if (!m_doc) return false;
    const auto l = poppler_document_get_page_layout(m_doc);
    return l == POPPLER_PAGE_LAYOUT_TWO_PAGE_LEFT || l == POPPLER_PAGE_LAYOUT_TWO_COLUMN_LEFT;
}

std::vector<core::PageClues> PdfDoc::outline_clues() const {
    std::vector<core::PageClues> out(static_cast<std::size_t>(m_pages));
    for (int i = 0; i < m_pages; ++i) {
        auto& c = out[std::size_t(i)];
        c.width = 612; c.height = 792;   // a page that will not load still has a place
        if (Page p(m_doc, i); p) {
            double w = 0, h = 0;
            poppler_page_get_size(p.p, &w, &h);
            if (w > 1 && h > 1) { c.width = w; c.height = h; }
            c.label = take(poppler_page_get_label(p.p));
        }
    }
    return out;
}

void PdfDoc::read_text(int page, core::PageClues& into) const {
    into.numbers.clear();
    into.romans.clear();
    into.lean = 0;
    Page p(m_doc, page);
    if (!p) return;
    const std::string text = take(poppler_page_get_text(p.p));
    PopplerRectangle* rects = nullptr;
    guint n = 0;
    if (text.empty() || !poppler_page_get_text_layout(p.p, &rects, &n) || !rects) return;

    // Lines, each with its box. One rectangle per character of `text`.
    struct Line { std::string s; double x1 = 1e9, y1 = 1e9, x2 = -1e9, y2 = -1e9; };
    std::vector<Line> lines(1);
    const char* c = text.c_str();
    for (guint i = 0; i < n && *c; ++i) {
        const char* next = g_utf8_next_char(c);
        if (*c == '\n') lines.emplace_back();
        else {
            auto& l = lines.back();
            l.s.append(c, next);
            if (!g_unichar_isspace(g_utf8_get_char(c))) {
                l.x1 = std::min(l.x1, std::min(rects[i].x1, rects[i].x2));
                l.x2 = std::max(l.x2, std::max(rects[i].x1, rects[i].x2));
                l.y1 = std::min(l.y1, std::min(rects[i].y1, rects[i].y2));
                l.y2 = std::max(l.y2, std::max(rects[i].y1, rects[i].y2));
            }
        }
        c = next;
    }
    g_free(rects);
    std::erase_if(lines, [](const Line& l) { return l.x2 < l.x1; });
    if (lines.empty()) return;

    // The folio sits on the outermost lines: near the page's top or bottom
    // edge, or simply the first and last thing printed (small pages and deep
    // margins put it further in).
    double top = 1e9, bottom = -1e9;
    for (const auto& l : lines) { top = std::min(top, l.y1); bottom = std::max(bottom, l.y2); }
    const double h = into.height;
    for (const auto& l : lines) {
        const double mid = (l.y1 + l.y2) / 2, tall = std::max(4.0, l.y2 - l.y1);
        if (mid < h * 0.10 || mid > h * 0.90 || mid < top + tall || mid > bottom - tall)
            core::folio_candidates(l.s, into.numbers, into.romans);
    }

    std::vector<double> left, right;
    for (const auto& l : lines)
        if (l.s.size() > 20) { left.push_back(l.x1); right.push_back(l.x2); }
    if (left.size() >= 5) {
        std::sort(left.begin(), left.end());
        std::sort(right.begin(), right.end());
        const double x1 = left[left.size() / 5], x2 = right[right.size() - 1 - right.size() / 5];
        into.lean = (x1 - (into.width - x2)) / into.width;
        if (into.lean == 0) into.lean = 1e-9;   // 0 means "no text"
    }
}

Cairo::RefPtr<Cairo::ImageSurface> PdfDoc::render(int page, int w, int h) const {
    auto s = Cairo::ImageSurface::create(Cairo::Surface::Format::RGB24, std::max(1, w), std::max(1, h));
    cairo_t* cr = cairo_create(s->cobj());
    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_paint(cr);
    if (Page p(m_doc, page); p) {
        double pw = 0, ph = 0;
        poppler_page_get_size(p.p, &pw, &ph);
        if (pw > 0 && ph > 0) {
            cairo_scale(cr, w / pw, h / ph);
            poppler_page_render(p.p, cr);
        }
    }
    cairo_destroy(cr);
    s->flush();
    return s;
}

void PdfDoc::describe(core::Book& into) const {
    core::BookMeta m;
    if (m_doc) {
        m.title = core::clean_pdf_title(take(poppler_document_get_title(m_doc)));
        const std::string by = core::collapse_ws(take(poppler_document_get_author(m_doc)));
        if (!by.empty()) m.creators.push_back(by);
    }
    std::vector<core::TocEntry> toc;
    if (PopplerIndexIter* it = m_doc ? poppler_index_iter_new(m_doc) : nullptr) {
        walk_index(m_doc, it, 0, toc);
        poppler_index_iter_free(it);
    }
    into.set_pages(m_file, std::move(m), m_pages, std::move(toc));
}

bool open_any(core::Book& book, const std::string& file, std::string& error) {
    if (PdfDoc::looks_like(file)) {
        PdfDoc d;
        if (!d.open(file, error)) return false;
        d.describe(book);
        return true;
    }
    if (book.open(file)) return true;
    error = book.error();
    return false;
}

}  // namespace kaflip

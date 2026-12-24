#pragma once
// PdfDoc -- one open PDF (s016). The only file that includes poppler.h is
// PdfDoc.cpp. No widget, no GTK: safe on a worker thread, as long as each
// thread opens its OWN PdfDoc (a poppler document is not shared).
#include "core/Epub.hpp"
#include "core/Pairing.hpp"

#include <cairomm/surface.h>

#include <memory>
#include <string>
#include <vector>

typedef struct _PopplerDocument PopplerDocument;

namespace kaflip {

class PdfDoc {
public:
    PdfDoc() = default;
    ~PdfDoc();
    PdfDoc(const PdfDoc&) = delete;
    PdfDoc& operator=(const PdfDoc&) = delete;

    bool open(const std::string& file, std::string& error);
    const std::string& file() const { return m_file; }
    int  pages() const { return m_pages; }
    bool first_left() const;   // the PDF asks for its first page on the left

    // Size and label: quick, for every page at once. read_text adds what the
    // text says (folio candidates, margins) for one page: slower, off-thread.
    std::vector<core::PageClues> outline_clues() const;
    void read_text(int page, core::PageClues& into) const;

    // The page exactly as designed, w x h device pixels, on white.
    Cairo::RefPtr<Cairo::ImageSurface> render(int page, int w, int h) const;

    // Title (when it is one), author, contents: a Book of pages for the Shell.
    void describe(core::Book& into) const;

    static bool looks_like(const std::string& file);   // %PDF- in its first bytes

private:
    PopplerDocument* m_doc = nullptr;
    std::string      m_file;
    int              m_pages = 0;
};

// Any book file -> a Book: an EPUB opened, or a PDF described.
bool open_any(core::Book& book, const std::string& file, std::string& error);

}  // namespace kaflip

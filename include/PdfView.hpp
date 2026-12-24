#pragma once
// PdfView -- a PDF on screen, as it was designed (s016): two facing pages (one
// when the window is too narrow), nothing restyled. core::pair_pages decides
// which pages face each other; this draws them, turns them, zooms them.
//
// Two worker threads, each with its own PdfDoc: one renders pages (the ones on
// view first, then the neighbours, so a turn is instant), one reads the text
// of the whole file for the pairing clues. The pages show at once, paired by
// size and label; when the clues are in they are paired again, and the page
// being read stays on screen.
#include "PdfDoc.hpp"
#include "core/Pairing.hpp"

#include <glibmm/dispatcher.h>
#include <gtkmm/drawingarea.h>
#include <sigc++/signal.h>

#include <atomic>
#include <condition_variable>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace kaflip {

class PdfView : public Gtk::DrawingArea {
public:
    PdfView();
    ~PdfView() override;

    void show_file(const PdfDoc& doc, std::vector<int> shifts, int page);
    void clear();
    void set_shifts(const std::vector<int>& shifts);   // the pairing, live

    int  first() const;      // the first / last page on view (0-based)
    int  last() const;
    int  pages() const { return static_cast<int>(m_clues.size()); }
    int  left() const;       // the pages on view by side, -1 = none; for the shift keys
    int  right() const;
    bool two_up() const { return m_two; }
    std::string where() const;   // "pages 46-47", "page xii", "12-13 of 320"
    std::string name_of(int page) const;   // what is printed on it, else its place in the file

    // Already a whole opening (or a foldout): it has no side to shift to.
    bool is_alone_wide(int page) const {
        return page >= 0 && page < pages() && m_pairs.side[std::size_t(page)] == core::Side::None;
    }
    void hold(int page) { if (page >= 0 && page < pages()) m_page = page; }   // the next re-pairing keeps this one in view

    bool can_forward() const, can_back() const;
    bool turn(int dir);
    void go(int page);

    double zoom() const { return m_zoom; }          // 1 = the whole page fits
    void   set_zoom(double z);
    bool   pan(double dx, double dy);               // false: already at that edge

    sigc::signal<void()>& signal_changed() { return m_changed; }
    sigc::signal<void(const std::string&)>& signal_tap() { return m_tap; }   // "back" / "center" / "forward"
    // `blank`: a supplied blank was clicked; `page` is the one to shift to take it out.
    sigc::signal<void(int page, bool blank, double x, double y)>& signal_menu() { return m_menu; }

private:
    struct Slot { int page = -1; double x = 0, y = 0, w = 0, h = 0; bool blank = false; };
    struct Shot { Cairo::RefPtr<Cairo::ImageSurface> img; int w = 0, h = 0; };
    struct Job  { int page = 0, w = 0, h = 0; };

    void draw(const Cairo::RefPtr<Cairo::Context>& cr, int w, int h);
    std::vector<Slot> slots(int page, int w, int h) const;   // unzoomed origin; pan applied by the caller
    bool wants_two(int w, int h) const;
    void clamp_pan(int w, int h);
    void repair();                  // pair again, stay on the page
    void ask(int w, int h);         // tell the renderer what is wanted
    void on_dispatch();
    void render_loop();
    void clue_loop();
    int  page_at(double x, double y) const;

    std::string                  m_file;
    std::vector<core::PageClues> m_clues;
    std::vector<int>             m_shifts;
    bool                         m_first_left = false;
    core::Pairing                m_pairs;
    double                       m_median_h = 792;
    int                          m_page = 0;
    bool                         m_two = true;
    double                       m_zoom = 1.0, m_px = 0, m_py = 0;
    double                       m_drag_x = 0, m_drag_y = 0;
    std::map<int, Shot>          m_shots;

    // shared with the workers, under m_mx
    std::mutex                   m_mx;
    std::condition_variable      m_cv;
    std::atomic<bool>            m_quit{false};
    std::atomic<unsigned>        m_gen{0};         // bumps per file: late answers are dropped
    std::string                  m_job_file;
    std::vector<Job>             m_jobs;
    struct Done { unsigned gen; int page; Shot shot; };
    std::vector<Done>            m_done;
    unsigned                     m_clue_want = 0, m_clue_done = 0;
    std::vector<core::PageClues> m_clue_in, m_clue_out;
    Glib::Dispatcher             m_dispatch;
    std::thread                  m_render_thread, m_clue_thread;

    sigc::signal<void()>                    m_changed;
    sigc::signal<void(const std::string&)>  m_tap;
    sigc::signal<void(int, bool, double, double)> m_menu;
};

}  // namespace kaflip

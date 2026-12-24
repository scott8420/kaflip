#include "PdfView.hpp"
#include "Log.hpp"

#include <gdk/gdk.h>
#include <gtkmm/gestureclick.h>
#include <gtkmm/gesturedrag.h>

#include <algorithm>
#include <cmath>
#include <set>

namespace kaflip {

PdfView::PdfView() {
    set_name("reader.pdf");
    set_focusable(true);
    set_hexpand(true);
    set_vexpand(true);
    set_draw_func(sigc::mem_fun(*this, &PdfView::draw));
    signal_resize().connect([this](int w, int h) {
        const bool two = wants_two(w, h);
        clamp_pan(w, h);
        if (two != m_two) { m_two = two; m_changed.emit(); }
    });
    m_dispatch.connect(sigc::mem_fun(*this, &PdfView::on_dispatch));

    // A click is a tap (the Shell uses it in focus mode); a drag moves a
    // zoomed page; the other button offers to shift the page under it.
    auto click = Gtk::GestureClick::create();
    click->set_button(GDK_BUTTON_PRIMARY);
    click->signal_released().connect([this](int, double x, double) {
        const double third = get_width() / 3.0;
        grab_focus();
        m_tap.emit(x < third ? "back" : x > 2 * third ? "forward" : "center");
    });
    add_controller(click);
    auto drag = Gtk::GestureDrag::create();
    drag->set_button(GDK_BUTTON_PRIMARY);
    drag->signal_drag_begin().connect([this](double, double) { m_drag_x = m_px; m_drag_y = m_py; });
    drag->signal_drag_update().connect([this, d = drag.get()](double dx, double dy) {
        if (m_zoom <= 1.0 || std::hypot(dx, dy) < 6) return;
        d->set_state(Gtk::EventSequenceState::CLAIMED);   // no longer a tap
        m_px = m_drag_x - dx;
        m_py = m_drag_y - dy;
        clamp_pan(get_width(), get_height());
        queue_draw();
    });
    add_controller(drag);
    auto menu = Gtk::GestureClick::create();
    menu->set_button(GDK_BUTTON_SECONDARY);
    menu->signal_pressed().connect([this](int, double x, double y) {
        if (const int p = page_at(x, y); p >= 0) return m_menu.emit(p, false, x, y);
        // A supplied blank: what takes it out is shifting the page that comes
        // after it -- the one beside it, or the first of the next opening.
        for (const auto& s : slots(m_page, get_width(), get_height()))
            if (s.blank && x + m_px >= s.x && x + m_px < s.x + s.w && y + m_py >= s.y && y + m_py < s.y + s.h) {
                const int next = left() < 0 ? right() : left() + 1;
                if (next < pages()) m_menu.emit(next, true, x, y);
                return;
            }
    });
    add_controller(menu);

    m_render_thread = std::thread([this] { render_loop(); });
    m_clue_thread = std::thread([this] { clue_loop(); });
}

PdfView::~PdfView() {
    { std::lock_guard lk(m_mx); m_quit = true; }
    m_cv.notify_all();
    m_render_thread.join();
    m_clue_thread.join();
}

// ── opening ─────────────────────────────────────────────────────────────────
void PdfView::show_file(const PdfDoc& doc, std::vector<int> shifts, int page) {
    m_file = doc.file();
    m_clues = doc.outline_clues();
    m_first_left = doc.first_left();
    m_shifts = std::move(shifts);
    m_shots.clear();
    m_zoom = 1.0;
    m_px = m_py = 0;
    m_page = std::clamp(page, 0, std::max(0, pages() - 1));
    std::vector<double> hs;
    for (const auto& c : m_clues) hs.push_back(c.height);
    std::nth_element(hs.begin(), hs.begin() + std::ptrdiff_t(hs.size() / 2), hs.end());
    m_median_h = hs[hs.size() / 2];
    {
        std::lock_guard lk(m_mx);
        ++m_gen;
        m_job_file = m_file;
        m_jobs.clear();
        m_done.clear();
        m_clue_in = m_clues;
        m_clue_want = m_gen;
    }
    m_cv.notify_all();
    repair();
}

void PdfView::clear() {
    { std::lock_guard lk(m_mx); ++m_gen; m_jobs.clear(); m_done.clear(); m_job_file.clear(); }
    m_file.clear();
    m_clues.clear();
    m_shots.clear();
    m_pairs = {};
}

void PdfView::set_shifts(const std::vector<int>& shifts) {
    if (shifts == m_shifts || m_clues.empty()) return;
    m_shifts = shifts;
    repair();
}

void PdfView::repair() {
    m_pairs = core::pair_pages(m_clues, m_shifts, m_first_left);
    if (get_width() > 0) m_two = wants_two(get_width(), get_height());
    clamp_pan(get_width(), get_height());
    queue_draw();
    m_changed.emit();
}

// ── where we are ────────────────────────────────────────────────────────────
int PdfView::left() const {
    if (m_clues.empty()) return -1;
    if (!m_two) return m_page;
    return m_pairs.spreads[std::size_t(m_pairs.spread_of[std::size_t(m_page)])].left;
}
int PdfView::right() const {
    if (m_clues.empty() || !m_two) return -1;
    return m_pairs.spreads[std::size_t(m_pairs.spread_of[std::size_t(m_page)])].right;
}
int PdfView::first() const { const int l = left(); return l >= 0 ? l : right(); }
int PdfView::last() const  { const int r = right(); return r >= 0 ? r : left(); }

std::string PdfView::name_of(int page) const {
    const auto f = core::page_number(m_pairs, page);
    if (!f.n) return {};
    if (!f.roman) return std::to_string(f.n);
    std::string out;
    int n = f.n;
    static const std::pair<int, const char*> kR[] = {
        {100, "c"}, {90, "xc"}, {50, "l"}, {40, "xl"}, {10, "x"}, {9, "ix"}, {5, "v"}, {4, "iv"}, {1, "i"}};
    for (const auto& [v, r] : kR) while (n >= v) { out += r; n -= v; }
    return out;
}

// The printed numbers when the pages carry them; else the place in the file.
std::string PdfView::where() const {
    const int a = first(), b = last();
    if (a < 0) return {};
    const std::string na = name_of(a), nb = name_of(b);
    if (a == b && !na.empty()) return "page " + na;
    if (a != b && !na.empty() && !nb.empty()) return "pages " + na + "\u2013" + nb;
    if (a != b && !(na + nb).empty()) return "page " + na + nb;   // only one of them prints it
    const std::string of = " of " + std::to_string(pages());
    return a == b ? std::to_string(a + 1) + of : std::to_string(a + 1) + "\u2013" + std::to_string(b + 1) + of;
}

bool PdfView::can_forward() const { return !m_clues.empty() && last() + 1 < pages(); }
bool PdfView::can_back() const { return !m_clues.empty() && first() > 0; }

bool PdfView::turn(int dir) {
    if (dir > 0 ? !can_forward() : !can_back()) return false;
    go(dir > 0 ? last() + 1 : first() - 1);
    return true;
}

void PdfView::go(int page) {
    if (m_clues.empty()) return;
    m_page = std::clamp(page, 0, pages() - 1);
    m_page = first();
    m_px = m_py = 0;
    if (const auto s = slots(m_page, get_width(), get_height()); s.size() == 2 && s[0].page < 0)
        m_px = s[1].x - 10;   // zoomed on the cover: the page, not the empty desk
    clamp_pan(get_width(), get_height());
    queue_draw();
    m_changed.emit();
}

// ── layout ──────────────────────────────────────────────────────────────────
// Two pages unless that would make them much smaller than one alone.
bool PdfView::wants_two(int w, int h) const {
    if (m_clues.empty() || w < 2 || h < 2) return true;
    std::vector<double> r;
    for (const auto& c : m_clues) r.push_back(c.width / c.height);
    std::nth_element(r.begin(), r.begin() + std::ptrdiff_t(r.size() / 2), r.end());
    const double a = r[r.size() / 2];
    if (a > 1.15) return true;   // openings already: pair_pages set each one alone
    return std::min(double(h), w / (2 * a)) >= 0.6 * std::min(double(h), w / a);
}

std::vector<PdfView::Slot> PdfView::slots(int page, int w, int h) const {
    std::vector<Slot> out;
    if (page < 0 || page >= pages() || w < 2 || h < 2) return out;
    core::Spread s{page, -1, true, false};
    if (m_two) s = m_pairs.spreads[std::size_t(m_pairs.spread_of[std::size_t(page)])];

    // Pages of nearly one size meet at one height (scans vary by a few
    // percent); a card or a foldout keeps its true size beside the rest.
    struct Dim { double w, h; };
    const auto dim = [&](int p) -> Dim {
        const auto& c = m_clues[std::size_t(p)];
        const double k = c.height / m_median_h;
        const double hh = s.wide || (k > 0.85 && k < 1.18) ? 1.0 : k;
        return {hh * c.width / c.height, hh};
    };
    std::vector<std::pair<int, Dim>> v;
    if (s.wide) v.push_back({s.left, dim(s.left)});
    else {
        const Dim l = dim(s.left >= 0 ? s.left : s.right), r = dim(s.right >= 0 ? s.right : s.left);
        v.push_back({s.left, l});
        v.push_back({s.right, r});
    }
    double tw = 0, th = 0;
    for (const auto& [p, d] : v) { tw += d.w; th = std::max(th, d.h); }
    const double margin = 10;   // the desk shows around the book
    const double k = std::min((w - 2 * margin) / tw, (h - 2 * margin) / th) * m_zoom;
    double x = std::max(margin, (w - tw * k) / 2);
    const double y0 = std::max(margin, (h - th * k) / 2);
    // Whole device pixels, and the two pages share the spine's exact pixel.
    const double sf = std::max(1, get_scale_factor());
    const auto snap = [sf](double t) { return std::round(t * sf) / sf; };
    for (const auto& [p, d] : v) {
        Slot o;
        o.page = p;
        o.blank = p < 0 && s.blank;
        o.x = snap(x);
        o.w = std::max(1 / sf, snap(x + d.w * k) - o.x);
        o.y = snap(y0 + (th - d.h) * k / 2);
        o.h = std::max(1 / sf, snap(o.y + d.h * k) - o.y);
        x += d.w * k;
        out.push_back(o);
    }
    return out;
}

void PdfView::clamp_pan(int w, int h) {
    double right = 0, bottom = 0;
    for (const auto& s : slots(m_page, w, h)) {
        right = std::max(right, s.x + s.w);
        bottom = std::max(bottom, s.y + s.h);
    }
    const double mx = std::max(0.0, right + 10 - w), my = std::max(0.0, bottom + 10 - h);
    m_px = m_zoom > 1.0 ? std::clamp(m_px, 0.0, mx) : 0;
    m_py = m_zoom > 1.0 ? std::clamp(m_py, 0.0, my) : 0;
}

void PdfView::set_zoom(double z) {
    z = std::clamp(z, 1.0, 4.0);
    if (z == m_zoom) return;
    const double k = z / m_zoom, w = get_width(), h = get_height();
    m_px = (m_px + w / 2) * k - w / 2;   // about the middle of the view
    m_py = (m_py + h / 2) * k - h / 2;
    m_zoom = z;
    clamp_pan(get_width(), get_height());
    queue_draw();
}

bool PdfView::pan(double dx, double dy) {
    const double x = m_px, y = m_py;
    m_px += dx;
    m_py += dy;
    clamp_pan(get_width(), get_height());
    if (std::abs(m_px - x) + std::abs(m_py - y) < 0.5) return false;
    queue_draw();
    return true;
}

int PdfView::page_at(double x, double y) const {
    for (const auto& s : slots(m_page, get_width(), get_height()))
        if (s.page >= 0 && x + m_px >= s.x && x + m_px < s.x + s.w && y + m_py >= s.y && y + m_py < s.y + s.h)
            return s.page;
    return -1;
}

// ── drawing ─────────────────────────────────────────────────────────────────
namespace {
// The colour of a page's paper, so a supplied blank beside a yellowed scan is
// yellowed too: the lightest of a few spots just inside its corners.
void paper_of(const Cairo::RefPtr<Cairo::ImageSurface>& img, double& r, double& g, double& b) {
    r = g = b = 1;
    if (!img) return;
    const int w = img->get_width(), h = img->get_height(), st = img->get_stride();
    const unsigned char* d = img->get_data();
    int best = -1;
    for (const double fx : {0.04, 0.5, 0.96})
        for (const double fy : {0.03, 0.97}) {
            const auto* px = reinterpret_cast<const std::uint32_t*>(d + std::ptrdiff_t(int(fy * (h - 1))) * st);
            const std::uint32_t v = px[int(fx * (w - 1))];
            const int R = (v >> 16) & 255, G = (v >> 8) & 255, B = v & 255;
            if (R + G + B > best) { best = R + G + B; r = R / 255.0; g = G / 255.0; b = B / 255.0; }
        }
    if (best < 3 * 150) r = g = b = 1;   // a dark picture is not paper
}
}  // namespace

void PdfView::draw(const Cairo::RefPtr<Cairo::Context>& cr, int w, int h) {
    if (m_clues.empty()) return;
    const auto sl = slots(m_page, w, h);
    const double sf = std::max(1, get_scale_factor());
    cr->translate(-std::round(m_px * sf) / sf, -std::round(m_py * sf) / sf);
    for (const auto& s : sl) {
        if (s.page < 0) {
            if (!s.blank) continue;   // outside the covers: just the desk
            double r = 1, g = 1, b = 1;
            for (const auto& o : sl)
                if (o.page >= 0)
                    if (auto it = m_shots.find(o.page); it != m_shots.end()) paper_of(it->second.img, r, g, b);
            cr->set_source_rgb(r, g, b);
            cr->rectangle(s.x, s.y, s.w, s.h);
            cr->fill();
            continue;
        }
        const auto it = m_shots.find(s.page);
        if (it == m_shots.end()) {   // on its way
            cr->set_source_rgb(1, 1, 1);
            cr->rectangle(s.x, s.y, s.w, s.h);
            cr->fill();
            continue;
        }
        const auto& shot = it->second;
        cr->save();
        cr->rectangle(s.x, s.y, s.w, s.h);
        cr->clip();
        cr->translate(s.x, s.y);
        cr->scale(s.w / shot.w, s.h / shot.h);
        auto pat = Cairo::SurfacePattern::create(shot.img);
        const bool exact = shot.w == int(std::lround(s.w * sf)) && shot.h == int(std::lround(s.h * sf));
        pat->set_filter(exact ? Cairo::SurfacePattern::Filter::NEAREST : Cairo::SurfacePattern::Filter::GOOD);
        pat->set_extend(Cairo::Pattern::Extend::PAD);
        cr->set_source(pat);
        cr->paint();
        cr->restore();
    }
    ask(w, h);
}

// The pages on view, then the next opening, then the one before; anything
// else is forgotten, so a thousand-page scan costs the memory of a few pages.
void PdfView::ask(int w, int h) {
    const double sf = std::max(1, get_scale_factor());
    std::vector<Job> jobs;
    std::set<int> keep;
    const auto want = [&](int page) {
        for (const auto& s : slots(page, w, h)) {
            if (s.page < 0 || !keep.insert(s.page).second) continue;
            Job j{s.page, int(std::lround(s.w * sf)), int(std::lround(s.h * sf))};
            const double big = double(j.w) * j.h / 40e6;   // at most 40 megapixels a page
            if (big > 1) { j.w = int(j.w / std::sqrt(big)); j.h = int(j.h / std::sqrt(big)); }
            const auto it = m_shots.find(s.page);
            if (it == m_shots.end() || it->second.w != j.w || it->second.h != j.h) jobs.push_back(j);
        }
    };
    want(m_page);
    if (can_forward()) want(last() + 1);
    if (can_back()) want(first() - 1);
    std::erase_if(m_shots, [&](const auto& e) { return !keep.count(e.first); });
    { std::lock_guard lk(m_mx); m_jobs = std::move(jobs); }
    m_cv.notify_all();
}

// ── the workers ─────────────────────────────────────────────────────────────
void PdfView::render_loop() {
    PdfDoc doc;
    unsigned gen = 0;
    bool ok = false;
    for (;;) {
        Job j;
        std::string file;
        unsigned g;
        {
            std::unique_lock lk(m_mx);
            m_cv.wait(lk, [this] { return m_quit || !m_jobs.empty(); });
            if (m_quit) return;
            j = m_jobs.front();
            m_jobs.erase(m_jobs.begin());
            file = m_job_file;
            g = m_gen;
        }
        if (g != gen) {
            std::string err;
            ok = doc.open(file, err);
            gen = g;
        }
        if (!ok) continue;
        Shot s{doc.render(j.page, j.w, j.h), j.w, j.h};
        { std::lock_guard lk(m_mx); m_done.push_back({g, j.page, std::move(s)}); }
        m_dispatch.emit();
    }
}

void PdfView::clue_loop() {
    unsigned seen = 0;
    for (;;) {
        std::string file;
        std::vector<core::PageClues> clues;
        {
            std::unique_lock lk(m_mx);
            m_cv.wait(lk, [&] { return m_quit || m_clue_want != seen; });
            if (m_quit) return;
            seen = m_clue_want;
            file = m_job_file;
            clues = m_clue_in;
        }
        PdfDoc doc;
        std::string err;
        if (file.empty() || !doc.open(file, err)) continue;
        for (int i = 0; i < doc.pages() && i < int(clues.size()); ++i) {
            if (m_quit || m_gen != seen) break;
            doc.read_text(i, clues[std::size_t(i)]);
        }
        if (m_quit) return;
        if (m_gen != seen) continue;
        { std::lock_guard lk(m_mx); m_clue_out = std::move(clues); m_clue_done = seen; }
        m_dispatch.emit();
    }
}

void PdfView::on_dispatch() {
    std::vector<Done> done;
    std::vector<core::PageClues> clues;
    {
        std::lock_guard lk(m_mx);
        done.swap(m_done);
        if (m_clue_done == m_gen && !m_clue_out.empty()) clues.swap(m_clue_out);
    }
    bool redraw = false;
    for (auto& d : done)
        if (d.gen == m_gen && !m_clues.empty()) { m_shots[d.page] = std::move(d.shot); redraw = true; }
    if (!clues.empty() && clues.size() == m_clues.size()) {
        m_clues = std::move(clues);
        repair();
        if (auto lg = log::get(log::Area::Book)) {
            std::string blanks;
            for (const auto& s : m_pairs.spreads)
                if (s.blank) blanks += " " + std::to_string(s.first() + 1);
            lg->info("pdf paired by {}: {} pages, {} openings; blanks at file page{}", m_pairs.clue, pages(),
                     m_pairs.spreads.size(), blanks.empty() ? " -" : blanks);
        }
    } else if (redraw) queue_draw();
}

}  // namespace kaflip

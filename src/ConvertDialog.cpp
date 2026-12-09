// ConvertDialog -- see include/ConvertDialog.hpp (s014 m6).
#include "ConvertDialog.hpp"
#include "Log.hpp"

#include <giomm/appinfo.h>
#include <giomm/file.h>
#include <glibmm/main.h>
#include <glibmm/miscutils.h>
#include <gtkmm/filedialog.h>
#include <gtkmm/headerbar.h>
#include <gtkmm/separator.h>
#include <gtkmm/headerbar.h>

#include <filesystem>
#include <fstream>
#include <sstream>

namespace kaflip {

namespace cv = core::convert;
namespace fs = std::filesystem;

namespace {
Gtk::Label* heading(const char* text) {
    auto l = Gtk::make_managed<Gtk::Label>(text);
    l->set_xalign(0);
    l->add_css_class("heading");
    return l;
}
std::string short_path(const std::string& p) {
    const std::string home = Glib::get_home_dir();
    if (!home.empty() && p.rfind(home, 0) == 0) return "~" + p.substr(home.size());
    return p;
}
}  // namespace

ConvertDialog::ConvertDialog(Gtk::Window& parent, std::string prefs_file)
    : m_prefs_file(std::move(prefs_file)), m_parent(parent) {
    set_name("convert.dialog");
    set_title("Convert");
    set_transient_for(parent);
    set_default_size(560, -1);
    set_hide_on_close(true);
    add_css_class("kaflip");
    add_css_class("convert-dialog");
    m_dispatch.connect(sigc::mem_fun(*this, &ConvertDialog::on_dispatch));
    load_prefs();
    build();
    build_run();
    refresh();

}

ConvertDialog::~ConvertDialog() {
    m_stop = true;
    if (m_thread.joinable()) m_thread.join();
}

void ConvertDialog::build() {
    auto header = Gtk::make_managed<Gtk::HeaderBar>();
    set_titlebar(*header);

    auto box = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::VERTICAL, 10);
    box->set_margin(18);

    // What.
    box->append(*heading("Books"));
    auto what_row = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 10);
    m_what.set_xalign(0);
    m_what.set_hexpand(true);
    m_what.set_wrap(true);
    m_choose_books.set_label("Choose a folder…");
    m_choose_books.set_tooltip_text("Convert every EPUB in a folder (and its folders) instead");
    m_choose_books.signal_clicked().connect(sigc::mem_fun(*this, &ConvertDialog::on_choose_books));
    what_row->append(m_what);
    what_row->append(m_choose_books);
    box->append(*what_row);

    // Formats.
    box->append(*heading("Formats"));
    auto fmts = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 18);
    m_fmt_odt.set_label("ODT (LibreOffice)");
    m_fmt_rtf.set_label("RTF");
    m_fmt_docx.set_label("DOCX (Word, KDP)");
    auto has = [&](cv::Format f) {
        return std::find(m_prefs.formats.begin(), m_prefs.formats.end(), f) != m_prefs.formats.end();
    };
    m_fmt_odt.set_active(has(cv::Format::Odt));
    m_fmt_rtf.set_active(has(cv::Format::Rtf));
    m_fmt_docx.set_active(has(cv::Format::Docx));
    for (auto* c : {&m_fmt_odt, &m_fmt_rtf, &m_fmt_docx}) {
        c->signal_toggled().connect(sigc::mem_fun(*this, &ConvertDialog::refresh));
        fmts->append(*c);
    }
    box->append(*fmts);

    // American punctuation.
    auto am = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 12);
    auto am_text = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::VERTICAL, 2);
    am_text->set_hexpand(true);
    auto am_title = Gtk::make_managed<Gtk::Label>("American punctuation");
    am_title->set_xalign(0);
    auto am_note = Gtk::make_managed<Gtk::Label>(
        "‘Single’ dialogue becomes “double,” periods and commas go inside the quotes, "
        "spaced dashes close up—like this—and Mr becomes Mr.");
    am_note->set_xalign(0);
    am_note->set_wrap(true);
    am_note->add_css_class("dim-label");
    am_text->append(*am_title);
    am_text->append(*am_note);
    m_american.set_active(m_prefs.american);
    m_american.set_valign(Gtk::Align::CENTER);
    am->append(*am_text);
    am->append(m_american);
    am->set_margin_top(6);
    box->append(*am);

    // Where.
    box->append(*heading("Save"));
    m_beside.set_label("Beside each book");
    m_into.set_label("In a folder:");
    m_into.set_group(m_beside);
    (m_prefs.to_folder ? m_into : m_beside).set_active(true);
    m_beside.signal_toggled().connect(sigc::mem_fun(*this, &ConvertDialog::refresh));
    box->append(m_beside);
    auto into_row = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 8);
    m_folder_label.set_xalign(0);
    m_folder_label.set_hexpand(true);
    m_folder_label.set_ellipsize(Pango::EllipsizeMode::MIDDLE);
    m_choose_folder.set_label("Choose…");
    m_choose_folder.signal_clicked().connect(sigc::mem_fun(*this, &ConvertDialog::on_choose_folder));
    into_row->append(m_into);
    into_row->append(m_folder_label);
    into_row->append(m_choose_folder);
    box->append(*into_row);
    auto mirror = Gtk::make_managed<Gtk::Label>("Books from a folder keep their subfolders there.");
    mirror->set_xalign(0);
    mirror->set_margin_start(28);
    mirror->add_css_class("dim-label");
    box->append(*mirror);
    m_force.set_label("Convert again even when the file is up to date");
    m_force.set_active(m_prefs.force);
    box->append(m_force);
    box->append(*Gtk::make_managed<Gtk::Separator>());

    // Buttons.
    auto buttons = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 8);
    buttons->set_halign(Gtk::Align::END);
    buttons->set_margin_top(6);
    m_close.set_label("Close");
    m_close.signal_clicked().connect([this] { set_visible(false); });
    m_convert.set_label("Convert");
    m_convert.add_css_class("suggested-action");
    m_convert.signal_clicked().connect(sigc::mem_fun(*this, &ConvertDialog::on_convert));
    buttons->append(m_close);
    buttons->append(m_convert);
    box->append(*buttons);

    set_child(*box);
    set_default_widget(m_convert);
}

// The run window: "Converting..." (progress, Stop), then "Conversion
// complete" (what happened, Open folder, Close). Hide-on-close; closing it
// while converting stops after the book in hand.
void ConvertDialog::build_run() {
    m_run.set_name("convert.run");
    m_run.set_title("Converting");
    m_run.set_transient_for(m_parent);
    m_run.set_default_size(460, -1);
    m_run.set_resizable(false);
    m_run.set_hide_on_close(true);
    m_run.add_css_class("kaflip");
    m_run.add_css_class("convert-dialog");
    m_run.set_titlebar(*Gtk::make_managed<Gtk::HeaderBar>());
    auto box = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::VERTICAL, 10);
    box->set_margin(18);
    m_run_title.set_xalign(0);
    m_run_title.set_wrap(true);
    m_run_title.add_css_class("heading");
    box->append(m_run_title);
    m_progress.set_show_text(true);
    box->append(m_progress);
    m_status.set_xalign(0);
    m_status.set_ellipsize(Pango::EllipsizeMode::MIDDLE);
    m_status.add_css_class("dim-label");
    box->append(m_status);
    m_result.set_xalign(0);
    m_result.set_wrap(true);
    m_result.set_selectable(true);
    m_result.set_max_width_chars(60);
    box->append(m_result);
    auto buttons = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 8);
    buttons->set_halign(Gtk::Align::END);
    buttons->set_margin_top(6);
    m_open.set_label("Open folder");
    m_open.signal_clicked().connect(sigc::mem_fun(*this, &ConvertDialog::on_open_folder));
    m_stop_close.signal_clicked().connect([this] {
        if (m_busy) {
            m_stop = true;
            m_stop_close.set_sensitive(false);
            m_status.set_text("Stopping after this book…");
        } else {
            m_run.set_visible(false);
        }
    });
    buttons->append(m_open);
    buttons->append(m_stop_close);
    box->append(*buttons);
    m_run.set_child(*box);
    m_run.signal_close_request().connect([this] {
        if (m_busy) m_stop = true;
        return false;
    }, false);
}

void ConvertDialog::set_books(std::vector<std::string> inputs, const std::string& what) {
    if (m_busy) {   // one job at a time; show the one running
        Glib::signal_idle().connect_once([this] { set_visible(false); m_run.present(); });
        return;
    }
    m_inputs = std::move(inputs);
    m_what.set_text(what);
    refresh();
    // Enter converts: the focus starts on Convert, not on the first button.
    Glib::signal_idle().connect_once([this] { if (m_convert.get_sensitive()) m_convert.grab_focus(); });
}

cv::Prefs ConvertDialog::prefs_from_ui() const {
    cv::Prefs p;
    p.formats.clear();
    if (m_fmt_odt.get_active()) p.formats.push_back(cv::Format::Odt);
    if (m_fmt_rtf.get_active()) p.formats.push_back(cv::Format::Rtf);
    if (m_fmt_docx.get_active()) p.formats.push_back(cv::Format::Docx);
    p.american = m_american.get_active();
    p.to_folder = m_into.get_active();
    p.folder = m_prefs.folder;
    p.force = m_force.get_active();
    return p;
}

void ConvertDialog::refresh() {
    const bool any_fmt = m_fmt_odt.get_active() || m_fmt_rtf.get_active() || m_fmt_docx.get_active();
    const bool into = m_into.get_active();
    m_folder_label.set_text(m_prefs.folder.empty() ? "(none chosen)" : short_path(m_prefs.folder));
    m_folder_label.set_sensitive(into);
    const bool ready = !m_inputs.empty() && any_fmt && (!into || !m_prefs.folder.empty());
    m_convert.set_sensitive(!m_busy && ready);
    m_convert.set_tooltip_text(m_busy ? "A conversion is running"
                               : !any_fmt ? "Pick at least one format"
                               : (into && m_prefs.folder.empty()) ? "Choose the folder to save into" : "");
}

void ConvertDialog::load_prefs() {
    std::ifstream in(m_prefs_file);
    if (!in) return;
    std::stringstream ss;
    ss << in.rdbuf();
    cv::Prefs p;
    if (cv::prefs_from_json(ss.str(), p)) m_prefs = p;
}

void ConvertDialog::save_prefs() {
    std::error_code ec;
    fs::create_directories(fs::path(m_prefs_file).parent_path(), ec);
    const std::string tmp = m_prefs_file + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) return;
        out << cv::prefs_to_json(m_prefs);
    }
    fs::rename(tmp, m_prefs_file, ec);
}

void ConvertDialog::on_choose_books() {
    auto dialog = Gtk::FileDialog::create();
    dialog->set_title("Convert the books in a folder");
    dialog->select_folder(*this, [this, dialog](const Glib::RefPtr<Gio::AsyncResult>& result) {
        try {
            auto dir = dialog->select_folder_finish(result);
            if (!dir || dir->get_path().empty()) return;
            const std::string p = dir->get_path();
            set_books({p}, "Every book in " + short_path(p) + " and its folders");
        } catch (const Glib::Error&) {}
    });
}

void ConvertDialog::on_choose_folder() {
    auto dialog = Gtk::FileDialog::create();
    dialog->set_title("Save the converted books in");
    if (!m_prefs.folder.empty()) dialog->set_initial_folder(Gio::File::create_for_path(m_prefs.folder));
    dialog->select_folder(*this, [this, dialog](const Glib::RefPtr<Gio::AsyncResult>& result) {
        try {
            auto dir = dialog->select_folder_finish(result);
            if (!dir || dir->get_path().empty()) return;
            m_prefs.folder = dir->get_path();
            m_into.set_active(true);
            refresh();
        } catch (const Glib::Error&) {}
    });
}

void ConvertDialog::on_convert() {
    if (m_busy) return;
    m_prefs = prefs_from_ui();
    save_prefs();
    if (m_thread.joinable()) m_thread.join();
    {
        std::lock_guard<std::mutex> lock(m_mx);
        m_done = m_total = m_ok = m_skipped = m_failed = 0;
        m_now.clear();
        m_open_dir.clear();
        m_errors.clear();
        m_finished = m_stopped = false;
    }
    m_stop = false;
    m_busy = true;
    // This window goes; the run window shows the work, then the result.
    set_visible(false);
    m_run.set_title("Converting");
    m_run_title.set_text(m_what.get_text());   // what: the window title says what is happening
    m_result.set_visible(false);
    m_open.set_visible(false);
    m_progress.set_fraction(0);
    m_progress.set_text("Looking for books…");
    m_progress.set_visible(true);
    m_status.set_text("");
    m_status.set_visible(true);
    m_stop_close.set_label("Stop");
    m_stop_close.set_tooltip_text("Stop after the book being converted");
    m_stop_close.set_sensitive(true);
    m_stop_close.remove_css_class("suggested-action");
    m_run.present();
    refresh();
    if (auto lg = log::get(log::Area::Library)) {
        std::string fl;
        for (auto f : m_prefs.formats) fl += std::string(fl.empty() ? "" : ",") + cv::format_ext(f);
        lg->info("convert: {} input(s) -> {}{}{}", m_inputs.size(), fl, m_prefs.american ? " american" : "",
                 m_prefs.to_folder ? " into " + m_prefs.folder : " beside");
    }
    m_thread = std::thread(&ConvertDialog::work, this, m_inputs, m_prefs);
}

// The worker: the plan, then one book after another. Never touches a widget.
void ConvertDialog::work(std::vector<std::string> inputs, cv::Prefs p) {
    const cv::BatchPlan plan = cv::plan_batch(inputs, p.formats, p.to_folder ? p.folder : "", p.force);
    std::vector<const cv::Job*> todo;
    int skipped = 0;
    for (const auto& j : plan.jobs) (j.skip ? (void)++skipped : todo.push_back(&j));
    {
        std::lock_guard<std::mutex> lock(m_mx);
        m_total = int(todo.size());
        m_skipped = skipped;
        for (const auto& e : plan.errors) m_errors.push_back(e);
        if (p.to_folder) m_open_dir = p.folder;
        else if (!plan.jobs.empty()) m_open_dir = fs::path(plan.jobs.front().out).parent_path().string();
    }
    m_dispatch.emit();
    cv::Options opt;
    opt.american = p.american;
    for (const auto* j : todo) {
        if (m_stop) {
            std::lock_guard<std::mutex> lock(m_mx);
            m_stopped = true;
            break;
        }
        {
            std::lock_guard<std::mutex> lock(m_mx);
            m_now = fs::path(j->out).filename().string();
        }
        m_dispatch.emit();
        std::string err;
        const bool ok = cv::convert_file(j->in, j->out, j->fmt, opt, err);
        {
            std::lock_guard<std::mutex> lock(m_mx);
            ++m_done;
            if (ok) ++m_ok;
            else {
                ++m_failed;
                m_errors.push_back(fs::path(j->in).filename().string() + " (" + cv::format_ext(j->fmt) + "): " + err);
            }
        }
        m_dispatch.emit();
    }
    {
        std::lock_guard<std::mutex> lock(m_mx);
        m_finished = true;
    }
    m_dispatch.emit();
}

void ConvertDialog::on_dispatch() {
    int done, total, ok, skipped, failed;
    std::string now, open_dir;
    std::vector<std::string> errors;
    bool finished, stopped;
    {
        std::lock_guard<std::mutex> lock(m_mx);
        done = m_done; total = m_total; ok = m_ok; skipped = m_skipped; failed = m_failed;
        now = m_now; open_dir = m_open_dir; errors = m_errors;
        finished = m_finished; stopped = m_stopped;
    }
    if (!m_busy) return;   // a signal queued before the finish was already handled
    if (!finished) {
        m_progress.set_fraction(total ? double(done) / total : 0);
        m_progress.set_text(total ? "Converting " + std::to_string(std::min(done + 1, total)) + " of " +
                                    std::to_string(total)
                                  : "Looking for books…");
        m_status.set_text(now);
        return;
    }
    if (m_thread.joinable()) m_thread.join();
    m_busy = false;
    m_progress.set_visible(false);
    m_status.set_visible(false);

    std::string r;
    auto plural = [](int n, const char* one, const char* many) {
        return std::to_string(n) + " " + (n == 1 ? one : many);
    };
    r = plural(ok, "file written", "files written");
    if (skipped) r += ", " + std::to_string(skipped) + " already up to date";
    if (failed) r += ", " + std::to_string(failed) + " failed";
    r += ".";
    if (ok == 0 && skipped == 0 && failed == 0 && errors.empty()) r = "No EPUB books found there.";
    for (std::size_t i = 0; i < errors.size() && i < 6; ++i) r += "\n" + errors[i];
    if (errors.size() > 6) r += "\n… and " + std::to_string(errors.size() - 6) + " more";
    m_result.set_text(r);
    m_result.set_visible(true);
    m_open_dir = open_dir;
    m_open.set_visible(!open_dir.empty() && (ok > 0 || skipped > 0));
    m_run.set_title(stopped ? "Conversion stopped" : "Conversion complete");
    if (failed) m_run.set_title("Conversion complete — with errors");
    m_stop_close.set_label("Close");
    m_stop_close.set_tooltip_text("");
    m_stop_close.set_sensitive(true);
    m_stop_close.add_css_class("suggested-action");
    m_run.present();
    m_stop_close.grab_focus();   // Enter closes it
    refresh();
    if (auto lg = log::get(log::Area::Library))
        lg->info("convert: {} written, {} up to date, {} failed{}", ok, skipped, failed, stopped ? " (stopped)" : "");
}

void ConvertDialog::on_open_folder() {
    if (m_open_dir.empty()) return;
    try {
        Gio::AppInfo::launch_default_for_uri(Gio::File::create_for_path(m_open_dir)->get_uri());
    } catch (const Glib::Error& e) {
        if (auto lg = log::get(log::Area::Library)) lg->warn("convert: cannot open {}: {}", m_open_dir, e.what());
    }
}

}  // namespace kaflip

#pragma once
// ConvertDialog -- EPUB -> ODT / RTF / DOCX from inside Ka-flip (s014 m6).
//
// A hide-on-close singleton (the About / Reading style lifetime). The Shell
// says WHAT to convert (set_books: the open book, a cover's book, or the
// whole library); "Choose a folder..." swaps that for a folder of EPUBs. The
// window holds the HOW: formats, American punctuation, beside each book or
// into a folder, convert again when up to date -- remembered in
// ~/.config/kaflip/convert.json.
//
// The work runs on one worker thread (REQUIREMENTS: long jobs never hang the
// window): core::convert::plan_batch, then convert_file book by book -- the
// same core the `kaflip-convert` CLI runs. Progress comes back through a
// Glib::Dispatcher; Stop asks the worker to finish the book in hand and stop.
// s014 m6b (Scott): Convert closes this window and opens a second, small
// one -- "Converting..." with the progress bar and Stop, which turns into
// "Conversion complete" with what happened, Open folder and Close.
// Converting writes new files only -- the library is never touched, so it is
// not an undo step (like turning a page).
#include "core/Convert.hpp"

#include <glibmm/dispatcher.h>
#include <gtkmm/box.h>
#include <gtkmm/button.h>
#include <gtkmm/checkbutton.h>
#include <gtkmm/label.h>
#include <gtkmm/progressbar.h>
#include <gtkmm/switch.h>
#include <gtkmm/window.h>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace kaflip {

class ConvertDialog : public Gtk::Window {
public:
    ConvertDialog(Gtk::Window& parent, std::string prefs_file);
    ~ConvertDialog() override;   // stops and joins the worker

    // What to convert: EPUB files and/or folders, and how to name them
    // ("Brand of the Werewolf", "your library -- 42 books").
    void set_books(std::vector<std::string> inputs, const std::string& what);
    bool busy() const { return m_busy; }

private:
    void build();
    void load_prefs();
    void save_prefs();
    core::convert::Prefs prefs_from_ui() const;
    void refresh();              // sensitivity, the folder label, the Convert button
    void on_choose_books();      // a folder of EPUBs instead
    void on_choose_folder();     // where to save
    void on_convert();           // or Stop, while running
    void on_open_folder();
    void on_dispatch();          // main thread: progress / done
    void work(std::vector<std::string> inputs, core::convert::Prefs p);   // the worker

    std::string                 m_prefs_file;
    core::convert::Prefs        m_prefs;
    std::vector<std::string>    m_inputs;

    Gtk::Label                  m_what, m_folder_label;
    Gtk::Button                 m_choose_books, m_choose_folder, m_convert, m_close;
    Gtk::CheckButton            m_fmt_odt, m_fmt_rtf, m_fmt_docx, m_beside, m_into, m_force;
    Gtk::Switch                 m_american;

    // The run window: progress, then the result.
    void build_run();
    Gtk::Window&                m_parent;
    Gtk::Window                 m_run;
    Gtk::Label                  m_run_title, m_status, m_result;
    Gtk::ProgressBar            m_progress;
    Gtk::Button                 m_open, m_stop_close;

    Glib::Dispatcher            m_dispatch;
    std::thread                 m_thread;
    std::atomic<bool>           m_stop{false};
    bool                        m_busy = false;

    std::mutex                  m_mx;          // guards the fields below
    int                         m_done = 0, m_total = 0, m_ok = 0, m_skipped = 0, m_failed = 0;
    std::string                 m_now, m_open_dir;
    std::vector<std::string>    m_errors;
    bool                        m_finished = false, m_stopped = false;
};

}  // namespace kaflip

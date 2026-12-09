// kaflip-convert -- EPUB -> ODT / RTF / DOCX from the command line (s014).
// GTK-free: links kaflip_core only, so it runs headless (ssh, the Pi).
//
//   kaflip-convert [-t odt,rtf,docx|all] [-o DIR] [-a] [-f] [-j N] [-n] [-q|-v] BOOK.epub|FOLDER...
//
// m5: the batch tool. The plan (which books, where each goes, what is up to
// date) is core::convert::plan_batch -- the app's Convert dialog uses the
// same. Books convert on N threads (default: every core); each conversion is
// independent (its own Book, its own writer), so nothing is shared but the
// console.
#include "core/Convert.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace cv = kaflip::core::convert;

static int usage(int rc) {
    (rc ? std::cerr : std::cout) <<
        "usage: kaflip-convert [options] BOOK.epub|FOLDER...\n"
        "  -t LIST         odt (default), rtf, docx, or several: odt,docx -- or all\n"
        "  -o DIR          write there; a book found in a folder keeps its subfolders\n"
        "                  (default: beside each book)\n"
        "  -a, --american  American punctuation: British 'single' dialogue becomes\n"
        "                  \"double\", periods and commas go inside closing quotes,\n"
        "                  spaced dashes close up, Mr -> Mr.\n"
        "  -f, --force     convert even when the output is newer than the book\n"
        "  -j N            N books at once (default: every core)\n"
        "  -n, --dry-run   say what would be done, write nothing\n"
        "  -q, --quiet     only errors and the summary\n"
        "  -v, --verbose   also list the books skipped as up to date\n"
        "Folders are searched recursively (hidden folders skipped).\n";
    return rc;
}

int main(int argc, char** argv) {
    std::vector<cv::Format> fmts{cv::Format::Odt};
    std::string out_dir;
    cv::Options opt;
    bool force = false, dry = false, quiet = false, verbose = false;
    unsigned jobs = std::max(1u, std::thread::hardware_concurrency());
    std::vector<std::string> inputs;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto value = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
        if (a == "-h" || a == "--help") return usage(0);
        else if (a == "-t") {
            const char* v = value();
            auto f = v ? cv::formats_from_list(v) : std::nullopt;
            if (!f) { std::cerr << "kaflip-convert: -t wants odt, rtf, docx (comma-separated) or all\n"; return 2; }
            fmts = *f;
        } else if (a == "-o") {
            const char* v = value();
            if (!v) return usage(2);
            out_dir = v;
        } else if (a == "-j") {
            const char* v = value();
            const int n = v ? std::atoi(v) : 0;
            if (n < 1) { std::cerr << "kaflip-convert: -j wants a number >= 1\n"; return 2; }
            jobs = unsigned(n);
        } else if (a == "-a" || a == "--american") opt.american = true;
        else if (a == "-f" || a == "--force") force = true;
        else if (a == "-n" || a == "--dry-run") dry = true;
        else if (a == "-q" || a == "--quiet") quiet = true;
        else if (a == "-v" || a == "--verbose") verbose = true;
        else if (a == "--") { for (++i; i < argc; ++i) inputs.push_back(argv[i]); }
        else if (!a.empty() && a[0] == '-') { std::cerr << "kaflip-convert: unknown option " << a << "\n"; return usage(2); }
        else inputs.push_back(a);
    }
    if (inputs.empty()) return usage(2);

    const cv::BatchPlan plan = cv::plan_batch(inputs, fmts, out_dir, force);
    for (const auto& e : plan.errors) std::cerr << e << "\n";

    std::vector<const cv::Job*> todo;
    int skipped = 0;
    for (const auto& j : plan.jobs) {
        if (j.skip) {
            ++skipped;
            if (verbose) std::cout << "up to date  " << j.out << "\n";
        } else {
            todo.push_back(&j);
        }
    }
    if (dry) {
        for (const auto* j : todo) std::cout << "would write " << j->out << "  <- " << j->in << "\n";
        std::cout << "kaflip-convert: " << todo.size() << " to convert, " << skipped << " up to date"
                  << (plan.errors.empty() ? "" : ", " + std::to_string(plan.errors.size()) + " not found")
                  << " (dry run)\n";
        return plan.errors.empty() ? 0 : 1;
    }

    const auto t0 = std::chrono::steady_clock::now();
    std::atomic<std::size_t> next{0};
    std::atomic<int> done{0}, failed{0};
    std::mutex out_m;
    auto worker = [&] {
        for (std::size_t k; (k = next++) < todo.size();) {
            const cv::Job& j = *todo[k];
            std::string err;
            cv::AmericanStats st;
            const bool ok = cv::convert_file(j.in, j.out, j.fmt, opt, err, &st);
            std::lock_guard<std::mutex> lock(out_m);
            if (ok) {
                ++done;
                if (!quiet) {
                    std::cout << j.in << " -> " << j.out;
                    if (opt.american) {
                        if (st.quotes + st.moved + st.dashes + st.titles == 0)
                            std::cout << "  (American: no changes)";
                        else
                            std::cout << "  (American: " << st.quotes << " quotes, " << st.moved << " stops moved in, "
                                      << st.dashes << " dashes, " << st.titles << " titles)";
                    }
                    std::cout << "\n";
                }
            } else {
                ++failed;
                std::cerr << j.in << " (" << cv::format_ext(j.fmt) << "): " << err << "\n";
            }
        }
    };
    const unsigned n = std::min<unsigned>(jobs, std::max<std::size_t>(1, todo.size()));
    std::vector<std::thread> pool;
    for (unsigned t = 1; t < n; ++t) pool.emplace_back(worker);
    worker();
    for (auto& t : pool) t.join();
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

    char tbuf[32];
    std::snprintf(tbuf, sizeof tbuf, "%.1f s", secs);
    if (!quiet || failed || !plan.errors.empty() || todo.size() + skipped > 1)
        std::cout << "kaflip-convert: " << done << " converted, " << skipped << " up to date, " << failed
                  << " failed" << (plan.errors.empty() ? "" : ", " + std::to_string(plan.errors.size()) + " not found")
                  << "  (" << n << (n == 1 ? " job, " : " jobs, ") << tbuf << ")\n";
    return (failed || !plan.errors.empty()) ? 1 : 0;
}

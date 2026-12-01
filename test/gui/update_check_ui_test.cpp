// Help > User Guide, the new-version box and UpdateChecker (GH #593), through a
// real MainWindow and the real worker thread.
//
// No VHDL oracle: host UI. The oracles are the literal URLs the issue names
// (https://www.jnext.es/user-guide/ and https://github.com/jorgegv/jnext/releases),
// Qt's documented QDesktopServices::setUrlHandler (no browser starts) and queued
// invocation semantics (a queued call runs on the receiver's thread; one whose
// receiver died is dropped). The fetch is faked: nothing here touches the network.
//
// Run: ./build/test/update_check_ui_test

#include <QApplication>
#include <QDesktopServices>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "gui/main_window.h"
#include "gui/update_checker.h"
#include "version.h"
#include "../row_id.h"

namespace {

int g_total = 0, g_pass = 0, g_fail = 0;

void check(const char* id, const char* desc, bool cond, const std::string& detail = {})
{
    report_row_id(id);
    ++g_total;
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("  FAIL %s: %s", id, desc);
        if (!detail.empty()) std::printf(" [%s]", detail.c_str());
        std::printf("\n");
    }
}

// What QDesktopServices hands the "https" scheme to instead of a browser.
class UrlSink : public QObject {
    Q_OBJECT
public:
    std::vector<QString> urls;
public slots:
    void got(const QUrl& u) { urls.push_back(u.toString()); }
};

std::string newer_body()
{
    return "{\"id\":1,\"tag_name\":\"v99.0.0\",\"draft\":false,\"prerelease\":false}";
}

QList<QMessageBox*> boxes(QWidget* w)
{
    return w->findChildren<QMessageBox*>(QStringLiteral("updateAvailableBox"));
}

void settle()
{
    QApplication::processEvents();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QApplication::processEvents();
}

} // namespace

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QTemporaryDir cfgdir;
    qputenv("JNEXT_CONFIG_DIR", cfgdir.path().toUtf8());
    QApplication app(argc, argv);

    UrlSink sink;
    QDesktopServices::setUrlHandler(QStringLiteral("https"), &sink, "got");

    MainWindow w;
    QApplication::processEvents();

    {   // UPDUI-01
        QMenu* help = nullptr;
        for (QAction* a : w.menuBar()->actions())
            if (a->text() == QStringLiteral("&Help")) help = a->menu();
        QAction* guide = nullptr;
        bool before_about = false;
        if (help) {
            const QList<QAction*> acts = help->actions();
            for (int i = 0; i + 1 < acts.size(); ++i)
                if (acts[i]->text() == QStringLiteral("&User Guide")) {
                    guide = acts[i];
                    before_about = acts[i + 1]->text() == QStringLiteral("&About JNEXT...");
                }
        }
        sink.urls.clear();
        if (guide) guide->trigger();
        check("UPDUI-01", "Help holds &User Guide immediately before &About JNEXT...; triggering it opens https://www.jnext.es/user-guide/ once",
              help && guide && before_about && sink.urls.size() == 1 &&
                  sink.urls[0] == QStringLiteral("https://www.jnext.es/user-guide/"),
              std::to_string(sink.urls.size()) + (sink.urls.empty() ? "" : " " + sink.urls[0].toStdString()));
    }

    {   // UPDUI-02
        update_check::Result r;
        r.outcome = update_check::Outcome::Newer;
        r.latest = "v99.0.0";
        w.on_update_check_result(r);
        QApplication::processEvents();
        const QList<QMessageBox*> bs = boxes(&w);
        QMessageBox* b = bs.size() == 1 ? bs[0] : nullptr;
        const bool props = b && !b->isModal() && b->textFormat() == Qt::PlainText &&
                           b->text().contains(QStringLiteral("JNEXT v99.0.0 is available")) &&
                           b->text().contains(QStringLiteral("running v" JNEXT_VERSION_STRING)) && b->isVisible();
        QAbstractButton* open = nullptr;
        if (b)
            for (QAbstractButton* x : b->buttons())
                if (x->text() == QStringLiteral("Open Releases Page")) open = x;
        sink.urls.clear();
        if (open) open->click();
        settle();
        check("UPDUI-02", "a Newer result shows one visible non-modal plain-text box naming both versions; Open Releases Page opens https://github.com/jorgegv/jnext/releases once",
              props && open && sink.urls.size() == 1 &&
                  sink.urls[0] == QStringLiteral("https://github.com/jorgegv/jnext/releases"),
              std::string("boxes=") + std::to_string(bs.size()) + " props=" + std::to_string(props) +
                  " urls=" + std::to_string(sink.urls.size()));
    }

    {   // UPDUI-03
        settle();
        update_check::Result cur;
        cur.outcome = update_check::Outcome::Current;
        cur.latest = "v1.0.0";
        w.on_update_check_result(cur);
        const size_t after_current = boxes(&w).size();
        update_check::Result bad;
        bad.outcome = update_check::Outcome::Failed;
        bad.error = "the server's name could not be found";
        w.on_update_check_result(bad);
        QApplication::processEvents();
        check("UPDUI-03", "a Current result and a Failed one show no new-version box",
              after_current == 0 && boxes(&w).empty());
    }

    {   // UPDUI-04
        std::atomic<bool> worker_thread_differs{false};
        QThread* const gui = QThread::currentThread();
        const sdcard::DownloadFn fetch = [&](const std::string&, const std::string& dest,
                                             const sdcard::ProgressFn&, std::string&) {
            worker_thread_differs = QThread::currentThread() != gui;
            FILE* f = std::fopen(dest.c_str(), "wb");
            if (!f) return false;
            const std::string b = newer_body();
            std::fwrite(b.data(), 1, b.size(), f);
            std::fclose(f);
            return true;
        };
        UpdateChecker uc(fetch, "https://x.example/latest");
        bool on_gui_thread = false;
        update_check::Result got;
        QObject::connect(&uc, &UpdateChecker::finished, &uc, [&](const update_check::Result& r) {
            on_gui_thread = QThread::currentThread() == gui;
            got = r;
        });
        QSignalSpy spy(&uc, &UpdateChecker::finished);
        uc.start();
        const bool arrived = spy.wait(5000);
        check("UPDUI-04", "an UpdateChecker fetches on a worker thread and emits finished on the GUI thread with Newer v99.0.0",
              arrived && spy.count() == 1 && on_gui_thread && worker_thread_differs &&
                  got.outcome == update_check::Outcome::Newer && got.latest == "v99.0.0",
              std::string("arrived=") + std::to_string(arrived) + " gui=" + std::to_string(on_gui_thread) +
                  " worker=" + std::to_string(worker_thread_differs.load()));
    }

    {   // UPDUI-05
        std::atomic<bool> started{false}, saw_cancel{false};
        const sdcard::DownloadFn fetch = [&](const std::string&, const std::string&,
                                             const sdcard::ProgressFn& progress, std::string& err) {
            started = true;
            for (int i = 0; i < 1000; ++i) {
                if (!progress(0, 0)) { saw_cancel = true; err = "cancelled by user"; return false; }
                QThread::msleep(10);
            }
            return false;
        };
        int delivered = 0;
        std::chrono::milliseconds took{0};
        QObject receiver;
        {
            auto uc = std::make_unique<UpdateChecker>(fetch, "https://x.example/latest");
            QObject::connect(uc.get(), &UpdateChecker::finished, &receiver,
                             [&](const update_check::Result&) { ++delivered; });
            uc->start();
            QThread::msleep(100);
            const auto t0 = std::chrono::steady_clock::now();
            uc.reset();
            took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0);
        }
        QApplication::processEvents();
        check("UPDUI-05", "destroying an UpdateChecker mid-fetch cancels the fetch, returns within 2 s and delivers nothing late",
              started && saw_cancel && took.count() < 2000 && delivered == 0,
              "started=" + std::to_string(started.load()) + " cancel=" + std::to_string(saw_cancel.load()) +
                  " ms=" + std::to_string(took.count()) + " delivered=" + std::to_string(delivered));
    }

    {   // UPDUI-06
        const QByteArray old_tmp = qgetenv("TMPDIR");
        qputenv("TMPDIR", "/nonexistent-no-tmpdir-593");
        std::atomic<bool> fetched{false};
        const sdcard::DownloadFn fetch = [&](const std::string&, const std::string&, const sdcard::ProgressFn&,
                                             std::string&) { fetched = true; return false; };
        UpdateChecker uc(fetch, "https://x.example/latest");
        qputenv("TMPDIR", old_tmp);
        QSignalSpy spy(&uc, &UpdateChecker::finished);
        uc.start();
        const bool arrived = spy.wait(5000);
        const update_check::Result got = arrived ? qvariant_cast<update_check::Result>(spy.at(0).at(0)) : update_check::Result{};
        check("UPDUI-06", "an UpdateChecker whose temporary directory cannot be made fails without fetching (nothing is written to the current directory)",
              arrived && got.outcome == update_check::Outcome::Failed && !fetched,
              std::string("arrived=") + std::to_string(arrived) + " fetched=" + std::to_string(fetched.load()));
    }

    std::printf("\n==============================================\n");
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n", g_total, g_pass, g_fail, 0);
    return g_fail == 0 ? 0 : 1;
}

#include "update_check_ui_test.moc"

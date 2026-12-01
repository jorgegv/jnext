#include "gui/update_checker.h"

#include <QMetaObject>

#include "version.h"

UpdateChecker::UpdateChecker(sdcard::DownloadFn fetch, std::string url, QObject* parent)
    : QObject(parent), fetch_(std::move(fetch)), url_(std::move(url))
{
    qRegisterMetaType<update_check::Result>();
}

UpdateChecker::~UpdateChecker()
{
    cancel_ = true;
    if (worker_.joinable()) worker_.join();
}

void UpdateChecker::start()
{
    if (worker_.joinable()) return;
    worker_ = std::thread([this] {
        // An unusable scratch directory has an empty path: fail rather than write into the cwd.
        update_check::Result r;
        if (!scratch_.isValid()) {
            r.error = "no temporary directory";
        } else {
            r = update_check::run(fetch_, url_, scratch_.path().toStdString(), JNEXT_VERSION_STRING,
                                  [this] { return cancel_.load(); });
        }
        QMetaObject::invokeMethod(this, [this, r] { emit finished(r); }, Qt::QueuedConnection);
    });
}

#pragma once

#include <QObject>
#include <QTemporaryDir>
#include <atomic>
#include <string>
#include <thread>

#include "core/update_check.h"

Q_DECLARE_METATYPE(update_check::Result)

/// GH #593 - runs update_check::run() on a worker thread and delivers its Result
/// to the GUI thread (a queued call), so the window and the emulator never wait
/// for the network. Destroying it cancels the fetch through the ProgressFn
/// (within one 200 ms tick), joins the thread and drops a result not yet
/// delivered: the posted call has this object as its context.
class UpdateChecker : public QObject {
    Q_OBJECT
public:
    UpdateChecker(sdcard::DownloadFn fetch, std::string url, QObject* parent = nullptr);
    ~UpdateChecker() override;

    /// Starts the worker; once only.
    void start();

signals:
    void finished(const update_check::Result& result);

private:
    sdcard::DownloadFn fetch_;
    std::string        url_;
    QTemporaryDir      scratch_;
    std::atomic<bool>  cancel_{false};
    std::thread        worker_;
};

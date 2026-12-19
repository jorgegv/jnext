// Missed-capture error names what ended the run (GitHub issue #622).
//
// Like render_policy_test this file has NO VHDL oracle: it tests a *host*
// message contract, not emulated hardware. Its oracle is the text the owner
// observed in the issue and the pre-fix headless strings
// (--delayed-automatic-exit fired N frame(s) before the capture was due),
// which users grep for and the user guide quotes: those stay byte-identical.
// Every other cause is stated by the issue's rule: the error names what ended
// the run, and the first cause recorded wins.
//
// Run: ./build/test/run_end_test

#include "platform/run_end.h"

#include <cstdio>
#include <string>
#include "../row_id.h"

namespace {

int g_pass = 0, g_fail = 0;

void check(const char* id, const char* desc, bool cond, const std::string& detail = {})
{
    report_row_id(id);
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("  FAIL %s: %s", id, desc);
        if (!detail.empty()) std::printf(" [%s]", detail.c_str());
        std::printf("\n");
    }
}

const std::string SHOT = "--delayed-screenshot: NO screenshot was written to 'shot.png' (layers: all)";

}  // namespace

int main()
{
    std::printf("run_end_test (missed-capture cause, issue #622)\n");

    {
        const std::string got = missed_capture_message(SHOT, run_end::auto_exit(), 150, "capture");
        check("RUNEND-01", "automatic exit: pre-fix headless text, byte for byte",
              got == "--delayed-screenshot: NO screenshot was written to 'shot.png' (layers: all); "
                     "--delayed-automatic-exit fired 150 frame(s) before the capture was due. "
                     "Exiting non-zero.", got);
    }
    {
        const std::string got = missed_capture_message(SHOT, run_end::script(0), 150, "capture");
        check("RUNEND-02", "script exit 0 is named, not the automatic exit",
              got == SHOT + "; a script exit (status 0) ended the run 150 frame(s) before the "
                            "capture was due. Exiting non-zero.", got);
    }
    {
        const std::string got = missed_capture_message(SHOT, run_end::script(3), 1, "capture");
        check("RUNEND-03", "script exit status is carried",
              got == SHOT + "; a script exit (status 3) ended the run 1 frame(s) before the "
                            "capture was due. Exiting non-zero.", got);
    }
    {
        const std::string got = missed_capture_message(SHOT, run_end::signal("SIGTERM"), 7, "capture");
        check("RUNEND-04", "a signal is named",
              got == SHOT + "; SIGTERM ended the run 7 frame(s) before the capture was due. "
                            "Exiting non-zero.", got);
    }
    {
        const std::string got = missed_capture_message(SHOT, run_end::window_closed(), 7, "capture");
        check("RUNEND-05", "a window close is named",
              got == SHOT + "; closing the window ended the run 7 frame(s) before the capture "
                            "was due. Exiting non-zero.", got);
    }
    {
        const std::string got = missed_capture_message(SHOT, run_end::benchmark(), 7, "capture");
        check("RUNEND-06", "--benchmark is named",
              got == SHOT + "; --benchmark ended the run 7 frame(s) before the capture was due. "
                            "Exiting non-zero.", got);
    }
    {
        const std::string got = missed_capture_message(SHOT, run_end::startup_error(), 7, "capture");
        check("RUNEND-07", "a refused startup is named",
              got == SHOT + "; the error above ended the run 7 frame(s) before the capture was "
                            "due. Exiting non-zero.", got);
    }
    {
        const std::string got = missed_capture_message(SHOT, run_end::auto_exit(), 0, "capture");
        check("RUNEND-08", "a capture that came due and was never taken: still-pending sentence",
              got == SHOT + "; --delayed-automatic-exit fired with the capture still pending. "
                            "Exiting non-zero.", got);
    }
    {
        const std::string got = missed_capture_message(
            "--delayed-snapshot: NO snapshot was written to 'x.sna'", run_end::script(0), 150, "save");
        check("RUNEND-09", "the snapshot error uses the same composer, noun 'save'",
              got == "--delayed-snapshot: NO snapshot was written to 'x.sna'; a script exit "
                     "(status 0) ended the run 150 frame(s) before the save was due. "
                     "Exiting non-zero.", got);
    }
    {
        RunEnd e;
        e.set(run_end::script(0));
        e.set(run_end::auto_exit());
        e.set(run_end::signal("SIGTERM"));
        check("RUNEND-10", "the first cause recorded wins",
              e.cause_or("x") == run_end::script(0), e.cause_or("x"));
    }
    {
        RunEnd e;
        const bool fallback = e.cause_or("the emulator exited") == "the emulator exited";
        e.set("boom");
        check("RUNEND-11", "nothing recorded gives the fallback; a recorded cause replaces it",
              fallback && e.cause_or("the emulator exited") == "boom");
    }

    std::printf("\n====================================================\n");
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n",
                g_pass + g_fail, g_pass, g_fail, 0);
    return g_fail > 0 ? 1 : 0;
}

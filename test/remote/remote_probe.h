#pragma once

// ---------------------------------------------------------------------------
// The remote-target probe's logic (GH #518, epic #486; R2.8).
//
// `remote_target_probe` (remote_target_probe.cpp) is a TEST-SUPPORT binary. Where
// `dzrp_client_probe` sends raw DZRP frames, this one drives the SHIPPED client stack
// the way the debugger window does: `RemoteSession` (connect) -> `DzrpTarget` ->
// `Debugger(Target&)` -> the facade's verbs, against another jnext serving DZRP. The
// scenario `jnext` writes a 19-byte Z80 program into the remote, runs, stops, steps
// and watches it, and checks every landing against the Z80 encodings (not against
// the remote's own say-so). The logic lives here so `remote_target_test` runs it
// in-process over a memory link, with known-answer perturbations (`ProbeEnv`).
// ---------------------------------------------------------------------------

#include <cstdio>
#include <string>

#include "dzrp_probe.h"

namespace jnext {
namespace remote {
namespace dzrp {

/// Exit: 0 every step passed; 1 a step failed (or the connect failed); 2 usage error.
/// `argv[0]` is the program name. `env.wait_hook` is called every turn of every wait (null
/// in the binary: no served machine lives in this process); `env.make_link` null = TCP.
int run_remote_probe(int argc, char** argv, std::FILE* out, const ProbeEnv& env);

/// Test support: the same with the output captured (see `run_probe_captured`).
std::string run_remote_probe_captured(int argc, char** argv, const ProbeEnv& env, int& rc);

}  // namespace dzrp
}  // namespace remote
}  // namespace jnext

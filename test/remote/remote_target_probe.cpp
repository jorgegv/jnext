// remote_target_probe: the remote-target end-to-end probe (GH #518, epic #486). See remote_probe.h.
#include <cstdio>

#include "remote_probe.h"

int main(int argc, char** argv) {
    return jnext::remote::dzrp::run_remote_probe(argc, argv, stdout, {});
}

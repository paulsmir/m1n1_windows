#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../src/hv_autonomous.h"
#include "../src/hv_standalone_stop.h"

int main(void)
{
    struct hv_standalone_stop stop = hv_standalone_stop_get();

    /* A silent refusal still puts something readable on the panel. */
    assert(!strcmp(stop.checkpoint, "UNKNOWN") && !strcmp(stop.reason, "unnamed"));
    hv_standalone_stop_note(NULL, "x");
    hv_standalone_stop_note("x", NULL);
    assert(!strcmp(hv_standalone_stop_get().checkpoint, "UNKNOWN"));

    /* The cause wins over the generic line of the caller. */
    hv_standalone_stop_note("READY", "display-surface");
    hv_standalone_stop_note(hv_standalone_stage_name(HV_AUTONOMOUS_STAGE_READY), "stage-refused");
    stop = hv_standalone_stop_get();
    assert(!strcmp(stop.checkpoint, "READY") && !strcmp(stop.reason, "display-surface"));

    for (uint32_t stage = 0; stage < HV_AUTONOMOUS_STAGE_COUNT; stage++)
        assert(hv_standalone_stage_name(stage) && strcmp(hv_standalone_stage_name(stage), "UNKNOWN"));
    assert(!strcmp(hv_standalone_stage_name(HV_AUTONOMOUS_STAGE_COUNT), "UNKNOWN"));
    puts("hv_standalone_stop_test: ok");
    return 0;
}

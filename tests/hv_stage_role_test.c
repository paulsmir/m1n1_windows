#include <assert.h>
#include <stdio.h>

#include "../src/hv_stage_role.h"

int main(void)
{
    assert(hv_stage_role_allows_bootstrap(HV_STAGE_ROLE_STAGE0));
    assert(!hv_stage_role_allows_autonomous(HV_STAGE_ROLE_STAGE0));
    assert(!hv_stage_role_allows_bootstrap(HV_STAGE_ROLE_STAGE1));
    assert(hv_stage_role_allows_autonomous(HV_STAGE_ROLE_STAGE1));
    assert(hv_stage_role_allows_bootstrap(HV_STAGE_ROLE_DEVELOPMENT));
    assert(hv_stage_role_allows_autonomous(HV_STAGE_ROLE_DEVELOPMENT));
    /* EXP3203: a stage0 that owns DCP forces a second bootstrap in stage1, which times out. */
    assert(!hv_stage_role_owns_display(HV_STAGE_ROLE_STAGE0));
    assert(hv_stage_role_owns_display(HV_STAGE_ROLE_STAGE1));
    assert(hv_stage_role_owns_display(HV_STAGE_ROLE_DEVELOPMENT));
    puts("hv_stage_role_test: ok");
    return 0;
}

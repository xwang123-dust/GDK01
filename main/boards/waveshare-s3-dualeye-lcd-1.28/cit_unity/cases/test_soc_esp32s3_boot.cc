#include "../core/cit_unity_test_actions.h"
#include "../../config.h"

#include <unity.h>

TEST_CASE("soc esp32s3 boot smoke", "[cit][soc][esp32s3]") {
    TEST_ASSERT_TRUE_MESSAGE(
        dualeye_cit_unity::cit_unity_run_soc_smoke(),
        "SOC smoke validation failed");
}

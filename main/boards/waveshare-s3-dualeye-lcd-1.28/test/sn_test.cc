#include "sn_test.h"

#include "../config.h"
#include "board.h"

#include <esp_log.h>

namespace dualeye_test {

namespace {
constexpr const char* TAG = "dualeye_sn_test";
}

void SnTest::LogCurrentSn(const char* source) {
    auto& board = Board::GetInstance();
    ESP_LOGI(TAG, "SN test source=%s sn=%s", source, board.GetSn().c_str());
}

void SnTest::OnClick() {
    auto& board = Board::GetInstance();
    std::string sn = board.GenerateSn(Board::kTestSnLength);
    if (sn.empty()) {
        ESP_LOGE(TAG, "Failed to generate SN for test mode");
        return;
    }

    if (!board.SetSn(sn)) {
        ESP_LOGE(TAG, "Failed to save SN=%s", sn.c_str());
        return;
    }

    ESP_LOGI(TAG, "SN test generated and saved sn=%s length=%u",
             sn.c_str(),
             static_cast<unsigned>(sn.size()));
}

}  // namespace dualeye_test

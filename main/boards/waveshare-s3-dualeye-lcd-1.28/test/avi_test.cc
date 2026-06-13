#include "avi_test.h"

#include "application.h"

namespace dualeye_test {

void AviTest::OnClick() {
    Application::GetInstance().PlayAviNext();
}

}  // namespace dualeye_test


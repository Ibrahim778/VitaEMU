// A host thread for jobs in a row: src/common/lane.h.
#include <atomic>
#include <future>
#include <vector>

#include "common/lane.h"
#include "test_util.h"

using namespace vitaemu;

namespace {

void lane_keeps_the_order() {
    std::vector<int> done;
    Lane lane;
    lane.finish();  // nothing to wait for
    for (int n = 0; n < 1000; n++)
        lane.post([&done, n] { done.push_back(n); });
    lane.finish();
    CHECK(done.size() == 1000);
    for (int n = 0; n < 1000; n++)
        CHECK(done[static_cast<std::size_t>(n)] == n);
    lane.post([&done] { done.clear(); });
    lane.finish();
    CHECK(done.empty());
}

// Two lanes, where one waits for what the other makes; nothing is left out when they end.
void lane_waits_for_another() {
    std::atomic<int> sum = 0;
    {
        Lane first, second;
        for (int n = 1; n <= 200; n++) {
            const auto made = std::make_shared<std::promise<int>>();
            const std::shared_future<int> coming = made->get_future().share();
            second.post([&sum, coming] { sum += coming.get(); });
            first.post([made, n] { made->set_value(n); });
        }
    }
    CHECK(sum == 200 * 201 / 2);
}

}  // namespace

void register_lane_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["lane_keeps_the_order"] = lane_keeps_the_order;
    tests["lane_waits_for_another"] = lane_waits_for_another;
}

#pragma once
#include "system/tv_app_policy.hpp"
#include "utils/json_min.hpp"
#include <atomic>
#include <mutex>
#include <functional>

namespace openstation {
class UinputKeys;
namespace tvapp {
inline std::mutex control_mu;
json::Value execute(const json::Value& args, const json::Value& apps, UinputKeys& remote,
                    const std::atomic<bool>* abort, std::function<bool()> display_active = {});
}
}

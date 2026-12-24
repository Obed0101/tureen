#pragma once

#include <functional>

namespace tureen::pal {

// Unlike the C API's borrowed argument, the queue owns the closure even if
// shutdown discards an accepted call. False means it will never run.
bool post_owned(std::function<void()> call);

}  // namespace tureen::pal

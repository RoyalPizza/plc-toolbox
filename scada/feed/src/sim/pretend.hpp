#pragma once

// Many screens in one loop, each doing what a real one would but draw.

#include "bench_link.hpp"

#include <string>

// Values in tags whose name begins with this carry the time of their last change: UTC
// microseconds.
constexpr const char* STAMP_NAME = "Changed_us_";

// clock_ahead_us: how far the service's clock is ahead of this computer's. stop: give up when it
// turns true.
LinkResult pretend_run(const std::string& address, const LinkRun& run, int64_t clock_ahead_us,
                       const volatile long& stop);

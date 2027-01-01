#pragma once

// What the logger decides about values, apart from PLCs and the database so that it can be tested
// with made-up values and times: is it worth logging, and does an alarm begin or end.

#include "bulk.hpp"

#include <stdint.h>

#include <string>

enum class AlarmKind
{
    ON_TRUE,
    ON_FALSE,
    ABOVE,   // over high
    BELOW,   // under low
    OUTSIDE, // under low or over high
};

enum class Severity
{
    LOW,
    MEDIUM,
    HIGH,
};

struct Alarm
{
    int64_t id = 0;
    int plc = 0; // index into the configuration
    std::string name;
    AlarmKind kind = AlarmKind::ON_TRUE;
    double low = 0.0;
    double high = 0.0;
    double deadband = 0.0; // how far back the value must come before the alarm ends
    int delay_ms = 0;      // how long it must last before it counts
    Severity severity = Severity::MEDIUM;
    std::string message;

    // running
    int next_on_point = -1; // the next alarm on the same point
    bool on = false;
    int64_t began_ms = 0;
    bool unseen = false;       // on, but the value has not been watched all along
    bool waiting = false;      // the condition holds and the delay runs
    int64_t waiting_since = 0; // monotonic
    std::string problem;       // why it can't work, or empty
};

enum class AlarmChange
{
    NONE,
    BEGAN,
    ENDED,        // and the end was seen
    ENDED_UNSEEN, // it ended some time while nobody was looking
};

// Whether this value is to be logged after that one. A change within the deadband is not, for real
// numbers; a change of quality always is.
bool decide_changed(const BulkValue& last, const BulkValue& now, double deadband);

// The time to log at: now, or just after the last one if the clock was set back.
int64_t decide_stamp(int64_t last_ms, int64_t now_ms);

// Whether the alarm can be worked out from values of this type.
bool decide_alarm_fits(AlarmKind kind, BulkType type);

// Takes a freshly read value. Sets on and began_ms. now_ms is the time to record; steady_ms is a
// clock that nobody sets, for the delay.
AlarmChange decide_alarm(Alarm& alarm, const BulkValue& value, int64_t now_ms, int64_t steady_ms);

// A PLC does not tell Pump from PUMP, \Main.Count from Program:Main.Count, or List[007] from
// List[7], so names are compared in this form.
std::string decide_fold(const std::string& name);

// Whether name is that tag, a member of it, or an element of it. Both folded.
bool decide_is_under(const std::string& name, const std::string& tag);

const char* decide_kind_name(AlarmKind kind);
const char* decide_severity_name(Severity severity);

// "above 80", "outside 2 to 8", "true"
std::string decide_condition_text(const Alarm& alarm);
std::string decide_value_text(const BulkValue& value);

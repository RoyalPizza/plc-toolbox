#pragma once

// What the logger decides about values, apart from PLCs and the database so that it can be tested
// with made-up values and times: is it worth logging, and does an alarm begin or end.

#include "bulk.hpp"

#include <stdint.h>

#include <string>
#include <unordered_map>

// What is known of a value. Kept in the file as these numbers, explained there by the table
// status_codes: never give one another meaning, or use it again.
enum class LogStatus
{
    NEVER_READ = 0,
    GOOD = 1,
    OFFLINE = 2,
    NOT_FOUND = 3,
    REFUSED = 4,
    UNUSABLE = 5,
    LOGGER_OFF = 6,
};
constexpr int STATUS_COUNT = 7;

enum class AlarmKind
{
    ON_TRUE,
    ON_FALSE,
    ABOVE,   // over high
    BELOW,   // under low
    OUTSIDE, // under low or over high
};

// How bad an alarm is. People name their own.
struct AlarmSeverity
{
    int64_t id = 0;
    std::string name;
    std::string color; // "#RRGGBB"
};

struct Alarm
{
    int64_t id = 0;
    int plc = 0;      // index into the configuration
    std::string name; // of the value, or of the integer the bit is in
    int bit = -1;     // 0 and up for a bit of an integer
    AlarmKind kind = AlarmKind::ON_TRUE;
    double low = 0.0;
    double high = 0.0;
    double deadband = 0.0;   // how far back the value must come before the alarm ends
    int delay_ms = 0;        // how long it must last before it counts
    int64_t severity_id = 0; // 0 when it was not said
    std::string title;       // short, for a list of alarms
    std::string description; // more, or nothing
    bool description_given = true;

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
// numbers; a change of status always is.
bool decide_changed(const BulkValue& last, LogStatus last_status, const BulkValue& now,
                    LogStatus status, double deadband);

// The time to log at: now, or just after the last one if the clock was set back.
int64_t decide_stamp(int64_t last_ms, int64_t now_ms);

// Whether the alarm can be worked out from values of this type.
bool decide_alarm_fits(AlarmKind kind, BulkType type);

// Takes a freshly read value. Sets on and began_ms. now_ms is the time to record; steady_ms is a
// clock that nobody sets, for the delay.
AlarmChange decide_alarm(Alarm& alarm, const BulkValue& value, int64_t now_ms, int64_t steady_ms);

// "Faults[12].3" is bit 3 of Faults[12]: no member's name begins with a digit. False, and name as
// it is with no bit, for anything else.
bool decide_split_bit(const std::string& full_name, std::string& name, int& bit);

// Put together again, for people.
std::string decide_alarm_name(const Alarm& alarm);

// The entry for the longest part of a folded name: for "pump1.motor.speed" that, "pump1.motor" or
// "pump1". -1 if there is none.
int decide_longest_part(const std::unordered_map<std::string, int>& names,
                        const std::string& folded);

// What is wrong with the alarm by itself, or empty.
std::string decide_alarm_fault(const Alarm& alarm);

// A PLC does not tell Pump from PUMP, \Main.Count from Program:Main.Count, or List[007] from
// List[7], so names are compared in this form.
std::string decide_fold(const std::string& name);

// The same but for the letters' case: how a name is kept in the file, where case makes no
// difference. So that one name can't be there twice.
std::string decide_plain(const std::string& name);

// With all its digits, and no more.
std::string decide_number_text(double number);

// Whether name is that tag, a member of it, or an element of it. Both folded.
bool decide_is_under(const std::string& name, const std::string& tag);

const char* decide_status_name(LogStatus status);
const char* decide_status_meaning(LogStatus status);
const char* decide_kind_name(AlarmKind kind);

// "above 80", "outside 2 to 8", "true"
std::string decide_condition_text(const Alarm& alarm);

// "Faults[12].3 true", for an alarm that nobody gave a title.
std::string decide_title(const Alarm& alarm);

// "#RRGGBB"
bool decide_is_color(const std::string& text);
std::string decide_value_text(const BulkValue& value);
// The value, or why there is none.
std::string decide_value_text(const BulkValue& value, LogStatus status);

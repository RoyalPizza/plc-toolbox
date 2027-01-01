#include "decide.hpp"

#include <math.h>
#include <stdio.h>

static bool is_number(const BulkValue& value, double& number);
static bool condition_holds(const Alarm& alarm, double number);
static bool condition_is_over(const Alarm& alarm, double number);

bool decide_changed(const BulkValue& last, const BulkValue& now, double deadband)
{
    if (last.good != now.good)
    {
        return true;
    }
    if (!now.good)
    {
        return false;
    }
    if (last.type != now.type)
    {
        return true;
    }

    switch (now.type)
    {
        case BulkType::BOOL:
        case BulkType::INTEGER:
            return last.integer != now.integer;
        case BulkType::STRING:
            return last.text != now.text;
        case BulkType::REAL:
            break;
    }
    if (isnan(last.real) || isnan(now.real))
    {
        return isnan(last.real) != isnan(now.real);
    }
    if (last.real == now.real)
    {
        return false;
    }
    return !(fabs(now.real - last.real) < deadband);
}

int64_t decide_stamp(int64_t last_ms, int64_t now_ms)
{
    return now_ms > last_ms ? now_ms : last_ms + 1;
}

bool decide_alarm_fits(AlarmKind kind, BulkType type)
{
    switch (kind)
    {
        case AlarmKind::ON_TRUE:
        case AlarmKind::ON_FALSE:
            return type == BulkType::BOOL || type == BulkType::INTEGER;
        case AlarmKind::ABOVE:
        case AlarmKind::BELOW:
        case AlarmKind::OUTSIDE:
            return type == BulkType::INTEGER || type == BulkType::REAL;
    }
    return false;
}

AlarmChange decide_alarm(Alarm& alarm, const BulkValue& value, int64_t now_ms, int64_t steady_ms)
{
    double number = 0.0;
    if (!value.good || !decide_alarm_fits(alarm.kind, value.type) || !is_number(value, number))
    {
        alarm.waiting = false; // it can't be said to have lasted
        alarm.unseen = alarm.on;
        return AlarmChange::NONE;
    }

    if (alarm.on)
    {
        bool unseen = alarm.unseen;
        alarm.unseen = false;
        if (!condition_is_over(alarm, number))
        {
            return AlarmChange::NONE;
        }
        alarm.on = false;
        alarm.waiting = false;
        return unseen ? AlarmChange::ENDED_UNSEEN : AlarmChange::ENDED;
    }

    if (!condition_holds(alarm, number))
    {
        alarm.waiting = false;
        return AlarmChange::NONE;
    }
    if (!alarm.waiting)
    {
        alarm.waiting = true;
        alarm.waiting_since = steady_ms;
    }
    if (steady_ms - alarm.waiting_since < alarm.delay_ms)
    {
        return AlarmChange::NONE;
    }
    alarm.on = true;
    alarm.unseen = false;
    alarm.began_ms = decide_stamp(alarm.began_ms, now_ms);
    alarm.waiting = false;
    return AlarmChange::BEGAN;
}

std::string decide_fold(const std::string& name)
{
    bool in_program = !name.empty() && name[0] == '\\';
    std::string folded = in_program ? "program:" : "";
    for (size_t i = in_program ? 1 : 0; i < name.size(); i++)
    {
        char c = name[i];
        bool starts_index = !folded.empty() && (folded.back() == '[' || folded.back() == ',');
        bool more_digits = i + 1 < name.size() && name[i + 1] >= '0' && name[i + 1] <= '9';
        if (c == '0' && starts_index && more_digits)
        {
            continue;
        }
        folded += c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
    }
    return folded;
}

bool decide_is_under(const std::string& name, const std::string& tag)
{
    size_t length = tag.size();
    return name.compare(0, length, tag) == 0 &&
           (name.size() == length || name[length] == '.' || name[length] == '[');
}

const char* decide_kind_name(AlarmKind kind)
{
    switch (kind)
    {
        case AlarmKind::ON_TRUE:
            return "true";
        case AlarmKind::ON_FALSE:
            return "false";
        case AlarmKind::ABOVE:
            return "above";
        case AlarmKind::BELOW:
            return "below";
        case AlarmKind::OUTSIDE:
            return "outside";
    }
    return "?";
}

const char* decide_severity_name(Severity severity)
{
    switch (severity)
    {
        case Severity::LOW:
            return "low";
        case Severity::MEDIUM:
            return "medium";
        case Severity::HIGH:
            return "high";
    }
    return "?";
}

std::string decide_condition_text(const Alarm& alarm)
{
    char text[96];
    const char* kind = decide_kind_name(alarm.kind);
    switch (alarm.kind)
    {
        case AlarmKind::ON_TRUE:
        case AlarmKind::ON_FALSE:
            return kind;
        case AlarmKind::ABOVE:
            snprintf(text, sizeof(text), "%s %g", kind, alarm.high);
            return text;
        case AlarmKind::BELOW:
            snprintf(text, sizeof(text), "%s %g", kind, alarm.low);
            return text;
        case AlarmKind::OUTSIDE:
            snprintf(text, sizeof(text), "%s %g to %g", kind, alarm.low, alarm.high);
            return text;
    }
    return "?";
}

std::string decide_value_text(const BulkValue& value)
{
    if (!value.good)
    {
        return "bad";
    }

    char text[48];
    switch (value.type)
    {
        case BulkType::BOOL:
            return value.integer ? "true" : "false";
        case BulkType::INTEGER:
            snprintf(text, sizeof(text), "%lld", (long long)value.integer);
            return text;
        case BulkType::REAL:
            // A REAL has about 7 digits, an LREAL 15. More would show what neither holds.
            snprintf(text, sizeof(text), "%.*g", (double)(float)value.real == value.real ? 7 : 15,
                     value.real);
            return text;
        case BulkType::STRING:
            return "\"" + value.text + "\"";
    }
    return "?";
}

static bool is_number(const BulkValue& value, double& number)
{
    number = value.type == BulkType::REAL ? value.real : (double)value.integer;
    return !isnan(number);
}

static bool condition_holds(const Alarm& alarm, double number)
{
    switch (alarm.kind)
    {
        case AlarmKind::ON_TRUE:
            return number != 0.0;
        case AlarmKind::ON_FALSE:
            return number == 0.0;
        case AlarmKind::ABOVE:
            return number > alarm.high;
        case AlarmKind::BELOW:
            return number < alarm.low;
        case AlarmKind::OUTSIDE:
            return number < alarm.low || number > alarm.high;
    }
    return false;
}

static bool condition_is_over(const Alarm& alarm, double number)
{
    switch (alarm.kind)
    {
        case AlarmKind::ON_TRUE:
        case AlarmKind::ON_FALSE:
            return !condition_holds(alarm, number);
        case AlarmKind::ABOVE:
            return number <= alarm.high - alarm.deadband;
        case AlarmKind::BELOW:
            return number >= alarm.low + alarm.deadband;
        case AlarmKind::OUTSIDE:
            return number >= alarm.low + alarm.deadband && number <= alarm.high - alarm.deadband;
    }
    return false;
}

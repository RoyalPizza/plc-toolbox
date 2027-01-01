#include "decide.hpp"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static bool is_number(const BulkValue& value, double& number);
static bool condition_holds(const Alarm& alarm, double number);
static bool condition_is_over(const Alarm& alarm, double number);

bool decide_changed(const BulkValue& last, LogStatus last_status, const BulkValue& now,
                    LogStatus status, double deadband)
{
    if (last_status != status)
    {
        return true;
    }
    if (status != LogStatus::GOOD)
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

bool decide_split_bit(const std::string& full_name, std::string& name, int& bit)
{
    size_t dot = full_name.rfind('.');
    size_t digits = dot == std::string::npos ? 0 : full_name.size() - dot - 1;
    bool is_bit = dot != 0 && (digits == 1 || digits == 2) &&
                  full_name.find_first_not_of("0123456789", dot + 1) == std::string::npos;
    name = is_bit ? full_name.substr(0, dot) : full_name;
    bit = is_bit ? atoi(full_name.c_str() + dot + 1) : -1;
    return is_bit;
}

std::string decide_alarm_name(const Alarm& alarm)
{
    return alarm.bit < 0 ? alarm.name : alarm.name + "." + std::to_string(alarm.bit);
}

std::string decide_alarm_fault(const Alarm& alarm)
{
    bool true_or_false = alarm.kind == AlarmKind::ON_TRUE || alarm.kind == AlarmKind::ON_FALSE;
    if (alarm.bit >= 64)
    {
        return "there is no bit " + std::to_string(alarm.bit) + " in any integer";
    }
    if (alarm.bit >= 0 && !true_or_false)
    {
        return "a bit is only true or false";
    }
    if (alarm.kind == AlarmKind::OUTSIDE &&
        alarm.low + alarm.deadband > alarm.high - alarm.deadband)
    {
        return "with these limits and deadband the alarm could never end";
    }
    return "";
}

std::string decide_plain(const std::string& name)
{
    bool in_program = !name.empty() && name[0] == '\\';
    std::string plain = in_program ? "Program:" : "";
    for (size_t i = in_program ? 1 : 0; i < name.size(); i++)
    {
        char c = name[i];
        bool starts_index = !plain.empty() && (plain.back() == '[' || plain.back() == ',');
        bool more_digits = i + 1 < name.size() && name[i + 1] >= '0' && name[i + 1] <= '9';
        if (c == '0' && starts_index && more_digits)
        {
            continue;
        }
        plain += c;
    }
    return plain;
}

std::string decide_fold(const std::string& name)
{
    std::string folded = decide_plain(name);
    for (char& c : folded)
    {
        c = c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
    }
    return folded;
}

std::string decide_number_text(double number)
{
    char text[40];
    int digits = 6;
    do
    {
        snprintf(text, sizeof(text), "%.*g", digits, number);
        digits++;
    } while (digits <= 17 && strtod(text, nullptr) != number);
    return text;
}

int decide_longest_part(const std::unordered_map<std::string, int>& names,
                        const std::string& folded)
{
    std::string part = names.empty() ? std::string() : folded;
    while (!part.empty())
    {
        auto found = names.find(part);
        if (found != names.end())
        {
            return found->second;
        }
        size_t cut = part.find_last_of(".[");
        part.resize(cut == std::string::npos ? 0 : cut);
    }
    return -1;
}

bool decide_is_under(const std::string& name, const std::string& tag)
{
    size_t length = tag.size();
    return name.compare(0, length, tag) == 0 &&
           (name.size() == length || name[length] == '.' || name[length] == '[');
}

const char* decide_status_name(LogStatus status)
{
    switch (status)
    {
        case LogStatus::NEVER_READ:
            return "never read";
        case LogStatus::GOOD:
            return "good";
        case LogStatus::OFFLINE:
            return "PLC offline";
        case LogStatus::NOT_FOUND:
            return "not found";
        case LogStatus::REFUSED:
            return "refused";
        case LogStatus::UNUSABLE:
            return "can't be used";
        case LogStatus::LOGGER_OFF:
            return "logger was off";
    }
    return "?";
}

const char* decide_status_meaning(LogStatus status)
{
    switch (status)
    {
        case LogStatus::NEVER_READ:
            return "It was added, and no logger has tried to read it yet.";
        case LogStatus::GOOD:
            return "Read from the PLC.";
        case LogStatus::OFFLINE:
            return "The PLC does not answer. Why is in plc_states.";
        case LogStatus::NOT_FOUND:
            return "The PLC answers, and has nothing by this name.";
        case LogStatus::REFUSED:
            return "The PLC has it, but does not let it be read.";
        case LogStatus::UNUSABLE:
            return "It is of a kind or size that can't be logged.";
        case LogStatus::LOGGER_OFF:
            return "No logger ran, or it was held up, so nobody looked.";
    }
    return "?";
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

std::string decide_title(const Alarm& alarm)
{
    return decide_plain(decide_alarm_name(alarm)) + " " + decide_condition_text(alarm);
}

bool decide_is_color(const std::string& text)
{
    return text.size() == 7 && text[0] == '#' &&
           text.find_first_not_of("0123456789abcdefABCDEF", 1) == std::string::npos;
}

std::string decide_condition_text(const Alarm& alarm)
{
    std::string kind = decide_kind_name(alarm.kind);
    switch (alarm.kind)
    {
        case AlarmKind::ON_TRUE:
        case AlarmKind::ON_FALSE:
            return kind;
        case AlarmKind::ABOVE:
            return kind + " " + decide_number_text(alarm.high);
        case AlarmKind::BELOW:
            return kind + " " + decide_number_text(alarm.low);
        case AlarmKind::OUTSIDE:
            return kind + " " + decide_number_text(alarm.low) + " to " +
                   decide_number_text(alarm.high);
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

std::string decide_value_text(const BulkValue& value, LogStatus status)
{
    return status == LogStatus::GOOD ? decide_value_text(value) : decide_status_name(status);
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

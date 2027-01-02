#include "screen.hpp"

#include "net.hpp"
#include "plc.hpp"

#include <algorithm>

constexpr int CONNECT_MS = 3000;
constexpr int RETRY_MS = 1000;
constexpr int GONE_MS = 10000; // without a single byte: the service's computer may have lost its
                               // power, and nobody tells
constexpr int RECEIVE_SIZE = 256 * 1024; // at a time

static void lose(ScreenData& screen, const std::string& why, std::vector<ScreenEventKind>& events);
static bool take_received(ScreenData& screen, std::vector<ScreenEventKind>& events,
                          size_t events_before);
static bool take_message(ScreenData& screen, const uint8_t* data, size_t size,
                         std::vector<ScreenEventKind>& events);
static bool take_list(ScreenData& screen, MessageReader& reader);
static bool take_update(ScreenData& screen, MessageReader& reader, bool& used);

void screen_init(ScreenData& screen, const std::string& address, int port)
{
    screen = ScreenData();
    screen.address = address;
    screen.port = port;
}

void screen_close(ScreenData& screen)
{
    net_close(screen.sock);
    screen.sock = -1;
    screen.step = ScreenStep::AWAY;
    screen.live = false;
    screen.has_list = false;
    screen.received_size = 0;
    screen.list_waits = false;
}

int screen_tick(ScreenData& screen, int most_bytes, std::vector<ScreenEventKind>& events)
{
    int64_t now_ms = plc_monotonic_ms();
    if (screen.step == ScreenStep::AWAY)
    {
        if (now_ms < screen.retry_ms)
        {
            return 0;
        }
        screen.sock = net_connect_begin(screen.address.c_str(), screen.port);
        screen.step = ScreenStep::CONNECTING;
        screen.since_ms = now_ms;
        if (screen.sock < 0)
        {
            lose(screen, net_error(), events);
        }
        return 0;
    }

    if (screen.step == ScreenStep::CONNECTING)
    {
        int result = net_connect_poll(screen.sock);
        if (result < 0 || (result == 0 && now_ms - screen.since_ms > CONNECT_MS))
        {
            lose(screen, result < 0 ? net_error() : "no answer", events);
            return 0;
        }
        if (result == 0)
        {
            return 0;
        }
        MessageBytes hello;
        message_begin(hello, MessageKind::HELLO);
        hello.insert(hello.end(), { 'P', 'T', 'B', 'X' });
        message_put_u32(hello, MESSAGE_VERSION);
        message_end(hello);
        if (net_send(screen.sock, hello.data(), (int)hello.size()) < 0)
        {
            lose(screen, net_error(), events);
            return 0;
        }
        screen.step = ScreenStep::LISTENING;
        screen.heard_ms = now_ms;
        screen.byte_ms = now_ms;
        events.push_back(ScreenEventKind::CONNECTED);
    }

    int taken = 0;
    size_t events_before = events.size();
    if (!take_received(screen, events, events_before)) // a list that had to wait
    {
        return 0;
    }
    while (taken < most_bytes && !screen.list_waits)
    {
        int room = std::min(RECEIVE_SIZE, most_bytes - taken);
        if (screen.received.size() < screen.received_size + (size_t)room)
        {
            screen.received.resize(screen.received_size + (size_t)room);
        }
        int got = net_recv(screen.sock, screen.received.data() + screen.received_size, room);
        if (got < 0)
        {
            lose(screen, net_error(), events);
            return taken;
        }
        if (got == 0)
        {
            if (plc_monotonic_ms() - screen.byte_ms > GONE_MS)
            {
                lose(screen, "nothing comes from the service", events);
                return taken;
            }
            break;
        }
        screen.byte_ms = plc_monotonic_ms();
        taken += got;
        screen.received_size += (size_t)got;
        if (!take_received(screen, events, events_before))
        {
            return taken;
        }
    }

    // Long without an update: it is not live, but the connection may still come round.
    if (screen.live && plc_monotonic_ms() - screen.heard_ms > SCREEN_LOST_MS)
    {
        screen.live = false;
        screen.error = "no update from the service";
        events.push_back(ScreenEventKind::LOST);
    }
    return taken;
}

double screen_real(const ScreenValue& value)
{
    double real = 0.0;
    memcpy(&real, &value.bits, sizeof(real));
    return real;
}

static void lose(ScreenData& screen, const std::string& why, std::vector<ScreenEventKind>& events)
{
    bool first = screen.step == ScreenStep::LISTENING || screen.live || screen.error.empty();
    screen_close(screen);
    screen.error = why;
    screen.retry_ms = plc_monotonic_ms() + RETRY_MS;
    if (first)
    {
        events.push_back(ScreenEventKind::LOST);
    }
}

// Every whole message that has come in. But a list behind an update waits for the next tick: the
// caller looks at the update when the tick is over, and has to find the list that it goes by.
// False when the connection was given up.
static bool take_received(ScreenData& screen, std::vector<ScreenEventKind>& events,
                          size_t events_before)
{
    size_t at = 0;
    screen.list_waits = false;
    while (screen.received_size - at >= MESSAGE_HEADER)
    {
        const uint8_t* data = screen.received.data() + at;
        uint32_t size = 0;
        memcpy(&size, data, sizeof(size));
        if (size < MESSAGE_HEADER || size > MESSAGE_MOST)
        {
            lose(screen, "the service sent something that is no message", events);
            return false;
        }
        if (screen.received_size - at < size)
        {
            break;
        }
        if (data[4] == (uint8_t)MessageKind::LIST && events.size() > events_before &&
            events.back() == ScreenEventKind::UPDATE)
        {
            screen.list_waits = true;
            break;
        }
        if (!take_message(screen, data, size, events))
        {
            return false;
        }
        at += size;
    }
    if (at > 0)
    {
        memmove(screen.received.data(), screen.received.data() + at, screen.received_size - at);
        screen.received_size -= at;
    }
    return true;
}

// False when the connection was given up.
static bool take_message(ScreenData& screen, const uint8_t* data, size_t size,
                         std::vector<ScreenEventKind>& events)
{
    MessageReader reader = { .data = data, .size = size, .at = MESSAGE_HEADER };
    switch ((MessageKind)data[4])
    {
        case MessageKind::REFUSED:
        {
            std::string why = message_take_text(reader);
            lose(screen, "refused: " + why, events);
            return false;
        }

        case MessageKind::LIST:
            if (!take_list(screen, reader))
            {
                lose(screen, "the service sent a list that makes no sense", events);
                return false;
            }
            events.push_back(ScreenEventKind::LIST);
            return true;

        case MessageKind::UPDATE:
        {
            bool used = false;
            if (!take_update(screen, reader, used))
            {
                lose(screen, "the service sent an update that makes no sense", events);
                return false;
            }
            screen.unused += used ? 0 : 1;
            if (used)
            {
                screen.updates++;
                screen.live = true;
                screen.error.clear();
                screen.heard_ms = plc_monotonic_ms();
                events.push_back(ScreenEventKind::UPDATE);
            }
            return true;
        }

        case MessageKind::HELLO:
            break;
    }
    lose(screen, "the service sent something that is no message", events);
    return false;
}

static bool take_list(ScreenData& screen, MessageReader& reader)
{
    FeedList list;
    uint64_t run = message_take_u64(reader);
    uint32_t number = message_take_u32(reader);
    list.plcs.resize(message_take_count(reader, 4));
    for (std::string& plc : list.plcs)
    {
        plc = message_take_text(reader);
    }
    list.tags.resize(message_take_count(reader, 9));
    bool texts = false;
    for (FeedTag& tag : list.tags)
    {
        uint32_t plc = message_take_u32(reader);
        uint8_t type = message_take_u8(reader);
        tag.name = message_take_text(reader);
        if (!reader.ok || plc >= list.plcs.size() || type > (uint8_t)FeedType::TEXT)
        {
            return false;
        }
        tag.plc = (int)plc;
        tag.type = (FeedType)type;
        texts = texts || tag.type == FeedType::TEXT;
    }
    list.severities.resize(message_take_count(reader, 8));
    for (FeedSeverity& severity : list.severities)
    {
        severity.color = message_take_u32(reader);
        severity.name = message_take_text(reader);
    }
    list.alarms.resize(message_take_count(reader, 20));
    for (FeedAlarm& alarm : list.alarms)
    {
        uint32_t plc = message_take_u32(reader);
        uint32_t severity = message_take_u32(reader);
        alarm.name = message_take_text(reader);
        alarm.title = message_take_text(reader);
        alarm.description = message_take_text(reader);
        if (!reader.ok || plc >= list.plcs.size() || severity >= list.severities.size())
        {
            return false;
        }
        alarm.plc = (int)plc;
        alarm.severity = (int)severity;
    }
    if (!reader.ok || reader.at != reader.size)
    {
        return false;
    }

    // Nothing of before goes by this list.
    std::swap(screen.list, list);
    screen.values.assign(screen.list.tags.size(), ScreenValue());
    screen.texts.assign(texts ? screen.list.tags.size() : 0, std::string());
    screen.plcs.assign(screen.list.plcs.size(), FeedPlcState());
    screen.active.clear();
    screen.run = run;
    screen.list_number = number;
    screen.has_list = true;
    screen.live = false;
    return true;
}

static bool take_update(ScreenData& screen, MessageReader& reader, bool& used)
{
    uint64_t run = message_take_u64(reader);
    uint32_t number = message_take_u32(reader);
    int64_t time_ms = (int64_t)message_take_u64(reader);
    used = false;
    if (!reader.ok)
    {
        return false;
    }
    if (!screen.has_list || run != screen.run || number != screen.list_number)
    {
        return true; // by another list
    }

    if (message_take_count(reader, 6) != screen.plcs.size())
    {
        return reader.ok;
    }
    std::vector<FeedPlcState> plcs(screen.plcs.size());
    for (FeedPlcState& plc : plcs)
    {
        plc.state = message_take_u8(reader);
        plc.mode = message_take_u8(reader);
        plc.error = message_take_text(reader);
    }
    if (message_take_count(reader, 5) != screen.values.size())
    {
        return reader.ok;
    }
    std::swap(screen.plcs, plcs);
    size_t count = screen.values.size();
    for (size_t i = 0; i < count; i++)
    {
        ScreenValue& value = screen.values[i];
        if (screen.list.tags[i].type == FeedType::TEXT)
        {
            value.status = message_take_u8(reader);
            screen.texts[i] = message_take_text(reader);
            continue;
        }
        if (reader.size - reader.at < 9)
        {
            return false;
        }
        value.status = reader.data[reader.at];
        memcpy(&value.bits, reader.data + reader.at + 1, sizeof(value.bits));
        reader.at += 9;
    }
    screen.active.resize(message_take_count(reader, 12));
    for (FeedActive& active : screen.active)
    {
        active.alarm = message_take_u32(reader);
        active.began_ms = (int64_t)message_take_u64(reader);
        if (active.alarm >= screen.list.alarms.size())
        {
            return false;
        }
    }
    if (!reader.ok || reader.at != reader.size)
    {
        return false;
    }
    screen.time_ms = time_ms;
    used = true;
    return true;
}

#include "feed.hpp"

#include "messages.hpp"
#include "net.hpp"
#include "plc.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <random>

constexpr int HELLO_MS = 10000;      // to say hello in
constexpr int STUCK_MS = 10000;      // without taking a byte
constexpr int CRAWL_MS = 60000;      // for one message, however it trickles
constexpr int MOST_STRANGERS = 50;   // connections that have not said hello
constexpr int SEND_SIZE = 64 * 1024; // at a time, so that Windows does not hold whole updates for
                                     // a screen that takes none
constexpr int64_t PASS_BYTES = 4 * 1024 * 1024; // in one feed_tick, a few milliseconds of it

// A message on its way to one or more screens.
struct FeedPack
{
    MessageBytes bytes;
    int users = 0; // screens part way through it
    int64_t round = 0;
};

enum class FeedScreenStep
{
    HELLO, // nothing heard yet
    FED,
    REFUSED, // told why, then closed
};

struct FeedScreen
{
    int sock = -1;
    FeedScreenStep step = FeedScreenStep::HELLO;
    int64_t since_ms = 0; // in this step
    uint8_t hello[MESSAGE_HELLO_SIZE] = {};
    size_t heard = 0;

    int pack = -1; // what it is taking, or none
    size_t at = 0;
    int64_t pack_ms = 0;  // when it began with it
    int64_t taken_ms = 0; // when it last took a byte
    uint32_t list = 0;    // the one it has
    int64_t round = 0;    // the last one it was given
};

struct Feed
{
    int listener = -1;
    uint64_t run = 0;
    uint32_t list = 0;
    std::vector<FeedType> types; // of the list's tags
    size_t plc_count = 0;
    size_t alarm_count = 0;
    std::vector<FeedPack> packs;
    int list_pack = -1;
    int round_pack = -1; // the newest, or none since the list changed
    int64_t round = 0;
    std::vector<FeedScreen> screens;
    size_t turn = 0; // who goes first
    FeedStatus status;
};

static int new_pack(Feed* feed);
static void let_go(Feed* feed, int& pack);
static void take_screens(Feed* feed, int64_t now_ms);
static bool listen_to(Feed* feed, FeedScreen& screen, int64_t now_ms);
static void refuse(Feed* feed, FeedScreen& screen, const std::string& why, int64_t now_ms);
static void choose_pack(Feed* feed, FeedScreen& screen, int64_t now_ms);
static bool send_to(Feed* feed, FeedScreen& screen, int64_t now_ms, int64_t& left);
static void begin_pack(Feed* feed, FeedScreen& screen, int pack, int64_t now_ms);
static bool drop(Feed* feed, const std::string& why);

Feed* feed_create()
{
    Feed* feed = new Feed;
    std::random_device random;
    feed->run = ((uint64_t)random() << 32) | random();
    return feed;
}

void feed_destroy(Feed* feed)
{
    if (feed != nullptr)
    {
        feed_stop(feed);
        delete feed;
    }
}

bool feed_listen(Feed* feed, const char* address, int port, std::string& error)
{
    feed_stop(feed);
    feed->listener = net_listen(address, port);
    if (feed->listener < 0)
    {
        error = net_error();
        return false;
    }
    return true;
}

void feed_stop(Feed* feed)
{
    for (FeedScreen& screen : feed->screens)
    {
        let_go(feed, screen.pack);
        net_close(screen.sock);
    }
    feed->screens.clear();
    feed->status.screens = 0;
    net_close(feed->listener);
    feed->listener = -1;
}

void feed_set_list(Feed* feed, const FeedList& list)
{
    let_go(feed, feed->list_pack);
    let_go(feed, feed->round_pack); // it goes by the old list
    feed->list++;
    feed->plc_count = list.plcs.size();
    feed->alarm_count = list.alarms.size();
    feed->types.clear();
    feed->list_pack = new_pack(feed);

    MessageBytes& out = feed->packs[feed->list_pack].bytes;
    message_begin(out, MessageKind::LIST);
    message_put_u64(out, feed->run);
    message_put_u32(out, feed->list);
    message_put_u32(out, (uint32_t)list.plcs.size());
    for (const std::string& plc : list.plcs)
    {
        message_put_text(out, plc);
    }
    message_put_u32(out, (uint32_t)list.tags.size());
    for (const FeedTag& tag : list.tags)
    {
        message_put_u32(out, (uint32_t)tag.plc);
        message_put_u8(out, (uint8_t)tag.type);
        message_put_text(out, tag.name);
        feed->types.push_back(tag.type);
    }
    message_put_u32(out, (uint32_t)list.severities.size());
    for (const FeedSeverity& severity : list.severities)
    {
        message_put_u32(out, severity.color);
        message_put_text(out, severity.name);
    }
    message_put_u32(out, (uint32_t)list.alarms.size());
    for (const FeedAlarm& alarm : list.alarms)
    {
        message_put_u32(out, (uint32_t)alarm.plc);
        message_put_u32(out, (uint32_t)alarm.severity);
        message_put_text(out, alarm.name);
        message_put_text(out, alarm.title);
        message_put_text(out, alarm.description);
    }
    message_end(out);
    feed->status.list_bytes = (int)out.size();
}

bool feed_update(Feed* feed, const FeedRound& round)
{
    if (feed->list_pack < 0 || round.value_count != feed->types.size() ||
        round.plc_count != feed->plc_count)
    {
        return false;
    }
    for (size_t i = 0; i < round.active_count; i++)
    {
        if (round.active[i].alarm >= feed->alarm_count)
        {
            return false;
        }
    }

    let_go(feed, feed->round_pack);
    feed->round_pack = new_pack(feed);
    feed->round++;
    FeedPack& pack = feed->packs[feed->round_pack];
    pack.round = feed->round;
    MessageBytes& out = pack.bytes;
    message_begin(out, MessageKind::UPDATE);
    message_put_u64(out, feed->run);
    message_put_u32(out, feed->list);
    message_put_u64(out, (uint64_t)round.time_ms);
    message_put_u32(out, (uint32_t)round.plc_count);
    for (size_t i = 0; i < round.plc_count; i++)
    {
        message_put_u8(out, round.plcs[i].state);
        message_put_u8(out, round.plcs[i].mode);
        message_put_text(out, round.plcs[i].error);
    }

    message_put_u32(out, (uint32_t)round.value_count);
    size_t at = out.size();
    out.resize(at + round.value_count * 9); // right unless there are texts, which add to it
    for (size_t i = 0; i < round.value_count; i++)
    {
        const FeedValue& value = round.values[i];
        if (feed->types[i] == FeedType::TEXT)
        {
            uint32_t size = std::min(value.text_size, MESSAGE_MOST_TEXT);
            if (out.size() < at + 5 + size + (round.value_count - i) * 9)
            {
                out.resize(at + 5 + size + (round.value_count - i) * 9 + out.size() / 2);
            }
            out[at] = value.status;
            memcpy(out.data() + at + 1, &size, sizeof(size));
            memcpy(out.data() + at + 5, value.text, size);
            at += 5 + (size_t)size;
            continue;
        }
        out[at] = value.status;
        if (feed->types[i] == FeedType::REAL)
        {
            memcpy(out.data() + at + 1, &value.real, sizeof(value.real));
        }
        else
        {
            memcpy(out.data() + at + 1, &value.integer, sizeof(value.integer));
        }
        at += 9;
    }
    out.resize(at);

    message_put_u32(out, (uint32_t)round.active_count);
    for (size_t i = 0; i < round.active_count; i++)
    {
        message_put_u32(out, round.active[i].alarm);
        message_put_u64(out, (uint64_t)round.active[i].began_ms);
    }
    message_end(out);
    feed->status.updates++;
    feed->status.update_bytes = (int)out.size();
    return true;
}

bool feed_tick(Feed* feed)
{
    if (feed->listener < 0)
    {
        return false;
    }

    int64_t now_ms = plc_monotonic_ms();
    take_screens(feed, now_ms);
    int64_t left = PASS_BYTES;
    size_t count = feed->screens.size();
    feed->turn = count > 0 ? (feed->turn + 1) % count : 0;
    for (size_t i = 0; i < count; i++)
    {
        FeedScreen& screen = feed->screens[(feed->turn + i) % count];
        if (!listen_to(feed, screen, now_ms) || !send_to(feed, screen, now_ms, left))
        {
            let_go(feed, screen.pack);
            net_close(screen.sock);
            screen.sock = -1;
        }
    }

    feed->status.screens = 0;
    for (size_t i = 0; i < feed->screens.size();)
    {
        if (feed->screens[i].sock < 0)
        {
            feed->screens.erase(feed->screens.begin() + (ptrdiff_t)i);
            continue;
        }
        feed->status.screens += feed->screens[i].step == FeedScreenStep::FED ? 1 : 0;
        i++;
    }
    return left <= 0;
}

void feed_watch(const Feed* feed, std::vector<NetWatch>& watches)
{
    if (feed->listener >= 0)
    {
        watches.push_back({ feed->listener, false });
    }
    for (const FeedScreen& screen : feed->screens)
    {
        watches.push_back({ screen.sock, screen.pack >= 0 });
    }
}

const FeedStatus& feed_status(const Feed* feed)
{
    return feed->status;
}

// ---------------------------------------------------------------------------
//  Packs. The feed itself holds on to the newest list and round; a screen to what it is taking.
// ---------------------------------------------------------------------------

static int new_pack(Feed* feed)
{
    for (size_t i = 0; i < feed->packs.size(); i++)
    {
        if (feed->packs[i].users == 0)
        {
            feed->packs[i].users = 1;
            return (int)i; // with the room it had
        }
    }
    feed->packs.emplace_back();
    feed->packs.back().users = 1;
    return (int)feed->packs.size() - 1;
}

static void let_go(Feed* feed, int& pack)
{
    if (pack >= 0)
    {
        feed->packs[pack].users--;
    }
    pack = -1;
}

// ---------------------------------------------------------------------------
//  Screens.
// ---------------------------------------------------------------------------

static void take_screens(Feed* feed, int64_t now_ms)
{
    for (int sock = net_accept(feed->listener); sock >= 0; sock = net_accept(feed->listener))
    {
        if (feed->screens.size() >= (size_t)(FEED_MOST_SCREENS + MOST_STRANGERS))
        {
            net_close(sock);
            continue;
        }
        FeedScreen screen;
        screen.sock = sock;
        screen.since_ms = now_ms;
        feed->screens.push_back(screen);
    }
}

// A screen says hello and then nothing more, ever. False when it is gone, or is no screen.
static bool listen_to(Feed* feed, FeedScreen& screen, int64_t now_ms)
{
    uint8_t extra = 0;
    bool greeting = screen.step == FeedScreenStep::HELLO;
    int got = greeting ? net_recv(screen.sock, screen.hello + screen.heard,
                                  (int)(MESSAGE_HELLO_SIZE - screen.heard))
                       : net_recv(screen.sock, &extra, 1);
    if (got < 0)
    {
        return false;
    }
    if (!greeting)
    {
        return got == 0 || drop(feed, "it sent something after its hello");
    }
    screen.heard += (size_t)got;
    if (screen.heard < MESSAGE_HELLO_SIZE)
    {
        return now_ms - screen.since_ms < HELLO_MS || drop(feed, "it never said hello");
    }

    MessageReader reader = { .data = screen.hello, .size = MESSAGE_HELLO_SIZE };
    bool ours = message_take_u32(reader) == MESSAGE_HELLO_SIZE &&
                message_take_u8(reader) == (uint8_t)MessageKind::HELLO &&
                memcmp(screen.hello + MESSAGE_HEADER, "PTBX", 4) == 0;
    reader.at += 4;
    uint32_t version = message_take_u32(reader);
    if (!ours)
    {
        return drop(feed, "it is not one of our screens");
    }
    if (version != MESSAGE_VERSION)
    {
        refuse(feed, screen,
               "this service speaks version " + std::to_string(MESSAGE_VERSION) +
                   ", and the screen version " + std::to_string(version),
               now_ms);
        return true;
    }
    int fed = 0;
    for (const FeedScreen& other : feed->screens)
    {
        fed += other.step == FeedScreenStep::FED ? 1 : 0;
    }
    if (fed >= FEED_MOST_SCREENS)
    {
        refuse(feed, screen, "there are " + std::to_string(fed) + " screens already", now_ms);
        return true;
    }
    screen.step = FeedScreenStep::FED;
    screen.since_ms = now_ms;
    screen.round = feed->round > 0 ? feed->round - 1 : 0; // what was before it came is not skipped
    return true;
}

static void refuse(Feed* feed, FeedScreen& screen, const std::string& why, int64_t now_ms)
{
    int pack = new_pack(feed);
    MessageBytes& out = feed->packs[pack].bytes;
    message_begin(out, MessageKind::REFUSED);
    message_put_text(out, why);
    message_end(out);
    begin_pack(feed, screen, pack, now_ms);
    let_go(feed, pack);
    screen.step = FeedScreenStep::REFUSED;
    screen.since_ms = now_ms;
}

static void begin_pack(Feed* feed, FeedScreen& screen, int pack, int64_t now_ms)
{
    screen.pack = pack;
    screen.at = 0;
    screen.pack_ms = now_ms;
    screen.taken_ms = now_ms;
    feed->packs[pack].users++;
}

// The list if it has not got it, else the newest round if it has not got that.
static void choose_pack(Feed* feed, FeedScreen& screen, int64_t now_ms)
{
    if (screen.step != FeedScreenStep::FED || feed->list_pack < 0)
    {
        return;
    }
    if (screen.list != feed->list)
    {
        begin_pack(feed, screen, feed->list_pack, now_ms);
        screen.list = feed->list;
        return;
    }
    if (feed->round_pack >= 0 && screen.round != feed->round)
    {
        feed->status.skipped += feed->round - screen.round - 1;
        begin_pack(feed, screen, feed->round_pack, now_ms);
        screen.round = feed->round;
    }
}

// Sends until it takes no more, has everything, or this pass has done enough. False to let it go.
static bool send_to(Feed* feed, FeedScreen& screen, int64_t now_ms, int64_t& left)
{
    while (left > 0)
    {
        if (screen.pack < 0)
        {
            choose_pack(feed, screen, now_ms);
        }
        if (screen.pack < 0)
        {
            return screen.step != FeedScreenStep::REFUSED;
        }

        const MessageBytes& bytes = feed->packs[screen.pack].bytes;
        int size = (int)std::min(bytes.size() - screen.at, (size_t)SEND_SIZE);
        int sent = net_send_some(screen.sock, bytes.data() + screen.at, size);
        if (sent < 0)
        {
            return false;
        }
        if (sent == 0)
        {
            break;
        }
        screen.taken_ms = now_ms;
        screen.at += (size_t)sent;
        left -= sent;
        feed->status.bytes += sent;
        if (screen.at == bytes.size())
        {
            feed->status.sent += feed->packs[screen.pack].round > 0 ? 1 : 0;
            let_go(feed, screen.pack);
        }
    }

    if (screen.pack >= 0 && left > 0 && now_ms - screen.taken_ms > STUCK_MS)
    {
        return drop(feed, "it took nothing for " + std::to_string(STUCK_MS / 1000) + " s");
    }
    if (screen.pack >= 0 && now_ms - screen.pack_ms > CRAWL_MS)
    {
        return drop(feed, "one message took it over " + std::to_string(CRAWL_MS / 1000) + " s");
    }
    return true;
}

static bool drop(Feed* feed, const std::string& why)
{
    feed->status.dropped++;
    feed->status.last_drop = why;
    return false;
}

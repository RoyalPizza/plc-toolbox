#include "bench_link.hpp"

#include "net.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

constexpr int64_t EPOCH_US = 11644473600000000LL; // from 1601 to 1970

int64_t link_now_us()
{
    FILETIME time;
    GetSystemTimePreciseAsFileTime(&time);
    uint64_t ticks = ((uint64_t)time.dwHighDateTime << 32) | time.dwLowDateTime;
    return (int64_t)(ticks / 10) - EPOCH_US;
}

void link_begin(MessageBytes& out, LinkKind kind)
{
    message_begin(out, (MessageKind)kind);
}

void link_put_run(MessageBytes& out, const LinkRun& run)
{
    for (uint32_t number :
         { run.port, run.screens, run.slow, run.frozen, run.seconds, run.network })
    {
        message_put_u32(out, number);
    }
}

bool link_take_run(MessageReader& reader, LinkRun& run)
{
    for (uint32_t* number :
         { &run.port, &run.screens, &run.slow, &run.frozen, &run.seconds, &run.network })
    {
        *number = message_take_u32(reader);
    }
    return reader.ok && run.port > 0 && run.port < 65536 && run.screens <= LINK_MOST_SCREENS &&
           run.slow <= LINK_MOST_SCREENS && run.frozen <= LINK_MOST_SCREENS &&
           run.screens + run.slow + run.frozen <= LINK_MOST_SCREENS &&
           run.seconds <= LINK_MOST_SECONDS && run.network <= 100000;
}

void link_put_result(MessageBytes& out, const LinkResult& result)
{
    message_put_u32(out, (uint32_t)sizeof(result)); // plain numbers, eight bytes each
    const uint8_t* bytes = (const uint8_t*)&result;
    out.insert(out.end(), bytes, bytes + sizeof(result));
}

bool link_take_result(MessageReader& reader, LinkResult& result)
{
    if (message_take_u32(reader) != sizeof(result) || reader.size - reader.at != sizeof(result))
    {
        return false;
    }
    memcpy(&result, reader.data + reader.at, sizeof(result));
    return true;
}

int link_receive(LinkPipe& pipe, MessageBytes& message)
{
    for (;;)
    {
        uint32_t size = 0;
        if (pipe.received.size() >= MESSAGE_HEADER)
        {
            memcpy(&size, pipe.received.data(), sizeof(size));
            if (size < MESSAGE_HEADER || size > LINK_MOST_SIZE)
            {
                return -1;
            }
            if (pipe.received.size() >= size)
            {
                message.assign(pipe.received.begin(), pipe.received.begin() + size);
                pipe.received.erase(pipe.received.begin(), pipe.received.begin() + size);
                return 1;
            }
        }
        uint8_t buffer[1024];
        int got = net_recv(pipe.sock, buffer, (int)sizeof(buffer));
        if (got <= 0)
        {
            return got;
        }
        pipe.received.insert(pipe.received.end(), buffer, buffer + got);
    }
}

#include "protocol.hpp"

#include "abcip.hpp"
#include "net.hpp"
#include "sim.hpp"

static int not_supported(const Plc* plc);

bool protocol_is_supported(int protocol)
{
    return protocol == PROTO_SIM || protocol == PROTO_ABCIP;
}

int protocol_connect_begin(Plc* plc)
{
    switch (plc->protocol)
    {
        case PROTO_SIM:
            return sim_connect(plc) < 0 ? -1 : 1;
        case PROTO_ABCIP:
            return abcip_connect_begin(plc);
    }
    return not_supported(plc);
}

int protocol_connect_poll(Plc* plc)
{
    switch (plc->protocol)
    {
        case PROTO_SIM:
            return 1;
        case PROTO_ABCIP:
            return abcip_connect_poll(plc);
    }
    return not_supported(plc);
}

void protocol_disconnect(Plc* plc)
{
    switch (plc->protocol)
    {
        case PROTO_SIM:
            sim_disconnect(plc);
            break;
        case PROTO_ABCIP:
            abcip_disconnect(plc);
            break;
    }
}

void protocol_drop(Plc* plc)
{
    switch (plc->protocol)
    {
        case PROTO_SIM:
            sim_disconnect(plc);
            break;
        case PROTO_ABCIP:
            abcip_drop(plc);
            break;
    }
}

int protocol_browse(Plc* plc, char names[][MAX_NAME], unsigned char* types, int max)
{
    switch (plc->protocol)
    {
        case PROTO_SIM:
            return sim_browse(plc, names, types, max);
        case PROTO_ABCIP:
            return abcip_browse(plc, names, types, max);
    }
    return not_supported(plc);
}

int protocol_poll_begin(Plc* plc, Tag* tags, int count)
{
    switch (plc->protocol)
    {
        case PROTO_SIM:
            return sim_poll_begin(plc, tags, count);
        case PROTO_ABCIP:
            return abcip_poll_begin(plc, tags, count);
    }
    return not_supported(plc);
}

int protocol_poll_read(Plc* plc, Tag* tags, int count, Value* out)
{
    switch (plc->protocol)
    {
        case PROTO_SIM:
            return sim_poll_read(plc, tags, count, out);
        case PROTO_ABCIP:
            return abcip_poll_read(plc, tags, count, out);
    }
    return not_supported(plc);
}

int protocol_write_begin(Plc* plc, Tag* tag, Value value)
{
    switch (plc->protocol)
    {
        case PROTO_SIM:
            return sim_write(plc, tag, value) < 0 ? WRITE_REFUSED : 0;
        case PROTO_ABCIP:
            return abcip_write_begin(plc, tag, value);
    }
    not_supported(plc);
    return WRITE_REFUSED;
}

int protocol_write_poll(Plc* plc, Tag* tag)
{
    switch (plc->protocol)
    {
        case PROTO_SIM:
            return 1; // done when it was begun
        case PROTO_ABCIP:
            return abcip_write_poll(plc, tag);
    }
    not_supported(plc);
    return WRITE_REFUSED;
}

int protocol_write(Plc* plc, Tag* tag, Value value)
{
    int result = protocol_write_begin(plc, tag, value);
    while (result == 0)
    {
        result = protocol_write_poll(plc, tag);
        if (result == 0)
        {
            net_sleep(1);
        }
    }
    return result == 1 ? 0 : result;
}

int protocol_idle(Plc* plc)
{
    return plc->protocol == PROTO_ABCIP ? abcip_idle(plc) : 0;
}

static int not_supported(const Plc* plc)
{
    plc_set_error("plc '%s': %s is not implemented in this build", plc->name,
                  plc_protocol_name(plc->protocol));
    return -1;
}

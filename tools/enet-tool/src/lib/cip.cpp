// PLC Enet Tool - CIP explicit messaging

#include <string.h>
#include <stdio.h>

#include "bytes.hpp"
#include "net.hpp"
#include "enip.hpp"
#include "cip.hpp"
#include "trace.hpp"

// RegisterSession data: protocol version 1, options 0
int cip_build_register_session(uint8_t *buf, int cap)
{
    if (cap < ENIP_HEADER_SIZE + 4)
        return 0;

    enip_write_header(buf, ENIP_CMD_REGISTER_SESSION, 4, 0);
    write_u16_le(buf + 24, 1);
    write_u16_le(buf + 26, 0);
    return ENIP_HEADER_SIZE + 4;
}

// Logical path: class, instance, optional attribute. 8-bit segments below 256, 16-bit otherwise.
static int write_segment(uint8_t *p, uint8_t type8, uint16_t value)
{
    if (value < 256)
    {
        p[0] = type8;
        p[1] = (uint8_t)value;
        return 2;
    }
    p[0] = (uint8_t)(type8 | 1);
    p[1] = 0;
    write_u16_le(p + 2, value);
    return 4;
}

// SendRRData (24-byte header, then):
//   0  u32  interface handle (0 = CIP)
//   4  u16  timeout (seconds)
//   6  u16  item count (2)
//   8  u16  null address item type, u16 length 0
//  12  u16  unconnected data item type (0x00B2), u16 length
//  16       Message Router request: service, path size in words, path, data
int cip_build_request(uint8_t *buf, int cap, uint32_t session, uint8_t service,
                      uint16_t class_id, uint16_t instance, int attribute, const uint8_t *data, int data_len)
{
    uint8_t path[12];
    int     path_len = 0;

    path_len += write_segment(path + path_len, 0x20, class_id);
    path_len += write_segment(path + path_len, 0x24, instance);
    if (attribute >= 0)
        path_len += write_segment(path + path_len, 0x30, (uint16_t)attribute);

    int mr_len = 2 + path_len + data_len;
    int total = ENIP_HEADER_SIZE + 16 + mr_len;
    if (total > cap || data_len < 0)
        return 0;

    enip_write_header(buf, ENIP_CMD_SEND_RR_DATA, (uint16_t)(16 + mr_len), session);

    uint8_t *p = buf + ENIP_HEADER_SIZE;
    write_u32_le(p + 0, 0);
    write_u16_le(p + 4, 10);
    write_u16_le(p + 6, 2);
    write_u16_le(p + 8, ENIP_ITEM_NULL_ADDRESS);
    write_u16_le(p + 10, 0);
    write_u16_le(p + 12, ENIP_ITEM_UNCONNECTED_DATA);
    write_u16_le(p + 14, (uint16_t)mr_len);

    uint8_t *mr = p + 16;
    mr[0] = service;
    mr[1] = (uint8_t)(path_len / 2);
    memcpy(mr + 2, path, path_len);
    if (data_len > 0)
        memcpy(mr + 2 + path_len, data, data_len);

    return total;
}

// SendRRData reply: same layout; the unconnected data item holds the Message Router reply:
//   0  u8   reply service (request | 0x80)
//   1  u8   reserved
//   2  u8   general status
//   3  u8   additional status size in words
//   4       additional status words, then reply data
bool cip_parse_reply(const uint8_t *buf, int len, uint8_t request_service, CipReply *out, char *error, int error_cap)
{
    memset(out, 0, sizeof(*out));

    if (len < ENIP_HEADER_SIZE)
    {
        snprintf(error, error_cap, "reply too short");
        return false;
    }

    EnipHeader h;
    enip_read_header(buf, &h);

    if (h.command != ENIP_CMD_SEND_RR_DATA)
    {
        snprintf(error, error_cap, "unexpected reply command 0x%04X", h.command);
        return false;
    }
    if (h.status != 0)
    {
        snprintf(error, error_cap, "encapsulation error 0x%04X: %s", h.status, enip_status_text(h.status));
        return false;
    }
    if (ENIP_HEADER_SIZE + h.length > len)
    {
        snprintf(error, error_cap, "reply shorter than its length field");
        return false;
    }

    const uint8_t *p   = buf + ENIP_HEADER_SIZE;
    const uint8_t *end = p + h.length;

    if (end - p < 8)
    {
        snprintf(error, error_cap, "reply has no item list");
        return false;
    }
    int item_count = read_u16_le(p + 6);
    p += 8;

    const uint8_t *mr = NULL;
    int            mr_len = 0;

    for (int i = 0; i < item_count; i++)
    {
        if (end - p < 4)
            break;
        int type = read_u16_le(p + 0);
        int item_len = read_u16_le(p + 2);
        p += 4;
        if (end - p < item_len)
            break;
        if (type == ENIP_ITEM_UNCONNECTED_DATA)
        {
            mr = p;
            mr_len = item_len;
            break;
        }
        p += item_len;
    }

    if (!mr)
    {
        snprintf(error, error_cap, "reply has no unconnected data item");
        return false;
    }
    if (mr_len < 4)
    {
        snprintf(error, error_cap, "Message Router reply too short");
        return false;
    }

    out->service   = mr[0];
    out->status    = mr[2];
    out->ext_count = mr[3];

    if (out->service != (request_service | CIP_SERVICE_REPLY))
    {
        snprintf(error, error_cap, "reply is for service 0x%02X, expected 0x%02X", out->service, request_service | CIP_SERVICE_REPLY);
        return false;
    }

    int data_at = 4 + out->ext_count * 2;
    if (data_at > mr_len)
    {
        snprintf(error, error_cap, "additional status runs past the reply");
        return false;
    }
    if (out->ext_count > 0)
        out->ext_status = read_u16_le(mr + 4);

    out->data_len = mr_len - data_at;
    if (out->data_len > CIP_MAX_DATA)
        out->data_len = CIP_MAX_DATA;
    memcpy(out->data, mr + data_at, out->data_len);

    return true;
}

bool cip_parse_request(const uint8_t *buf, int len, CipRequest *out)
{
    memset(out, 0, sizeof(*out));
    out->class_id = out->instance = out->attribute = -1;

    if (len < ENIP_HEADER_SIZE)
        return false;

    EnipHeader h;
    enip_read_header(buf, &h);
    if (h.command != ENIP_CMD_SEND_RR_DATA || ENIP_HEADER_SIZE + h.length > len)
        return false;
    out->session = h.session;
    memcpy(out->context, buf + 12, 8);

    const uint8_t *p   = buf + ENIP_HEADER_SIZE;
    const uint8_t *end = p + h.length;
    if (end - p < 8)
        return false;
    int item_count = read_u16_le(p + 6);
    p += 8;

    const uint8_t *mr = NULL;
    int            mr_len = 0;
    for (int i = 0; i < item_count; i++)
    {
        if (end - p < 4)
            return false;
        int type = read_u16_le(p + 0);
        int item_len = read_u16_le(p + 2);
        p += 4;
        if (end - p < item_len)
            return false;
        if (type == ENIP_ITEM_UNCONNECTED_DATA)
        {
            mr = p;
            mr_len = item_len;
        }
        p += item_len;
    }
    if (!mr || mr_len < 2)
        return false;

    out->service = mr[0];
    int path_len = mr[1] * 2;
    if (2 + path_len > mr_len)
        return false;

    // logical segments: 0x20/0x21 class, 0x24/0x25 instance, 0x30/0x31 attribute (8-bit / 16-bit)
    const uint8_t *s = mr + 2;
    const uint8_t *s_end = s + path_len;
    while (s < s_end)
    {
        int  type = s[0] & 0xFC;
        bool wide = (s[0] & 0x03) == 1;
        int  value;
        if (!wide && s_end - s >= 2)
        {
            value = s[1];
            s += 2;
        }
        else if (wide && s_end - s >= 4)
        {
            value = read_u16_le(s + 2);
            s += 4;
        }
        else
            return false;

        if (type == 0x20)
            out->class_id = value;
        else if (type == 0x24)
            out->instance = value;
        else if (type == 0x30)
            out->attribute = value;
        else
            return false;
    }

    out->data = mr + 2 + path_len;
    out->data_len = mr_len - 2 - path_len;
    return true;
}

int cip_build_reply(uint8_t *buf, int cap, const CipRequest *request, uint8_t status, const uint8_t *data, int data_len)
{
    int mr_len = 4 + data_len;
    int total = ENIP_HEADER_SIZE + 16 + mr_len;
    if (total > cap || data_len < 0)
        return 0;

    enip_write_header(buf, ENIP_CMD_SEND_RR_DATA, (uint16_t)(16 + mr_len), request->session);
    memcpy(buf + 12, request->context, 8);

    uint8_t *p = buf + ENIP_HEADER_SIZE;
    write_u32_le(p + 0, 0);
    write_u16_le(p + 4, 0);
    write_u16_le(p + 6, 2);
    write_u16_le(p + 8, ENIP_ITEM_NULL_ADDRESS);
    write_u16_le(p + 10, 0);
    write_u16_le(p + 12, ENIP_ITEM_UNCONNECTED_DATA);
    write_u16_le(p + 14, (uint16_t)mr_len);

    uint8_t *mr = p + 16;
    mr[0] = (uint8_t)(request->service | CIP_SERVICE_REPLY);
    mr[1] = 0;
    mr[2] = status;
    mr[3] = 0;
    if (data_len > 0)
        memcpy(mr + 4, data, data_len);

    return total;
}

// CIP STRING: UINT length, then the characters (a pad byte may follow if the length is odd)
bool cip_parse_string(const uint8_t *data, int len, char *out, int cap)
{
    if (len < 2)
        return false;
    int n = read_u16_le(data);
    if (2 + n > len)
        return false;

    int copy = (n < cap - 1) ? n : cap - 1;
    for (int i = 0; i < copy; i++)
    {
        char c = (char)data[2 + i];
        out[i] = (c >= 32 && c < 127) ? c : '?';
    }
    out[copy] = 0;
    return true;
}

// Interface Configuration (attribute 5): five UDINTs (IPs as little-endian numbers), then the domain STRING
bool cip_parse_interface_config(const uint8_t *data, int len, CipInterfaceConfig *out)
{
    memset(out, 0, sizeof(*out));
    if (len < 20)
        return false;

    out->ip      = read_u32_le(data + 0);
    out->mask    = read_u32_le(data + 4);
    out->gateway = read_u32_le(data + 8);
    out->dns1    = read_u32_le(data + 12);
    out->dns2    = read_u32_le(data + 16);

    // the domain name is optional in practice; accept its absence
    if (len >= 22)
        return cip_parse_string(data + 20, len - 20, out->domain, sizeof(out->domain));
    return true;
}

// ---------------------------------------------------------------------------------------------
// jobs

enum
{
    PHASE_CONNECTING,
    PHASE_REGISTERING,
    PHASE_WAITING,
};

// The request sequence of each job kind
struct JobStep
{
    uint8_t  service;
    uint16_t class_id;
    int      attribute;
};

static const JobStep read_steps[] = {
    { CIP_SERVICE_GET_ATTRIBUTE_SINGLE, CIP_CLASS_TCPIP, CIP_TCPIP_CONTROL },
    { CIP_SERVICE_GET_ATTRIBUTE_SINGLE, CIP_CLASS_TCPIP, CIP_TCPIP_INTERFACE_CONFIG },
    { CIP_SERVICE_GET_ATTRIBUTE_SINGLE, CIP_CLASS_TCPIP, CIP_TCPIP_HOSTNAME },
    { CIP_SERVICE_GET_ATTRIBUTE_SINGLE, CIP_CLASS_ETHERNET_LINK, CIP_ELINK_MAC },
    { CIP_SERVICE_GET_ATTRIBUTE_SINGLE, CIP_CLASS_TCPIP, CIP_TCPIP_STATUS },
    { CIP_SERVICE_GET_ATTRIBUTE_SINGLE, CIP_CLASS_TCPIP, CIP_TCPIP_CAPABILITY },
};

static const JobStep disable_steps[] = {
    { CIP_SERVICE_GET_ATTRIBUTE_SINGLE, CIP_CLASS_ETHERNET_LINK, CIP_ELINK_MAC },      // is it the right device?
    { CIP_SERVICE_GET_ATTRIBUTE_SINGLE, CIP_CLASS_TCPIP, CIP_TCPIP_CONTROL },          // current method
    { CIP_SERVICE_GET_ATTRIBUTE_SINGLE, CIP_CLASS_TCPIP, CIP_TCPIP_INTERFACE_CONFIG }, // is there an IP to keep?
    { CIP_SERVICE_SET_ATTRIBUTE_SINGLE, CIP_CLASS_TCPIP, CIP_TCPIP_CONTROL },          // set static
    { CIP_SERVICE_GET_ATTRIBUTE_SINGLE, CIP_CLASS_TCPIP, CIP_TCPIP_CONTROL },          // read back
};

static const JobStep *job_steps(const CipJob *j, int *count)
{
    if (j->kind == CIP_JOB_READ_TCPIP)
    {
        *count = (int)(sizeof(read_steps) / sizeof(read_steps[0]));
        return read_steps;
    }
    *count = (int)(sizeof(disable_steps) / sizeof(disable_steps[0]));
    return disable_steps;
}

static void job_finish(CipJob *j, int result)
{
    if (j->sock != NET_INVALID_SOCKET)
    {
        if (j->handle)
        {
            uint8_t packet[ENIP_HEADER_SIZE];
            enip_write_header(packet, ENIP_CMD_UNREGISTER_SESSION, 0, j->handle);
            net_tcp_send(j->sock, packet, sizeof(packet));      // no reply; the device closes the connection
        }
        net_close(j->sock);
    }
    j->sock   = NET_INVALID_SOCKET;
    j->handle = 0;
    j->result = result;

    static const char *names[] = { "running", "ok", "already static", "no ip", "refused", "not static",
                                   "wrong device", "unreadable", "unreachable", "error" };
    trace("cip", "job finished: %s%s%s", (result >= 0 && result <= CIP_RESULT_ERROR) ? names[result] : "?",
          j->error[0] ? ", error: " : "", j->error);
}

static bool job_send_step(CipJob *j)
{
    int            count;
    const JobStep *steps = job_steps(j, &count);
    const JobStep *s = &steps[j->step];

    uint8_t data[4];
    int     data_len = 0;
    if (s->service == CIP_SERVICE_SET_ATTRIBUTE_SINGLE)
    {
        write_u32_le(data, j->info.control & ~(uint32_t)CIP_CONTROL_METHOD_MASK);   // keep the DNS bit
        data_len = 4;
    }

    trace("cip", "step %d: service 0x%02X class 0x%02X instance 1 attribute %d%s", j->step, s->service, s->class_id,
          s->attribute, data_len ? " (with 4 bytes of data)" : "");
    uint8_t packet[CIP_MAX_PACKET];
    int     len = cip_build_request(packet, sizeof(packet), j->handle, s->service, s->class_id, 1, s->attribute, data, data_len);
    if (!net_tcp_send(j->sock, packet, len))
    {
        snprintf(j->error, sizeof(j->error), "%s", net_last_error());
        return false;
    }
    j->phase = PHASE_WAITING;
    j->step_start_ms = net_time_ms();
    return true;
}

// Stores one read into info. Returns the attribute's status (0x13 if the data was too short).
static uint8_t store_read(CipJob *j, int class_id, int attribute)
{
    const CipReply *r = &j->reply;
    CipTcpIpInfo   *i = &j->info;
    uint8_t         status = r->status;

    if (class_id == CIP_CLASS_ETHERNET_LINK)
    {
        if (status == 0 && r->data_len < 6)
            status = 0x13;
        if (status == 0)
            memcpy(i->mac, r->data, 6);
        i->mac_status = status;
        return status;
    }

    switch (attribute)
    {
    case CIP_TCPIP_CONTROL:
        if (status == 0 && r->data_len < 4)
            status = 0x13;
        if (status == 0)
            i->control = read_u32_le(r->data);
        i->control_status = status;
        break;
    case CIP_TCPIP_INTERFACE_CONFIG:
        if (status == 0 && !cip_parse_interface_config(r->data, r->data_len, &i->config))
            status = 0x13;
        i->config_status = status;
        break;
    case CIP_TCPIP_HOSTNAME:
        if (status == 0 && !cip_parse_string(r->data, r->data_len, i->hostname, sizeof(i->hostname)))
            status = 0x13;
        i->hostname_status = status;
        break;
    case CIP_TCPIP_STATUS:
        if (status == 0 && r->data_len < 4)
            status = 0x13;
        if (status == 0)
            i->iface_status = read_u32_le(r->data);
        i->iface_status_status = status;
        break;
    case CIP_TCPIP_CAPABILITY:
        if (status == 0 && r->data_len < 4)
            status = 0x13;
        if (status == 0)
            i->capability = read_u32_le(r->data);
        i->capability_status = status;
        break;
    }
    return status;
}

// Handles the reply to the current step. Returns false when the job has finished.
static bool job_handle_reply(CipJob *j)
{
    int            count;
    const JobStep *steps = job_steps(j, &count);
    const JobStep *s = &steps[j->step];

    if (j->kind == CIP_JOB_READ_TCPIP)
    {
        store_read(j, s->class_id, s->attribute);
    }
    else if (j->step == 0)
    {
        if (store_read(j, s->class_id, s->attribute) == 0 && j->check_mac &&
            memcmp(j->info.mac, j->expected_mac, 6) != 0)
        {
            job_finish(j, CIP_RESULT_WRONG_DEVICE);
            return false;
        }
    }
    else if (j->step == 1)
    {
        if (store_read(j, s->class_id, s->attribute) != 0)
        {
            job_finish(j, CIP_RESULT_UNREADABLE);
            return false;
        }
        j->control_before = j->info.control;
        if ((j->info.control & CIP_CONTROL_METHOD_MASK) == CIP_CONTROL_STATIC)
        {
            job_finish(j, CIP_RESULT_ALREADY_STATIC);
            return false;
        }
    }
    else if (j->step == 2)
    {
        if (store_read(j, s->class_id, s->attribute) == 0 && j->info.config.ip == 0)
        {
            job_finish(j, CIP_RESULT_NO_IP);
            return false;
        }
    }
    else if (j->step == 3)
    {
        if (j->reply.status != 0)
        {
            job_finish(j, CIP_RESULT_REFUSED);
            return false;
        }
    }
    else
    {
        if (store_read(j, s->class_id, s->attribute) != 0 ||
            (j->info.control & CIP_CONTROL_METHOD_MASK) != CIP_CONTROL_STATIC)
        {
            job_finish(j, CIP_RESULT_NOT_STATIC);
            return false;
        }
    }

    j->step++;
    if (j->step >= count)
    {
        job_finish(j, CIP_RESULT_OK);
        return false;
    }
    if (!job_send_step(j))
    {
        job_finish(j, CIP_RESULT_ERROR);
        return false;
    }
    return true;
}

bool cip_job_start(CipJob *j, int kind, uint32_t ip, int timeout_ms)
{
    memset(j, 0, sizeof(*j));
    j->kind       = kind;
    j->result     = CIP_RESULT_RUNNING;
    j->ip         = ip;
    j->timeout_ms = timeout_ms;
    j->phase      = PHASE_CONNECTING;

    j->info.control_status = j->info.config_status = j->info.hostname_status = CIP_NOT_READ;
    j->info.mac_status = j->info.iface_status_status = j->info.capability_status = CIP_NOT_READ;

    {
        char ip_text[16];
        net_ip_to_string(ip, ip_text, sizeof(ip_text));
        trace("cip", "job start: %s on %s, timeout %d ms per step", kind == CIP_JOB_READ_TCPIP ? "read TCP/IP settings" : "disable BOOTP/DHCP",
              ip_text, timeout_ms);
    }
    j->sock = net_tcp_connect_start(ip, ENIP_PORT);
    if (j->sock == NET_INVALID_SOCKET)
    {
        snprintf(j->error, sizeof(j->error), "%s", net_last_error());
        job_finish(j, CIP_RESULT_UNREACHABLE);
        return false;
    }
    j->step_start_ms = net_time_ms();
    return true;
}

void cip_job_expect_mac(CipJob *j, const uint8_t mac[6])
{
    j->check_mac = true;
    memcpy(j->expected_mac, mac, 6);
}

bool cip_job_poll(CipJob *j)
{
    if (j->result != CIP_RESULT_RUNNING)
        return false;

    if ((int)(net_time_ms() - j->step_start_ms) >= j->timeout_ms)
    {
        if (j->phase == PHASE_WAITING)
        {
            snprintf(j->error, sizeof(j->error), "no reply within %d ms", j->timeout_ms);
            job_finish(j, CIP_RESULT_ERROR);
        }
        else
        {
            snprintf(j->error, sizeof(j->error), "no answer on TCP %d within %d ms", ENIP_PORT, j->timeout_ms);
            job_finish(j, CIP_RESULT_UNREACHABLE);
        }
        return false;
    }

    if (j->phase == PHASE_CONNECTING)
    {
        int state = net_tcp_connect_poll(j->sock);
        if (state == 0)
            return true;
        if (state < 0)
        {
            snprintf(j->error, sizeof(j->error), "%s", net_last_error());
            job_finish(j, CIP_RESULT_UNREACHABLE);
            return false;
        }

        uint8_t packet[CIP_MAX_PACKET];
        int     len = cip_build_register_session(packet, sizeof(packet));
        if (!net_tcp_send(j->sock, packet, len))
        {
            snprintf(j->error, sizeof(j->error), "%s", net_last_error());
            job_finish(j, CIP_RESULT_UNREACHABLE);
            return false;
        }
        j->phase = PHASE_REGISTERING;
        j->step_start_ms = net_time_ms();
        return true;
    }

    // receive until one whole encapsulation packet is here
    int got = net_tcp_recv(j->sock, j->rx + j->rx_len, (int)sizeof(j->rx) - j->rx_len);
    if (got < 0)
    {
        snprintf(j->error, sizeof(j->error), "%s", net_last_error());
        job_finish(j, j->phase == PHASE_REGISTERING ? CIP_RESULT_UNREACHABLE : CIP_RESULT_ERROR);
        return false;
    }
    j->rx_len += got;
    if (j->rx_len < ENIP_HEADER_SIZE)
        return true;

    EnipHeader h;
    enip_read_header(j->rx, &h);
    int need = ENIP_HEADER_SIZE + h.length;
    if (need > (int)sizeof(j->rx))
    {
        snprintf(j->error, sizeof(j->error), "reply too large (%d bytes)", h.length);
        job_finish(j, CIP_RESULT_ERROR);
        return false;
    }
    if (j->rx_len < need)
        return true;
    j->rx_len = 0;   // one request at a time, so nothing follows

    if (j->phase == PHASE_REGISTERING)
    {
        if (h.command != ENIP_CMD_REGISTER_SESSION || h.status != 0 || h.session == 0)
        {
            if (h.status != 0)
                snprintf(j->error, sizeof(j->error), "RegisterSession refused: %s", enip_status_text(h.status));
            else
                snprintf(j->error, sizeof(j->error), "RegisterSession: unexpected reply");
            job_finish(j, CIP_RESULT_UNREACHABLE);
            return false;
        }
        j->handle = h.session;
        trace("cip", "session registered: handle 0x%08X", j->handle);
        if (!job_send_step(j))
        {
            job_finish(j, CIP_RESULT_ERROR);
            return false;
        }
        return true;
    }

    int            count;
    const JobStep *steps = job_steps(j, &count);
    if (!cip_parse_reply(j->rx, need, steps[j->step].service, &j->reply, j->error, sizeof(j->error)))
    {
        job_finish(j, CIP_RESULT_ERROR);
        return false;
    }
    trace("cip", "reply to step %d: service 0x%02X, status 0x%02X (%s), %d additional status word(s) (first 0x%04X), %d data byte(s)",
          j->step, j->reply.service, j->reply.status, cip_status_text(j->reply.status), j->reply.ext_count,
          j->reply.ext_status, j->reply.data_len);
    return job_handle_reply(j);
}

void cip_job_cancel(CipJob *j)
{
    if (j->result == CIP_RESULT_RUNNING)
    {
        snprintf(j->error, sizeof(j->error), "cancelled");
        job_finish(j, CIP_RESULT_ERROR);
    }
}

const char *cip_method_name(uint32_t control)
{
    switch (control & CIP_CONTROL_METHOD_MASK)
    {
    case CIP_CONTROL_STATIC: return "static (stored IP)";
    case CIP_CONTROL_BOOTP:  return "BOOTP";
    case CIP_CONTROL_DHCP:   return "DHCP";
    }
    return "unknown";
}

void cip_job_summary(const CipJob *j, char *out, int cap)
{
    char ip[16], a[16], b[16], c[16];
    net_ip_to_string(j->ip, ip, sizeof(ip));

    switch (j->result)
    {
    case CIP_RESULT_RUNNING:
        snprintf(out, cap, "still running");
        break;
    case CIP_RESULT_OK:
        if (j->kind == CIP_JOB_READ_TCPIP)
        {
            snprintf(out, cap, "Read the TCP/IP settings of %s.", ip);
        }
        else
        {
            net_ip_to_string(j->info.config.ip, a, sizeof(a));
            net_ip_to_string(j->info.config.mask, b, sizeof(b));
            net_ip_to_string(j->info.config.gateway, c, sizeof(c));
            snprintf(out, cap, "Switched %s from %s to static (Configuration Control 0x%08X), keeping IP %s, mask %s, gateway %s.\n"
                               "Power-cycle the device, then read its settings again to confirm it kept its IP and stays static.",
                     ip, cip_method_name(j->control_before), j->info.control, a, b, c);
        }
        break;
    case CIP_RESULT_ALREADY_STATIC:
        snprintf(out, cap, "%s is already static (Configuration Control 0x%08X). Nothing to do.", ip, j->info.control);
        break;
    case CIP_RESULT_NO_IP:
        snprintf(out, cap, "%s has no IP configured, so it wasn't switched to static. Assign one first.", ip);
        break;
    case CIP_RESULT_REFUSED:
        if (j->reply.ext_count > 0)
            snprintf(a, sizeof(a), " (0x%04X)", j->reply.ext_status);
        else
            a[0] = 0;
        snprintf(out, cap, "%s refused the change: 0x%02X %s%s.\n%s", ip, j->reply.status, cip_status_text(j->reply.status), a,
                 (j->reply.status == 0x0C || j->reply.status == 0x10)
                     ? "Hint: the device is busy or protected. An 843ES with active I/O connections rejects IP changes;\n"
                       "stop the connections and try again."
                     : "Hint: use RSLinx Classic -> Module Configuration -> Port Configuration on the device instead.");
        break;
    case CIP_RESULT_NOT_STATIC:
        snprintf(out, cap, "%s accepted the change but still doesn't read back as static.", ip);
        break;
    case CIP_RESULT_WRONG_DEVICE:
    {
        char found[20], wanted[20];
        net_mac_to_string(j->info.mac, 6, found, sizeof(found));
        net_mac_to_string(j->expected_mac, 6, wanted, sizeof(wanted));
        snprintf(out, cap, "Nothing was changed: %s answers as %s, not %s.\n"
                           "Two devices may be using this IP. Give the new one another address.", ip, found, wanted);
        break;
    }
    case CIP_RESULT_UNREADABLE:
        snprintf(out, cap, "Couldn't read Configuration Control from %s: %s.", ip,
                 cip_status_text(j->info.control_status == CIP_NOT_READ ? 0x13 : j->info.control_status));
        break;
    case CIP_RESULT_UNREACHABLE:
        snprintf(out, cap, "Can't open a CIP session with %s: %s", ip, j->error);
        break;
    default:
        snprintf(out, cap, "Error talking to %s: %s", ip, j->error);
        break;
    }
}

// CIP general status codes (CIP Networks Library Vol 1, Appendix B)
const char *cip_status_text(uint8_t status)
{
    switch (status)
    {
    case 0x00: return "success";
    case 0x01: return "connection failure";
    case 0x02: return "resource unavailable";
    case 0x03: return "invalid parameter value";
    case 0x04: return "path segment error";
    case 0x05: return "path destination unknown (object or instance doesn't exist)";
    case 0x06: return "partial transfer";
    case 0x07: return "connection lost";
    case 0x08: return "service not supported";
    case 0x09: return "invalid attribute value";
    case 0x0A: return "attribute list error";
    case 0x0B: return "already in requested mode/state";
    case 0x0C: return "object state conflict";
    case 0x0D: return "object already exists";
    case 0x0E: return "attribute not settable";
    case 0x0F: return "privilege violation";
    case 0x10: return "device state conflict";
    case 0x11: return "reply data too large";
    case 0x12: return "fragmentation of a primitive value";
    case 0x13: return "not enough data";
    case 0x14: return "attribute not supported";
    case 0x15: return "too much data";
    case 0x16: return "object does not exist";
    case 0x19: return "store operation failure";
    case 0x1E: return "embedded service error";
    case 0x1F: return "vendor specific error";
    case 0x20: return "invalid parameter";
    case 0x26: return "path size invalid";
    }
    return "unknown CIP status";
}

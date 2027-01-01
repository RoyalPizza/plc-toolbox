#include "enip.hpp"

#include "log.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <cstdio>
#include <cstring>

constexpr uint16_t PROTOCOL_VERSION = 1;
constexpr uint16_t CPF_NULL_ADDRESS = 0x0000;
constexpr uint16_t CPF_LIST_IDENTITY = 0x000C;
constexpr uint16_t CPF_UNCONNECTED_DATA = 0x00B2;
constexpr uint16_t CPF_ITEM_COUNT = 2;
constexpr size_t RR_FIXED_SIZE = 6;          // interface handle, timeout
constexpr size_t MAX_MESSAGE_PAYLOAD = 65511; // 65535 minus the header
constexpr size_t SOCKADDR_ITEM_SIZE = 16;
constexpr int MIN_SECONDS = 1;
constexpr size_t TRACE_BYTES_PER_LINE = 64;
constexpr size_t UDP_BUFFER_SIZE = 1500;

static bool send_all(EnipSession& session, const std::vector<uint8_t>& bytes);
static bool receive_exact(EnipSession& session, uint8_t* out, size_t count,
                          ULONGLONG deadline);
static bool exchange(EnipSession& session, uint16_t command, const std::vector<uint8_t>& payload,
                     EnipHeader& reply_header, std::vector<uint8_t>& reply_payload);
static void set_error(EnipSession& session, const char* what);
static void trace_bytes(const EnipSession& session, const char* direction, const uint8_t* data,
                        size_t len);
static bool connect_with_timeout(SOCKET socket, const sockaddr_in& address, int timeout_ms);

bool enip_open(EnipSession& session, const std::string& ip, int timeout_ms, bool trace)
{
    enip_close(session);
    session.ip = ip;
    session.timeout_ms = timeout_ms;
    session.trace = trace;
    session.error.clear();
    session.next_context = 1;

    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons(ENIP_PORT);
    if (inet_pton(AF_INET, ip.c_str(), &address.sin_addr) != 1)
    {
        session.error = "not an IPv4 address";
        return false;
    }

    session.socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (session.socket == INVALID_SOCKET)
    {
        set_error(session, "can't create a socket");
        return false;
    }
    if (!connect_with_timeout(session.socket, address, timeout_ms))
    {
        int socket_error = 0;
        int len = sizeof(socket_error);
        getsockopt(session.socket, SOL_SOCKET, SO_ERROR, (char*)&socket_error, &len);
        session.error = socket_error == WSAECONNREFUSED
                            ? "no TCP connection on port 44818 (refused)"
                            : "no TCP connection on port 44818 (no reply in time)";
        enip_close(session);
        return false;
    }

    DWORD timeout = (DWORD)timeout_ms;
    setsockopt(session.socket, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof(timeout));
    setsockopt(session.socket, SOL_SOCKET, SO_SNDTIMEO, (const char*)&timeout, sizeof(timeout));
    BOOL no_delay = TRUE;
    setsockopt(session.socket, IPPROTO_TCP, TCP_NODELAY, (const char*)&no_delay,
               sizeof(no_delay));

    std::vector<uint8_t> payload;
    cip_put_u16(payload, PROTOCOL_VERSION);
    cip_put_u16(payload, 0); // option flags
    EnipHeader reply_header;
    std::vector<uint8_t> reply_payload;
    if (!exchange(session, ENIP_REGISTER_SESSION, payload, reply_header, reply_payload))
    {
        enip_close(session);
        return false;
    }
    session.session_handle = reply_header.session_handle;
    return true;
}

void enip_close(EnipSession& session)
{
    if (session.socket == INVALID_SOCKET)
    {
        return;
    }
    if (session.session_handle != 0)
    {
        std::vector<uint8_t> message;
        std::vector<uint8_t> empty;
        enip_build_message(ENIP_UNREGISTER_SESSION, session.session_handle, 0, empty, message);
        send(session.socket, (const char*)message.data(), (int)message.size(), 0);
    }
    closesocket(session.socket);
    session.socket = INVALID_SOCKET;
    session.session_handle = 0;
}

bool enip_request(EnipSession& session, const std::vector<uint8_t>& request, CipReply& reply)
{
    reply = CipReply();
    if (session.socket == INVALID_SOCKET)
    {
        session.error = "session not open";
        return false;
    }

    int seconds = (session.timeout_ms + 999) / 1000;
    std::vector<uint8_t> payload;
    enip_build_rr_payload(request, (uint16_t)(seconds < MIN_SECONDS ? MIN_SECONDS : seconds),
                          payload);

    EnipHeader reply_header;
    std::vector<uint8_t> reply_payload;
    if (!exchange(session, ENIP_SEND_RR_DATA, payload, reply_header, reply_payload))
    {
        return false;
    }

    std::vector<uint8_t> cip_bytes;
    if (!enip_parse_rr_payload(reply_payload.data(), reply_payload.size(), cip_bytes) ||
        !cip_parse_reply(cip_bytes.data(), cip_bytes.size(), reply))
    {
        session.error = "malformed reply";
        return false;
    }
    // A routed request (Unconnected_Send) answers with the embedded service's reply, or with
    // its own service code if the routing failed: either is fine.
    if (reply.service != request[0] && request[0] != CIP_UNCONNECTED_SEND)
    {
        session.error = "reply to a different service";
        return false;
    }
    return true;
}

bool enip_list_identity(const std::vector<std::string>& addresses, int wait_ms,
                        std::vector<EnipIdentity>& found)
{
    found.clear();
    SOCKET udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (udp == INVALID_SOCKET)
    {
        log_error("list identity: can't create a UDP socket (%d)", WSAGetLastError());
        return false;
    }

    std::vector<uint8_t> message;
    std::vector<uint8_t> empty;
    enip_build_message(ENIP_LIST_IDENTITY, 0, 0, empty, message);
    for (const std::string& text : addresses)
    {
        sockaddr_in address = {};
        address.sin_family = AF_INET;
        address.sin_port = htons(ENIP_PORT);
        if (inet_pton(AF_INET, text.c_str(), &address.sin_addr) != 1)
        {
            continue;
        }
        sendto(udp, (const char*)message.data(), (int)message.size(), 0,
               (const sockaddr*)&address, sizeof(address));
    }

    ULONGLONG deadline = GetTickCount64() + (ULONGLONG)wait_ms;
    uint8_t buffer[UDP_BUFFER_SIZE];
    while (GetTickCount64() < deadline)
    {
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(udp, &readable);
        ULONGLONG left = deadline - GetTickCount64();
        timeval wait = { (long)(left / 1000), (long)((left % 1000) * 1000) };
        if (select(0, &readable, nullptr, nullptr, &wait) <= 0)
        {
            break;
        }

        sockaddr_in from = {};
        int from_len = sizeof(from);
        int received = recvfrom(udp, (char*)buffer, (int)sizeof(buffer), 0, (sockaddr*)&from,
                                &from_len);
        if (received < (int)ENIP_HEADER_SIZE)
        {
            continue;
        }
        EnipHeader header = enip_parse_header(buffer);
        if (header.command != ENIP_LIST_IDENTITY || header.status != 0)
        {
            continue;
        }

        EnipIdentity identity;
        if (!enip_parse_list_identity(buffer + ENIP_HEADER_SIZE, (size_t)received - ENIP_HEADER_SIZE,
                                      identity))
        {
            continue;
        }
        char text[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &from.sin_addr, text, sizeof(text));
        identity.ip = text; // where it answered from, not what it claims
        bool seen = false;
        for (const EnipIdentity& earlier : found)
        {
            seen = seen || earlier.ip == identity.ip;
        }
        if (!seen)
        {
            found.push_back(identity);
        }
    }

    closesocket(udp);
    return true;
}

void enip_build_message(uint16_t command, uint32_t session_handle, uint64_t sender_context,
                        const std::vector<uint8_t>& payload, std::vector<uint8_t>& out)
{
    out.clear();
    cip_put_u16(out, command);
    cip_put_u16(out, (uint16_t)payload.size());
    cip_put_u32(out, session_handle);
    cip_put_u32(out, 0); // status
    cip_put_u32(out, (uint32_t)(sender_context & 0xFFFFFFFF));
    cip_put_u32(out, (uint32_t)(sender_context >> 32));
    cip_put_u32(out, 0); // options
    out.insert(out.end(), payload.begin(), payload.end());
}

void enip_build_rr_payload(const std::vector<uint8_t>& cip_request, uint16_t timeout_seconds,
                           std::vector<uint8_t>& out)
{
    out.clear();
    cip_put_u32(out, 0); // interface handle: CIP
    cip_put_u16(out, timeout_seconds);
    cip_put_u16(out, CPF_ITEM_COUNT);
    cip_put_u16(out, CPF_NULL_ADDRESS);
    cip_put_u16(out, 0);
    cip_put_u16(out, CPF_UNCONNECTED_DATA);
    cip_put_u16(out, (uint16_t)cip_request.size());
    out.insert(out.end(), cip_request.begin(), cip_request.end());
}

EnipHeader enip_parse_header(const uint8_t* data)
{
    std::vector<uint8_t> bytes(data, data + ENIP_HEADER_SIZE);
    CipReader reader = cip_reader(bytes);
    EnipHeader header;
    header.command = cip_read_u16(reader);
    header.len = cip_read_u16(reader);
    header.session_handle = cip_read_u32(reader);
    header.status = cip_read_u32(reader);
    header.sender_context = cip_read_u64(reader);
    header.options = cip_read_u32(reader);
    return header;
}

bool enip_parse_rr_payload(const uint8_t* data, size_t len, std::vector<uint8_t>& cip_reply)
{
    cip_reply.clear();
    if (len < RR_FIXED_SIZE)
    {
        return false;
    }
    std::vector<uint8_t> bytes(data + RR_FIXED_SIZE, data + len);
    CipReader reader = cip_reader(bytes);
    uint16_t count = cip_read_u16(reader);
    for (uint16_t i = 0; i < count && reader.ok; i++)
    {
        uint16_t type = cip_read_u16(reader);
        uint16_t item_len = cip_read_u16(reader);
        if (!reader.ok || reader.position + item_len > reader.len)
        {
            return false;
        }
        if (type == CPF_UNCONNECTED_DATA)
        {
            cip_reply.assign(bytes.begin() + (ptrdiff_t)reader.position,
                             bytes.begin() + (ptrdiff_t)(reader.position + item_len));
            return true;
        }
        reader.position += item_len;
    }
    return false;
}

bool enip_parse_list_identity(const uint8_t* data, size_t len, EnipIdentity& out)
{
    out = EnipIdentity();
    std::vector<uint8_t> bytes(data, data + len);
    CipReader reader = cip_reader(bytes);
    uint16_t count = cip_read_u16(reader);
    for (uint16_t i = 0; i < count && reader.ok; i++)
    {
        uint16_t type = cip_read_u16(reader);
        uint16_t item_len = cip_read_u16(reader);
        size_t item_end = reader.position + item_len;
        if (!reader.ok || item_end > reader.len)
        {
            return false;
        }
        if (type != CPF_LIST_IDENTITY)
        {
            reader.position = item_end;
            continue;
        }

        cip_read_u16(reader); // encapsulation protocol version
        reader.position += SOCKADDR_ITEM_SIZE; // the device's own idea of its address
        out.vendor = cip_read_u16(reader);
        out.device_type = cip_read_u16(reader);
        out.product_code = cip_read_u16(reader);
        out.revision_major = cip_read_u8(reader);
        out.revision_minor = cip_read_u8(reader);
        out.status = cip_read_u16(reader);
        out.serial = cip_read_u32(reader);
        out.product_name = cip_read_short_string(reader);
        out.state = cip_read_u8(reader);
        return reader.ok && reader.position <= item_end;
    }
    return false;
}

std::string enip_ip_text(uint32_t address)
{
    char text[INET_ADDRSTRLEN];
    snprintf(text, sizeof(text), "%u.%u.%u.%u", (address >> 24) & 0xFF, (address >> 16) & 0xFF,
             (address >> 8) & 0xFF, address & 0xFF);
    return text;
}

bool enip_parse_ip(const std::string& text, uint32_t& address)
{
    in_addr parsed = {};
    if (inet_pton(AF_INET, text.c_str(), &parsed) != 1)
    {
        return false;
    }
    address = ntohl(parsed.s_addr);
    return true;
}

static bool send_all(EnipSession& session, const std::vector<uint8_t>& bytes)
{
    size_t sent = 0;
    while (sent < bytes.size())
    {
        int result = send(session.socket, (const char*)bytes.data() + sent,
                          (int)(bytes.size() - sent), 0);
        if (result <= 0)
        {
            set_error(session, "send failed");
            return false;
        }
        sent += (size_t)result;
    }
    return true;
}

// Reads exactly count bytes by the deadline (a tick count). The deadline covers the whole
// reply: a device sending a byte at a time can't keep resetting it.
static bool receive_exact(EnipSession& session, uint8_t* out, size_t count, ULONGLONG deadline)
{
    size_t received = 0;
    while (received < count)
    {
        ULONGLONG now = GetTickCount64();
        if (now >= deadline)
        {
            session.error = "no reply (timed out)";
            return false;
        }
        ULONGLONG left_ms = deadline - now;
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(session.socket, &readable);
        timeval wait = { (long)(left_ms / 1000), (long)(left_ms % 1000) * 1000 };
        int ready = select(0, &readable, nullptr, nullptr, &wait);
        if (ready == 0)
        {
            session.error = "no reply (timed out)";
            return false;
        }
        if (ready < 0)
        {
            set_error(session, "receive failed");
            return false;
        }
        int result = recv(session.socket, (char*)out + received, (int)(count - received), 0);
        if (result == 0)
        {
            session.error = "device closed the connection";
            return false;
        }
        if (result < 0)
        {
            set_error(session, WSAGetLastError() == WSAETIMEDOUT ? "no reply (timed out)"
                                                                   : "receive failed");
            return false;
        }
        received += (size_t)result;
    }
    return true;
}

// One request, one reply, matched by sender context.
static bool exchange(EnipSession& session, uint16_t command, const std::vector<uint8_t>& payload,
                     EnipHeader& reply_header, std::vector<uint8_t>& reply_payload)
{
    uint64_t context = session.next_context++;
    std::vector<uint8_t> message;
    enip_build_message(command, session.session_handle, context, payload, message);
    trace_bytes(session, ">>", message.data(), message.size());
    if (!send_all(session, message))
    {
        return false;
    }

    ULONGLONG deadline = GetTickCount64() + (ULONGLONG)session.timeout_ms;
    uint8_t header_bytes[ENIP_HEADER_SIZE];
    if (!receive_exact(session, header_bytes, sizeof(header_bytes), deadline))
    {
        return false;
    }
    reply_header = enip_parse_header(header_bytes);
    if (reply_header.len > MAX_MESSAGE_PAYLOAD)
    {
        session.error = "reply length out of range";
        return false;
    }
    reply_payload.resize(reply_header.len);
    if (reply_header.len > 0 &&
        !receive_exact(session, reply_payload.data(), reply_header.len, deadline))
    {
        return false;
    }
    if (session.trace)
    {
        std::vector<uint8_t> whole(header_bytes, header_bytes + ENIP_HEADER_SIZE);
        whole.insert(whole.end(), reply_payload.begin(), reply_payload.end());
        trace_bytes(session, "<<", whole.data(), whole.size());
    }

    if (reply_header.command != command || reply_header.sender_context != context)
    {
        session.error = "reply doesn't match the request";
        return false;
    }
    if (reply_header.status != 0)
    {
        char text[80];
        snprintf(text, sizeof(text), "encapsulation status 0x%04X", reply_header.status);
        session.error = text;
        return false;
    }
    return true;
}

static void set_error(EnipSession& session, const char* what)
{
    int code = WSAGetLastError();
    if (code == 0)
    {
        session.error = what;
        return;
    }
    char text[120];
    snprintf(text, sizeof(text), "%s (Winsock %d)", what, code);
    session.error = text;
}

static void trace_bytes(const EnipSession& session, const char* direction, const uint8_t* data,
                        size_t len)
{
    if (!session.trace)
    {
        return;
    }
    for (size_t start = 0; start < len; start += TRACE_BYTES_PER_LINE)
    {
        std::string hex;
        for (size_t i = start; i < len && i < start + TRACE_BYTES_PER_LINE; i++)
        {
            char byte[4];
            snprintf(byte, sizeof(byte), "%02X ", data[i]);
            hex += byte;
        }
        log_info("trace %s %s %s", session.ip.c_str(), direction, hex.c_str());
    }
}

// connect() with a time limit: non-blocking, wait with select, then back to blocking.
static bool connect_with_timeout(SOCKET socket, const sockaddr_in& address, int timeout_ms)
{
    u_long non_blocking = 1;
    ioctlsocket(socket, FIONBIO, &non_blocking);
    int result = connect(socket, (const sockaddr*)&address, sizeof(address));
    if (result != 0 && WSAGetLastError() != WSAEWOULDBLOCK)
    {
        return false;
    }
    if (result != 0)
    {
        fd_set writable;
        fd_set failed;
        FD_ZERO(&writable);
        FD_ZERO(&failed);
        FD_SET(socket, &writable);
        FD_SET(socket, &failed);
        timeval wait = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
        if (select(0, nullptr, &writable, &failed, &wait) <= 0 || FD_ISSET(socket, &failed))
        {
            return false;
        }
    }
    u_long blocking = 0;
    ioctlsocket(socket, FIONBIO, &blocking);
    return true;
}

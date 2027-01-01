// PLC Enet Tool - CIP explicit messaging (unconnected, over an EtherNet/IP TCP session)
//
// Session: TCP 44818 -> RegisterSession -> SendRRData (one request/reply each) -> UnRegisterSession.
// Calls block for at most the session timeout. Fine for the CLI; revisit for the GUI (v2).
// Reference: docs/downloaded/opener (cpf.c, ciptcpipinterface.c), docs/downloaded/wireshark, docs/enet-tool-design.md section 3c.

#ifndef CIP_HPP
#define CIP_HPP

#include <stdint.h>
#include "net.hpp"

#define CIP_SERVICE_GET_ATTRIBUTE_SINGLE  0x0E
#define CIP_SERVICE_SET_ATTRIBUTE_SINGLE  0x10
#define CIP_SERVICE_REPLY                 0x80    // reply service = request service | 0x80

#define CIP_CLASS_IDENTITY                0x01
#define CIP_CLASS_TCPIP                   0xF5
#define CIP_CLASS_ETHERNET_LINK           0xF6

// TCP/IP Interface Object (0xF5) instance 1 attributes
#define CIP_TCPIP_STATUS                  1       // DWORD
#define CIP_TCPIP_CAPABILITY              2       // DWORD
#define CIP_TCPIP_CONTROL                 3       // DWORD, Configuration Control
#define CIP_TCPIP_INTERFACE_CONFIG        5       // IP, mask, gateway, DNS 1, DNS 2, domain
#define CIP_TCPIP_HOSTNAME                6       // STRING

// Ethernet Link Object (0xF6) instance 1 attributes
#define CIP_ELINK_MAC                     3       // USINT[6]

// Configuration Control (attribute 3): bits 0-3 are the method, bit 4 enables DNS
#define CIP_CONTROL_METHOD_MASK           0x0F
#define CIP_CONTROL_STATIC                0
#define CIP_CONTROL_BOOTP                 1
#define CIP_CONTROL_DHCP                  2
#define CIP_CONTROL_DNS_ENABLE            0x10

// Configuration Capability (attribute 2)
#define CIP_CAP_BOOTP_CLIENT              0x01
#define CIP_CAP_DNS_CLIENT                0x02
#define CIP_CAP_DHCP_CLIENT               0x04
#define CIP_CAP_DHCP_DNS_UPDATE           0x08
#define CIP_CAP_SETTABLE                  0x10
#define CIP_CAP_HARDWARE_CONFIGURABLE     0x20
#define CIP_CAP_CHANGE_NEEDS_RESET        0x40
#define CIP_CAP_ACD                       0x80

// Status (attribute 1): bits 0-3 say where the configuration came from
#define CIP_STATUS_CONFIG_MASK            0x0F
#define CIP_STATUS_NOT_CONFIGURED         0
#define CIP_STATUS_FROM_BOOTP_DHCP_NV     1
#define CIP_STATUS_FROM_HARDWARE          2       // switches / thumbwheels
#define CIP_STATUS_CONFIG_PENDING         0x20
#define CIP_STATUS_ACD_CONFLICT           0x40
#define CIP_STATUS_ACD_FAULT              0x80

#define CIP_MAX_DATA                      500
#define CIP_MAX_PACKET                    600

struct CipReply
{
    uint8_t  service;              // reply service code (request | 0x80)
    uint8_t  status;               // general status, 0 = success
    uint16_t ext_status;           // first additional status word, if any
    int      ext_count;            // number of additional status words
    uint8_t  data[CIP_MAX_DATA];
    int      data_len;
};

struct CipInterfaceConfig
{
    uint32_t ip;
    uint32_t mask;
    uint32_t gateway;
    uint32_t dns1;
    uint32_t dns2;
    char     domain[49];
};

// A SendRRData request carrying one unconnected Message Router request (the device side)
struct CipRequest
{
    uint32_t       session;
    uint8_t        context[8];
    uint8_t        service;
    int            class_id;       // -1 if the path has none
    int            instance;       // -1 if the path has none
    int            attribute;      // -1 if the path has none
    const uint8_t *data;           // request data after the path (points into the parsed buffer)
    int            data_len;
};

// Device side (used by the fake device and selftest): parse a SendRRData request, build its reply.
bool cip_parse_request(const uint8_t *buf, int len, CipRequest *out);
int  cip_build_reply(uint8_t *buf, int cap, const CipRequest *request, uint8_t status, const uint8_t *data, int data_len);

// Packet building and parsing (no network, used by selftest)
int  cip_build_register_session(uint8_t *buf, int cap);
int  cip_build_request(uint8_t *buf, int cap, uint32_t session, uint8_t service,
                       uint16_t class_id, uint16_t instance, int attribute, const uint8_t *data, int data_len);
bool cip_parse_reply(const uint8_t *buf, int len, uint8_t request_service, CipReply *out, char *error, int error_cap);
bool cip_parse_interface_config(const uint8_t *data, int len, CipInterfaceConfig *out);
bool cip_parse_string(const uint8_t *data, int len, char *out, int cap);  // CIP STRING: UINT length + chars

const char *cip_status_text(uint8_t status);

// ---------------------------------------------------------------------------------------------
// Jobs: one high-level operation over its own session, non-blocking (start, poll until false).
// connect -> RegisterSession -> requests one at a time -> UnRegisterSession -> close.

enum CipJobKind
{
    CIP_JOB_READ_TCPIP,            // read the TCP/IP settings (attributes 3, 5, 6, MAC, 1, 2)
    CIP_JOB_DISABLE_BOOTP,         // switch Configuration Control to static, keeping the IP, and read it back
};

enum CipJobResult
{
    CIP_RESULT_RUNNING,
    CIP_RESULT_OK,                 // read: done (single attributes may still be unavailable); disable: now static
    CIP_RESULT_ALREADY_STATIC,     // disable: nothing to do
    CIP_RESULT_NO_IP,              // disable: the device has no IP configured, so it wasn't locked in
    CIP_RESULT_REFUSED,            // disable: the device refused the change (see reply.status)
    CIP_RESULT_NOT_STATIC,         // disable: accepted, but doesn't read back as static
    CIP_RESULT_WRONG_DEVICE,       // disable: another device than the expected one has this IP
    CIP_RESULT_UNREADABLE,         // disable: couldn't read Configuration Control
    CIP_RESULT_UNREACHABLE,        // couldn't connect or open a session
    CIP_RESULT_ERROR,              // transport or format error after connecting (see error)
};

#define CIP_NOT_READ 0xFF          // attribute status before it's been read

// TCP/IP settings. Each *_status is the CIP status of that read (0 = ok, CIP_NOT_READ = not read).
struct CipTcpIpInfo
{
    uint8_t            control_status;
    uint32_t           control;          // attribute 3
    uint8_t            config_status;
    CipInterfaceConfig config;           // attribute 5
    uint8_t            hostname_status;
    char               hostname[65];     // attribute 6
    uint8_t            mac_status;
    uint8_t            mac[6];           // Ethernet Link attribute 3
    uint8_t            iface_status_status;
    uint32_t           iface_status;     // attribute 1
    uint8_t            capability_status;
    uint32_t           capability;       // attribute 2
};

struct CipJob
{
    int          kind;
    int          result;
    uint32_t     ip;
    int          timeout_ms;             // per step: connect, and each reply
    NetSocket    sock;
    uint32_t     handle;
    int          phase;
    int          step;
    uint32_t     step_start_ms;
    uint8_t      rx[CIP_MAX_PACKET];
    int          rx_len;
    CipTcpIpInfo info;
    uint32_t     control_before;         // disable: Configuration Control before the change
    CipReply     reply;                  // last reply (for REFUSED: status and additional status)
    bool         check_mac;              // disable: only if the device has expected_mac
    uint8_t      expected_mac[6];
    char         error[256];
};

bool cip_job_start(CipJob *j, int kind, uint32_t ip, int timeout_ms);

// Right after starting a disable: change nothing if the device at this IP turns out to have another
// MAC (someone else already had the IP). A device that won't tell its MAC is changed all the same.
void cip_job_expect_mac(CipJob *j, const uint8_t mac[6]);
bool cip_job_poll(CipJob *j);            // true while running; then see j->result
void cip_job_cancel(CipJob *j);

// Outcome of a finished job in plain words, the same in the CLI and GUI.
// Disable: one or more lines, with a hint when the device refused.
void cip_job_summary(const CipJob *j, char *out, int cap);

// "static (stored IP)", "BOOTP", "DHCP"
const char *cip_method_name(uint32_t control);

#endif

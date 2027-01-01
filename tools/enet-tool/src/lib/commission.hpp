// PLC Enet Tool - commissioning: BOOTP/DHCP server + Disable BOOTP/DHCP after each assignment
//
// Shared by the CLI (bootp-server --disable) and the GUI (BOOTP/DHCP tab) so both behave the same.
// Each assignment moves through: Waiting -> Offered -> Assigned -> Disabling -> Disabled
// (or Declined / Disable failed). Disable retries while the device is still starting up.
// Reference: docs/enet-tool-design.md sections 4 and 6.5.

#ifndef COMMISSION_HPP
#define COMMISSION_HPP

#include <stdint.h>
#include "bootp.hpp"
#include "cip.hpp"

#define COMMISSION_DISABLE_DELAY_MS   2000    // first attempt after the device got its address
#define COMMISSION_DISABLE_RETRY_MS   2000
#define COMMISSION_DISABLE_GIVE_UP_MS 30000
#define COMMISSION_DISABLE_TIMEOUT_MS 1000    // per connect / reply

enum CommissionState
{
    COMMISSION_WAITING,           // no request from this MAC yet
    COMMISSION_OFFERED,           // DHCPOFFER sent
    COMMISSION_ASSIGNED,          // DHCPACK / BOOTREPLY sent, no disable asked for
    COMMISSION_DISABLING,         // assigned; Disable BOOTP/DHCP pending or running
    COMMISSION_DISABLED,          // assigned and switched to static
    COMMISSION_DISABLE_FAILED,    // assigned, but Disable didn't work (see detail)
    COMMISSION_DECLINED,          // the device says the address is already in use
};

struct CommissionItem
{
    uint8_t  mac[6];
    uint32_t ip;
    bool     disable;             // run Disable BOOTP/DHCP after assigning
    int      state;
    int      attempts;            // Disable attempts so far
    int      attempts_done;       // finished attempts (for reporting progress)
    uint32_t assigned_ms;         // server time the device got its address
    uint32_t next_ms;             // server time of the next Disable attempt
    bool     job_running;
    CipJob   job;
    char     detail[512];         // outcome of the last Disable attempt
};

struct Commission
{
    BootpServer    server;
    CommissionItem items[BOOTP_MAX_ASSIGNMENTS];
    int            count;
    char           error[256];
};

bool commission_start(Commission *c, uint32_t nic_ip, uint32_t mask, uint32_t gateway);

// Items are kept in the same order as the server's assignments.
bool commission_add(Commission *c, const uint8_t mac[6], uint32_t ip, bool disable);
void commission_remove(Commission *c, int index);

// Runs the server and any Disable jobs. Writes up to max server events; returns the count, or -1 on error.
int  commission_poll(Commission *c, BootpEvent *events, int max);

// True when there is at least one item and every item is done (assigned, disabled, or failed).
bool commission_finished(const Commission *c);

void commission_stop(Commission *c);

// Server time (ms since commission_start)
uint32_t commission_time_ms(const Commission *c);

const char *commission_state_text(int state);

#endif

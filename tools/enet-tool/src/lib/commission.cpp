// PLC Enet Tool - commissioning: BOOTP/DHCP server + Disable BOOTP/DHCP after each assignment

#include <string.h>
#include <stdio.h>

#include "net.hpp"
#include "bootp.hpp"
#include "cip.hpp"
#include "commission.hpp"
#include "trace.hpp"

static void set_state(CommissionItem *item, int state)
{
    if (item->state != state)
    {
        char ip[16];
        net_ip_to_string(item->ip, ip, sizeof(ip));
        trace("comm", "%s: %s -> %s", ip, commission_state_text(item->state), commission_state_text(state));
    }
    item->state = state;
}

bool commission_start(Commission *c, uint32_t nic_ip, uint32_t mask, uint32_t gateway)
{
    memset(c, 0, sizeof(*c));

    if (!bootp_server_start(&c->server, nic_ip, mask, gateway, NULL, 0))
    {
        snprintf(c->error, sizeof(c->error), "%s", c->server.error);
        return false;
    }
    return true;
}

uint32_t commission_time_ms(const Commission *c)
{
    return net_time_ms() - c->server.start_ms;
}

bool commission_add(Commission *c, const uint8_t mac[6], uint32_t ip, bool disable)
{
    if (!bootp_server_add(&c->server, mac, ip))
    {
        snprintf(c->error, sizeof(c->error), "%s", c->server.error);
        return false;
    }

    CommissionItem *item = &c->items[c->count++];
    memset(item, 0, sizeof(*item));
    memcpy(item->mac, mac, 6);
    item->ip      = ip;
    item->disable = disable;
    item->state   = COMMISSION_WAITING;
    return true;
}

void commission_remove(Commission *c, int index)
{
    if (index < 0 || index >= c->count)
        return;

    if (c->items[index].job_running)
        cip_job_cancel(&c->items[index].job);

    bootp_server_remove(&c->server, index);
    memmove(&c->items[index], &c->items[index + 1], (c->count - index - 1) * sizeof(CommissionItem));
    c->count--;
}

static void on_event(Commission *c, const BootpEvent *e)
{
    if (e->assignment < 0 || e->assignment >= c->count)
        return;

    CommissionItem *item = &c->items[e->assignment];

    switch (e->action)
    {
    case BOOTP_ACTION_OFFERED:
        if (item->state == COMMISSION_WAITING || item->state == COMMISSION_DECLINED)
            set_state(item, COMMISSION_OFFERED);
        break;

    case BOOTP_ACTION_REPLIED:
    case BOOTP_ACTION_ACKED:
        // A device that asks again after being disabled didn't keep it: start over.
        if (item->state == COMMISSION_DISABLING)
            break;
        item->assigned_ms = e->time_ms;
        if (item->disable)
        {
            set_state(item, COMMISSION_DISABLING);
            item->attempts      = 0;
            item->attempts_done = 0;
            item->next_ms       = e->time_ms + COMMISSION_DISABLE_DELAY_MS;
            item->detail[0]     = 0;
        }
        else
        {
            set_state(item, COMMISSION_ASSIGNED);
        }
        break;

    case BOOTP_ACTION_DECLINED:
        if (item->job_running)
        {
            cip_job_cancel(&item->job);
            item->job_running = false;
        }
        set_state(item, COMMISSION_DECLINED);
        break;

    default:
        break;
    }
}

static void run_disable(Commission *c, CommissionItem *item)
{
    uint32_t now = commission_time_ms(c);

    if (!item->job_running)
    {
        if (now < item->next_ms)
            return;
        item->attempts++;
        trace("comm", "disable attempt %d starting", item->attempts);
        item->job_running = cip_job_start(&item->job, CIP_JOB_DISABLE_BOOTP, item->ip, COMMISSION_DISABLE_TIMEOUT_MS);
        cip_job_expect_mac(&item->job, item->mac);
        if (item->job_running)
            return;
        // failed to even start: handled below as an unreachable result
    }
    else if (cip_job_poll(&item->job))
    {
        return;
    }

    item->job_running = false;
    item->attempts_done = item->attempts;
    trace("comm", "disable attempt %d finished: result %d", item->attempts, item->job.result);
    cip_job_summary(&item->job, item->detail, sizeof(item->detail));

    int result = item->job.result;
    now = commission_time_ms(c);

    if (result == CIP_RESULT_OK || result == CIP_RESULT_ALREADY_STATIC)
    {
        set_state(item, COMMISSION_DISABLED);
    }
    else if ((result == CIP_RESULT_UNREACHABLE || result == CIP_RESULT_ERROR) &&
             now - item->assigned_ms < COMMISSION_DISABLE_GIVE_UP_MS)
    {
        item->next_ms = now + COMMISSION_DISABLE_RETRY_MS;     // still starting up: try again
    }
    else
    {
        set_state(item, COMMISSION_DISABLE_FAILED);
    }
}

int commission_poll(Commission *c, BootpEvent *events, int max)
{
    int count = bootp_server_poll(&c->server, events, max);
    if (count < 0)
    {
        snprintf(c->error, sizeof(c->error), "%s", c->server.error);
        return -1;
    }

    for (int i = 0; i < count; i++)
        on_event(c, &events[i]);

    for (int i = 0; i < c->count; i++)
    {
        if (c->items[i].state == COMMISSION_DISABLING)
            run_disable(c, &c->items[i]);
    }

    return count;
}

bool commission_finished(const Commission *c)
{
    if (c->count == 0)
        return false;

    for (int i = 0; i < c->count; i++)
    {
        int s = c->items[i].state;
        if (s != COMMISSION_ASSIGNED && s != COMMISSION_DISABLED && s != COMMISSION_DISABLE_FAILED)
            return false;
    }
    return true;
}

void commission_stop(Commission *c)
{
    for (int i = 0; i < c->count; i++)
    {
        if (c->items[i].job_running)
        {
            cip_job_cancel(&c->items[i].job);
            c->items[i].job_running = false;
        }
    }
    bootp_server_stop(&c->server);
}

const char *commission_state_text(int state)
{
    switch (state)
    {
    case COMMISSION_WAITING:        return "Waiting";
    case COMMISSION_OFFERED:        return "Offered";
    case COMMISSION_ASSIGNED:       return "Assigned";
    case COMMISSION_DISABLING:      return "Disabling";
    case COMMISSION_DISABLED:       return "Disabled";
    case COMMISSION_DISABLE_FAILED: return "Disable failed";
    case COMMISSION_DECLINED:       return "Declined (in use)";
    }
    return "?";
}

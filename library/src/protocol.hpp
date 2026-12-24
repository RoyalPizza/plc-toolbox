#pragma once

// Real and simulated PLCs present the same surface. Each function switches on Plc.protocol; a
// protocol that is not written yet fails with a plain message. See docs/library-design.md
// section 5.4.

#include "plc.hpp"

// False for a protocol that has a name but no code yet.
bool protocol_is_supported(int protocol);

// Starts connecting without waiting. 1 connected, 0 still trying (call protocol_connect_poll
// until it says otherwise), -1 failed.
int protocol_connect_begin(Plc* plc);
int protocol_connect_poll(Plc* plc);

// Closes the connection, or abandons one still being made. Safe to call twice.
void protocol_disconnect(Plc* plc);

// Fills names and types; returns how many, or -1.
int protocol_browse(Plc* plc, char names[][MAX_NAME], unsigned char* types, int max);

// poll_begin fires the request; poll_read returns 0 not ready, 1 out is filled, -1 the
// connection is no good. That split is what lets one loop hold several PLCs without blocking.
int protocol_poll_begin(Plc* plc, Tag* tags, int count);
int protocol_poll_read(Plc* plc, Tag* tags, int count, Value* out);

// 0 written, WRITE_REFUSED the PLC said no, WRITE_BROKEN the connection is no good.
int protocol_write(Plc* plc, Tag* tag, Value value);

// Keeps an idle connection alive where the protocol needs that. -1 the connection is no good.
int protocol_idle(Plc* plc);

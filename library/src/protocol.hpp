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

// The same without waiting for the PLC's goodbye, which can take half a second. For loops.
void protocol_drop(Plc* plc);

// Fills names and types; returns how many, or -1.
int protocol_browse(Plc* plc, char names[][MAX_NAME], unsigned char* types, int max);

// poll_begin fires the request; poll_read returns 0 not ready, 1 out is filled, -1 the
// connection is no good. That split is what lets one loop hold several PLCs without blocking.
int protocol_poll_begin(Plc* plc, Tag* tags, int count);
int protocol_poll_read(Plc* plc, Tag* tags, int count, Value* out);

// A write that never waits. write_begin returns 0 once the request is on its way; write_poll then
// returns 0 no answer yet, 1 written. Both can answer WRITE_REFUSED, the PLC said no, or
// WRITE_BROKEN, the connection is no good. One request at a time per PLC, polls included.
int protocol_write_begin(Plc* plc, Tag* tag, Value value);
int protocol_write_poll(Plc* plc, Tag* tag);

// Both of the above, waiting for the answer: 0 written, or WRITE_REFUSED or WRITE_BROKEN.
int protocol_write(Plc* plc, Tag* tag, Value value);

// Keeps an idle connection alive where the protocol needs that. -1 the connection is no good.
int protocol_idle(Plc* plc);

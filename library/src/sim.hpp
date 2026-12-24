#pragma once

// The simulated PLC. Deliberately dumb: it exists to exercise the engine,
// storage, CLI, and charts without hardware. See docs/library-design.md section 5.5.
//
// Reached through protocol.cpp; nothing calls these directly.

#include "plc.hpp"

int sim_connect(Plc* plc);
void sim_disconnect(Plc* plc);
int sim_browse(Plc* plc, char names[][MAX_NAME], unsigned char* types, int max);
int sim_poll_begin(Plc* plc, Tag* tags, int count);
int sim_poll_read(Plc* plc, Tag* tags, int count, Value* out);
int sim_write(Plc* plc, Tag* tag, Value value);

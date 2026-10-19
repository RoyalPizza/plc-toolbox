#ifndef ENGINE_H
#define ENGINE_H

// The polling loop. Single threaded: one pass per tick, no thread per PLC, no
// worker pool. It owns every connection and it is the only thing that writes
// value rows. See docs/library-design.md section 5.7.
//
//     if (engine_start(&project, 5000) < 0) ...
//     while (project.running)
//         engine_tick(&project);
//     engine_stop(&project);

#include "plc.h"

// Connects every PLC, primes the schedule, and clears the last-value map so the
// first poll writes a full snapshot. Returns how many PLCs connected -- zero is
// a valid answer, the tick loop keeps retrying them -- or negative if the
// engine could not be started at all.
//
// auto_stop_ms is a budget: after that much time the loop stops itself and
// p->running goes to zero. Zero means no budget, which is what a GUI holding a
// record button passes. It is what lets a caller run the real engine for a
// while without hand-rolling a duration or a Ctrl-C handler.
int  engine_start(Project *p, int auto_stop_ms);

// One pass. Cheap and non-blocking; call it as fast as the caller likes.
void engine_tick (Project *p);

// Disconnects everything. Safe to call when not running.
void engine_stop (Project *p);

// Queues a write for the top of the next tick and returns; it does not block
// and it does not report what the PLC made of the value. Allowed while running
// -- writing a value is not a configuration edit. Fails if the engine is not
// running, since nothing would ever drain the queue.
int  engine_write_tag(Project *p, int tag_index, Value v);

#endif

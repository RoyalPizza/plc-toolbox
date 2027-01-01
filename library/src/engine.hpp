#pragma once

// The polling loop. Single threaded: one pass per tick, no thread per PLC, no
// worker pool. It owns every connection and it is the only thing that writes
// value rows. See docs/library-design.md section 5.7.
//
//     engine_start(&project);
//     while (project.running)
//         engine_tick(&project);

#include "project.hpp"

// Starts connecting every PLC, primes the schedule, and clears the last-value map so the first
// poll writes a full snapshot. Does not wait for the PLCs: the ticks finish the connecting, and
// keep retrying whatever is down. Returns 0, or negative if there is nothing to run.
int engine_start(Project* project);

// Makes the loop stop itself this long from now, for a caller with no stop button.
void engine_stop_after(Project* project, int budget_ms);

// How many PLCs are part way through connecting, and how many are connected.
int engine_connecting_count(const Project* project);
int engine_connected_count(const Project* project);

// One pass. Cheap and non-blocking; call it as fast as the caller likes.
void engine_tick(Project* project);

// Disconnects everything. Safe to call when not running.
void engine_stop(Project* project);

// Queues a write for the next tick and returns without waiting. What the PLC made of it comes
// back as an event and in Project.writes_done and writes_failed. Allowed while running --
// writing a value is not a configuration edit. Fails if the engine is not running, since
// nothing would ever drain the queue.
int engine_write_tag(Project* project, int tag_index, Value v);

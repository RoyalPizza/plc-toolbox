#ifndef PROTOCOL_H
#define PROTOCOL_H

// Real and simulated PLCs present the same surface. Dispatch is a plain table
// of function pointers indexed by Plc.protocol -- no class hierarchy, no
// registration system. An unsupported operation is a null pointer, and the
// caller says so plainly rather than pretending. See docs/library-design.md section 5.4.

#include "plc.h"

struct Protocol {
    const char *name;
    int  (*connect)   (Plc *plc);
    void (*disconnect)(Plc *plc);
    int  (*browse)    (Plc *plc, char names[][MAX_NAME], unsigned char *types, int max);
    int  (*tag_check) (Plc *plc, Tag *tag);            // optional, may be null
    int  (*poll_begin)(Plc *plc, Tag *tags, int count);
    int  (*poll_read) (Plc *plc, Tag *tags, int count, Value *out);
    int  (*write)     (Plc *plc, Tag *tag, Value value);
    int  (*idle)      (Plc *plc);                      // optional, may be null
};

// poll_begin fires the request; poll_read returns 0 not-ready, 1 filled out,
// -1 error. That split is what lets one loop hold several PLCs without
// blocking on any of them.
extern Protocol g_protocols[PROTO_COUNT];

#endif

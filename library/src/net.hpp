#pragma once

// The socket layer. Deliberately thin, and nothing in it waits. Winsock now; the BSD half
// arrives with task 12. See docs/library-design.md sections 5.1 and 12.2.
//
// Nothing above this file includes a platform header.

// Starts a TCP connect. Returns the socket, or -1 with the reason in net_error().
int net_connect_begin(const char* ip, int port);

// 1 connected, 0 still trying, -1 failed. The caller owns the timeout, and closes the socket.
int net_connect_poll(int sock);

void net_close(int sock);

// Sends every byte or fails. Packets here are a few KB against a socket buffer
// of tens, so this effectively never has to wait.
int net_send(int sock, const unsigned char* buf, int len);

// Non-blocking. Returns how many bytes were taken -- 0 when none have arrived
// yet -- or -1 if the peer closed or the socket broke.
int net_recv(int sock, unsigned char* buf, int max);

// Only the bounded waits use this: connect, and the one-shot round trips. The
// tick loop's own idle sleep stays in engine.cpp.
void net_sleep(int ms);

// The last socket error as text, for the message a caller prints.
const char* net_error(void);

// Diagnostic only: test/abprobe hangs its packet log here. When set, trace sees every buffer
// just before it is sent and every chunk just after it arrives. Null turns it off.
typedef void (*NetTrace)(int sock, int sending, const unsigned char* buf, int len);
void net_set_trace(NetTrace trace);

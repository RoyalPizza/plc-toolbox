#pragma once

// Everything that goes over the network: a log of every byte, and the guard. Every socket of the
// library sends through net_send, which shows each buffer to the guard before a byte of it leaves.
// What is not a read stops the program.

// Starts the log of bytes at path, and the guard. False if the file can't be made.
bool packet_start(const char* path);
void packet_stop();

enum class PacketLevel
{
    IDENTITY, // what the PLC is, and nothing else
    LISTS,    // also the list of tags, the definitions and the change markers
    VALUES,   // also what is in the tags
};

// It begins with IDENTITY.
void packet_allow(PacketLevel level);

// The one exception: writing this tag, by exactly this name, until packet_forbid_writes. False for
// a name that may not be written at all.
bool packet_allow_write(const char* tag);
void packet_forbid_writes();

// The names that --write takes: "LT_W_" and more. No dots, no index.
bool packet_may_be_written(const char* tag);

// Why a body may not be sent, or null. For the tests too. command is the encapsulation's.
const char* packet_refuse(unsigned command, const unsigned char* body, int len);

constexpr int GUARD_EXIT_CODE = 3;

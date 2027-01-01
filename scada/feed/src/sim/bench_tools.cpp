#include "bench_tools.hpp"

#include "bench_link.hpp"
#include "net.hpp"
#include "plc.hpp"

#include <intrin.h>

constexpr int STOP_MS = 15000;

static double cycles_per_us = 1.0;

void tools_start()
{
    int64_t before_us = link_now_us();
    uint64_t before = __rdtsc();
    net_sleep(200);
    cycles_per_us = (double)(__rdtsc() - before) / (double)(link_now_us() - before_us);
}

bool start_program(const std::string& command, bool pipes, Started& started)
{
    STARTUPINFOA startup = {};
    startup.cb = sizeof(startup);
    HANDLE their_input = nullptr;
    HANDLE their_output = nullptr;
    if (pipes)
    {
        SECURITY_ATTRIBUTES inherit = { sizeof(inherit), nullptr, TRUE };
        CreatePipe(&their_input, &started.input, &inherit, 0);
        CreatePipe(&started.output, &their_output, &inherit, 0);
        SetHandleInformation(started.input, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(started.output, HANDLE_FLAG_INHERIT, 0);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = their_input;
        startup.hStdOutput = their_output;
        startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    }
    std::string line = command;
    BOOL ok =
        CreateProcessA(nullptr, line.data(), nullptr, nullptr, pipes ? TRUE : FALSE,
                       CREATE_NEW_PROCESS_GROUP, nullptr, nullptr, &startup, &started.process);
    if (pipes)
    {
        CloseHandle(their_input);
        CloseHandle(their_output);
    }
    return ok != FALSE;
}

void end_program(Started& started)
{
    if (WaitForSingleObject(started.process.hProcess, STOP_MS) != WAIT_OBJECT_0)
    {
        TerminateProcess(started.process.hProcess, 1);
    }
    CloseHandle(started.process.hProcess);
    CloseHandle(started.process.hThread);
    if (started.input != nullptr)
    {
        CloseHandle(started.input);
    }
    if (started.output != nullptr)
    {
        CloseHandle(started.output);
    }
    started = Started();
}

int64_t processor_us(HANDLE process)
{
    ULONG64 cycles = 0;
    QueryProcessCycleTime(process, &cycles);
    return (int64_t)((double)cycles / cycles_per_us);
}

int accept_screens(int listener, int wait_ms)
{
    int64_t end_ms = plc_monotonic_ms() + wait_ms;
    int sock = -1;
    while (sock < 0 && plc_monotonic_ms() < end_ms)
    {
        net_wait(&listener, 1, 200);
        sock = net_accept(listener);
    }
    return sock;
}

std::string read_output(Started& started)
{
    std::string text;
    char part[4096];
    DWORD size = 0;
    while (started.output != nullptr &&
           ReadFile(started.output, part, sizeof(part), &size, nullptr) && size > 0)
    {
        text.append(part, size);
    }
    return text;
}

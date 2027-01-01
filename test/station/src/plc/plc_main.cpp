// station-plc.exe: a simulated PLC for the station to talk to.
//
//   station-plc.exe [<ip> [<tag>]]     127.0.0.25 and Station unless told otherwise
#include "log.hpp"
#include "net.hpp"
#include "plc/station_plc.hpp"

#include <cstdio>

int main(int argc, char** argv)
{
    const char* ip = argc > 1 ? argv[1] : "127.0.0.25";
    const char* tag = argc > 2 ? argv[2] : "Station";
    setvbuf(stdout, nullptr, _IONBF, 0); // each line at once, into a file too
    StationPlc plc;
    if (!station_plc_start(plc, ip, tag))
    {
        log_error("%s", plc_last_error());
        return 1;
    }
    log_output("simulated PLC on %s with %s. Ctrl+C stops it.", ip, tag);
    while (true)
    {
        station_plc_scan(plc);
        net_sleep(1);
    }
}

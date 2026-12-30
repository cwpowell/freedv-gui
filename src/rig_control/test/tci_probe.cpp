// tci_probe.cpp - standalone smoke test for TciClient.
// Build:  g++ -std=c++14 -pthread TciClient.cpp tci_probe.cpp -o tci_probe
// Run:    ./tci_probe [host] [port]      (default 127.0.0.1 40002)
// Connects to a TCI server, prints what it sends, and asks VFO A frequency.
#include "TciClient.h"
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <chrono>

int main(int argc, char** argv)
{
    std::string host = argc > 1 ? argv[1] : "127.0.0.1";
    int port = argc > 2 ? atoi(argv[2]) : 40002;

    TciClient c;
    c.setLog    ([](const std::string& s){ printf("[log]    %s\n", s.c_str()); fflush(stdout); });
    c.setOnState([](bool up){ printf("[state]  %s\n", up ? "connected" : "disconnected"); fflush(stdout); });
    c.setOnText ([&](const std::string& t){ printf("[text]   %s\n", t.c_str()); fflush(stdout); });
    c.setOnBinary([](const uint8_t*, size_t n){ printf("[binary] %zu bytes\n", n); fflush(stdout); });

    printf("Connecting to %s:%d ...\n", host.c_str(), port); fflush(stdout);
    c.start(host, port);

    std::this_thread::sleep_for(std::chrono::seconds(2));
    printf(">> sending vfo:0,0;\n"); fflush(stdout);
    c.sendText("vfo:0,0;");

    int secs = argc > 3 ? atoi(argv[3]) : 10;
    std::this_thread::sleep_for(std::chrono::seconds(secs));
    c.stop();
    printf("done.\n");
    return 0;
}

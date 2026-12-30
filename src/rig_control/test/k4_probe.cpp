// k4_probe.cpp - standalone smoke test for K4Transport against a live K4.
// Build: g++ -std=c++14 -pthread -I. K4Protocol.cpp K4Transport.cpp test/k4_probe.cpp -o /tmp/k4_probe
// Run:   /tmp/k4_probe <host> <port> <password> [secs]
//        e.g. /tmp/k4_probe 172.16.3.248 9205 'my K4 password' 15
#include "K4Transport.h"
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <chrono>

int main(int argc, char** argv)
{
    if (argc < 4)
    {
        printf("usage: k4_probe <host> <port> <password> [secs]\n");
        return 2;
    }
    std::string host = argv[1];
    int port = atoi(argv[2]);
    std::string pw = argv[3];
    int secs = argc > 4 ? atoi(argv[4]) : 15;

    K4Transport t;
    t.setLog    ([](const std::string& s){ printf("[log]   %s\n", s.c_str()); fflush(stdout); });
    t.setOnState([](bool up){ printf("[state] %s\n", up ? "connected" : "disconnected (wrong password closes the link)"); fflush(stdout); });
    t.setOnCat  ([](const std::string& c){ printf("[cat]   %s\n", c.c_str()); fflush(stdout); });
    t.setOnAudio([](const uint8_t*, size_t n){ printf("[audio] %zu bytes\n", n); fflush(stdout); });

    printf("Connecting to K4 %s:%d ...\n", host.c_str(), port); fflush(stdout);
    t.start(host, port, pw);

    std::this_thread::sleep_for(std::chrono::seconds(2));
    printf(">> querying FA;MD;FB;\n"); fflush(stdout);
    t.sendCat("FA;MD;FB;");

    std::this_thread::sleep_for(std::chrono::seconds(secs));
    t.stop();
    printf("done.\n");
    return 0;
}

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <chrono>
#include "p4ml_manager_tcp_api.h"  // provides atp_tcp::UpdateOnAckTCP

// Parse our 48-bit P4 header from UDP payload
struct P4Hdr {
    uint8_t bitmap;     // 2b
    uint8_t overflow;   // 1b
    uint8_t collision;  // 1b
    uint8_t resend;     // 1b
    uint8_t ecn;        // 1b
    uint8_t ack;        // 1b
    uint8_t app;        // 8b
    uint32_t seq;       // 32b
    uint8_t pad;        // 1b
    uint16_t aggr;      // followed 16b
};

static bool parse_p4hdr(const uint8_t* buf, size_t len, P4Hdr& out) {
    if (len < 8) return false;
    uint64_t w = 0;
    for (int i = 0; i < 6; ++i) { w = (w << 8) | buf[i]; }
    out.bitmap    = (uint8_t)((w >> 46) & 0x3);
    out.overflow  = (uint8_t)((w >> 45) & 0x1);
    out.collision = (uint8_t)((w >> 44) & 0x1);
    out.resend    = (uint8_t)((w >> 43) & 0x1);
    out.ecn       = (uint8_t)((w >> 42) & 0x1);
    out.ack       = (uint8_t)((w >> 41) & 0x1);
    out.app       = (uint8_t)((w >> 33) & 0xFF);
    out.seq       = (uint32_t)((w >> 1) & 0xFFFFFFFFu);
    out.pad       = (uint8_t)(w & 0x1);
    out.aggr      = (uint16_t)((buf[6] << 8) | buf[7]);
    return true;
}

int main(int argc, char** argv) {
    // Args: --port 6000 --duration 60
    int port = 6000;
    int duration = 60;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--port") && i+1 < argc) { port = atoi(argv[++i]); }
        else if (!strcmp(argv[i], "--duration") && i+1 < argc) { duration = atoi(argv[++i]); }
    }

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) { perror("socket"); return 1; }
    int on = 1; setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    sockaddr_in addr{}; addr.sin_family = AF_INET; addr.sin_addr.s_addr = INADDR_ANY; addr.sin_port = htons(port);
    if (bind(fd, (sockaddr*)&addr, sizeof(addr)) < 0) { perror("bind"); return 2; }

    atp_tcp::AckState ackst;
    atp_tcp::CCState ccs(/*init_cwnd=*/1, /*init_ssthresh=*/64);

    auto t_end = std::chrono::steady_clock::now() + std::chrono::seconds(duration);
    uint8_t buf[2048];

    while (std::chrono::steady_clock::now() < t_end) {
        fd_set rfds; FD_ZERO(&rfds); FD_SET(fd, &rfds);
        timeval tv{}; tv.tv_sec = 0; tv.tv_usec = 200000; // 200ms
        int rc = select(fd+1, &rfds, nullptr, nullptr, &tv);
        if (rc < 0) { perror("select"); break; }
        if (rc == 0) continue;
        sockaddr_in src{}; socklen_t slen = sizeof(src);
        ssize_t n = recvfrom(fd, buf, sizeof(buf), 0, (sockaddr*)&src, &slen);
        if (n <= 0) continue;
        P4Hdr h{};
        if (!parse_p4hdr(buf, (size_t)n, h)) continue;
        if (h.ack == 1) {
            atp_tcp::UpdateOnAckTCP(ackst, ccs, h.seq, h.ecn);
        }
    }

    close(fd);
    return 0;
}

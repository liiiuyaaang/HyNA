#ifndef CC_MANAGER_TCP_H
#define CC_MANAGER_TCP_H

#include "packet.h"
#include <stdint.h>

class CC_manager_tcp {
public:
    explicit CC_manager_tcp(int init_window_packets,
                            int init_ssthresh_packets = 64)
    {
        cwnd_bytes = (init_window_packets > 0 ? init_window_packets : 1) * (uint64_t)P4ML_PACKET_SIZE;
        ssthresh_bytes = (init_ssthresh_packets > 0 ? init_ssthresh_packets : 64) * (uint64_t)P4ML_PACKET_SIZE;
        if (cwnd_bytes < (uint64_t)P4ML_PACKET_SIZE) cwnd_bytes = P4ML_PACKET_SIZE;
    }

    // TCP-style adjust: called at a window boundary or per-ACK aggregated
    // acked_packets: number of ACKed packets in this update interval
    // ecn: ECN signal observed in this interval
    // dup3: fast retransmit trigger (3 duplicate ACKs)
    int adjustWindow(int acked_packets, bool ecn, bool dup3)
    {
        if (ecn || dup3) {
            // congestion: multiplicative decrease
            ssthresh_bytes = cwnd_bytes / 2;
            if (ssthresh_bytes < (uint64_t)P4ML_PACKET_SIZE) ssthresh_bytes = P4ML_PACKET_SIZE;
            cwnd_bytes = ssthresh_bytes;
        } else {
            if (cwnd_bytes < ssthresh_bytes) {
                // slow start: per-ACK +1 MSS => per-RTT approx doubling
                cwnd_bytes += (uint64_t)acked_packets * (uint64_t)P4ML_PACKET_SIZE;
            } else {
                // congestion avoidance: per-RTT +1 MSS => per-ACK +1/cwnd
                // approximate: add acked/cwnd_pkts MSS
                uint64_t cwnd_pkts = (cwnd_bytes + P4ML_PACKET_SIZE - 1) / P4ML_PACKET_SIZE;
                if (cwnd_pkts == 0) cwnd_pkts = 1;
                cwnd_bytes += (uint64_t)acked_packets * (uint64_t)P4ML_PACKET_SIZE / cwnd_pkts;
            }
        }
        // clamp >= 1 packet
        if (cwnd_bytes < (uint64_t)P4ML_PACKET_SIZE) cwnd_bytes = P4ML_PACKET_SIZE;
        // keep fractional bytes during CA so that small increments accumulate over ACKs;
        // when reporting packets we floor to whole packets.
        if (cwnd_bytes == 0) cwnd_bytes = P4ML_PACKET_SIZE;
        return (int)(cwnd_bytes / P4ML_PACKET_SIZE);
    }

    int get_cwnd_packets() const { return (int)(cwnd_bytes / P4ML_PACKET_SIZE); }
    int get_ssthresh_packets() const { return (int)(ssthresh_bytes / P4ML_PACKET_SIZE); }

private:
    uint64_t cwnd_bytes;
    uint64_t ssthresh_bytes;
};

#endif

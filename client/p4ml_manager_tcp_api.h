#ifndef P4ML_MANAGER_TCP_API_H
#define P4ML_MANAGER_TCP_API_H

#include <stdint.h>
#include <unordered_map>
#include "../common/CC_manager_tcp.h"

namespace atp_tcp {

struct AckState {
    std::unordered_map<uint32_t,int> dup_cnt;
    uint32_t last_ack = 0;
};

struct CCState {
    CC_manager_tcp cc;
    int cwnd_pkts;
    int ssthresh_pkts;
    int round;
    int acks_in_round;     // number of ACKs seen in current round
    int window_target;     // cwnd size (in pkts) captured at the start of current round
    bool ecn_latched;
    bool md_done_in_round; // multiplicative decrease applied once per round
    CCState(int init_cwnd, int init_ssthresh);
};

int UpdateOnAckTCP(AckState& ackst, CCState& ccs, uint32_t seq_num, bool is_ecn);

} // namespace atp_tcp

#endif

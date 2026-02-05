#include <stdio.h>
#include <stdint.h>
#include <unordered_map>
#include <algorithm>
#include "../common/CC_manager_tcp.h"
#include "p4ml_manager_tcp_api.h"

namespace atp_tcp {

CCState::CCState(int init_cwnd, int init_ssthresh)
    : cc(init_cwnd, init_ssthresh), cwnd_pkts(0), ssthresh_pkts(0), round(0), acks_in_round(0), window_target(0), ecn_latched(false), md_done_in_round(false) {
    cwnd_pkts = cc.get_cwnd_packets();
    ssthresh_pkts = cc.get_ssthresh_packets();
    window_target = cwnd_pkts; // 一轮（round）的定义：收到一个拥塞窗口大小数量的 ACK
}

int UpdateOnAckTCP(AckState& ackst, CCState& ccs, uint32_t seq_num, bool is_ecn) {
    bool dup3 = false;
    if (seq_num <= ackst.last_ack) {
        // 针对丢失片段的重复 ACK（duplicate ACK）
        uint32_t missing = ackst.last_ack + 1; // 期望的第一个未确认的序号
        int& cnt = ackst.dup_cnt[missing];
        cnt++;
        if (cnt >= 3) dup3 = true;
    } else {
        // 有序 ACK：推进 last_ack，并清理过期的重复计数
        for (uint32_t s = ackst.last_ack + 1; s <= seq_num; ++s) {
            ackst.dup_cnt.erase(s);
        }
        ackst.last_ack = seq_num;
    }

    // 在当前轮内锁存 ECN；每一轮至多执行一次乘法减小（MD）。
    if (is_ecn) ccs.ecn_latched = true;

    bool use_ecn = ccs.ecn_latched && !ccs.md_done_in_round;
    int new_cwnd = ccs.cc.adjustWindow(/*acked_packets=*/1, /*ecn=*/use_ecn, /*dup3=*/dup3 && !ccs.md_done_in_round);
    ccs.cwnd_pkts = new_cwnd;
    ccs.ssthresh_pkts = ccs.cc.get_ssthresh_packets();

    if (use_ecn || (dup3 && !ccs.md_done_in_round)) {
        ccs.md_done_in_round = true; // 记录本轮已经执行过 MD
    }

    // 一轮（round）的定义：收到一个拥塞窗口大小数量的 ACK。
    // 计数基于本轮开始时快照的窗口大小（window_target）。
    if (ccs.window_target <= 0) ccs.window_target = 1;
    ccs.acks_in_round += 1;
    if (ccs.acks_in_round >= ccs.window_target) {
        ccs.round++;
        printf("[CC] round=%d cwnd=%d ssthresh=%d ecn=%d dup3=%d\n", ccs.round, ccs.cwnd_pkts, ccs.ssthresh_pkts, (int)is_ecn, (int)dup3);
        // 开始下一轮：以当前 cwnd 作为新的目标窗口，重置计数器
        ccs.window_target = ccs.cwnd_pkts;
        ccs.acks_in_round = 0;
        ccs.ecn_latched = false; // 为下一轮清空 ECN 锁存
        ccs.md_done_in_round = false;
    }
    return new_cwnd;
}

} // namespace atp_tcp

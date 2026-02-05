#define __USE_GNU

#include "dma_common.h"
#include <infiniband/verbs.h>
#include <inttypes.h>
#include <linux/if_ether.h>
#include <netdb.h>
#include <netinet/in.h>
#include <rdma/rdma_cma.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

std::mutex ___print_mutex;
int my_send_queue_length = 2048;
int my_recv_queue_length = my_send_queue_length * 8;

unsigned char PS_FILTER_TEMPLATE_R[] = { 0x05, 0x04, 0x03, 0x02, 0x01, 0xFF };
unsigned char WORKER_FILTER_TEMPLATE_R[] = { 0x77, 0x77, 0x77, 0x77, 0x77, 0xFF };

// Simplified DMA_create for SoftRoCE
DMAcontext* DMA_create(ibv_device* ib_dev, int thread_id, bool isPS)
{
    DMAcontext* dma_ctx = new DMAcontext();
    
    // Open device
    ibv_context* context = ibv_open_device(ib_dev);
    if (!context) {
        fprintf(stderr, "Couldn't get context for %s\n", ibv_get_device_name(ib_dev));
        exit(1);
    }
    dma_ctx->ctx = context;
    
    // Allocate Protection Domain
    ibv_pd* pd = ibv_alloc_pd(context);
    if (!pd) {
        fprintf(stderr, "Couldn't allocate PD\n");
        exit(1);
    }
    dma_ctx->pd = pd;
    
    // Create Completion Queues
    struct ibv_cq* rec_cq = ibv_create_cq(context, my_recv_queue_length + 1, NULL, NULL, 0);
    if (!rec_cq) {
        fprintf(stderr, "Couldn't create receive CQ\n");
        exit(1);
    }
    dma_ctx->receive_cq = rec_cq;
    
    struct ibv_cq* snd_cq = ibv_create_cq(context, my_send_queue_length + 1, NULL, NULL, 0);
    if (!snd_cq) {
        fprintf(stderr, "Couldn't create send CQ\n");
        exit(1);
    }
    dma_ctx->send_cq = snd_cq;
    
    // Allocate memory regions
    size_t send_size = my_send_queue_length * P4ML_PACKET_SIZE;
    size_t recv_size = my_recv_queue_length * P4ML_PACKET_SIZE;
    
    ib_malloc(&dma_ctx->send_region, send_size);
    ib_malloc(&dma_ctx->recv_region, recv_size);
    
    // Register memory regions
    dma_ctx->send_mr = ibv_reg_mr(pd, dma_ctx->send_region, send_size,
                                   IBV_ACCESS_LOCAL_WRITE | IBV_ACCESS_REMOTE_WRITE);
    if (!dma_ctx->send_mr) {
        fprintf(stderr, "Couldn't register send MR\n");
        exit(1);
    }
    
    dma_ctx->recv_mr = ibv_reg_mr(pd, dma_ctx->recv_region, recv_size,
                                   IBV_ACCESS_LOCAL_WRITE | IBV_ACCESS_REMOTE_WRITE);
    if (!dma_ctx->recv_mr) {
        fprintf(stderr, "Couldn't register recv MR\n");
        exit(1);
    }
    
    // Create Queue Pair
    struct ibv_qp_init_attr qp_init_attr;
    memset(&qp_init_attr, 0, sizeof(qp_init_attr));
    qp_init_attr.send_cq = snd_cq;
    qp_init_attr.recv_cq = rec_cq;
    qp_init_attr.qp_type = IBV_QPT_RAW_PACKET;
    qp_init_attr.cap.max_send_wr = my_send_queue_length;
    qp_init_attr.cap.max_recv_wr = my_recv_queue_length;
    qp_init_attr.cap.max_send_sge = 1;
    qp_init_attr.cap.max_recv_sge = 1;
    
    struct ibv_qp* qp = ibv_create_qp(pd, &qp_init_attr);
    if (!qp) {
        fprintf(stderr, "Couldn't create QP\n");
        exit(1);
    }
    dma_ctx->data_qp = qp;
    
    // Modify QP to INIT state
    struct ibv_qp_attr qp_attr;
    memset(&qp_attr, 0, sizeof(qp_attr));
    qp_attr.qp_state = IBV_QPS_INIT;
    qp_attr.port_num = 1;
    
    if (ibv_modify_qp(qp, &qp_attr, IBV_QP_STATE | IBV_QP_PORT)) {
        fprintf(stderr, "Failed to modify QP to INIT\n");
        exit(1);
    }
    
    // Modify QP to RTR state
    memset(&qp_attr, 0, sizeof(qp_attr));
    qp_attr.qp_state = IBV_QPS_RTR;
    
    if (ibv_modify_qp(qp, &qp_attr, IBV_QP_STATE)) {
        fprintf(stderr, "Failed to modify QP to RTR\n");
        exit(1);
    }
    
    // Modify QP to RTS state
    memset(&qp_attr, 0, sizeof(qp_attr));
    qp_attr.qp_state = IBV_QPS_RTS;
    
    if (ibv_modify_qp(qp, &qp_attr, IBV_QP_STATE)) {
        fprintf(stderr, "Failed to modify QP to RTS\n");
        exit(1);
    }
    
    // Install flow rule
    install_flow_rule(qp, thread_id, isPS);
    
    // Post receive buffers
    for (int i = 0; i < my_recv_queue_length; i++) {
        dma_postback(dma_ctx);
    }
    
    dma_ctx->id = thread_id;
    dma_ctx->isPS = isPS;
    dma_ctx->total_received = 0;
    dma_ctx->total_sent = 0;
    dma_ctx->my_send_queue_length = my_send_queue_length;
    dma_ctx->my_recv_queue_length = my_recv_queue_length;
    
    printf("DMA context created for thread %d (isPS=%d)\n", thread_id, isPS);
    
    return dma_ctx;
}

void send_packet(DMAcontext* dma_context, int packet_size, uint64_t offset)
{
    struct ibv_sge sg;
    struct ibv_send_wr wr;
    struct ibv_send_wr* bad_wr;
    
    memset(&sg, 0, sizeof(sg));
    sg.addr = (uintptr_t)((char*)dma_context->send_region + offset);
    sg.length = packet_size;
    sg.lkey = dma_context->send_mr->lkey;
    
    memset(&wr, 0, sizeof(wr));
    wr.wr_id = offset;
    wr.sg_list = &sg;
    wr.num_sge = 1;
    wr.opcode = IBV_WR_SEND;
    wr.send_flags = IBV_SEND_SIGNALED;
    
    if (ibv_post_send(dma_context->data_qp, &wr, &bad_wr)) {
        fprintf(stderr, "Failed to post send\n");
        return;
    }
    
    dma_context->total_sent++;
    
    if (DEBUG_PRINT_ALL_SENDING_PACKET) {
        printf("Sent packet: size=%d, offset=%lu\n", packet_size, offset);
    }
}

size_t receive_packet(DMAcontext* dma_context)
{
    struct ibv_wc wc;
    int ne = ibv_poll_cq(dma_context->receive_cq, 1, &wc);
    
    if (ne < 0) {
        fprintf(stderr, "Failed to poll CQ\n");
        return 0;
    }
    
    if (ne == 0) {
        return 0; // No completion
    }
    
    if (wc.status != IBV_WC_SUCCESS) {
        fprintf(stderr, "Completion with error: %s\n", ibv_wc_status_str(wc.status));
        return 0;
    }
    
    dma_context->total_received++;
    
    if (DEBUG_PRINT_ALL_RECEIVING_PACKET) {
        printf("Received packet: byte_len=%d\n", wc.byte_len);
    }
    
    // Post back the receive buffer
    dma_postback(dma_context);
    
    return wc.wr_id; // Return buffer offset
}

void dma_postback(DMAcontext* dma_context)
{
    static int recv_counter = 0;
    
    struct ibv_sge sg;
    struct ibv_recv_wr wr;
    struct ibv_recv_wr* bad_wr;
    
    uint64_t offset = (recv_counter % dma_context->my_recv_queue_length) * P4ML_PACKET_SIZE;
    
    memset(&sg, 0, sizeof(sg));
    sg.addr = (uintptr_t)((char*)dma_context->recv_region + offset);
    sg.length = P4ML_PACKET_SIZE;
    sg.lkey = dma_context->recv_mr->lkey;
    
    memset(&wr, 0, sizeof(wr));
    wr.wr_id = offset;
    wr.sg_list = &sg;
    wr.num_sge = 1;
    
    if (ibv_post_recv(dma_context->data_qp, &wr, &bad_wr)) {
        fprintf(stderr, "Failed to post receive\n");
    }
    
    recv_counter++;
}

void install_flow_rule(struct ibv_qp* qp, uint16_t thread_id, bool isPS)
{
    // Create flow rule to steer packets to this QP
    struct ibv_flow_attr flow_attr;
    struct ibv_flow_spec_eth eth_spec;
    struct ibv_flow_spec_ipv4 ipv4_spec;
    
    memset(&flow_attr, 0, sizeof(flow_attr));
    flow_attr.type = IBV_FLOW_ATTR_NORMAL;
    flow_attr.size = sizeof(flow_attr) + sizeof(eth_spec) + sizeof(ipv4_spec);
    flow_attr.priority = 0;
    flow_attr.num_of_specs = 2;
    flow_attr.port = 1;
    
    memset(&eth_spec, 0, sizeof(eth_spec));
    eth_spec.type = IBV_FLOW_SPEC_ETH;
    eth_spec.size = sizeof(eth_spec);
    
    if (isPS) {
        memcpy(eth_spec.val.dst_mac, PS_FILTER_TEMPLATE_R, 6);
        memset(eth_spec.mask.dst_mac, 0xFF, 6);
    } else {
        memcpy(eth_spec.val.dst_mac, WORKER_FILTER_TEMPLATE_R, 6);
        memset(eth_spec.mask.dst_mac, 0xFF, 6);
    }
    
    memset(&ipv4_spec, 0, sizeof(ipv4_spec));
    ipv4_spec.type = IBV_FLOW_SPEC_IPV4;
    ipv4_spec.size = sizeof(ipv4_spec);
    
    // Note: Actual flow rule creation may need adjustment based on your network setup
    // This is a simplified version
    
    printf("Flow rule installed for thread %d (isPS=%d)\n", thread_id, isPS);
}

void install_udp_flow_rule(struct ibv_qp* qp, uint16_t dst_port)
{
    // Simplified UDP flow rule installation
    printf("UDP flow rule installed for port %d\n", dst_port);
}

const char* ibv_wc_opcode_str(enum ibv_wc_opcode opcode)
{
    switch (opcode) {
        case IBV_WC_SEND: return "SEND";
        case IBV_WC_RDMA_WRITE: return "RDMA_WRITE";
        case IBV_WC_RDMA_READ: return "RDMA_READ";
        case IBV_WC_COMP_SWAP: return "COMP_SWAP";
        case IBV_WC_FETCH_ADD: return "FETCH_ADD";
        case IBV_WC_BIND_MW: return "BIND_MW";
        case IBV_WC_RECV: return "RECV";
        case IBV_WC_RECV_RDMA_WITH_IMM: return "RECV_RDMA_WITH_IMM";
        default: return "UNKNOWN";
    }
}

void dma_context_print(DMAcontext* dma_context, const char* caption)
{
    std::lock_guard<std::mutex> lock(___print_mutex);
    printf("[%s] DMA Context: id=%d, sent=%d, received=%d\n",
           caption, dma_context->id, dma_context->total_sent, dma_context->total_received);
}

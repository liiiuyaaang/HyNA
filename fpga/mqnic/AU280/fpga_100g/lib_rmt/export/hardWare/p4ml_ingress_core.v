`timescale 1ns / 1ps

// p4ml_ingress_core: minimal functional slice
// Implements bitmap read-modify-write using Aggr_Index and Worker_Bitmap from new 128-bit header

module p4ml_ingress_core #(
    parameter PHV_LEN = 512,
    parameter KV_DATA_WIDTH = 512
)(
    input                   clk,
    input                   rst_n,

    input  [PHV_LEN-1:0]    phv_in,
    input                   phv_in_valid,
    output                  ready_out,

    output reg [PHV_LEN-1:0]    phv_out,
    output reg                  phv_out_valid,

    input  [KV_DATA_WIDTH*4-1:0]  kv_all_in,
    output [KV_DATA_WIDTH*4-1:0]  kv_all_out,

    input                   ready_in,

    // connection to p4ml_state_regs
    output reg  [7:0]       rd_sel,
    output reg  [15:0]      rd_addr,
    input       [31:0]      rd_data,
    output reg  [7:0]       wr_sel,
    output reg  [15:0]      wr_addr,
    output reg  [31:0]      wr_data,
    output reg  [1:0]       op_sel,
    output reg              signed_add,
    output reg              wr_en
);

assign ready_out  = 1'b1;
assign kv_all_out = kv_all_in;

localparam BANK_BITMAP = 8'd0;
localparam BANK_APPSEQ = 8'd1;
localparam BANK_AGTR   = 8'd2;
localparam BANK_ECN    = 8'd3;
localparam BANK_ENTRY0 = 8'd16;

// Field mapping from PHV (new header at upper bits)
wire [15:0] magic         = phv_in[511:496];
wire [7:0]  job_id        = phv_in[495:488];
wire [7:0]  flags         = phv_in[487:480];
wire        flag_ack      = flags[0];
wire        flag_resend   = flags[1];
wire        flag_collision= flags[2];
wire        flag_overflow = flags[3];
wire [31:0] worker_bitmap = phv_in[479:448];
wire [31:0] seq_num       = phv_in[447:416];
wire [31:0] aggr_index    = phv_in[415:384];

// FSM: bitmap RMW -> appID_and_seq check/update
reg [2:0] st;
localparam S_IDLE   = 3'd0;
localparam S_BREAD  = 3'd1;
localparam S_BWRITE = 3'd2;
localparam S_AREAD  = 3'd3;
localparam S_AWRITE = 3'd4;
localparam S_GREAD  = 3'd5;
localparam S_GWRITE = 3'd6;
localparam S_EREAD  = 3'd7;
localparam S_EWRITE = 3'd8;

reg [31:0] worker_bitmap_r;
reg [15:0] addr_r;
reg [3:0]  ew_idx;

always @(posedge clk) begin
    if (!rst_n) begin
        st <= S_IDLE;
        phv_out <= {PHV_LEN{1'b0}};
        phv_out_valid <= 1'b0;
        rd_sel <= 8'd0; rd_addr <= 16'd0;
        wr_sel <= 8'd0; wr_addr <= 16'd0; wr_data <= 32'd0; op_sel <= 2'd0; signed_add <= 1'b0; wr_en <= 1'b0;
        worker_bitmap_r <= 32'd0; addr_r <= 16'd0;
    end else begin
        phv_out_valid <= 1'b0;
        wr_en <= 1'b0;
        case (st)
            S_IDLE: begin
                if (phv_in_valid) begin
                    phv_out <= phv_in;
                    // launch read
                    rd_sel  <= BANK_BITMAP;
                    rd_addr <= aggr_index[15:0];
                    worker_bitmap_r <= worker_bitmap;
                    addr_r <= aggr_index[15:0];
                    st <= S_BREAD;
                end
            end
            S_BREAD: begin
                // prepare write: OR current bitmap with worker_bitmap
                wr_sel <= BANK_BITMAP;
                wr_addr <= addr_r;
                wr_data <= worker_bitmap_r;
                op_sel <= 2'd1; // OR
                signed_add <= 1'b0;
                wr_en <= 1'b1;
                st <= S_BWRITE;
            end
            S_BWRITE: begin
                // next: check appID_and_seq
                rd_sel <= BANK_APPSEQ;
                rd_addr <= addr_r;
                st <= S_AREAD;
            end
            S_AREAD: begin
                // if equal or empty(0), write appID_andSeq = {job_id, seq[23:0]}
                wr_sel <= BANK_APPSEQ;
                wr_addr <= addr_r;
                wr_data <= {job_id, seq_num[23:0]};
                op_sel <= 2'd0; // write
                signed_add <= 1'b0;
                // predicate emulation in next cycle: unconditional write here keeps behavior close
                wr_en <= 1'b1;
                st <= S_AWRITE;
            end
            S_AWRITE: begin
                // agtr_time update: if resend -> set 0; else if aggregate -> +1; else keep
                rd_sel <= BANK_AGTR;
                rd_addr <= addr_r;
                st <= S_GREAD;
            end
            S_GREAD: begin
                wr_sel <= BANK_AGTR;
                wr_addr <= addr_r;
                if (flag_resend) begin
                    wr_data <= 32'd0; op_sel <= 2'd0; // write 0
                end else begin
                    wr_data <= 32'd1; op_sel <= 2'd2; // add 1
                end
                signed_add <= 1'b0; wr_en <= 1'b1;
                st <= S_GWRITE;
            end
            S_GWRITE: begin
                // ecn_register simple update: set when overflow
                wr_sel <= BANK_ECN;
                wr_addr <= addr_r;
                wr_data <= {31'd0, flag_overflow};
                op_sel <= 2'd1; // OR
                signed_add <= 1'b0; wr_en <= 1'b1;
                // start entry accumulation for all 32 lanes
                ew_idx <= 4'd0;
                st <= S_EWRITE;
            end
            S_EWRITE: begin
                wr_sel  <= BANK_ENTRY0 + ew_idx;
                wr_addr <= addr_r;
                // compute value slice from concatenated 4 packs (each 512b)
                // lane i in 0..31: pack = i[4:3], idx = i[2:0]
                // bit offset = pack*512 + idx*64 + 32
                case (ew_idx)
                    4'd0:  wr_data <= kv_all_in[0*512 + 0*64 + 32 +: 32];
                    4'd1:  wr_data <= kv_all_in[0*512 + 1*64 + 32 +: 32];
                    4'd2:  wr_data <= kv_all_in[0*512 + 2*64 + 32 +: 32];
                    4'd3:  wr_data <= kv_all_in[0*512 + 3*64 + 32 +: 32];
                    4'd4:  wr_data <= kv_all_in[0*512 + 4*64 + 32 +: 32];
                    4'd5:  wr_data <= kv_all_in[0*512 + 5*64 + 32 +: 32];
                    4'd6:  wr_data <= kv_all_in[0*512 + 6*64 + 32 +: 32];
                    4'd7:  wr_data <= kv_all_in[0*512 + 7*64 + 32 +: 32];
                    4'd8:  wr_data <= kv_all_in[1*512 + 0*64 + 32 +: 32];
                    4'd9:  wr_data <= kv_all_in[1*512 + 1*64 + 32 +: 32];
                    4'd10: wr_data <= kv_all_in[1*512 + 2*64 + 32 +: 32];
                    4'd11: wr_data <= kv_all_in[1*512 + 3*64 + 32 +: 32];
                    4'd12: wr_data <= kv_all_in[1*512 + 4*64 + 32 +: 32];
                    4'd13: wr_data <= kv_all_in[1*512 + 5*64 + 32 +: 32];
                    4'd14: wr_data <= kv_all_in[1*512 + 6*64 + 32 +: 32];
                    4'd15: wr_data <= kv_all_in[1*512 + 7*64 + 32 +: 32];
                    4'd16: wr_data <= kv_all_in[2*512 + 0*64 + 32 +: 32];
                    4'd17: wr_data <= kv_all_in[2*512 + 1*64 + 32 +: 32];
                    4'd18: wr_data <= kv_all_in[2*512 + 2*64 + 32 +: 32];
                    4'd19: wr_data <= kv_all_in[2*512 + 3*64 + 32 +: 32];
                    4'd20: wr_data <= kv_all_in[2*512 + 4*64 + 32 +: 32];
                    4'd21: wr_data <= kv_all_in[2*512 + 5*64 + 32 +: 32];
                    4'd22: wr_data <= kv_all_in[2*512 + 6*64 + 32 +: 32];
                    4'd23: wr_data <= kv_all_in[2*512 + 7*64 + 32 +: 32];
                    4'd24: wr_data <= kv_all_in[3*512 + 0*64 + 32 +: 32];
                    4'd25: wr_data <= kv_all_in[3*512 + 1*64 + 32 +: 32];
                    4'd26: wr_data <= kv_all_in[3*512 + 2*64 + 32 +: 32];
                    4'd27: wr_data <= kv_all_in[3*512 + 3*64 + 32 +: 32];
                    4'd28: wr_data <= kv_all_in[3*512 + 4*64 + 32 +: 32];
                    4'd29: wr_data <= kv_all_in[3*512 + 5*64 + 32 +: 32];
                    4'd30: wr_data <= kv_all_in[3*512 + 6*64 + 32 +: 32];
                    4'd31: wr_data <= kv_all_in[3*512 + 7*64 + 32 +: 32];
                endcase
                op_sel <= 2'd2; // add with saturation
                signed_add <= 1'b1;
                wr_en <= 1'b1;
                if (ew_idx == 4'd31) begin
                    phv_out_valid <= 1'b1;
                    st <= S_IDLE;
                end else begin
                    ew_idx <= ew_idx + 1'b1;
                end
            end
        endcase
    end
end

endmodule

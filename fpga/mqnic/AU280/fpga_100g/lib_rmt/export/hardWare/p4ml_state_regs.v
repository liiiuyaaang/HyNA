`timescale 1ns / 1ps

module p4ml_state_regs #(
    parameter ADDR_WIDTH = 16,
    parameter DATA_WIDTH = 32
)(
    input clk,
    input rst_n,

    input  [7:0] rd_sel,
    input  [ADDR_WIDTH-1:0] rd_addr,
    output [DATA_WIDTH-1:0] rd_data,

    input  [7:0] wr_sel,
    input  [ADDR_WIDTH-1:0] wr_addr,
    input  [DATA_WIDTH-1:0] wr_data,
    input  [1:0] op_sel,
    input        signed_add,
    input        wr_en
);

localparam BANK_BITMAP = 8'd0;
localparam BANK_APPSEQ = 8'd1;
localparam BANK_AGTR   = 8'd2;
localparam BANK_ECN    = 8'd3;
localparam BANK_ENTRY0 = 8'd16;
localparam BANK_THRESH = 8'd60;
localparam BANK_COUNT  = 8'd61;

reg [DATA_WIDTH-1:0] mem_bitmap   [0:(1<<ADDR_WIDTH)-1];
reg [DATA_WIDTH-1:0] mem_appseq   [0:(1<<ADDR_WIDTH)-1];
reg [DATA_WIDTH-1:0] mem_agtr     [0:(1<<ADDR_WIDTH)-1];
reg [DATA_WIDTH-1:0] mem_ecn      [0:(1<<ADDR_WIDTH)-1];
reg [DATA_WIDTH-1:0] mem_entry [0:31] [0:(1<<ADDR_WIDTH)-1];
reg [DATA_WIDTH-1:0] mem_thresh;
reg [DATA_WIDTH-1:0] mem_count;

wire [DATA_WIDTH-1:0] rd_d_bitmap = mem_bitmap[rd_addr];
wire [DATA_WIDTH-1:0] rd_d_appseq = mem_appseq[rd_addr];
wire [DATA_WIDTH-1:0] rd_d_agtr   = mem_agtr[rd_addr];
wire [DATA_WIDTH-1:0] rd_d_ecn    = mem_ecn[rd_addr];
reg  [DATA_WIDTH-1:0] rd_d_entry;

always @(*) begin
    rd_d_entry = mem_entry[0][rd_addr];
    if (rd_sel>=BANK_ENTRY0 && rd_sel<BANK_ENTRY0+32)
        rd_d_entry = mem_entry[rd_sel-BANK_ENTRY0][rd_addr];
end

reg [DATA_WIDTH-1:0] rd_mux;
always @(*) begin
    case (rd_sel)
        BANK_BITMAP: rd_mux = rd_d_bitmap;
        BANK_APPSEQ: rd_mux = rd_d_appseq;
        BANK_AGTR  : rd_mux = rd_d_agtr;
        BANK_ECN   : rd_mux = rd_d_ecn;
        BANK_THRESH: rd_mux = mem_thresh;
        BANK_COUNT : rd_mux = mem_count;
        default    : rd_mux = rd_d_entry;
    endcase
end
assign rd_data = rd_mux;

function [DATA_WIDTH-1:0] add_sat;
    input [DATA_WIDTH-1:0] a;
    input [DATA_WIDTH-1:0] b;
    input signed_mode;
    reg signed [31:0] sa;
    reg signed [31:0] sb;
    reg signed [32:0] ss;
    begin
        if (signed_mode) begin
            sa = a; sb = b; ss = sa + sb;
            if (ss > 32'sd2147483647) add_sat = 32'h7FFFFFFF;
            else if (ss < -32'sd2147483647) add_sat = 32'h80000001;
            else add_sat = ss[31:0];
        end else begin
            add_sat = a + b;
        end
    end
endfunction

reg [DATA_WIDTH-1:0] wcalc;
always @(*) begin
    case (op_sel)
        2'd0: wcalc = wr_data;
        2'd1: wcalc = rd_data | wr_data;
        2'd2: wcalc = add_sat(rd_data, wr_data, signed_add);
        default: wcalc = wr_data;
    endcase
end

integer i;
always @(posedge clk) begin
    if (!rst_n) begin
        mem_thresh <= 0;
        mem_count <= 0;
        for (i=0;i<32;i=i+1) begin
            mem_entry[i][wr_addr] <= 0;
        end
    end else if (wr_en) begin
        if (wr_sel==BANK_BITMAP) mem_bitmap[wr_addr] <= wcalc;
        else if (wr_sel==BANK_APPSEQ) mem_appseq[wr_addr] <= wcalc;
        else if (wr_sel==BANK_AGTR) mem_agtr[wr_addr] <= wcalc;
        else if (wr_sel==BANK_ECN) mem_ecn[wr_addr] <= wcalc;
        else if (wr_sel==BANK_THRESH) mem_thresh <= wcalc;
        else if (wr_sel==BANK_COUNT) mem_count <= wcalc;
        else if (wr_sel>=BANK_ENTRY0 && wr_sel<BANK_ENTRY0+32)
            mem_entry[wr_sel-BANK_ENTRY0][wr_addr] <= wcalc;
    end
end

endmodule

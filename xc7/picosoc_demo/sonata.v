/*
 *  PicoSoC - A simple example SoC using PicoRV32
 *
 *  Copyright (C) 2017  Clifford Wolf <clifford@clifford.at>
 *
 *  Permission to use, copy, modify, and/or distribute this software for any
 *  purpose with or without fee is hereby granted, provided that the above
 *  copyright notice and this permission notice appear in all copies.
 *
 *  THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 *  WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 *  MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 *  ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 *  WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 *  ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 *  OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 *
 */

module top (
    input	 clk,
    input	 nrst,

    output	 tx,
    input	 rx,


    output	 eth_rst,
    output	 eth_copi,
    output	 eth_sclk,
    input	 eth_cipo,
    input	 eth_intr,
    output	 eth_cs,
	    
    output [3:0] led
);

  wire clk_bufg;
  BUFG bufg (
      .I(clk),
      .O(clk_bufg)
  );

  reg [5:0] reset_cnt;
  wire resetn = &reset_cnt;

  always @(posedge clk_bufg or negedge nrst) begin
     if (!nrst) reset_cnt = 0;
     else reset_cnt <= reset_cnt + !resetn;
  end

  wire        iomem_valid;
  reg         iomem_ready;
  wire [ 3:0] iomem_wstrb;
  wire [31:0] iomem_addr;
  wire [31:0] iomem_wdata;
  reg  [31:0] iomem_rdata;

  reg  [31:0] gpio;
  reg  [31:0] eth;

  assign led = gpio[3:0];
  assign {eth_cs,eth_sclk,eth_copi,eth_rst} = eth[3:0];
   
  always @(posedge clk_bufg) begin
    if (!resetn) begin
      gpio <= 0;
      eth <= 0;
      iomem_ready <= 0;
      iomem_rdata <= 0;
    end else begin
      iomem_ready <= 0;
      if (iomem_valid && !iomem_ready && iomem_addr[31:24] == 8'h03) begin
        iomem_ready <= 1;
        iomem_rdata <= {28'b0, gpio[3:0]};
        if (iomem_wstrb[0]) gpio[7:0] <= iomem_wdata[7:0];
        if (iomem_wstrb[1]) gpio[15:8] <= iomem_wdata[15:8];
        if (iomem_wstrb[2]) gpio[23:16] <= iomem_wdata[23:16];
        if (iomem_wstrb[3]) gpio[31:24] <= iomem_wdata[31:24];
      end
      else if (iomem_valid && !iomem_ready && iomem_addr[31:24] == 8'h04) begin
        iomem_ready <= 1;
        iomem_rdata <= {26'b0, eth_intr, eth_cipo, eth_cs, eth_sclk, eth_copi, eth_rst};
        if (iomem_wstrb[0])
	  begin
	     $display("eth[5:0] = %6b", iomem_wdata[5:0]);
	     eth[7:0] <= iomem_wdata[7:0];
	  end;
	 
        if (iomem_wstrb[1]) eth[15:8] <= iomem_wdata[15:8];
        if (iomem_wstrb[2]) eth[23:16] <= iomem_wdata[23:16];
        if (iomem_wstrb[3]) eth[31:24] <= iomem_wdata[31:24];
      end
    end
  end

  picosoc_noflash soc (
      .clk   (clk_bufg),
      .resetn(resetn),

      .ser_tx(tx),
      .ser_rx(rx),

      .irq_5(1'b0),
      .irq_6(1'b0),
      .irq_7(1'b0),

      .iomem_valid(iomem_valid),
      .iomem_ready(iomem_ready),
      .iomem_wstrb(iomem_wstrb),
      .iomem_addr (iomem_addr),
      .iomem_wdata(iomem_wdata),
      .iomem_rdata(iomem_rdata)
  );

endmodule

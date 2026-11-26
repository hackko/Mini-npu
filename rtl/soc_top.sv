// soc_top.sv - mini-NPU SoC
//
//   +-----------------+        +-------------------------------+
//   |  PicoRV32       |  bus   |  RAM 256 KiB (fw, queues, data)|
//   |  (scheduler     |------->|  UART_TX / SIM_EXIT (MMIO)     |
//   |   RISC-V core)  |        |  npu_tile (regs + 4 KiB SRAM)  |
//   +-----------------+        +-------------------------------+
//            ^
//            |  DPI-C backdoor (ram_read / ram_write) used by the host harness
//            |  = the "transactor" between the host program and the chip.
//
// Memory map: see sw/include/npu_map.h

module soc_top (
    input  logic        clk,
    input  logic        resetn,
    output logic        trap,        // CPU hit an illegal instruction / misaligned access
    output logic        exit_valid,  // firmware wrote SIM_EXIT
    output logic [31:0] exit_code,
    output logic        bus_error    // access to an unmapped address
);
    localparam int RAM_WORDS = 65536;          // 256 KiB

    // ------------------------------------------------------------------
    // RISC-V scheduler core
    // ------------------------------------------------------------------
    logic        mem_valid, mem_instr, mem_ready;
    logic [31:0] mem_addr, mem_wdata, mem_rdata;
    logic [3:0]  mem_wstrb;

    /* verilator lint_off PINCONNECTEMPTY */
    picorv32 #(
        .ENABLE_COUNTERS (1),
        .ENABLE_MUL      (1),
        .ENABLE_DIV      (1),
        .BARREL_SHIFTER  (1),
        .COMPRESSED_ISA  (0),
        .PROGADDR_RESET  (32'h0000_0000),
        .STACKADDR       (32'h0000_8000)
    ) cpu (
        .clk          (clk),
        .resetn       (resetn),
        .trap         (trap),
        .mem_valid    (mem_valid),
        .mem_instr    (mem_instr),
        .mem_ready    (mem_ready),
        .mem_addr     (mem_addr),
        .mem_wdata    (mem_wdata),
        .mem_wstrb    (mem_wstrb),
        .mem_rdata    (mem_rdata),
        .mem_la_read  (),
        .mem_la_write (),
        .mem_la_addr  (),
        .mem_la_wdata (),
        .mem_la_wstrb (),
        .pcpi_valid   (),
        .pcpi_insn    (),
        .pcpi_rs1     (),
        .pcpi_rs2     (),
        .pcpi_wr      (1'b0),
        .pcpi_rd      (32'h0),
        .pcpi_wait    (1'b0),
        .pcpi_ready   (1'b0),
        .irq          (32'h0),
        .eoi          (),
        .trace_valid  (),
        .trace_data   ()
    );
    /* verilator lint_on PINCONNECTEMPTY */

    // ------------------------------------------------------------------
    // Main RAM + DPI backdoor
    // ------------------------------------------------------------------
    logic [31:0] ram [0:RAM_WORDS-1];

    export "DPI-C" function ram_read;
    export "DPI-C" function ram_write;

    function automatic int ram_read(input int byte_addr);
        return ram[byte_addr[17:2]];
    endfunction

    function automatic void ram_write(input int byte_addr, input int data);
        ram[byte_addr[17:2]] = data;
    endfunction

    // ------------------------------------------------------------------
    // Address decode
    // ------------------------------------------------------------------
    logic is_ram, is_uart, is_exit, is_tile_reg, is_tile_sram;
    always_comb begin
        is_ram       = (mem_addr < 32'h0004_0000);
        is_uart      = (mem_addr == 32'h1000_0000);
        is_exit      = (mem_addr == 32'h1000_0004);
        is_tile_reg  = (mem_addr[31:16] == 16'h2000);
        is_tile_sram = (mem_addr[31:16] == 16'h2001);
    end

    // ------------------------------------------------------------------
    // NPU compute tile
    // ------------------------------------------------------------------
    logic [31:0] tile_rdata;
    logic        bus_req;
    assign bus_req = mem_valid && !mem_ready;

    npu_tile #(.SRAM_WORDS(1024)) tile (
        .clk      (clk),
        .resetn   (resetn),
        .reg_sel  (bus_req && is_tile_reg),
        .sram_sel (bus_req && is_tile_sram),
        .we       (|mem_wstrb),
        .addr     (mem_addr[15:0]),
        .wdata    (mem_wdata),
        .rdata    (tile_rdata)
    );

    // ------------------------------------------------------------------
    // Bus responder: every access completes in one cycle
    // ------------------------------------------------------------------
    logic [15:0] ram_idx;
    assign ram_idx = mem_addr[17:2];

    always_ff @(posedge clk) begin
        if (!resetn) begin
            mem_ready  <= 1'b0;
            mem_rdata  <= 32'h0;
            exit_valid <= 1'b0;
            exit_code  <= 32'h0;
            bus_error  <= 1'b0;
        end else begin
            mem_ready <= 1'b0;
            if (bus_req) begin
                mem_ready <= 1'b1;
                mem_rdata <= 32'h0;
                if (is_ram) begin
                    mem_rdata <= ram[ram_idx];
                    if (mem_wstrb[0]) ram[ram_idx][ 7: 0] <= mem_wdata[ 7: 0];
                    if (mem_wstrb[1]) ram[ram_idx][15: 8] <= mem_wdata[15: 8];
                    if (mem_wstrb[2]) ram[ram_idx][23:16] <= mem_wdata[23:16];
                    if (mem_wstrb[3]) ram[ram_idx][31:24] <= mem_wdata[31:24];
                end else if (is_uart) begin
                    if (|mem_wstrb) begin
                        $write("%c", mem_wdata[7:0]);
                        $fflush();
                    end
                end else if (is_exit) begin
                    if (|mem_wstrb) begin
                        exit_valid <= 1'b1;
                        exit_code  <= mem_wdata;
                    end
                end else if (is_tile_reg || is_tile_sram) begin
                    mem_rdata <= tile_rdata;
                end else begin
                    bus_error <= 1'b1;
                    $display("[soc] BUS ERROR: unmapped %s at 0x%08x",
                             (|mem_wstrb) ? "write" : "read", mem_addr);
                end
            end
        end
    end
endmodule

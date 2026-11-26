// npu_tile.sv - a tiny "compute tile": local SRAM + one multiply-accumulate unit.
//
// The scheduler (RISC-V firmware) copies A and B into the tile SRAM, programs
// M/N/K and the offsets, writes CTRL=1, polls STATUS for DONE, then copies C out.
// The tile computes C[M][N] = A[M][K] x B[K][N] with one MAC per clock cycle.
//
// Register map (offsets from TILE_BASE, see sw/include/npu_map.h):
//   0x00 CTRL    W  bit0 = start
//   0x04 STATUS  R  bit0 = busy, bit1 = done
//   0x08 M, 0x0C N, 0x10 K
//   0x14 A_OFF, 0x18 B_OFF, 0x1C C_OFF   (word offsets in tile SRAM)
//   0x20 CYCLES  R  cycles taken by the last job
// SRAM window: TILE_SRAM_BASE .. +4 KiB, 32-bit words.

module npu_tile #(
    parameter int SRAM_WORDS = 1024
) (
    input  logic        clk,
    input  logic        resetn,

    // Simple bus slave port (driven by soc_top)
    input  logic        reg_sel,    // access to the register block
    input  logic        sram_sel,   // access to the SRAM window
    input  logic        we,
    input  logic [15:0] addr,       // byte offset inside the selected window
    input  logic [31:0] wdata,
    output logic [31:0] rdata
);
    localparam int AW = $clog2(SRAM_WORDS);

    logic [31:0] sram [0:SRAM_WORDS-1];

    logic [31:0] m, n, k, a_off, b_off, c_off;
    logic        busy, done;
    logic [31:0] cycles;

    // Loop counters of the running job
    logic [31:0] i, j, kk;
    logic [31:0] acc;

    // Current operands (combinational reads; fine for a behavioural model)
    logic [31:0] a_val, b_val, prod;
    always_comb begin
        a_val = sram[AW'(a_off + i * k + kk)];
        b_val = sram[AW'(b_off + kk * n + j)];
        prod  = a_val * b_val;   // int32 wrap-around arithmetic
    end

    // Register / SRAM read mux
    always_comb begin
        rdata = 32'h0;
        if (sram_sel) begin
            rdata = sram[addr[AW+1:2]];
        end else if (reg_sel) begin
            case (addr[7:0])
                8'h04: rdata = {30'b0, done, busy};
                8'h08: rdata = m;
                8'h0C: rdata = n;
                8'h10: rdata = k;
                8'h14: rdata = a_off;
                8'h18: rdata = b_off;
                8'h1C: rdata = c_off;
                8'h20: rdata = cycles;
                default: rdata = 32'h0;
            endcase
        end
    end

    always_ff @(posedge clk) begin
        if (!resetn) begin
            m <= 0; n <= 0; k <= 0;
            a_off <= 0; b_off <= 0; c_off <= 0;
            busy <= 0; done <= 0; cycles <= 0;
            i <= 0; j <= 0; kk <= 0; acc <= 0;
        end else begin
            // ---------------- bus writes ----------------
            if (we && sram_sel && !busy) begin
                sram[addr[AW+1:2]] <= wdata;
            end
            if (we && reg_sel && !busy) begin
                case (addr[7:0])
                    8'h00: if (wdata[0]) begin
                        // start a new job
                        done   <= 0;
                        cycles <= 0;
                        i <= 0; j <= 0; kk <= 0; acc <= 0;
                        if (m == 0 || n == 0 || k == 0) done <= 1;  // nothing to do
                        else                            busy <= 1;
                    end
                    8'h08: m     <= wdata;
                    8'h0C: n     <= wdata;
                    8'h10: k     <= wdata;
                    8'h14: a_off <= wdata;
                    8'h18: b_off <= wdata;
                    8'h1C: c_off <= wdata;
                    default: ;
                endcase
            end

            // ---------------- compute engine ----------------
            if (busy) begin
                cycles <= cycles + 1;
                if (kk == k - 1) begin
                    // finished one output element C[i][j]
                    sram[AW'(c_off + i * n + j)] <= acc + prod;
                    acc <= 0;
                    kk  <= 0;
                    if (j == n - 1) begin
                        j <= 0;
                        if (i == m - 1) begin
                            busy <= 0;
                            done <= 1;
                        end else begin
                            i <= i + 1;
                        end
                    end else begin
                        j <= j + 1;
                    end
                end else begin
                    acc <= acc + prod;
                    kk  <= kk + 1;
                end
            end
        end
    end
endmodule

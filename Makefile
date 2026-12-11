# mini-NPU build
#   make            build firmware + simulator
#   make test       build and run the regression
#   make spike      regression + every job recomputed in software on Spike (3-way check)
#   make TRACE=1    build with waveform support (then: python3 tests/run_tests.py --trace)
#   make clean

BUILD    := build
INC      := $(abspath sw/include)

# ---- RISC-V firmware (clang/lld; riscv64-unknown-elf-gcc also works with small changes)
CC_RV    ?= clang
OBJCOPY  ?= llvm-objcopy
RV_FLAGS := --target=riscv32-unknown-elf -march=rv32im -mabi=ilp32 -mno-relax \
            -O2 -ffreestanding -nostdlib -fno-builtin -I$(INC)
FW_SRCS  := sw/fw/start.S sw/fw/main.c

# ---- Verilator simulator
RTL      := third_party/picorv32/picorv32.v rtl/npu_tile.sv rtl/soc_top.sv
VFLAGS   := --cc --exe --build -j 0 --top-module soc_top -Wno-fatal -Wno-lint -Wno-style \
            -CFLAGS "-I$(INC) -O2" --Mdir $(BUILD)/obj_dir
ifeq ($(TRACE),1)
VFLAGS   += --trace -CFLAGS -DVM_TRACE=1
endif

.PHONY: all test spike clean
all: $(BUILD)/firmware.bin $(BUILD)/obj_dir/Vsoc_top

$(BUILD)/firmware.elf: $(FW_SRCS) sw/fw/link.ld sw/include/npu_map.h
	@mkdir -p $(BUILD)
	$(CC_RV) $(RV_FLAGS) -fuse-ld=lld -T sw/fw/link.ld -Wl,--no-relax $(FW_SRCS) -o $@

$(BUILD)/firmware.bin: $(BUILD)/firmware.elf
	$(OBJCOPY) -O binary $< $@

$(BUILD)/obj_dir/Vsoc_top: $(RTL) sim/sim_main.cpp sw/include/npu_map.h
	@mkdir -p $(BUILD)
	verilator $(VFLAGS) $(abspath $(RTL)) $(abspath sim/sim_main.cpp)

test: all
	python3 tests/run_tests.py

spike: all
	python3 tests/run_tests.py --spike

clean:
	rm -rf $(BUILD)

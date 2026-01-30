TARGET=sonata
$(TARGET): progmem_$(TARGET).v all
	uf2conv -b 0x00000000 -f 0x6ce29e6b build/$(TARGET)/top.bit -co $(TARGET)-picosoc.bit.slot1.uf2
	rsync $(TARGET)-picosoc.bit.slot1.uf2 192.168.1.169:Downloads

current_dir := ${CURDIR}
TOP := top
SOURCES := ${current_dir}/picosoc_noflash.v \
           ${current_dir}/picorv32.v \
           ${current_dir}/simpleuart.v \
           ${current_dir}/progmem_$(TARGET).v

SDC := ${current_dir}/picosoc.sdc

ifeq ($(TARGET),arty_35)
  SOURCES += ${current_dir}/arty.v
  PCF := ${current_dir}/arty.pcf
else ifeq ($(TARGET),arty_100)
  SOURCES += ${current_dir}/arty.v
  PCF := ${current_dir}/arty.pcf
else ifeq ($(TARGET),nexys4ddr)
  SOURCES += ${current_dir}/nexys4ddr.v
  PCF := ${current_dir}/nexys4ddr.pcf
else ifeq ($(TARGET),sonata)
  SOURCES += ${current_dir}/sonata.v
  PCF := ${current_dir}/sonata.pcf
else
  SOURCES += ${current_dir}/basys3.v
  PCF := ${current_dir}/basys3.pcf
endif

include ${current_dir}/../../common/common.mk

# -----------------------------------------------------------------------------
# Toolchain
# -----------------------------------------------------------------------------

CROSS ?= riscv32-unknown-elf-
CC     := $(CROSS)gcc
AS     := $(CROSS)as
OBJCOPY:= $(CROSS)objcopy

# -----------------------------------------------------------------------------
# Architecture
# -----------------------------------------------------------------------------

ARCH    := rv32im
ABI     := ilp32

CFLAGS  := -Os -march=$(ARCH) -mabi=$(ABI)
CFLAGS  += -ffreestanding -nostdlib
CFLAGS  += -Wall -Wextra -Werror -Wshadow -Wundef -Wconversion -Wsign-conversion
CFLAGS  += -fno-builtin

ASFLAGS  := -march=$(ARCH) -mabi=$(ABI)

LDFLAGS := -Wl,--build-id=none
LDFLAGS += -Wl,-Bstatic
LDFLAGS += -Wl,-T sections.lds
LDFLAGS += -Wl,--strip-debug
LDFLAGS += -Wl,-M=mapfile.txt

# -----------------------------------------------------------------------------
# Rules
# -----------------------------------------------------------------------------

progmem_$(TARGET).v: firmware.bin bin2verilog.py
	python3 bin2verilog.py > $@

firmware.bin: firmware.elf
	$(OBJCOPY) -O binary $< $@

firmware.elf: start.o firmware.o
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ start.o firmware.o -lgcc

# -----------------------------------------------------------------------------

sim: $(TARGET)_tb.v $(TARGET).v picosoc_noflash.v picorv32.v progmem.v simpleuart.v rom_init.vh
	iverilog -o $@ $(TARGET)_tb.v $(TARGET).v picosoc_noflash.v picorv32.v progmem.v simpleuart.v -v /home/Xilinx/Vivado/2017.2/data/verilog/src/unisims/BUFG.v /home/Xilinx/Vivado/2017.2/data/verilog/src/glbl.v 

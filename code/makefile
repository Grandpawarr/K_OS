.DEFAULT_GOAL := all
.DELETE_ON_ERROR:
# Environment
BUILD_DIR = ./build
OUT_DIR = ./out

# Build Tools
AS = nasm
ifeq ($(shell uname -s),Darwin)
CC = x86_64-elf-gcc
LD = x86_64-elf-ld
else ifneq ($(wildcard /etc/fedora-release),)
CC = x86_64-linux-gnu-gcc
LD = x86_64-linux-gnu-ld
else
CC = i686-linux-gnu-gcc
LD = i686-linux-gnu-ld
endif

# Build Flags
KERNEL_ENTRY = 0xc0001000
ASFLAGS = -f elf
CFLAGS = -c -m32 -std=gnu11 -ffreestanding -fno-pie -fno-stack-protector -nostdinc -MMD -MP -Wall -Wextra -Wshadow
LDFLAGS = -m elf_i386 -Ttext $(KERNEL_ENTRY) -e main -z noexecstack -z separate-code

# Include Files
LIB_INC = ./lib/inc
KERNEL_INC = ./kernel/inc
USR_INC = ./usr/inc
TEST_INC = ./test/inc

# Source Files
LIB_SRC = ./lib/src
KERNEL_SRC = ./kernel/src
USR_SRC = ./usr/src
TEST_SRC = ./test/src

# Output Files
lib_obj :=
kernel_obj :=

# MBR: mbr.bin
$(OUT_DIR)/mbr.bin: boot/mbr.s boot/boot.inc makefile | dir
	$(AS) -i boot/ $< -o $@
	@test $$(wc -c < $@) -eq 512 || { echo "MBR must be 512 bytes"; exit 1; }

# Bootloader: loader.bin
$(OUT_DIR)/loader.bin: boot/loader.s boot/boot.inc makefile | dir
	$(AS) -I boot/ $< -o $@
	@test $$(wc -c < $@) -le 2048 || { echo "loader exceeds 4 sectors"; exit 1; }

# Object Files: C
$(BUILD_DIR)/%.o: $(LIB_SRC)/%.c makefile | dir
	$(CC) $(CFLAGS) -I $(LIB_INC) $< -o $@

$(BUILD_DIR)/%.o: $(KERNEL_SRC)/%.c makefile | dir
	$(CC) $(CFLAGS) -I $(LIB_INC) -I $(KERNEL_INC) -I $(TEST_INC) $< -o $@

$(BUILD_DIR)/%.o: $(USR_SRC)/%.c makefile | dir
	$(CC) $(CFLAGS) -I $(LIB_INC) -I $(USR_INC) $< -o $@

$(BUILD_DIR)/%.o: $(TEST_SRC)/%.c makefile | dir
	$(CC) $(CFLAGS) -I $(LIB_INC) -I $(KERNEL_INC) -I $(TEST_INC) $< -o $@

# Object Files: Assembly
$(BUILD_DIR)/%.o: $(LIB_SRC)/%.s makefile | dir
	$(AS) $(ASFLAGS) $< -o $@

$(BUILD_DIR)/%.o: $(KERNEL_SRC)/%.s makefile | dir
	$(AS) $(ASFLAGS) $< -o $@

$(BUILD_DIR)/%.o: $(USR_SRC)/%.s makefile | dir
	$(AS) $(ASFLAGS) $< -o $@

# Lib Object Files
lib_obj		+= $(BUILD_DIR)/string.o
lib_obj		+= $(BUILD_DIR)/stdio.o

# Test Object Files
test_objs := $(BUILD_DIR)/test_all.o
test_objs += $(BUILD_DIR)/test_print.o
test_objs += $(BUILD_DIR)/test_string.o
test_objs += $(BUILD_DIR)/test_bitmap.o
test_objs += $(BUILD_DIR)/test_list.o
test_objs += $(BUILD_DIR)/test_memory.o
test_objs += $(BUILD_DIR)/test_interrupt.o
test_objs += $(BUILD_DIR)/test_timer.o
test_objs += $(BUILD_DIR)/test_thread.o
test_objs += $(BUILD_DIR)/test_printk.o
test_objs += $(BUILD_DIR)/test_ide.o
test_objs += $(BUILD_DIR)/test_fs.o
test_objs += $(BUILD_DIR)/test_inode.o
test_objs += $(BUILD_DIR)/test_dir.o
test_objs += $(BUILD_DIR)/test_file.o
test_objs += $(BUILD_DIR)/test_regression.o

$(BUILD_DIR)/test.o: $(test_objs)
	$(LD) -m elf_i386 -r $^ -o $@

# Kernel Object Files
kernel_obj += $(BUILD_DIR)/main.o
kernel_obj += $(BUILD_DIR)/test.o
kernel_obj += $(BUILD_DIR)/print.o
kernel_obj += $(BUILD_DIR)/bitmap.o
kernel_obj += $(BUILD_DIR)/list.o
kernel_obj += $(BUILD_DIR)/init.o
kernel_obj += $(BUILD_DIR)/memory.o
kernel_obj += $(BUILD_DIR)/kernel.o
kernel_obj += $(BUILD_DIR)/interrupt.o
kernel_obj	+= $(BUILD_DIR)/syscall_sys.o
kernel_obj	+= $(BUILD_DIR)/timer.o
kernel_obj	+= $(BUILD_DIR)/thread.o
kernel_obj	+= $(BUILD_DIR)/sched.o
kernel_obj	+= $(BUILD_DIR)/switch.o
kernel_obj	+= $(BUILD_DIR)/lock.o
kernel_obj	+= $(BUILD_DIR)/printk.o
kernel_obj	+= $(BUILD_DIR)/assert.o
kernel_obj	+= $(BUILD_DIR)/ide.o
kernel_obj	+= $(BUILD_DIR)/fs.o
kernel_obj	+= $(BUILD_DIR)/inode.o
kernel_obj	+= $(BUILD_DIR)/dir.o
kernel_obj	+= $(BUILD_DIR)/file.o
kernel_obj += $(lib_obj)

# Kernel: kernel.bin
$(OUT_DIR)/kernel.bin: $(kernel_obj)
	$(LD) $(LDFLAGS) $^ -o $@
	@test $$(wc -c < $@) -le 102400 || { echo "kernel exceeds 200 sectors"; exit 1; }

# Command
.PHONY: dir clean all

dir:
	mkdir -p $(BUILD_DIR) $(OUT_DIR)

clean:
	@echo ">>>Start $@..."
	rm -f $(BUILD_DIR)/*
	rm -f $(OUT_DIR)/*
	@echo ">>>make $@ done."

all: dir $(OUT_DIR)/mbr.bin $(OUT_DIR)/loader.bin $(OUT_DIR)/kernel.bin
	@echo ">>>make $@ done."

-include $(wildcard $(BUILD_DIR)/*.d)

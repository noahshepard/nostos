.PHONY: clean format newdisk fsck test-fsck sdcard

HOST_OS = $(shell uname -s)
HOST_ARCH = $(shell uname -m)
TOOL_LDFLAGS :=

ifndef IN_CONTAINER
ifneq ("$(wildcard /etc/image-version)","")
    IN_CONTAINER = 1
else
    IN_CONTAINER = 0
endif
endif

# Try to infer the correct TOOLPREFIX if not set
ifndef TOOLPREFIX
ifeq ($(HOST_OS), Darwin)
# MacOS
TOOLPREFIX = aarch64-elf-
TOOL_LDFLAGS += -Wl,-pie,--no-dynamic-linker
else
# Linux/Windows
ifneq ($(HOST_ARCH), aarch64)
TOOLPREFIX = aarch64-linux-gnu-
else
TOOLPREFIX = ""
endif
endif
endif


GCC = $(TOOLPREFIX)gcc
LD = $(TOOLPREFIX)ld
OBJCOPY = $(TOOLPREFIX)objcopy
STRIP = $(TOOLPREFIX)strip
PYTHON ?= python3

MAKEDIR = $(dir $(abspath $(lastword $(MAKEFILE_LIST))))
IMGNAME = weenix-ubuntu24
CONTNAME = weenix-container

QEMU ?= qemu-system-aarch64

CFLAGS = -Wall -Wextra -Werror -g -std=gnu2x
# Tell compiler to avoid automatically linking the C standard library and Linux/MacOS startup files
CFLAGS += -nostdlib -nostartfiles -ffreestanding
# Prevent compiler from using floating point and SIMD registers in kernel code
CFLAGS += -mgeneral-regs-only
# Compile atomics (kernel/sleeplock.c) to inline load/store-exclusive
# instructions, not to calls into libgcc, which we do not link
CFLAGS += -mno-outline-atomics

# FS_SELFTEST=n runs our file system self-tests of levels 1 to n at boot
# (see kernel/fs/fs_selftest.h for what each level tests).
FS_SELFTEST ?= 0
CFLAGS += -DFS_SELFTEST=$(FS_SELFTEST)

# SD_POLLED=1: the SD card driver polls forever, and never blocks.
# BLK_CACHE=0: the buffer cache forgets blocks as soon as it can.
SD_POLLED ?= 0
BLK_CACHE ?= 1
CFLAGS += -DSD_POLLED=$(SD_POLLED) -DBLK_CACHE=$(BLK_CACHE)

# PROGRAMS_ON_DISK=1: the build puts your programs into /bin on your file
# system, instead of embedding them in the kernel image. Set it here, once
# your kernel loads programs from /bin.
PROGRAMS_ON_DISK = 1
ifneq ($(filter-out 0 1,$(PROGRAMS_ON_DISK)),)
    $(error Invalid PROGRAMS_ON_DISK value: $(PROGRAMS_ON_DISK). Must be 0 or 1)
endif

# Modify the number of debug prints
DEBUG_LVL ?= 0
ifeq ($(DEBUG_LVL),0)
    CFLAGS += -DDEBUG_LEVEL=0
else ifeq ($(DEBUG_LVL),1)
    CFLAGS += -DDEBUG_LEVEL=1
else ifeq ($(DEBUG_LVL),2)
    CFLAGS += -DDEBUG_LEVEL=2
else
    $(error Invalid DEBUG_LVL value: $(DEBUG_LVL). Must be 0, 1 or 2)
endif

# Virtual memory. With VM_ENABLED = 0, the kernel is linked at the physical
# address where it is loaded (kernel/linker.ld). With VM_ENABLED = 1, it is
# linked at high virtual addresses (kernel/linker-vm.ld), which only work once
# boot.S has turned on the MMU.
VM_ENABLED = 1
ifeq ($(VM_ENABLED),0)
    KLINKERSCRIPT = kernel/linker.ld
else ifeq ($(VM_ENABLED),1)
    KLINKERSCRIPT = kernel/linker-vm.ld
else
    $(error Invalid VM_ENABLED value: $(VM_ENABLED). Must be 0 or 1)
endif


ASMFLAGS = -g

# Build flags for kernel code
# -fno-pie ensures all addresses in the kernel are absolute addresses
# since the kernel code is run directly at boot, rather than via an ELF loader
KCFLAGS = -fno-pie

# The compiler, flags, and kernel linker script this build uses, recorded in
# $(BUILDSTAMP). Every compile rule depends on that file, and the rule for it
# (below) rewrites it only when these change, so switching flags -- e.g.,
# `make qemu DEBUG_LVL=1` after a plain `make`, or a new value of VM_ENABLED
# -- rebuilds everything, and nothing else does.
BUILDSTAMP := .buildflags
BUILDFLAGS := $(GCC) $(CFLAGS) $(KCFLAGS) $(ASMFLAGS) $(TOOL_LDFLAGS) $(KLINKERSCRIPT)


K = kernel
U = user
ULIB = user/lib

# Find all the source files for user code
USRCS  := $(wildcard $(U)/*.c)

# Programs we provide as pre-compiled executables (user/prebuilt/*.elf) get
# embedded into the kernel image (or, with PROGRAMS_ON_DISK=1, go into /bin)
# just like the ones you compile yourself.
UPREBUILT := $(wildcard $(U)/prebuilt/*.elf)

ULIBSRCS := $(wildcard $(ULIB)/*.c)
ULIBASM  := $(wildcard $(ULIB)/*.S)
ULIBOBJS := $(ULIBSRCS:.c=.o) $(ULIBASM:.S=.o)
UHDRS    := $(wildcard $(U)/*.h) $(wildcard $(ULIB)/*.h)

# Programs that misbehave on purpose (user/diabolical/*.c), which we keep in
# their own directory but build just like the others.
UDIABSRCS := $(wildcard $(U)/diabolical/*.c)
# Their shared header (diab_delay.h): changing it must rebuild them all.
UDIABHDRS := $(wildcard $(U)/diabolical/*.h)

# The shell's commands (user/cmds/*.c: ls, cat, echo, ...), which sh runs with
# fork/dup2/execv; built like every other program, as user/<name>.elf.
UCMDSRCS := $(wildcard $(U)/cmds/*.c)
UCMDHDRS := $(wildcard $(U)/cmds/*.h)

# The names of all the programs above (e.g., user/name.c -> name). Each is
# built as user/<name>.elf.
UPROGS := $(sort $(basename $(notdir $(USRCS) $(UPREBUILT) $(UDIABSRCS) $(UCMDSRCS))))
UELFS  := $(UPROGS:%=$(U)/%.elf)

# Find all the source files for kernel code
KSRCS  := $(wildcard $(K)/*.c $(K)/drivers/*.c $(K)/vm/*.c $(K)/fs/*.c)

# With PROGRAMS_ON_DISK=0, the programs are embedded in the kernel image: each
# ELF file becomes an object file (user/<name>.elf -> kernel/<name>_kproc.o)
# that is linked into the kernel, and gen_user_prog_info.py generates a table
# of them (kernel/userprogs.c).
ifeq ($(PROGRAMS_ON_DISK),0)
UOBJS  := $(UPROGS:%=$(K)/%_kproc.o)
KSRCS  := $(sort $(KSRCS) $(K)/userprogs.c)
else
UOBJS  :=
endif

KASM   := $(wildcard $(K)/*.S $(K)/vm/*.S)
KOBJS  := $(KASM:%.S=%.o) $(KSRCS:%.c=%.o)

OBJDIR = obj
DEPSDIR = .deps
DEPS := $(shell find $(DEPSDIR) -name '*.d' 2>/dev/null)

all: kernel8.img armstub.bin procs.gdb

clean:
	rm -rf kernel8.img
	rm -rf $(K)/*.elf
	find $(K) -name *.o -delete
	rm -rf $(DEPSDIR)
	rm -f $(K)/*_kproc.o
	rm -f $(UELFS)
	rm -f $(U)/u_klib.h
	rm -f $(U)/syscalls.S $(U)/syscalls.o
	rm -f $(ULIBOBJS)
	rm -f armstub.bin
	rm -f bootloader/armstub.o bootloader/armstub.elf
	rm -rf $(OBJDIR)
	rm -f procs.gdb
	rm -f $(BUILDSTAMP)
	rm -f $(K)/userprogs.h $(K)/userprogs.c
	rm -f $(SDIMG) sdcard.img

format:
	find kernel user -name '*.[ch]' | xargs clang-format -i

# Always runs, but only touches $(BUILDSTAMP) when the flags differ from the
# ones it recorded; otherwise its timestamp, and everything built after it,
# stays as it was.
$(BUILDSTAMP): FORCE
	@if [ '$(BUILDFLAGS)' != "$$(cat $@ 2>/dev/null)" ]; then \
	    echo "* build flags changed; rebuilding"; \
	    echo '$(BUILDFLAGS)' > $@; \
	fi

.PHONY: FORCE
FORCE:

ifneq ($(DEPS),)
include $(DEPS)
endif

###################
# kernel files
###################

$(K)/%.o: $(K)/%.c $(BUILDSTAMP)
	mkdir -p $(@D) $(DEPSDIR)/$(K)/$(*D)
	$(GCC) $(CFLAGS) $(KCFLAGS) -MMD -MP -MF $(DEPSDIR)/$(K)/$*.d -Ikernel -c $< -o $@

$(K)/%.o: $(K)/%.S $(BUILDSTAMP)
	mkdir -p $(DEPSDIR)/$(K)/$(*D)
	$(GCC) $(ASMFLAGS) -MMD -MP -MF $(DEPSDIR)/$(K)/$*.d -c $< -o $@

ifeq ($(PROGRAMS_ON_DISK),0)
# Generate the table of user programs (kernel/userprogs.c, kernel/userprogs.h)
$(K)/userprogs.h: FORCE
	@$(PYTHON) $(U)/gen_user_prog_info.py --header $(K)/userprogs.h --source $(K)/userprogs.c $(UPROGS)
$(K)/userprogs.c: $(K)/userprogs.h ;

# Make sure userprogs.h exists before compiling any kernel objects
$(KOBJS): | $(K)/userprogs.h
endif

kernel8.img: $(KOBJS) $(UOBJS) $(KLINKERSCRIPT)
	$(LD) -T $(KLINKERSCRIPT) -o $(K)/kernel8.elf $(KOBJS) $(UOBJS)
	$(OBJCOPY) $(K)/kernel8.elf -O binary kernel8.img


###################
# bootloader
###################

# Bootloader for the Raspberry Pi 3 that sets up tick counter and other hardware configuration.
# The firmware loads this at address 0x0, and it eventually hands over control to the code in
# boot.S.
armstub.bin: bootloader/armstub.S $(BUILDSTAMP)
	$(GCC) $(ASMFLAGS) -c $< -o bootloader/armstub.o
	# Force linker to put the .text segment at address 0x0
	$(LD) -Ttext=0x0 -o bootloader/armstub.elf bootloader/armstub.o
	$(OBJCOPY) bootloader/armstub.elf -O binary $@


###################
# user programs
###################

# Generate trampoline header file
$(U)/u_klib.h: $(K)/memlayout.h
	$(PYTHON) $(U)/gen_klib_header.py > $@

# Generate the user-side system call stubs: one assembly function per
# #define SYS_... line in kernel/syscall.h, so that the kernel and user
# programs share one definition of each system call number.
$(U)/syscalls.S: $(K)/syscall.h $(U)/gen_syscall_stubs.py
	$(PYTHON) $(U)/gen_syscall_stubs.py > $@

$(U)/syscalls.o: $(U)/syscalls.S $(BUILDSTAMP)
	$(GCC) $(ASMFLAGS) -c $< -o $@

# Compile user library files into .o files
$(ULIB)/%.o: $(ULIB)/%.c $(UHDRS) $(U)/u_klib.h $(BUILDSTAMP)
	mkdir -p $(DEPSDIR)/$(ULIB)
	$(GCC) $(CFLAGS) -I$(U) -I$(ULIB) -MMD -MP -MF $(DEPSDIR)/$(ULIB)/$*.d -c $< -o $@

# Assemble user library .S files into .o files
$(ULIB)/%.o: $(ULIB)/%.S $(BUILDSTAMP)
	mkdir -p $(DEPSDIR)/$(ULIB)
	$(GCC) $(ASMFLAGS) -MMD -MP -MF $(DEPSDIR)/$(ULIB)/$*.d -c $< -o $@

# Compile user programs into .elf files (ELF executables)
# -e _start: set entry point to '_start' (in user/lib/u_start.S), which calls
#            main() and then exit()
# -I$(U) -I$(ULIB): include user/ and user/lib directories for headers
# -static: disable dynamic linking
# -static-pie: create a position-independent executable
# -Wl passes options to the linker, specifically:
#  -nmagic: avoid page alignment of segments in ELF executables (ARM64 requires 64kB alignment, which wastes a lot of space)
#  -T $(U)/procs.ld: use custom linker script to define memory layout
$(U)/%.elf: $(U)/%.c $(ULIBOBJS) $(U)/syscalls.o $(U)/u_klib.h $(BUILDSTAMP) | $(OBJDIR)
	$(GCC) $(CFLAGS) -e _start -I$(U) -I$(ULIB) -static-pie $(TOOL_LDFLAGS) -Wl,-nmagic,-T,$(U)/procs.ld -o $@ $(filter-out %.h $(BUILDSTAMP),$^)
	@cp $@ $(OBJDIR)/$(notdir $@) # Save a copy for GDB

# The diabolical programs are compiled from user/diabolical/<name>.c into
# user/<name>.elf, so that they get the same symbol names as every other
# program (_binary_user_<name>_elf_start). This rule only applies when there is
# no user/<name>.c for the program.
$(U)/%.elf: $(U)/diabolical/%.c $(UDIABHDRS) $(ULIBOBJS) $(U)/syscalls.o $(U)/u_klib.h $(BUILDSTAMP) | $(OBJDIR)
	$(GCC) $(CFLAGS) -e _start -I$(U) -I$(ULIB) -static-pie $(TOOL_LDFLAGS) -Wl,-nmagic,-T,$(U)/procs.ld -o $@ $(filter-out %.h $(BUILDSTAMP),$^)
	@cp $@ $(OBJDIR)/$(notdir $@) # Save a copy for GDB

# The shell's commands are compiled from user/cmds/<name>.c into
# user/<name>.elf, like the diabolical programs above.
$(U)/%.elf: $(U)/cmds/%.c $(UCMDHDRS) $(ULIBOBJS) $(U)/syscalls.o $(U)/u_klib.h $(BUILDSTAMP) | $(OBJDIR)
	$(GCC) $(CFLAGS) -e _start -I$(U) -I$(ULIB) -static-pie $(TOOL_LDFLAGS) -Wl,-nmagic,-T,$(U)/procs.ld -o $@ $(filter-out %.h $(BUILDSTAMP),$^)
	@cp $@ $(OBJDIR)/$(notdir $@) # Save a copy for GDB

# Pre-compiled programs (e.g., user/prebuilt/snake.elf) need no compiling: we
# just copy them next to the others. This rule only applies when there is no
# user/<name>.c for the program.
$(U)/%.elf: $(U)/prebuilt/%.elf | $(OBJDIR)
	cp $< $@
	@cp $< $(OBJDIR)/$(notdir $@) # Save a copy for GDB

# Turn ELF executable into an object file, so that we can link it into the kernel executable.
$(K)/%_kproc.o: $(U)/%.elf
	$(STRIP) --strip-unneeded $<
	$(OBJCOPY) -I binary $< -O elf64-littleaarch64 -B aarch64 $@ --rename-section .data=.elf_executables,alloc,load,readonly,data,contents

# Never delete these as "intermediate" files. Make would, since only
# pattern rules mention them, and then rebuild them -- and every program,
# and the SD card image, losing whatever programs wrote to it -- on the
# next make.
.SECONDARY: $(ULIBOBJS) $(U)/syscalls.o $(UELFS)

procs.gdb: kernel8.img $(UELFS) $(U)/gen_user_symbols.py
	$(PYTHON) $(U)/gen_user_symbols.py -t $(TOOLPREFIX) -o $@ kernel/kernel8.elf $(OBJDIR) $(UPROGS)

$(OBJDIR):
	mkdir -p $@

###################
# SD card image (Project 6)
###################

# The SD card image (see "The Disk Image and Its Tools" in the OS
# conventions). QEMU writes to it, so whatever your OS writes to the SD card
# stays there until the image is rebuilt -- which happens whenever anything
# that goes into it changes, and with `make newdisk` (or `make clean`).
#
# Partition 1 (FAT): a copy of disk/fat/, made by tools/mkdisk.py.
# Partition 2 (your file system): made by your tools/mkfs.py, from a
# staging directory, obj/root/, that holds a copy of disk/root/, the files
# that our self-tests read (tools/selftest_files.py), and, with
# PROGRAMS_ON_DISK=1, the programs, as /bin/<name>. Until you write
# tools/mkfs.py, partition 2 stays blank.
SDIMG = sd.img
FATFILES := $(shell find disk/fat -type f 2>/dev/null)
ROOTFILES := $(shell find disk/root -type f 2>/dev/null)
STAGE = $(OBJDIR)/root
PART2 = $(OBJDIR)/part2.img
PART2_BYTES := $(shell $(PYTHON) tools/mkdisk.py --part2-size)
ifeq ($(PROGRAMS_ON_DISK),1)
    PART2_PROGRAMS = $(UELFS)
endif

all: $(SDIMG)

$(PART2): tools/mkfs.py tools/selftest_files.py tools/mkdisk.py $(ROOTFILES) $(PART2_PROGRAMS) | $(OBJDIR)
	rm -rf $(STAGE)
	mkdir -p $(STAGE)
	cp -R disk/root/. $(STAGE)/
	$(PYTHON) tools/selftest_files.py $(STAGE)/selftest
ifeq ($(PROGRAMS_ON_DISK),1)
	mkdir -p $(STAGE)/bin
	$(foreach p,$(UPROGS),cp $(U)/$(p).elf $(STAGE)/bin/$(p);)
endif
	@if [ -s tools/mkfs.py ]; then \
	    echo "$(PYTHON) tools/mkfs.py $@ --size $(PART2_BYTES) --root $(STAGE)"; \
	    $(PYTHON) tools/mkfs.py $@ --size $(PART2_BYTES) --root $(STAGE); \
	else \
	    echo "* tools/mkfs.py is empty: partition 2 stays blank"; \
	    $(PYTHON) -c "open('$@', 'wb').truncate($(PART2_BYTES))"; \
	fi

$(SDIMG): tools/mkdisk.py $(FATFILES) $(PART2)
	$(PYTHON) tools/mkdisk.py -o $@ --fat-dir disk/fat --part2 $(PART2)

# Throw away the SD card image, with whatever your OS wrote to it, and make
# a fresh one.
newdisk:
	rm -f $(SDIMG) $(PART2)
	$(MAKE) $(SDIMG)

# Check your file system on the SD card image (after QEMU has exited).
fsck: | $(OBJDIR)
	@test -f $(SDIMG) || (echo "There is no $(SDIMG) yet: run make first." && false)
	@test -s tools/fsck.py || (echo "tools/fsck.py is empty." && false)
	$(PYTHON) tools/mkdisk.py --extract-part2 $(SDIMG) -o $(OBJDIR)/part2-check.img
	$(PYTHON) tools/fsck.py $(OBJDIR)/part2-check.img

# A complete image of a microSD card for a real Raspberry Pi: partition 1
# gets the Pi's boot files (disk/boot/), the files in disk/fat/, and
# kernel8.img; partition 2 gets your file system. Write it to a card with the
# Raspberry Pi Imager ("Use custom"). See "The Disk Image and Its Tools" in
# the OS conventions.
SDCARD = sdcard.img
BOOTFILES := $(shell find disk/boot -type f 2>/dev/null)

sdcard: $(SDCARD)

$(SDCARD): kernel8.img tools/mkdisk.py $(BOOTFILES) $(FATFILES) $(PART2) | $(OBJDIR)
	@test -f disk/boot/start.elf || (echo "disk/boot/ has no Raspberry Pi boot files yet: see disk/boot/README.txt." && false)
	rm -rf $(OBJDIR)/card-fat
	mkdir -p $(OBJDIR)/card-fat
	cp -R disk/boot/. $(OBJDIR)/card-fat/
	rm -f $(OBJDIR)/card-fat/README.txt  # (before disk/fat/readme.txt arrives)
	cp -R disk/fat/. $(OBJDIR)/card-fat/
	cp kernel8.img $(OBJDIR)/card-fat/
	$(PYTHON) tools/mkdisk.py -o $@ --fat-dir $(OBJDIR)/card-fat --part2 $(PART2)

# Check that your checker catches damage.
test-fsck:
	@test -s tools/test_fsck.py || (echo "tools/test_fsck.py is empty." && false)
	$(PYTHON) tools/test_fsck.py

###################
# QEMU
###################

include qemu.mk



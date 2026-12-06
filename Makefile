all : flash

TARGET:=ledmatrix
TARGET_MCU:=CH643Q
ADDITIONAL_C_FILES:=debug_output.c ch643_ledpwm.c buttons.c standby.c bootloader.c infrared.c ir_codec.c power.c vsense.c webusb_protocol.c flash_pages.c store.c persist.c pattern_player.c la04.c app_host.c app_util.c layout.c font.c nametag.c menu.c tools/saverestore.S
PREFIX?=riscv64-elf
MINICHLINK:=$(dir $(shell which minichlink))

# Project linker script: ch32fun's own script with the top 32K of flash
# reserved for the item store (must match STORE_FLASH_BASE/SIZE in
# flash_pages.h), so the build fails if the firmware grows into it; and
# with the top 12K of RAM left to apps (HH_APP_RAM_BASE/SIZE in
# apps/hhapp.h), so the firmware's data and stack stay below it.
LINKER_SCRIPT:=$(TARGET).ld
FLASH_MEMORY_LINE:=FLASH (rx) : ORIGIN = 0x00000000, LENGTH = 62K
STORE_MEMORY_LINES:=FLASH (rx) : ORIGIN = 0x00000000, LENGTH = 30K\n  STORE (r) : ORIGIN = 0x00007800, LENGTH = 32K
RAM_MEMORY_LINE:=RAM (xrw) : ORIGIN = 0x20000000, LENGTH = 20K
FIRMWARE_RAM_LINE:=RAM (xrw) : ORIGIN = 0x20000000, LENGTH = 8K
# The global pointer 0x800 into .data, not 0x3fc: a gp-relative load or
# store reaches 2K either side of it, so the linker can use one for the
# first 4K of the firmware's .data and .bss, not only the first 3K (smaller
# code). Higher than 0x800 and the start of .data drops out of reach.
GP_LINE:=__global_pointer$$ = . + 0x3fc;
FIRMWARE_GP_LINE:=__global_pointer$$ = . + 0x800;

# The firmware's identity (FW_INFO, webusb_protocol.c): the git commit, and
# -dirty if the firmware's own sources differ from it
FW_VERSION:=$(shell git rev-parse --short=7 HEAD 2>/dev/null || echo unknown)$(shell git diff --quiet HEAD -- ':(glob)*.c' ':(glob)*.h' ':(glob)apps/hhapp.h' tools/saverestore.S Makefile 2>/dev/null || echo -dirty)
EXTRA_CFLAGS+=-DFW_VERSION=\"$(FW_VERSION)\"
# Smaller code: switch as compare chains, not jump tables (with -Os they
# are smaller here); align data only as its type needs, not to words (a
# byte array read as words says aligned(4) itself); and leave loop
# invariants in the loop (fewer registers to save). The two hot loops, the
# row scan (ch643_ledpwm.c) and the animation decoder (la04.c), move them
# out still: an attribute on each. -mstrict-align: the QingKe V4 core traps
# on a misaligned load or store, and some options (-mtune=size) turn it off.
# -msave-restore: a function saves and restores ra and the s registers with
# a call to a shared routine (tools/saverestore.S: the toolchain has no
# rv32 libgcc), not with its own sw/lw. GCC never does that in a function
# with the interrupt attribute; the IRQ_HANDLER bodies (funconfig.h) may,
# since HPE saved t0 and t1 for them
SIZE_CFLAGS:=-mstrict-align -fno-jump-tables -malign-data=natural -fno-move-loop-invariants -msave-restore
EXTRA_CFLAGS+=$(SIZE_CFLAGS)

include ch32fun/ch32fun/ch32fun.mk

$(LINKER_SCRIPT) : $(CH32FUN)/ch32fun.ld Makefile
	$(PREFIX)-gcc -E -P -x c -DTARGET_MCU=$(TARGET_MCU) -DMCU_PACKAGE=$(MCU_PACKAGE) -DTARGET_MCU_LD=$(TARGET_MCU_LD) -DTARGET_MCU_MEMORY_SPLIT=$(TARGET_MCU_MEMORY_SPLIT) $< > $@.tmp
	grep -qF '$(FLASH_MEMORY_LINE)' $@.tmp || { echo "$<: FLASH memory line changed, update the Makefile" >&2; rm -f $@.tmp; exit 1; }
	grep -qF '$(RAM_MEMORY_LINE)' $@.tmp || { echo "$<: RAM memory line changed, update the Makefile" >&2; rm -f $@.tmp; exit 1; }
	grep -qF '$(GP_LINE)' $@.tmp || { echo "$<: global pointer line changed, update the Makefile" >&2; rm -f $@.tmp; exit 1; }
	sed -e 's/$(FLASH_MEMORY_LINE)/$(STORE_MEMORY_LINES)/' -e 's/$(RAM_MEMORY_LINE)/$(FIRMWARE_RAM_LINE)/' -e 's/$(subst $$,\$$,$(GP_LINE))/$(subst $$,\$$,$(FIRMWARE_GP_LINE))/' $@.tmp > $@
	rm -f $@.tmp

# The web interface's firmware (webui/firmware/, not in git): what its
# Firmware panel flashes when it is served from this checkout
webui-firmware : $(TARGET).bin
	mkdir -p webui/firmware
	cp $(TARGET).bin webui/firmware/ledmatrix.bin
	# the version as built into the image (its FW_INFO marker), not as of now
	printf '{"commit": "%s", "date": "%s", "bytes": %s}\n' "$$(grep -ao 'HH27-STARFISH-FW S[0-9]* [^[:cntrl:]]*' $(TARGET).bin | cut -d' ' -f3)" "$$(git log -1 --format=%cs HEAD)" "$$(stat -c %s $(TARGET).bin)" > webui/firmware/firmware.json

# The image for the flashing table (docs/FACTORY_TEST.md): the 62 KB of
# flash but its last page (tools/factory_image.py says why). The firmware, then a store that holds only the factory test app
# (apps/factory), and an empty persistent record, so the test runs at the
# first power-on. FACTORY_KEYS=0 leaves the test's KEY step out.
FACTORY_KEYS?=1
factory-image : $(TARGET).bin
	$(MAKE) -C apps -B build/factory.hhapp FACTORY_KEYS=$(FACTORY_KEYS)
	python3 tools/factory_image.py $(TARGET).bin apps/build/factory.hhapp factory.bin

.PHONY : factory-image

flash : cv_flash
clean : cv_clean
	rm -f $(LINKER_SCRIPT) factory.bin

# The firmware's debug log (debug_output.c, printf): SWIO, over the same
# probe used to flash. ch32fun.mk's own "monitor"/"terminal" do the same;
# this name is the one documented for this project.
monitor : $(MINICHLINK)/minichlink
	$(MINICHLINK)/minichlink -T

.PHONY : monitor

/*
 * The program runs from the NOR, libnor and everything it calls runs from RAM.
 * The link fails when anything in .ramcode refers to another code or constant section.
 */
ENTRY(start)

MEMORY {
	nor (rx) : ORIGIN = 0xA0100000, LENGTH = 32K
	extram (rwx) : ORIGIN = 0xB0000000, LENGTH = 32M
	sram (rwx) : ORIGIN = 0x00080000, LENGTH = 96K
	tcm (rwx) : ORIGIN = 0x01000000, LENGTH = 8K
}

EXTERN(nor_block_write)

NOCROSSREFS_TO(.nor .ramcode)
NOCROSSREFS_TO(.support .ramcode)
NOCROSSREFS_TO(.startup .ramcode)
NOCROSSREFS_TO(.unmarked .ramcode)
NOCROSSREFS_TO(.nor .support)
NOCROSSREFS_TO(.nor .startup)

SECTIONS {
	.startup ORIGIN(extram) : {
		KEEP(*(.boot.header))
		_boot_header_end = .;
		*(.startup)
	} >extram

	.ramcode : {
		*(.ramtext .ramtext.*)
		*stopwatch.c.obj(.text .text.* .rodata .rodata.*)
		*wdt.c.obj(.text .text.* .rodata .rodata.*)
		*cpu.c.obj(.text .text.* .rodata .rodata.*)
		*libgcc.a:*(.text .text.* .rodata .rodata.*)
		*libc_nano.a:*memset*(.text .text.*)
		*(.glue_7 .glue_7t .v4_bx .vfp11_veneer .iplt .igot.plt)
		. = ALIGN(4);
	} >extram

	.unmarked : {
		*libnor.a:*(.text .text.* .rodata .rodata.* .data .data.* .bss .bss.*)
	} >extram

	/* The size is a multiple of the largest program unit, 1024 bytes of the M18. */
	.nor : {
		KEEP(*xip-image.c.obj(.text.xip_image_run))
		*xip-image.dir/xip-image.c.obj(.text .text.* .rodata .rodata.*)
		. = ALIGN(1024);
	} >nor AT>extram
	_nor_loadaddr = LOADADDR(.nor);

	.support : {
		*(.text .text.*)
		*(.rodata .rodata.*)
		. = ALIGN(4);
	} >extram

	.rel.iplt : { *(.rel.iplt) } >extram

	.sram ORIGIN(sram) + 0x4000 : {
		_sram_start = .;
		*(.sram .sram.*)
		. = ALIGN(4);
		_sram_end = .;
	} >sram AT>extram
	_sram_loadaddr = LOADADDR(.sram);

	.init_array : {
		__preinit_array_start = .;
		KEEP(*(.preinit_array))
		__preinit_array_end = .;
		__init_array_start = .;
		KEEP(*(.init_array .init_array.*))
		__init_array_end = .;
		__fini_array_start = .;
		KEEP(*(.fini_array .fini_array.*))
		__fini_array_end = .;
	} >extram

	.data : {
		_data = .;
		*(.data .data.*)
		. = ALIGN(4);
		_edata = .;
	} >extram
	_data_loadaddr = LOADADDR(.data);

	.bss (NOLOAD) : {
		*(.bss .bss.* COMMON .noinit .noinit.*)
		. = ALIGN(4);
		_ebss = .;
	} >extram
	end = .;

	.comment 0 : { *(.comment) }
	.ARM.attributes 0 : { *(.ARM.attributes) }
	/DISCARD/ : { *(.debug* .eh_frame .ARM.exidx .ARM.exidx.* .ARM.extab .ARM.extab.*) }
}

_nor_start = ORIGIN(nor);
_nor_end = ORIGIN(nor) + SIZEOF(.nor);
_tcm_start = 0;
_tcm_end = 0;
_tcm_loadaddr = 0;
_stack_irq = ORIGIN(sram) + 0x4000;
_stack_fiq = _stack_irq - 0x1000;
_stack_abt = _stack_fiq - 0x1000;
_stack_und = _stack_abt - 0x400;
_stack_svc = _stack_und - 0x400;
_stack_sys = _stack_svc - 0x400;
PROVIDE(start = _start);
PROVIDE(boot_entry = _start);

ASSERT(SIZEOF(.unmarked) == 0, "libnor has code or data without __nor_xip")
ASSERT(nor_poll >= ADDR(.ramcode) && nor_poll < ADDR(.ramcode) + SIZEOF(.ramcode), "libnor is not in .ramcode")
ASSERT(xip_image_run == ORIGIN(nor), "the program is not in the NOR")

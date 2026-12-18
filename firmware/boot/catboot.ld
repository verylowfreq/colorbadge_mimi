/* catboot.ld - CAT Bootloader 2. Code is limited to the first 4KB of flash: the link fails
   when it does not fit. The application starts at 0x00001000 (ld/ch32v203k8_nzw.ld). */

ENTRY( _start )

MEMORY
{
	FLASH (rx)  : ORIGIN = 0x00000000, LENGTH = 4K
	RAM   (xrw) : ORIGIN = 0x20000000, LENGTH = 20K
}

SECTIONS
{
	.text :
	{
		KEEP(*(.init))
		*(.text .text.*)
		*(.rodata .rodata.*)
		*(.srodata .srodata.*)
		. = ALIGN(4);
	} >FLASH

	.data :
	{
		. = ALIGN(4);
		PROVIDE( _data_vma = . );
		*(.sdata .sdata.*)
		*(.data .data.*)
		. = ALIGN(4);
		PROVIDE( _edata = . );
	} >RAM AT>FLASH
	PROVIDE( _data_lma = LOADADDR(.data) );

	.bss (NOLOAD) :
	{
		. = ALIGN(4);
		PROVIDE( _sbss = . );
		*(.sbss .sbss.*)
		*(.bss .bss.*)
		*(COMMON)
		. = ALIGN(4);
		PROVIDE( _ebss = . );
	} >RAM

	/* gp reaches RAM 0x20000000..0x20000FFF (small variables come first) */
	PROVIDE( __global_pointer$ = ORIGIN(RAM) + 0x800 );
	PROVIDE( _eusrstack = ORIGIN(RAM) + LENGTH(RAM) );

	/DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}

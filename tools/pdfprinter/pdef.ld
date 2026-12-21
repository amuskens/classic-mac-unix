/* One flat, position-independent code resource (build.sh): the jump
   table first, then code and constants. Nothing writable. */
ENTRY(pdef_start)
SECTIONS
{
	. = 0;
	.text : {
		*(.text.entry)
		*(.text .text.*)
		*(.rodata .rodata.*)
		. = ALIGN(2);
	}
	.data : { *(.data .data.* .bss .bss.* COMMON) }
	/DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}

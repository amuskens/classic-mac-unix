/* Flat, position-independent DRVR image: glue.S's header first. */
OUTPUT_FORMAT("elf32-m68k")
SECTIONS
{
	. = 0;
	.text : {
		*glue.o(.text)
		*(.text .text.*)
		*(.rodata .rodata.*)
	}
	/DISCARD/ : { *(.comment) *(.note*) *(.eh_frame) *(.data) *(.bss) }
}

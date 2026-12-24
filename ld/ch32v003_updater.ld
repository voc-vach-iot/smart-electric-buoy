/* Updater CH32V003: 0x0000-0x07FF (2 KB). Không .data/.bss (updater chỉ dùng stack), xem src/ch32v003_updater/updater.c */
ENTRY( updater_vectors )

MEMORY
{
	FLASH (rx) : ORIGIN = 0x00000000, LENGTH = 2K   /* = CH32_UPDATER_SIZE */
	RAM (xrw)  : ORIGIN = 0x20000000, LENGTH = 2K
}

SECTIONS
{
	.init :
	{
		KEEP(*(SORT_NONE(.init)))   /* updater_vectors: j reset, j update, magic, proto ở 0x00-0x0F */
		. = ALIGN(4);
	} >FLASH

	.text :
	{
		*(.text .text.*)
		*(.rodata .rodata.* .srodata .srodata.*)
		. = ALIGN(4);
	} >FLASH

	.data : { *(.data .data.* .sdata .sdata.*) } >RAM AT>FLASH
	.bss (NOLOAD) : { *(.bss .bss.* .sbss .sbss.* COMMON) } >RAM

	PROVIDE( _eusrstack = ORIGIN(RAM) + LENGTH(RAM) );

	/DISCARD/ : { *(.note .note.*) *(.eh_frame .eh_frame.*) *(.comment .comment.*) }
}

ASSERT( updater_vectors == 0, "updater_vectors phai o dia chi 0" )
ASSERT( SIZEOF(.data) == 0 && SIZEOF(.bss) == 0, "updater khong duoc co bien toan cuc (.data/.bss): startup khong khoi tao RAM" )

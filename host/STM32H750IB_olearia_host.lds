/* Olearia Host OS Linker Script (STM32H750IB, APP_TYPE=BOOT_SRAM).
 *
 * Partitions ITCM, DTCM, AXI SRAM, RAM_D2, and 64 MiB SDRAM cleanly between
 * the Host OS and dynamically loaded SD-card applets (.olr):
 *   0x00000000 - 0x0000FFFF ( 64 KB): Host ITCMRAM (.itcmram_text: 0-wait Audio ISR hot path)
 *   0x20000000 - 0x2001FFFF (128 KB): Host .data, .bss, 32B MPU stack guard, stack (_estack)
 *   0x24000000 - 0x2403FFFF (256 KB): Host OS .text, .rodata, .axisram_bss (SDMMC DMA safe)
 *   0x24040000 - 0x24077FFF (224 KB): Reserved for loaded .olr applet code (MPU RO when running)
 *   0x24078000 - 0x2407FFFF ( 32 KB): Reserved for Daisy Bootloader
 *   0x30000000 - 0x30007FFF ( 32 KB): Host DMA buffers (MPU Non-Cacheable + XN)
 *   0x30008000 - 0x30047FFF (256 KB): Reserved for loaded .olr applet .data + .bss (MPU XN)
 *   0x38000000 - 0x3800FFFF ( 64 KB): Host RAM_D3 (.heap)
 *   0x38800000 - 0x38800FFF (  4 KB): Non-cacheable BACKUP_SRAM (boot_info + CrashGuard)
 *   0xC0000000 - 0xC17FFFFF ( 24 MB): Living Tape (MPU RO during applet process())
 *   0xC1800000 - 0xC1FFFFFF (  8 MB): Host SDRAM Hot Bank (.olr cache + staging)
 *   0xC2000000 - 0xC3FFFFFF ( 32 MB): Per-Applet Scratch Arena (host->sdram_alloc)
 */

ENTRY(Reset_Handler)

MEMORY
{
	FLASH       (RX)  : ORIGIN = 0x08000000, LENGTH = 128K
	DTCMRAM     (RWX) : ORIGIN = 0x20000000, LENGTH = 128K
	SRAM        (RWX) : ORIGIN = 0x24000000, LENGTH = 256K
	APPLET_CODE (RWX) : ORIGIN = 0x24040000, LENGTH = 224K
	RAM_D2_DMA  (RWX) : ORIGIN = 0x30000000, LENGTH = 32K
	APPLET_DATA (RWX) : ORIGIN = 0x30008000, LENGTH = 256K
	RAM_D3      (RWX) : ORIGIN = 0x38000000, LENGTH = 64K
	BACKUP_SRAM (RWX) : ORIGIN = 0x38800000, LENGTH = 4K
	ITCMRAM     (RWX) : ORIGIN = 0x00000000, LENGTH = 64K
	SDRAM       (RWX) : ORIGIN = 0xc0000000, LENGTH = 64M
	QSPIFLASH   (RX)  : ORIGIN = 0x90040000, LENGTH = 7936K
}

_estack = 0x20020000;

SECTIONS
{
	.isr_vector :
	{
		. = ALIGN(4);
		KEEP(*(.isr_vector))
		. = ALIGN(4);
	} > SRAM

	.text :
	{
		. = ALIGN(4);
		_stext = .;

		*(.text)
		*(.text*)
		*(.rodata)
		*(.rodata*)
		*(.glue_7)
		*(.glue_7t)
		KEEP(*(.init))
		KEEP(*(.fini))
		. = ALIGN(4);
		_etext = .;

	} > SRAM

	.ARM.extab :
	{
		. = ALIGN(4);
		*(.ARM.extab)
		*(.gnu.linkonce.armextab.*)
		. = ALIGN(4);
	} > SRAM

	.exidx :
	{
		. = ALIGN(4);
		PROVIDE(__exidx_start = .);
		*(.ARM.exidx*)
		. = ALIGN(4);
		PROVIDE(__exidx_end = .);
	} > SRAM

	.ARM.attributes 0 : { *(.ARM.attributes) }

	.preinit_array :
	{
		PROVIDE_HIDDEN(__preinit_array_start = .);
		KEEP(*(.preinit_array*))
		PROVIDE_HIDDEN(__preinit_array_end = .);
	} > SRAM

	.init_array :
	{
		PROVIDE_HIDDEN(__init_array_start = .);
		KEEP(*(SORT(.init_array.*)))
		KEEP(*(.init_array*))
		PROVIDE_HIDDEN(__init_array_end = .);
	} > SRAM

	.fini_array :
	{
		PROVIDE_HIDDEN(__fini_array_start = .);
		KEEP(*(.fini_array*))
		KEEP(*(SORT(.fini_array.*)))
		PROVIDE_HIDDEN(__fini_array_end = .);
	} > SRAM

	.sram1_bss (NOLOAD) :
	{
		. = ALIGN(4);
		_ssram1_bss = .;

		PROVIDE(__sram1_bss_start__ = _ssram1_bss);
		*(.sram1_bss)
		*(.sram1_bss*)
		. = ALIGN(4);
		_esram1_bss = .;

		PROVIDE(__sram1_bss_end__ = _esram1_bss);
	} > RAM_D2_DMA

	.data :
	{
		. = ALIGN(4);
		_sdata = .;

		PROVIDE(__data_start__ = _sdata);
		*(.data)
		*(.data*)
		. = ALIGN(4);
		_edata = .;

		PROVIDE(__data_end__ = _edata);
	} > DTCMRAM AT > SRAM

	_sidata = LOADADDR(.data);

	/* 0-wait-state ITCMRAM hot path (copied by main() before StartAudio) */
	.itcmram_text :
	{
		. = ALIGN(4);
		_sitcm = .;
		*(.itcmram_text)
		*(.itcmram_text*)
		. = ALIGN(4);
		_eitcm = .;
	} > ITCMRAM AT > SRAM

	_siitcm = LOADADDR(.itcmram_text);

	/* Host AXI SRAM BSS (placed after loadable LMAs so NOLOAD doesn't inflate .bin!) */
	.axisram_bss (NOLOAD) :
	{
		. = ALIGN(32);
		_saxisram_bss = .;
		*(.axisram_bss)
		*(.axisram_bss*)
		. = ALIGN(32);
		_eaxisram_bss = .;
	} > SRAM

	.bss (NOLOAD) :
	{
		. = ALIGN(4);
		_sbss = .;

		PROVIDE(__bss_start__ = _sbss);
		*(.bss)
		*(.bss*)
		*(COMMON)
		. = ALIGN(4);
		_ebss = .;

		PROVIDE(__bss_end__ = _ebss);
	} > DTCMRAM

	.dtcmram_bss (NOLOAD) :
	{
		. = ALIGN(4);
		_sdtcmram_bss = .;

		PROVIDE(__dtcmram_bss_start__ = _sdtcmram_bss);
		*(.dtcmram_bss)
		*(.dtcmram_bss*)
		. = ALIGN(4);
		_edtcmram_bss = .;

		PROVIDE(__dtcmram_bss_end__ = _edtcmram_bss);
	} > DTCMRAM

	/* 32-byte aligned MPU NO_ACCESS guard between Host DTCM BSS and downward stack */
	.dtcm_stack_guard (NOLOAD) :
	{
		. = ALIGN(32);
		_dtcm_stack_guard = .;
		. += 32;
	} > DTCMRAM

	.sdram_bss (NOLOAD) :
	{
		. = ALIGN(32);
		_ssdram_bss = .;

		PROVIDE(__sdram_bss_start = _ssdram_bss);
		*(.sdram_bss)
		*(.sdram_bss*)
		. = ALIGN(32);
		_esdram_bss = .;

		PROVIDE(__sdram_bss_end = _esdram_bss);
	} > SDRAM

	.backup_sram (NOLOAD) :
	{
		. = ALIGN(4);
		_sbackup_sram = .;

		PROVIDE(__backup_sram_start = _sbackup_sram);
		*(.backup_sram)
		*(.backup_sram*)
		. = ALIGN(4);
		_ebackup_sram = .;

		PROVIDE(__backup_sram_end = _ebackup_sram);
	} > BACKUP_SRAM

	.qspiflash_text :
	{
		. = ALIGN(4);
		_sqspiflash_text = .;

		PROVIDE(__qspiflash_text_start = _sqspiflash_text);
		*(.qspiflash_text)
		*(.qspiflash_text*)
		. = ALIGN(4);
		_eqspiflash_text = .;

		PROVIDE(__qspiflash_text_end = _eqspiflash_text);
	} > QSPIFLASH

	.qspiflash_data :
	{
		. = ALIGN(4);
		_sqspiflash_data = .;

		PROVIDE(__qspiflash_data_start = _sqspiflash_data);
		*(.qspiflash_data)
		*(.qspiflash_data*)
		. = ALIGN(4);
		_eqspiflash_data = .;

		PROVIDE(__qspiflash_data_end = _eqspiflash_data);
	} > QSPIFLASH

	.qspiflash_bss (NOLOAD) :
	{
		. = ALIGN(4);
		_sqspiflash_bss = .;

		PROVIDE(__qspiflash_bss_start = _sqspiflash_bss);
		*(.qspiflash_bss)
		*(.qspiflash_bss*)
		. = ALIGN(4);
		_eqspiflash_bss = .;

		PROVIDE(__qspiflash_bss_end = _eqspiflash_bss);
	} > QSPIFLASH

	/* Keep tiny heap in RAM_D3 (leaving APPLET_DATA in RAM_D2 100% isolated) */
	.heap (NOLOAD) :
	{
		. = ALIGN(4);
		PROVIDE(__heap_start__ = .);
		PROVIDE(__heap_start = .);
		KEEP(*(.heap))
		. = ALIGN(4);
		PROVIDE(__heap_end = .);
		PROVIDE(__heap_end__ = .);
	} > RAM_D3

	PROVIDE(end = .);

	.reserved_for_stack (NOLOAD) :
	{
		. = ALIGN(4);
		PROVIDE(__reserved_for_stack_start__ = .);
		KEEP(*(.reserved_for_stack))
		. = ALIGN(4);
		PROVIDE(__reserved_for_stack_end__ = .);
	} > DTCMRAM

    DISCARD :
    {
        libc.a ( * )
        libm.a ( * )
        libgcc.a ( * )
    }
}

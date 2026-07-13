
INCLUDE section_ccm.ld

/* Reserve stack space in CCM */
.stack(NOLOAD) :
{
  . = ALIGN(4);
  /* lowest address the main stack may reach before trampling CCM data:
     used by the crash diagnostic to paint/scan the stack region */
  _stack_paint_start = .;
  . = . + MAIN_STACK_SIZE;
  . = ALIGN(4);
} > CCM

.sdram(NOLOAD) :
{
  . = ALIGN(4);
  *(.sdram)
  *(.sdram*)
  *(.sdram_rodata)
  *(.sdram_rodata*)

  . = ALIGN(4);
  _esdram = .;

  /* Reserve heap space in RAM */
  . = . + MIN_HEAP_SIZE;
  . = ALIGN(4);
} > SDRAM

PROVIDE(_heap_start = _esdram);

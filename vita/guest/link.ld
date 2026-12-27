ENTRY(entry)
SECTIONS {
  . = 0x10000;
  .text : { *(.entry) *(.text*) *(.rodata*) . = ALIGN(4); }
  /DISCARD/ : { *(.ARM.exidx*) *(.comment) *(.note*) }
}

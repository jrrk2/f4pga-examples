SECTIONS {
  . = 0;
  .text : {
    *(.start*)
    *(.text*)
    *(.rodata*)
  }
}

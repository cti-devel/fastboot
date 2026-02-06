ENTRY(_start)

PHDRS
{
  text PT_LOAD FLAGS(5);  /* RX */
  data PT_LOAD FLAGS(6);  /* RW */
  bss  PT_LOAD FLAGS(6);  /* RW */
}

SECTIONS
{
  . = 0x500;
  __bss_start__ = .;
  .bss : { *(.bss); } :bss
  __bss_end__ = .;

  . = 0x1000;
  .text : { *(.text); } :text
  .data : { *(.data); } :data

  /DISCARD/ : { *(.note.*); }
}

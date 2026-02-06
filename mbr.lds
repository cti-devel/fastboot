ENTRY(_start)

SECTIONS
{
  . = 0x0600;

  /DISCARD/ : { *(.note.*); }
}

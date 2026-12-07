/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 Adam Polkosnik */
/*
 * Layout of an AmigaOS 4 Kickstart module (as the Mac Mini G4's own kernel
 * modules use): code at 0 with read-only data right after it in one R+X
 * segment, then the data 64 KB above the end of that, in a second R+W
 * segment. Used with -n (no file page alignment) and -q (relocations kept).
 */
OUTPUT_FORMAT("elf32-amigaos")
OUTPUT_ARCH(powerpc)
ENTRY(_start)
PHDRS
{
  text PT_LOAD FLAGS(5);
  data PT_LOAD FLAGS(6);
}
SECTIONS
{
  .text 0 : { *(.text .text.* .gnu.linkonce.t.*) } :text
  .rodata : { *(.rodata .rodata.* .gnu.linkonce.r.*) } :text
  .sdata2 : { *(.sdata2 .sdata2.* .gnu.linkonce.s2.*) } :text
  .sbss2  : { *(.sbss2 .sbss2.* .gnu.linkonce.sb2.*) } :text
  . = . + 0x10000;
  .data   : { *(.data .data.* .gnu.linkonce.d.*) } :data
  .sdata  : { *(.sdata .sdata.* .gnu.linkonce.s.*) } :data
  .sbss   : { *(.sbss .sbss.* .gnu.linkonce.sb.*) *(.scommon) } :data
  .bss    : { *(.bss .bss.* .gnu.linkonce.b.*) *(COMMON) } :data
  /DISCARD/ : { *(.comment) *(.note.GNU-stack) *(.eh_frame) *(.gnu.attributes) }
}

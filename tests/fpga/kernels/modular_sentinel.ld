OUTPUT_ARCH(riscv)
ENTRY(modular_sentinel)
PHDRS { text PT_LOAD FLAGS(5); }
SECTIONS
{
    . = 0;
    .text : { *(.text.modular_sentinel) *(.text .text.*) } :text
    .symtab 0 : { *(.symtab) } :NONE
    .shstrtab 0 : { *(.shstrtab) } :NONE
    .strtab 0 : { *(.strtab) } :NONE
    /DISCARD/ : { *(.comment) *(.note*) *(.riscv.attributes) *(.llvm_addrsig) }
    ASSERT(ADDR(.text) == 0, "sentinel must start at PC zero")
    ASSERT(modular_sentinel == 0, "sentinel entry must be zero")
    ASSERT(SIZEOF(.text) > 0, "empty sentinel")
    ASSERT(SIZEOF(.text) <= 1024, "sentinel exceeds 256 words")
    ASSERT((SIZEOF(.text) % 4) == 0, "sentinel is not word aligned")
}
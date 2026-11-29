@ MT6261 Doom entry: PSRAM stack, jump to the Thumb main().
	.arch armv5te
	.syntax unified
	.section .text._start, "ax", %progbits
	.code 32

	.global _start
	.type _start, %function
_start:
	ldr	sp, =0x10400000
	ldr	r0, =main
	blx	r0
1:	b	1b

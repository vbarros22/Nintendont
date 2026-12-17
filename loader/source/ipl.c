#include <gccore.h>
#include <string.h>
#include <stdlib.h>
#include "ipl.h"

// bootrom descrambler reversed by segher
// Copyright 2008 Segher Boessenkool <segher@kernel.crashing.org>
void Descrambler(unsigned char* data, unsigned int size)
{
	unsigned char acc = 0;
	unsigned char nacc = 0;

	unsigned short t = 0x2953;
	unsigned short u = 0xd9c2;
	unsigned short v = 0x3ff1;

	unsigned char x = 1;
	unsigned int it;
	for (it = 0; it < size; )
	{
		int t0 = t & 1;
		int t1 = (t >> 1) & 1;
		int u0 = u & 1;
		int u1 = (u >> 1) & 1;
		int v0 = v & 1;

		x ^= t1 ^ v0;
		x ^= (u0 | u1);
		x ^= (t0 ^ u1 ^ v0) & (t0 ^ u0);

		if (t0 == u0)
		{
			v >>= 1;
			if (v0)
				v ^= 0xb3d0;
		}

		if (t0 == 0)
		{
			u >>= 1;
			if (u0)
				u ^= 0xfb10;
		}

		t >>= 1;
		if (t0)
			t ^= 0xa740;

		nacc++;
		acc = 2*acc + x;
		if (nacc == 8)
		{
			data[it++] ^= acc;
			nacc = 0;
		}
	}
}

#define IPL_ROM_FONT_SJIS 0x1AFF00

#define DECRYPT_START 0x100
#define CODE_START 0x820

/*
 * PAL IPL on Wii U
 * ----------------
 * At boot the IPL calls __VIInit(VI_TVMODE_PAL_INT) ("li r3,4" right before
 * the call). __VIInit resets the VI and programs it from scratch, which a
 * real GameCube needs at power-on. On Wii U this direct PAL init corrupts
 * the picture. Passing NTSC instead (creedof69's 1.0 fix) shows a good
 * picture, but leaves the Wii U's video hardware in a bad state after the
 * session: later NTSC titles, and even the Homebrew Channel, stay black
 * until the console is powered off.
 *
 * Nintendont already configures the VI and the OS TV-mode global
 * (0x800000CC) for the game's region before jumping to the IPL, just as it
 * does for games. So on Wii U we skip that __VIInit call: the IPL's own
 * VIInit() then finds the VI already enabled and only reconfigures it, the
 * way games do (PAL games without the IPL work fine on Wii U).
 *
 *   PAL 1.0: "bl __VIInit" at 0x81300524
 *   PAL 1.2: "bl __VIInit" at 0x81300614
 *
 * The call is only patched after checking that it really is a "bl" to
 * __VIInit, so an unknown dump is never modified.
 */
#define IPL_RAM_BASE      0x81300000
#define IPL_RAM_END       (IPL_RAM_BASE + IPL_ROM_FONT_SJIS - CODE_START)
#define IPL_BUF_OFS(addr) ((addr) - IPL_RAM_BASE + CODE_START)

#define PAL10_TVMODE_ADDR 0x81300520
#define PAL12_TVMODE_ADDR 0x81300610
#define LI_R3_4           0x38600004
#define PPC_NOP           0x60000000

// 0x10 bytes into __VIInit: "srwi r31,r3,2" (tv format = mode >> 2)
#define VIINIT_SRWI_OFS   0x10
#define SRWI_R31_R3_2     0x547FF0BE

// Read one 32-bit word of IPL code from the still-scrambled file buffer.
// The descrambler is a position-dependent XOR stream that starts at
// DECRYPT_START, so we decode a temporary copy up to the word we need.
static u32 ipl_peek(const unsigned char *buf, u32 addr)
{
	u32 len = IPL_BUF_OFS(addr) + 4 - DECRYPT_START;
	unsigned char *tmp = malloc(len);
	u32 val = 0;
	if (!tmp)
		return 0;
	memcpy(tmp, buf + DECRYPT_START, len);
	Descrambler(tmp, len);
	memcpy(&val, tmp + len - 4, 4);
	free(tmp);
	return val;
}

int ipl_get_pal_rev(const unsigned char *buf)
{
	// Same check order as Better-Nintendont: 1.2 first, then 1.0.
	if (ipl_peek(buf, PAL12_TVMODE_ADDR) == LI_R3_4)
		return IPL_PAL_REV_12;
	if (ipl_peek(buf, PAL10_TVMODE_ADDR) == LI_R3_4)
		return IPL_PAL_REV_10;
	return IPL_PAL_REV_UNKNOWN;
}

static bool is_bl_to_viinit(u32 addr)
{
	u32 ins = *(vu32*)addr;
	s32 off;
	u32 target;

	if ((ins & 0xFC000003) != 0x48000001) // bl
		return false;
	off = ins & 0x03FFFFFC;
	if (off & 0x02000000)
		off -= 0x04000000;
	target = addr + off;
	if (target < IPL_RAM_BASE || target + VIINIT_SRWI_OFS + 4 > IPL_RAM_END)
		return false;
	return *(vu32*)(target + VIINIT_SRWI_OFS) == SRWI_R31_R3_2;
}

// Swiss "accept any region": make a "li r3,<n>" return 1 instead.
static void patch_li_r3_1(u32 addr)
{
	if ((*(vu32*)addr & 0xFFFF0000) == 0x38600000)
		*(vu32*)addr = 0x38600001;
}

void load_ipl(unsigned char *buf, bool wiiu_pal_fix)
{
	Descrambler(buf + DECRYPT_START, IPL_ROM_FONT_SJIS - DECRYPT_START);
	memcpy((void*)0x81300000, buf + CODE_START, IPL_ROM_FONT_SJIS - CODE_START);

	if (wiiu_pal_fix)
	{
		u32 tvmode = 0;
		if (*(vu32*)PAL12_TVMODE_ADDR == LI_R3_4)
			tvmode = PAL12_TVMODE_ADDR;
		else if (*(vu32*)PAL10_TVMODE_ADDR == LI_R3_4)
			tvmode = PAL10_TVMODE_ADDR;

		// Skip __VIInit: Nintendont has already set up the VI.
		if (tvmode && is_bl_to_viinit(tvmode + 4))
		{
			*(vu32*)(tvmode + 4) = PPC_NOP;

			// Without __VIInit the IPL no longer detects its own region
			// and rejects PAL discs, so accept any region code (Swiss).
			if (tvmode == PAL12_TVMODE_ADDR)
			{
				patch_li_r3_1(0x81300880);
				patch_li_r3_1(0x813008A4);
			}
			else
			{
				patch_li_r3_1(0x8130077C);
				patch_li_r3_1(0x813007A0);
			}
		}
	}

	DCFlushRange((void*)0x81300000, IPL_ROM_FONT_SJIS - CODE_START);
}

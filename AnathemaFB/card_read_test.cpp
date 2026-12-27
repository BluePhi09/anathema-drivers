// host test of card_read.h: every place and length copies exactly that, nothing beside it, and the vector registers stay
#include "card_read.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s (from %zu, to %zu, %zu bytes)\n", __LINE__, #x, f, t, n); exit(1); } } while (0)

int main()
{
	alignas(4096) static uint8_t card[12288], ram[12288], want[12288];
	for (size_t i = 0; i < sizeof(card); i++) card[i] = (uint8_t)(i * 7 + i / 256);
	for (size_t f = 0; f < 80; f += 4) for (size_t t = 0; t < 20; t += 4) for (size_t n = 0; n < 8300; n += n < 200 ? 4 : 508) {
		memset(ram, 0xa5, sizeof(ram)); memset(want, 0xa5, sizeof(want));
		memcpy(want + 64 + t, card + f, n);
		cardRead(ram + 64 + t, card + f, n);
		CHECK(!memcmp(ram, want, sizeof(ram)));
	}
	size_t f = 0, t = 0, n = 208;
	uint8_t in[64], out[64];
	for (int i = 0; i < 64; i++) in[i] = (uint8_t)(200 - i);
	uint8_t *to = ram; const uint8_t *from = card;
	__asm__ volatile("movdqu (%0), %%xmm0; movdqu 16(%0), %%xmm1; movdqu 32(%0), %%xmm2; movdqu 48(%0), %%xmm3" :: "r"(in) : "xmm0", "xmm1", "xmm2", "xmm3");
	cardStream(to, from, n);
	__asm__ volatile("movdqu %%xmm0, (%0); movdqu %%xmm1, 16(%0); movdqu %%xmm2, 32(%0); movdqu %%xmm3, 48(%0)" :: "r"(out) : "memory");
	CHECK(!memcmp(in, out, 64));
	CHECK(!memcmp(ram, card, n));
	printf("card read: ok\n");
}

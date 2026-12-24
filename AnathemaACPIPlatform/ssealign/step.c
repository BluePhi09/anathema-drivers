#include "ssealign.h"

enum { MX_FLAGS = 0x3f, MX_MASKS = 0x1f80, MX_UM = 1 << 11 };
enum { FL_CF = 1, FL_PF = 4, FL_AF = 16, FL_ZF = 64, FL_SF = 128, FL_OF = 2048, FL_RF = 1 << 16 };

int sa_step(struct sa_regs *r, unsigned features)
{
	uint8_t code[15] = {0}, m[16], d[16];
	unsigned n = sizeof code;
	struct sa_insn in;

	/* one private copy of the code: what is decoded is what is carried out, whatever other threads do to it meanwhile */
	if (sa_copyin(r->rip, code, n)) {
		n = 4096 - (r->rip & 4095);     /* the next page may not be there: the instruction can end before it */
		if (n >= sizeof code || sa_copyin(r->rip, code, n)) return 0;
	}
	if (sa_decode(code, n, r, features, &in) || !(in.ea & 15) || !sa_wanted(r, &in)) return 0;

	if (in.kind == SA_STORE) {
		sa_xmm_read(d, in.reg);
		if (sa_copyout(d, in.ea, 16)) return 0;
	} else {
		if (sa_copyin(in.ea, m, 16)) return 0;
		if (in.kind == SA_LOAD) {
			sa_xmm_write(m, in.reg);
		} else {
			uint32_t mx = sa_mxcsr_read(), now;
			/* masked, so that the stub can't raise #XM in the kernel. an exception the program wants to see is
			 * left to it (as the fault it is today); underflow is raised differently when unmasked */
			if ((in.flags & SA_FP) && !(mx & MX_UM)) return 0;
			now = (mx | MX_MASKS) & ~(uint32_t)MX_FLAGS;
			sa_xmm_read(d, in.reg);
			uint64_t fl = sa_run(in.stub, d, m, &now);
			now &= MX_FLAGS;
			if (now & ~(mx >> 7)) return 0;
			if (now & ~mx) sa_mxcsr_write(mx | now);
			if (in.flags & SA_FL) {
				uint64_t all = FL_CF | FL_PF | FL_AF | FL_ZF | FL_SF | FL_OF;
				r->rflags = (r->rflags & ~all) | (fl & all);
			} else sa_xmm_write(d, in.reg);
		}
	}
	r->rip += in.len;
	r->rflags &= ~(uint64_t)FL_RF;  /* set in a fault's frame, cleared once the instruction is through */
	return 1;
}

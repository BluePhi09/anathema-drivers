// SPDX-License-Identifier: MIT
// AnathemaMSK's own ring code with ring indices no chip should write: it must come back, and touch nothing for them.
#include "../../AnathemaMSK/msk.cpp"
#include "check.h"
static struct sk_softc c; static struct sk_if_softc s; static int done;
static void txdone(void *) { done++; }
int main() {
	s.sk_softc = &c; s.sk_txdone = txdone; alarm(5);
	s.sk_cdata.sk_tx_prod = 5;
	for (unsigned v : {256u, 1024u, 0xfffu, 6u}) { msk_txeof(&s, v); CHECK(s.sk_cdata.sk_tx_cons == 0 && !done); }
	CHECK(c.sk_wrong == 4);
	msk_txeof(&s, 5); CHECK(s.sk_cdata.sk_tx_cons == 5 && done == 1);
	s.sk_cdata.sk_tx_cons = 250; s.sk_cdata.sk_tx_prod = 4; msk_txeof(&s, 4); CHECK(s.sk_cdata.sk_tx_cons == 4 && done == 2);
	return result();
}

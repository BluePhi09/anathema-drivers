/* on_model_qemu.c: starts QEMU for on_model.c, its test socket on two pipes. SPDX-License-Identifier: BSD-3-Clause */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/prctl.h>
#include <unistd.h>
int bridge_start(int *in, int *out)
{
	int a[2], b[2]; char mem[600], dev[600];
	setlinebuf(stdout);
	if (pipe(a) || pipe(b)) abort();
	if (!fork()) {
		prctl(PR_SET_PDEATHSIG, SIGKILL);
		dup2(a[0], 0); dup2(b[1], 1); close(a[1]); close(b[0]);
		snprintf(mem, sizeof mem, "memory-backend-file,id=m,size=256M,share=on,mem-path=%s", getenv("RAM"));
		snprintf(dev, sizeof dev, "%s,netdev=w,addr=05.0", getenv("DEV") ? getenv("DEV") : "rtl8723be,debug=on");
		execl(getenv("QEMU_TEST"), "qemu", "-L", "/usr/share/qemu", "-M", "q35,accel=qtest,memory-backend=m", "-m", "256", "-object", mem, "-display", "none", "-nic", "none",
		    "-qtest", "stdio", "-qtest-log", "none", "-netdev", "user,id=w,net=10.0.9.0/24", "-device", dev, NULL);
		_exit(127);
	}
	close(a[0]); close(b[1]); *in = a[1]; *out = b[0];
	return 0;
}

// SPDX-License-Identifier: MIT
/* The whole PC stands still for a while (a paused VM): the clock goes on, nobody takes what the card says. Here whoever waits is kept from
 * waking by the lock that he needs for it. Behind rtw89_sta.c, with the card started */
int pthread_join(unsigned long, void **);
extern u64 (*host_clock)(void);
/* So much time goes by with the lock held. A clock of the test's own (test_pci.c: the card's turns) stands still meanwhile, but this is about
 * the PC's, which goes on: put forward by as much */
static void stand_for(unsigned us)
{
	usleep(us);
	if (host_clock) rtw_os_delay_us(us);
}
static struct completion stand_answer;
static bool stand_answers;
static void *stands(void *a)
{
	usleep(50000);
	rtw_os_lock(); stand_for(1000000); stand_for(500000); rtw_os_unlock();
	if (stand_answers) { usleep(100000); rtw_os_lock(); complete(&stand_answer); rtw_os_unlock(); }
	return a;
}
/* SILENCE: commands go out and none is answered yet; ANSWER: they are. AFTER: so many seconds of silence are enough, also for a firmware that
 * once seemed to take nine (the stand) */
static void test_stand(void (*silence)(void), void (*answer)(void), int after)
{
	unsigned long t; void *r; u64 t0, took;
	for (int k = 0; k < 2; k++) {				/* the answer comes after the stand; it doesn't come at all */
		stand_answers = !k; init_completion(&stand_answer);
		OK(!pthread_create(&t, NULL, stands, NULL));
		rtw_os_lock(); t0 = rtw_os_now_ns();
		unsigned long left = wait_for_completion_timeout(&stand_answer, 300);
		took = (rtw_os_now_ns() - t0) / NSEC_PER_MSEC;
		rtw_os_unlock(); pthread_join(t, &r);
		OK(k ? !left && took < 3000 : left > 0);
	}
	rtw_os_lock(); t0 = rtw_os_now_ns(); OK(!wait_for_completion_timeout(&stand_answer, 1000)); took = (rtw_os_now_ns() - t0) / NSEC_PER_MSEC; rtw_os_unlock();
	OK(took < 1700);						/* without a stand nobody waits twice */
	/* all of it under the lock: nobody else runs, or the driver's own commands every two seconds would be answered meanwhile */
	ENTER();
	OK(!silent_twice()); silence(); OK(!silent_twice());
	for (int i = 0; i < 90; i++) stand_for(100000);
	OK(rtw_firmware_silent(S.hw)); OK(!silent_twice());	/* by the clock it is; a healthy card is not given up for the stand */
	answer(); stand_for(600000); OK(!silent_twice());
	silence(); OK(!silent_twice());
	for (int i = 0; i < 10 * after; i++) stand_for(100000);
	OK(!silent_twice()); stand_for(600000); OK(silent_twice());	/* one that is silent indeed is still found */
	answer(); OK(!silent_twice());
	LEAVE();
}

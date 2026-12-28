/* SPDX-License-Identifier: MIT */
/* Self-test of the Linux API as amdgpu uses it, on the layer: memory, pages, DMA, locks, waits, completions,
 * work queues, kthreads, timers, time, RCU, IDR/XArray, firmware, and a PCI probe. Built like driver code
 * (LINUXKPI_VERSION set). The PCI part needs a device: on the host xb_host.c's fake function (vendor 0x1af4),
 * in the kext none (radeon=selftest runs without probing). */
#include <linux/types.h>
#include <linux/slab.h>
#include <linux/mm.h>
#include <linux/gfp.h>
#include <linux/vmalloc.h>
#include <linux/dma-mapping.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/rwsem.h>
#include <linux/wait.h>
#include <linux/completion.h>
#include <linux/workqueue.h>
#include <linux/kthread.h>
#include <linux/timer.h>
#include <linux/delay.h>
#include <linux/jiffies.h>
#include <linux/rcupdate.h>
#include <linux/idr.h>
#include <linux/xarray.h>
#include <linux/firmware.h>
#include <linux/pci.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include "selftest.h"
#include "../lkpi/xkpi_buffer.h"

u_long xkpi_pages_live(void);	/* lkpi/lx_page.c */

static void
test_memory(void)
{
	struct kmem_cache *c;
	struct page *p;
	char *a, *b;
	void *v;
	int i;

	a = kmalloc(100, GFP_KERNEL);
	ST(a != NULL);
	b = kzalloc(5000, GFP_KERNEL);
	ST(b != NULL && b[4999] == 0 && ((uintptr_t)b & (PAGE_SIZE - 1)) == 0);
	a = krealloc(a, 300, GFP_KERNEL);
	ST(a != NULL);
	kfree(a);
	kfree(b);
	kfree(NULL);
	v = kvmalloc(1 << 20, GFP_KERNEL | __GFP_ZERO);
	ST(v != NULL && ((char *)v)[(1 << 20) - 1] == 0);
	kvfree(v);

	c = kmem_cache_create("st", 72, 0, SLAB_HWCACHE_ALIGN, NULL);
	ST(c != NULL);
	a = kmem_cache_zalloc(c, GFP_KERNEL);
	ST(a != NULL && ((uintptr_t)a & 63) == 0 && a[71] == 0);
	kmem_cache_free(c, a);
	kmem_cache_destroy(c);

	/* an order-2 allocation: page + i are the following pages, page_address/page_to_phys agree */
	p = alloc_pages(GFP_KERNEL | __GFP_ZERO, 2);
	ST(p != NULL);
	if (p != NULL) {
		for (i = 0; i < 4; i++) {
			ST(page_to_phys(p + i) == page_to_phys(p) + i * PAGE_SIZE);
			ST(page_address(p + i) == (char *)page_address(p) + i * PAGE_SIZE);
		}
		ST(virt_to_page(page_address(p + 3)) == p + 3);
		ST(((char *)page_address(p))[4 * PAGE_SIZE - 1] == 0);
		{
			struct page *pages[4] = { p, p + 1, p + 2, p + 3 };

			v = vmap(pages, 4, 0, PAGE_KERNEL);
			ST(v != NULL);
			if (v != NULL) {
				((char *)v)[PAGE_SIZE + 5] = 0x5a;
				ST(((char *)page_address(p + 1))[5] == 0x5a);
				vunmap(v);
			}
		}
		__free_pages(p, 2);
	}

	/* many single pages: each is found by its address, and none after it was freed */
	{
		enum { MANY = 20000 };
		struct page **many = kvmalloc(MANY * sizeof(*many), GFP_KERNEL | __GFP_ZERO);
		int wrong = 0, n = 0;
		vm_paddr_t pa = 0;

		ST(many != NULL);
		while (many != NULL && n < MANY && (many[n] = alloc_pages(GFP_KERNEL, 0)) != NULL)
			n++;
		ST(n == MANY);
		for (i = 0; i < n; i++)
			wrong += virt_to_page(page_address(many[i])) != many[i];
		ST(wrong == 0);
		if (n == MANY)
			pa = page_to_phys(many[0]);
		for (i = 0; i < n; i++)
			__free_pages(many[i], 0);

		/* a frame that had a page made on demand gives the same one again after it was ours for a while; the frame of the
		 * last page freed usually comes back, and if none does there is nothing to see */
		if (n == MANY) {
			struct page *made = PHYS_TO_VM_PAGE(pa), *mine = NULL;

			ST(made != NULL && page_to_phys(made) == pa && PHYS_TO_VM_PAGE(pa) == made);
			for (n = 0; n < MANY && (many[n] = alloc_pages(GFP_KERNEL, 0)) != NULL; n++)
				if (page_to_phys(many[n]) == pa)
					mine = many[n];
			printf("xkpi: the frame with a page made on demand %s\n", mine != NULL ? "came back" : "did not come back");
			if (mine != NULL)
				ST(PHYS_TO_VM_PAGE(pa) == mine);
			while (n > 0)
				__free_pages(many[--n], 0);
			ST(PHYS_TO_VM_PAGE(pa) == made);
		}
		kvfree(many);
	}

	/* a buffer in one piece, as TTM gets it: the whole of it goes back by its first page */
	{
		struct page *pages[8];
		u_long live = xkpi_pages_live();
		size_t have = 0;

		ST(xkpi_buffer_alloc(8, pages) != NULL && xkpi_pages_live() == live + 8);
		ST(xkpi_buffer_handle(pages[0], &have) != NULL && have == 8 && xkpi_buffer_handle(pages[1], &have) == NULL);
		xkpi_buffer_free(pages[0]);
		ST(xkpi_pages_live() == live);
		/* so many pages that their list is longer than malloc's largest block. Refused, not a write to address 0 */
		have = (64 << 20) / sizeof(struct vm_page) + 1;
		printf("xkpi: a buffer of %zu MiB\n", have >> 8);
		ST(xkpi_buffer_alloc(have, pages) == NULL && xkpi_pages_live() == live);
	}
}

/* ---- locks, waits, completions ---- */

static DEFINE_MUTEX(st_mutex);
static DEFINE_SPINLOCK(st_lock);
static DECLARE_RWSEM(st_rwsem);
static DECLARE_WAIT_QUEUE_HEAD(st_wq);
static int st_cond;
static long st_sum, st_sum2;

static int
adder(void *arg)
{
	int i;

	for (i = 0; i < 5000; i++) {
		mutex_lock(&st_mutex);
		st_sum++;
		mutex_unlock(&st_mutex);
		spin_lock(&st_lock);
		st_sum2++;
		spin_unlock(&st_lock);
	}
	complete((struct completion *)arg);
	while (!kthread_should_stop())
		msleep(1);
	return (42);
}

static void
test_sync(void)
{
	struct completion done[3];
	struct task_struct *t[3];
	unsigned long j0;
	long r;
	int i;

	st_sum = st_sum2 = 0;
	for (i = 0; i < 3; i++) {
		init_completion(&done[i]);
		t[i] = kthread_run(adder, &done[i], "stadder%d", i);
		ST(!IS_ERR(t[i]));
	}
	for (i = 0; i < 3; i++)
		ST(wait_for_completion_timeout(&done[i], msecs_to_jiffies(5000)) > 0);
	for (i = 0; i < 3; i++)
		ST(kthread_stop(t[i]) == 42);
	ST(st_sum == 3 * 5000 && st_sum2 == 3 * 5000);

	down_read(&st_rwsem);
	ST(down_read_trylock(&st_rwsem));
	ST(!down_write_trylock(&st_rwsem));
	up_read(&st_rwsem);
	up_read(&st_rwsem);
	down_write(&st_rwsem);
	up_write(&st_rwsem);

	/* wait_event with timeout: nothing wakes it */
	j0 = jiffies;
	r = wait_event_timeout(st_wq, st_cond != 0, msecs_to_jiffies(50));
	ST(r == 0);
	ST(time_after_eq(jiffies, j0 + msecs_to_jiffies(50)));
	j0 = jiffies;
	msleep(20);
	ST(jiffies - j0 >= msecs_to_jiffies(20));
	udelay(100);
}

/* ---- work, timers, RCU ---- */

static struct work_struct st_work;
static struct delayed_work st_dwork;
static struct timer_list st_timer;
static int work_runs, dwork_runs, timer_runs, rcu_runs;
static struct rcu_head st_rcu;

static void wfn(struct work_struct *w) { work_runs++; wake_up(&st_wq); }
static void dwfn(struct work_struct *w) { dwork_runs++; }
static void tfn(struct timer_list *t) { timer_runs++; }
static void rfn(struct rcu_head *h) { rcu_runs++; }

static void
test_work(void)
{
	struct workqueue_struct *wq;
	unsigned long t0;

	INIT_WORK(&st_work, wfn);
	INIT_DELAYED_WORK(&st_dwork, dwfn);
	work_runs = dwork_runs = timer_runs = rcu_runs = 0;

	ST(schedule_work(&st_work));
	flush_work(&st_work);
	ST(work_runs == 1);

	wq = alloc_ordered_workqueue("st", 0);
	ST(wq != NULL);
	queue_work(wq, &st_work);
	flush_workqueue(wq);
	ST(work_runs == 2);
	destroy_workqueue(wq);

	/* runs after its delay, not before; flush_delayed_work would run it at once (Linux semantics) */
	t0 = jiffies;
	schedule_delayed_work(&st_dwork, msecs_to_jiffies(40));
	ST(delayed_work_pending(&st_dwork));
	msleep(15);
	ST(dwork_runs == 0);
	msleep(80);
	ST(dwork_runs == 1);
	ST(!delayed_work_pending(&st_dwork));
	schedule_delayed_work(&st_dwork, msecs_to_jiffies(1000));
	ST(cancel_delayed_work_sync(&st_dwork));
	ST(dwork_runs == 1);

	timer_setup(&st_timer, tfn, 0);
	mod_timer(&st_timer, jiffies + msecs_to_jiffies(20));
	msleep(60);
	ST(timer_runs == 1);
	mod_timer(&st_timer, jiffies + msecs_to_jiffies(500));
	ST(timer_delete_sync(&st_timer) == 1);
	ST(timer_runs == 1);

	rcu_read_lock();
	rcu_read_lock();
	rcu_read_unlock();
	rcu_read_unlock();
	synchronize_rcu();
	call_rcu(&st_rcu, rfn);
	rcu_barrier();
	ST(rcu_runs == 1);
}

static struct xarray xa;

static void
test_maps(void)
{
	struct idr idr;
	u32 id = 0;
	int a, b;

	idr_init(&idr);
	a = idr_alloc(&idr, &a, 1, 0, GFP_KERNEL);
	b = idr_alloc(&idr, &b, 1, 0, GFP_KERNEL);
	ST(a == 1 && b == 2);
	ST(idr_find(&idr, 2) == &b);
	idr_remove(&idr, 1);
	ST(idr_find(&idr, 1) == NULL);
	idr_destroy(&idr);

	xa_init_flags(&xa, XA_FLAGS_ALLOC);
	ST(xa_alloc(&xa, &id, &a, xa_limit_32b, GFP_KERNEL) == 0);
	ST(xa_load(&xa, id) == &a);
	xa_erase(&xa, id);
	ST(xa_load(&xa, id) == NULL);
	xa_destroy(&xa);
}

/* ---- PCI: a driver for the host's fake function ---- */

static int probed, irqs;
static void __iomem *st_mmio;

static irqreturn_t
st_irq(int irq, void *arg)
{
	irqs++;
	return (IRQ_HANDLED);
}

static int
st_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
	const struct firmware *fw;
	u32 v = 0;

	probed++;
	ST(pci_enable_device(pdev) == 0);
	pci_set_master(pdev);
	pci_read_config_dword(pdev, 0, &v);
	ST(v == 0x10421af4);
	ST(pdev->vendor == 0x1af4 && pdev->device == 0x1042);
	ST(pci_resource_len(pdev, 0) == (1 << 20));
	st_mmio = ioremap(pci_resource_start(pdev, 0), pci_resource_len(pdev, 0));
	ST(st_mmio != NULL);
	if (st_mmio != NULL) {
		writel(0xabcd1234, (char __iomem *)st_mmio + 16);
		ST(readl((char __iomem *)st_mmio + 16) == 0xabcd1234);
	}
	ST(pci_alloc_irq_vectors(pdev, 1, 1, PCI_IRQ_MSI | PCI_IRQ_INTX) == 1);
	ST(request_irq(pci_irq_vector(pdev, 0), st_irq, IRQF_SHARED, "st", pdev) == 0);
	ST(request_firmware(&fw, "amdgpu/xkpi_selftest.bin", &pdev->dev) == 0);
	if (fw != NULL) {
		ST(fw->size == 7 && memcmp(fw->data, "xkpi-st", 7) == 0);
		release_firmware(fw);
	}
	ST(request_firmware(&fw, "amdgpu/missing.bin", &pdev->dev) == -ENOENT);
	ST(request_firmware(&fw, "amdgpu/dcn_3_5_dmcub.bin", &pdev->dev) == -ENOENT);	/* present, refused */
	return (0);
}

static void
st_remove(struct pci_dev *pdev)
{
	free_irq(pci_irq_vector(pdev, 0), pdev);
	if (st_mmio != NULL)
		iounmap(st_mmio);
}

static const struct pci_device_id st_ids[] = {
	{ PCI_DEVICE(0x1af4, 0x1042) },
	{ 0 }
};

static struct pci_driver st_driver = {
	.name = "xkpi-selftest",
	.id_table = st_ids,
	.probe = st_probe,
	.remove = st_remove,
};

int xkpi_pci_attach(void *xb);
void xkpi_pci_detach(void);

int
xkpi_selftest_linux_pci(void *fake_device)
{
	st_fail = st_ok = 0;
	ST(pci_register_driver(&st_driver) == 0);
	ST(xkpi_pci_attach(fake_device) == 0);
	ST(probed == 1);
	xkpi_pci_detach();
	pci_unregister_driver(&st_driver);
	printf("selftest linux pci: %d ok, %d failed\n", st_ok, st_fail);
	return (st_fail);
}

int
xkpi_selftest_linux(void)
{
	st_fail = st_ok = 0;
	test_memory();
	test_sync();
	test_work();
	test_maps();
	printf("selftest linux: %d ok, %d failed\n", st_ok, st_fail);
	return (st_fail);
}

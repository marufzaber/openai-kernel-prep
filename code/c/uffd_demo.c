/* userfaultfd demo: resolve missing-page faults from user space. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <linux/userfaultfd.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

static long page_size;

static void *fault_handler(void *arg)
{
	int uffd = (int)(long)arg;
	char *src = mmap(NULL, page_size, PROT_READ | PROT_WRITE,
			 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	int served = 0;

	for (;;) {
		struct pollfd pfd = { .fd = uffd, .events = POLLIN };
		struct uffd_msg msg;

		if (poll(&pfd, 1, -1) < 0)
			break;
		if (read(uffd, &msg, sizeof(msg)) != sizeof(msg))
			continue;
		if (msg.event != UFFD_EVENT_PAGEFAULT)
			continue;

		/* "Fetch" the page. A lazy loader reads it from a snapshot file here. */
		memset(src, 'A' + served++, page_size);

		struct uffdio_copy copy = {
			.dst = msg.arg.pagefault.address & ~(page_size - 1),
			.src = (unsigned long)src,
			.len = page_size,
		};
		/* Atomically installs the page and wakes the faulting thread. */
		if (ioctl(uffd, UFFDIO_COPY, &copy) < 0)
			perror("UFFDIO_COPY");
	}
	return NULL;
}

int main(void)
{
	const int npages = 4;
	pthread_t thr;

	page_size = sysconf(_SC_PAGESIZE);

	int uffd = syscall(SYS_userfaultfd, O_CLOEXEC | O_NONBLOCK);
	if (uffd < 0) { perror("userfaultfd"); return 1; }

	struct uffdio_api api = { .api = UFFD_API };
	if (ioctl(uffd, UFFDIO_API, &api) < 0) { perror("UFFDIO_API"); return 1; }

	char *area = mmap(NULL, npages * page_size, PROT_READ | PROT_WRITE,
			  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

	struct uffdio_register reg = {
		.range = { .start = (unsigned long)area, .len = npages * page_size },
		.mode = UFFDIO_REGISTER_MODE_MISSING,
	};
	if (ioctl(uffd, UFFDIO_REGISTER, &reg) < 0) { perror("REGISTER"); return 1; }

	pthread_create(&thr, NULL, fault_handler, (void *)(long)uffd);

	for (int i = 0; i < npages; i++)        /* each first touch faults */
		printf("page %d starts with '%c'\n", i, area[i * page_size]);
	return 0;
}

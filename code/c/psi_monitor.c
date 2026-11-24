/* PSI trigger: wake when memory stalls exceed 150 ms in any 1 s window. */
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(void)
{
	const char trig[] = "some 150000 1000000";      /* stall us, window us */
	struct pollfd pfd;

	pfd.fd = open("/proc/pressure/memory", O_RDWR | O_NONBLOCK);
	if (pfd.fd < 0) { perror("open"); return 1; }
	pfd.events = POLLPRI;

	if (write(pfd.fd, trig, strlen(trig) + 1) < 0) { perror("write"); return 1; }

	for (;;) {
		int n = poll(&pfd, 1, 2000);

		if (n < 0) { perror("poll"); return 1; }
		if (n == 0) { puts("no pressure in 2 s"); break; }
		if (pfd.revents & POLLERR) { puts("event source gone"); break; }
		if (pfd.revents & POLLPRI)
			puts("memory pressure: pick a victim or shed load");
	}
	return 0;
}

/* eventfd + epoll: the wakeup primitive behind irqfd, ioeventfd and vhost. */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <unistd.h>

static void *kicker(void *arg)
{
	int efd = *(int *)arg;
	uint64_t one = 1;

	for (int i = 0; i < 3; i++)             /* three kicks, close together */
		if (write(efd, &one, sizeof(one)) != sizeof(one))
			perror("write");
	return NULL;
}

int main(void)
{
	int efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	int ep = epoll_create1(EPOLL_CLOEXEC);
	struct epoll_event ev = { .events = EPOLLIN, .data.fd = efd };
	pthread_t t;
	uint64_t count;

	epoll_ctl(ep, EPOLL_CTL_ADD, efd, &ev);
	pthread_create(&t, NULL, kicker, &efd);
	pthread_join(t, NULL);

	if (epoll_wait(ep, &ev, 1, 1000) == 1 &&
	    read(efd, &count, sizeof(count)) == sizeof(count))
		printf("woke once, counter = %llu\n", (unsigned long long)count);
	return 0;
}

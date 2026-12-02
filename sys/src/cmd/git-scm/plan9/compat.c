#include "../git-compat-util.h"

int
statvfs(const char *path, struct statvfs *buf)
{
	errno = ENOSYS;
	return -1;
}

/* read a line from the console without echoing it */
char *
getpass(const char *prompt)
{
	static char buf[256];
	int fd, ctl, n;
	char c;

	fd = open("/dev/cons", O_RDWR);
	if (fd < 0)
		return NULL;
	ctl = open("/dev/consctl", O_WRONLY);
	write(fd, prompt, strlen(prompt));
	if (ctl >= 0)
		write(ctl, "rawon", 5);
	n = 0;
	while (read(fd, &c, 1) == 1) {
		if (c == '\n' || c == '\r' || c == 0x04)
			break;
		if (c == '\b') {
			if (n > 0)
				n--;
			continue;
		}
		if (c == 0x15) {	/* ^U */
			n = 0;
			continue;
		}
		if (n < sizeof(buf) - 1)
			buf[n++] = c;
	}
	buf[n] = 0;
	if (ctl >= 0) {
		write(ctl, "rawoff", 6);
		close(ctl);
	}
	write(fd, "\n", 1);
	close(fd);
	return buf;
}

int
getpagesize(void)
{
	return 4096;
}

pid_t
getpgid(pid_t pid)
{
	return getpgrp();
}

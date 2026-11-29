/* Minimal newlib syscalls for the watch: heap in PSRAM, no file system. */
#include <stdint.h>
#include <stddef.h>
#include <sys/stat.h>
#include <errno.h>

extern char __heap_start[];
extern char __heap_end[];

static char *heap_ptr;

void *_sbrk(int inc)
{
	char *prev;

	if (!heap_ptr)
		heap_ptr = __heap_start;
	prev = heap_ptr;
	if (heap_ptr + inc > __heap_end) {
		errno = ENOMEM;
		return (void *)-1;
	}
	heap_ptr += inc;
	return prev;
}

int _write(int fd, const void *buf, int len)
{
	const char *p = (const char *)buf;
	int i;
	(void)fd;
	/* Surface printf/I_Error text on the debug channel (BROM send8). */
	for (i = 0; i < len; i++)
		((int (*)(int, int))0xFFF05857u)(p[i], 1);
	return len;
}

int _read(int fd, void *buf, int len)
{
	(void)fd; (void)buf; (void)len;
	return 0;
}

int _close(int fd) { (void)fd; return -1; }

int _fstat(int fd, struct stat *st)
{
	(void)fd;
	st->st_mode = S_IFCHR;
	return 0;
}

int _isatty(int fd) { (void)fd; return 1; }

int _lseek(int fd, int offset, int whence)
{
	(void)fd; (void)offset; (void)whence;
	return 0;
}

int _getpid(void) { return 1; }

/* No file system on the watch: the engine only probes these. */
int _open(const char *name, int flags, int mode)
{
	(void)name; (void)flags; (void)mode;
	return -1;
}

int _unlink(const char *path) { (void)path; return -1; }

int _link(const char *oldpath, const char *newpath)
{
	(void)oldpath; (void)newpath;
	return -1;
}

int mkdir(const char *path, mode_t mode)
{
	(void)path; (void)mode;
	return -1;
}

int _kill(int pid, int sig) { (void)pid; (void)sig; return -1; }

void _exit(int code)
{
	(void)code;
	/* Return to the resident payload (still at 0x70008000) so the command
	 * channel comes back without a power cycle; PSRAM keeps the WAD. */
	((void (*)(void))0x70008000u)();
	for (;;)
		;
}

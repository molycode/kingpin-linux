/* kp_compat - preloaded into the 1999 Kingpin binaries so they run on a modern Linux desktop. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <dirent.h>
#include <limits.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------------------------------------------ OSS ABI */
#define OSS_GETCAPS      _IOR('P', 15, int)
#define OSS_RESET        _IO ('P', 0)
#define OSS_SYNC         _IO ('P', 1)
#define OSS_SPEED        _IOWR('P', 2, int)
#define OSS_STEREO       _IOWR('P', 3, int)
#define OSS_GETBLKSIZE   _IOWR('P', 4, int)
#define OSS_SETFMT       _IOWR('P', 5, int)
#define OSS_CHANNELS     _IOWR('P', 6, int)
#define OSS_POST         _IO ('P', 8)
#define OSS_SUBDIVIDE    _IOWR('P', 9, int)
#define OSS_SETFRAGMENT  _IOWR('P', 10, int)
#define OSS_GETFMTS      _IOR('P', 11, int)
#define OSS_GETOSPACE    _IOR('P', 12, struct oss_buf_info)
#define OSS_NONBLOCK     _IO ('P', 14)
#define OSS_GETTRIGGER   _IOR('P', 16, int)
#define OSS_SETTRIGGER   _IOW('P', 16, int)
#define OSS_GETOPTR      _IOR('P', 18, struct oss_count_info)
#define OSS_GETODELAY    _IOR('P', 23, int)

#define DSP_CAP_TRIGGER  0x00001000
#define DSP_CAP_MMAP     0x00002000
#define DSP_CAP_REALTIME 0x00000200

#define AFMT_U8          0x00000008
#define AFMT_S16_LE      0x00000010

#define PCM_ENABLE_OUTPUT 0x00000002

struct oss_buf_info
{
	int fragments;
	int fragstotal;
	int fragsize;
	int bytes;
};

struct oss_count_info
{
	int bytes;
	int blocks;
	int ptr;
};

/* --------------------------------------------------------------- PulseAudio */
#define PA_SAMPLE_U8      0
#define PA_SAMPLE_S16LE   3
#define PA_STREAM_PLAYBACK 1

struct pa_sample_spec
{
	int format;
	unsigned int rate;
	unsigned char channels;
};

struct pa_buffer_attr
{
	unsigned int maxlength;
	unsigned int tlength;
	unsigned int prebuf;
	unsigned int minreq;
	unsigned int fragsize;
};

typedef struct pa_simple pa_simple;

static pa_simple *(*pa_simple_new)(const char *, const char *, int, const char *,
                                   const char *, const struct pa_sample_spec *,
                                   const void *, const struct pa_buffer_attr *, int *);
static int (*pa_simple_write)(pa_simple *, const void *, size_t, int *);
static int (*pa_simple_drain)(pa_simple *, int *);
static unsigned long long (*pa_simple_get_latency)(pa_simple *, int *);
static void (*pa_simple_free)(pa_simple *);

/* ------------------------------------------------------------------- state */
static int (*real_open)(const char *, int, ...);
static int (*real_open64)(const char *, int, ...);
static int (*real_close)(int);
static int (*real_ioctl)(int, unsigned long, ...);
static void *(*real_mmap)(void *, size_t, int, int, int, off_t);
static int (*real_munmap)(void *, size_t);
static FILE *(*real_fopen)(const char *, const char *);

static int dsp_fd = -1;
static unsigned char *dma;
static size_t dma_size;
static int frag_size = 4096;
static int frag_count = 8;
static int rate = 22050;
static int channels = 2;
static int bits = 16;
static int triggered;
static unsigned long long played;
static int stream_bps;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t worker;
static int worker_started;
static int verbose;
static FILE *dumpf;

static void logmsg(char const *fmt, ...)
{
	if (!verbose)
		return;
	va_list ap;
	va_start(ap, fmt);
	fprintf(stderr, "[kp-compat] ");
	vfprintf(stderr, fmt, ap);
	fprintf(stderr, "\n");
	va_end(ap);
}

static int (*real_GLimp_SetMode)(int *, int *, int, int);

static int renderer_fullscreen = -1;

static void init_real(void)
{
	if (real_open != NULL)
		return;
	real_open = dlsym(RTLD_NEXT, "open");
	real_open64 = dlsym(RTLD_NEXT, "open64");
	real_close = dlsym(RTLD_NEXT, "close");
	real_ioctl = dlsym(RTLD_NEXT, "ioctl");
	real_mmap = dlsym(RTLD_NEXT, "mmap");
	real_munmap = dlsym(RTLD_NEXT, "munmap");
	real_fopen = dlsym(RTLD_NEXT, "fopen");
	verbose = (getenv("KP_DEBUG") != NULL);
	{
		char const *d = getenv("KP_DUMP");
		if (d != NULL && *d != '\0')
			dumpf = fopen(d, "wb");
	}
}

static int load_pulse(void)
{
	static int tried;
	static int ok;

	if (tried)
		return ok;
	tried = 1;

	void *h = dlopen("libpulse-simple.so.0", RTLD_NOW);
	if (h == NULL)
	{
		fprintf(stderr, "[kp-compat] libpulse-simple.so.0 not found: %s\n", dlerror());
		return 0;
	}
	pa_simple_new = dlsym(h, "pa_simple_new");
	pa_simple_write = dlsym(h, "pa_simple_write");
	pa_simple_drain = dlsym(h, "pa_simple_drain");
	pa_simple_get_latency = dlsym(h, "pa_simple_get_latency");
	pa_simple_free = dlsym(h, "pa_simple_free");
	ok = (pa_simple_new && pa_simple_write && pa_simple_free);
	if (!ok)
		fprintf(stderr, "[kp-compat] libpulse-simple is missing expected symbols\n");
	return ok;
}

/* `played` is the play position the game polls through GETOPTR, so it must advance at real time. */
static void *worker_main(void *arg)
{
	(void) arg;

	if (!load_pulse())
		return NULL;

	struct pa_sample_spec ss;
	ss.format = (bits == 8) ? PA_SAMPLE_U8 : PA_SAMPLE_S16LE;
	ss.rate = rate;
	ss.channels = channels;

	int const frame = channels * (bits / 8);
	int const bytes_per_sec = rate * frame;
	int latency_ms = 25;
	char const *env = getenv("KP_LATENCY_MS");

	if (env != NULL)
	{
		/* Not atoi: since glibc 2.38 it binds __isoc23_strtol, which would raise the glibc floor. */
		int value = 0;
		char const *p = env;

		while (*p >= '0' && *p <= '9')
			value = value * 10 + (*p++ - '0');

		if (*p == '\0' && value > 0)
			latency_ms = value;
	}

	int target = (bytes_per_sec * latency_ms) / 1000;
	target -= target % frame;
	if (target < 512)
		target = 512;

	int chunk_size = target / 2;
	chunk_size -= chunk_size % frame;
	if (chunk_size < 256)
		chunk_size = 256;
	if (chunk_size > frag_size)
		chunk_size = frag_size;

	struct pa_buffer_attr attr;
	attr.maxlength = (unsigned) (target * 2);
	attr.tlength = (unsigned) target;
	attr.prebuf = (unsigned) chunk_size;
	attr.minreq = (unsigned) chunk_size;
	attr.fragsize = (unsigned) chunk_size;

	pthread_mutex_lock(&lock);
	stream_bps = bytes_per_sec;
	pthread_mutex_unlock(&lock);

	int err = 0;
	pa_simple *pa = pa_simple_new(NULL, "Kingpin", PA_STREAM_PLAYBACK, NULL,
	                              "game", &ss, NULL, &attr, &err);
	if (pa == NULL)
	{
		fprintf(stderr, "[kp-compat] pa_simple_new failed (error %d)\n", err);
		return NULL;
	}
	logmsg("stream open: %d Hz, %d ch, %d bit, frag %d x %d", rate, channels, bits,
	       frag_size, frag_count);
	logmsg("buffer: target %d B (%d ms), chunk %d B (%d ms)", target,
	       (target * 1000) / bytes_per_sec, chunk_size,
	       (chunk_size * 1000) / bytes_per_sec);

	unsigned char *chunk = malloc((size_t) chunk_size);
	if (chunk == NULL)
	{
		pa_simple_free(pa);
		return NULL;
	}

	/* pa_simple_write returns at once while the server has room: unpaced, we overtake the mixer. */
	struct timespec t0;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	unsigned long long paced = 0;
	int const pacing = (getenv("KP_NOPACE") == NULL);

	for (;;)
	{
		pthread_mutex_lock(&lock);
		int go = triggered && dma != NULL;
		size_t pos = (size_t) (played % (unsigned long long) dma_size);
		size_t n = (size_t) chunk_size;
		if (n > dma_size - pos)
			n = dma_size - pos;
		if (go)
			memcpy(chunk, dma + pos, n);
		pthread_mutex_unlock(&lock);

		if (!go)
		{
			usleep(5000);
			continue;
		}

		paced += n;
		if (pacing)
		{
			struct timespec now;
			clock_gettime(CLOCK_MONOTONIC, &now);
			long long elapsed_us = (long long) (now.tv_sec - t0.tv_sec) * 1000000LL
			                     + (now.tv_nsec - t0.tv_nsec) / 1000LL;
			long long due_us = (long long) ((paced * 1000000ULL)
			                                / (unsigned long long) bytes_per_sec);
			/* Run up to a full server buffer ahead: pacing any tighter underruns into crackle. */
			long long ahead = due_us - elapsed_us
			                - (long long) ((target * 1000000LL) / bytes_per_sec);
			if (ahead > 0)
			{
				if (ahead > 200000)
					ahead = 200000;
				usleep((useconds_t) ahead);
			}
		}

		if (dumpf != NULL)
		{
			fwrite(chunk, 1, n, dumpf);
			fflush(dumpf);
		}

		if (pa_simple_write(pa, chunk, n, &err) < 0)
		{
			fprintf(stderr, "[kp-compat] pa_simple_write failed (error %d)\n", err);
			break;
		}

		unsigned long long q = 0;
		if (pa_simple_get_latency != NULL)
		{
			int lerr = 0;
			unsigned long long usec = pa_simple_get_latency(pa, &lerr);
			if (usec != (unsigned long long) -1)
				q = (usec * (unsigned long long) bytes_per_sec) / 1000000ULL;
		}

		pthread_mutex_lock(&lock);
		played += n;
		pthread_mutex_unlock(&lock);

		if (verbose)
		{
			static unsigned long long next_report;
			if (played >= next_report)
			{
				next_report = played + (unsigned long long) bytes_per_sec * 3;
				logmsg("queue depth %llu B = %llu ms (this is the delay we add)",
				       q, (q * 1000ULL) / (unsigned long long) bytes_per_sec);
			}
		}
	}

	free(chunk);
	pa_simple_free(pa);
	return NULL;
}

static int is_dsp(char const *path)
{
	if (path == NULL)
		return 0;
	return strcmp(path, "/dev/dsp") == 0
	    || strcmp(path, "/dev/dsp0") == 0
	    || strcmp(path, "/dev/sound/dsp") == 0;
}

static char const *redirect_conf(char const *path)
{
	static char buf[4096];

	if (path == NULL || strcmp(path, "/etc/kingpin.conf") != 0)
		return path;

	char const *env = getenv("KP_CONF");
	if (env != NULL && *env != '\0')
		snprintf(buf, sizeof buf, "%s", env);
	else
		snprintf(buf, sizeof buf, "kingpin.conf");
	logmsg("redirect /etc/kingpin.conf -> %s", buf);
	return buf;
}

static int open_dsp(void)
{
	pthread_mutex_lock(&lock);
	if (dsp_fd >= 0)
	{
		pthread_mutex_unlock(&lock);
		errno = EBUSY;
		return -1;
	}
	/* A real descriptor so the game's close() and any fstat() behave sensibly. */
	dsp_fd = real_open("/dev/null", O_RDWR);
	played = 0;
	triggered = 0;
	pthread_mutex_unlock(&lock);
	logmsg("opened /dev/dsp as fd %d", dsp_fd);
	return dsp_fd;
}

/* ------------------------------------------------- case-insensitive fallback */
/* Downloads keep the BSP's spelling but GL_FindImage opens names lowercased: retry by case. */
#define KP_CASE_DIRS 8

struct casedir
{
	char	*path;
	char   **names;
	size_t	 count;
};

static struct casedir case_cache[KP_CASE_DIRS];
static size_t case_slot;

static int kp_ieq(char const *a, char const *b)
{
	while (*a != '\0' && *b != '\0')
	{
		if (tolower((unsigned char) *a) != tolower((unsigned char) *b))
			return 0;
		a++;
		b++;
	}
	return *a == *b;
}

static void case_free(struct casedir *d)
{
	size_t i;

	for (i = 0; i < d->count; i++)
		free(d->names[i]);
	free(d->names);
	free(d->path);
	memset(d, 0, sizeof(*d));
}

/* Only this process changes the game tree while it runs; its own writes invalidate the cache. */
static void case_flush(void)
{
	size_t i;

	for (i = 0; i < KP_CASE_DIRS; i++)
		if (case_cache[i].path != NULL)
			case_free(&case_cache[i]);
}

static struct casedir *case_list(char const *dir)
{
	DIR			   *dp;
	size_t			i;
	size_t			cap = 0;
	struct casedir *d;

	for (i = 0; i < KP_CASE_DIRS; i++)
		if (case_cache[i].path != NULL && strcmp(case_cache[i].path, dir) == 0)
			return &case_cache[i];

	dp = opendir(dir);
	if (dp == NULL)
		return NULL;

	d = &case_cache[case_slot];
	case_slot = (case_slot + 1) % KP_CASE_DIRS;
	if (d->path != NULL)
		case_free(d);

	d->path = strdup(dir);
	if (d->path == NULL)
	{
		closedir(dp);
		return NULL;
	}

	struct dirent *e;
	while ((e = readdir(dp)) != NULL)
	{
		if (d->count == cap)
		{
			size_t	ncap = (cap == 0) ? 64 : cap * 2;
			char  **nn = realloc(d->names, ncap * sizeof(*nn));

			if (nn == NULL)
				break;
			d->names = nn;
			cap = ncap;
		}
		d->names[d->count] = strdup(e->d_name);
		if (d->names[d->count] == NULL)
			break;
		d->count++;
	}
	closedir(dp);

	return d;
}

/* 1 when buf holds a different spelling worth trying. */
static int resolve_case(char const *path, char *buf, size_t bufsz)
{
	char const *p = path;
	size_t		len = 0;
	int			changed = 0;

	if (path == NULL || path[0] == '/')
		return 0;

	buf[0] = '\0';

	while (*p != '\0')
	{
		char const *slash = strchr(p, '/');
		size_t		seg = (slash != NULL) ? (size_t) (slash - p) : strlen(p);
		size_t		step = seg;
		char		name[NAME_MAX + 1];

		if (seg > NAME_MAX || len + seg + 2 > bufsz)
			return 0;

		memcpy(name, p, seg);
		name[seg] = '\0';
		memcpy(buf + len, name, seg + 1);

		if (seg != 0 && strcmp(name, ".") != 0 && strcmp(name, "..") != 0
		    && access(buf, F_OK) != 0)
		{
			char			parent[PATH_MAX];
			struct casedir *d;
			size_t			i;

			if (len == 0)
				strcpy(parent, ".");
			else
			{
				memcpy(parent, buf, len - 1);
				parent[len - 1] = '\0';
			}

			d = case_list(parent);
			for (i = 0; d != NULL && i < d->count; i++)
			{
				if (kp_ieq(d->names[i], name))
				{
					size_t rl = strlen(d->names[i]);

					if (len + rl + 2 > bufsz)
						return 0;
					memcpy(buf + len, d->names[i], rl + 1);
					seg = rl;
					changed = 1;
					break;
				}
			}
		}

		len += seg;
		p += step;

		if (slash != NULL)
		{
			p++;
			buf[len++] = '/';
			buf[len] = '\0';
		}
	}

	return changed;
}

/* -------------------------------------------------------------- interposed */

int open(const char *path, int flags, ...)
{
	mode_t mode = 0;
	va_list ap;

	init_real();
	if ((flags & O_CREAT) != 0)
	{
		va_start(ap, flags);
		mode = (mode_t) va_arg(ap, int);
		va_end(ap);
	}

	if (is_dsp(path))
		return open_dsp();

	char const *real_path = redirect_conf(path);
	int			fd = real_open(real_path, flags, mode);

	if (fd < 0 && errno == ENOENT && (flags & O_CREAT) == 0)
	{
		int  saved = errno;
		char alt[PATH_MAX];

		if (resolve_case(real_path, alt, sizeof alt))
		{
			fd = real_open(alt, flags, mode);
			if (fd >= 0)
				logmsg("case fallback: %s -> %s", real_path, alt);
		}
		if (fd < 0)
			errno = saved;
	}
	else if (fd >= 0 && (flags & O_CREAT) != 0)
		case_flush();

	return fd;
}

int open64(const char *path, int flags, ...)
{
	mode_t mode = 0;
	va_list ap;

	init_real();
	if ((flags & O_CREAT) != 0)
	{
		va_start(ap, flags);
		mode = (mode_t) va_arg(ap, int);
		va_end(ap);
	}

	if (is_dsp(path))
		return open_dsp();

	char const *real_path = redirect_conf(path);
	int			fd = (real_open64 != NULL) ? real_open64(real_path, flags, mode)
										   : real_open(real_path, flags, mode);

	if (fd < 0 && errno == ENOENT && (flags & O_CREAT) == 0)
	{
		int  saved = errno;
		char alt[PATH_MAX];

		if (resolve_case(real_path, alt, sizeof alt))
		{
			fd = (real_open64 != NULL) ? real_open64(alt, flags, mode)
									   : real_open(alt, flags, mode);
			if (fd >= 0)
				logmsg("case fallback: %s -> %s", real_path, alt);
		}
		if (fd < 0)
			errno = saved;
	}
	else if (fd >= 0 && (flags & O_CREAT) != 0)
		case_flush();

	return fd;
}

FILE *fopen(const char *path, const char *mode)
{
	init_real();

	char const *real_path = redirect_conf(path);
	FILE	   *f = real_fopen(real_path, mode);

	if (f == NULL && errno == ENOENT && mode != NULL && mode[0] == 'r')
	{
		int  saved = errno;
		char alt[PATH_MAX];

		if (resolve_case(real_path, alt, sizeof alt))
		{
			f = real_fopen(alt, mode);
			if (f != NULL)
				logmsg("case fallback: %s -> %s", real_path, alt);
		}
		if (f == NULL)
			errno = saved;
	}
	else if (f != NULL && mode != NULL && mode[0] != 'r')
		case_flush();

	return f;
}

int close(int fd)
{
	init_real();
	pthread_mutex_lock(&lock);
	if (fd >= 0 && fd == dsp_fd)
	{
		triggered = 0;
		dsp_fd = -1;
		logmsg("closed dsp fd %d", fd);
	}
	pthread_mutex_unlock(&lock);
	return real_close(fd);
}

void *mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset)
{
	init_real();

	if (fd < 0 || fd != dsp_fd)
		return real_mmap(addr, length, prot, flags, fd, offset);

	pthread_mutex_lock(&lock);
	if (dma == NULL)
	{
		dma_size = length;
		dma = real_mmap(NULL, dma_size, PROT_READ | PROT_WRITE,
		                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (dma == MAP_FAILED)
		{
			dma = NULL;
			pthread_mutex_unlock(&lock);
			errno = ENOMEM;
			return MAP_FAILED;
		}
		memset(dma, (bits == 8) ? 0x80 : 0, dma_size);
	}
	void *ret = dma;
	pthread_mutex_unlock(&lock);
	logmsg("mmap %zu bytes -> %p (our own buffer)", length, ret);
	return ret;
}

int munmap(void *addr, size_t length)
{
	init_real();
	pthread_mutex_lock(&lock);
	if (dma != NULL && addr == dma)
	{
		triggered = 0;
		pthread_mutex_unlock(&lock);
		return 0;       /* keep the buffer; the worker may still be reading it */
	}
	pthread_mutex_unlock(&lock);
	return real_munmap(addr, length);
}

int ioctl(int fd, unsigned long request, ...)
{
	va_list ap;
	void *arg;

	init_real();
	va_start(ap, request);
	arg = va_arg(ap, void *);
	va_end(ap);

	if (fd < 0 || fd != dsp_fd)
		return real_ioctl(fd, request, arg);

	int *ip = (int *) arg;

	switch (request)
	{
	case OSS_GETCAPS:
		*ip = DSP_CAP_TRIGGER | DSP_CAP_MMAP | DSP_CAP_REALTIME;
		return 0;

	case OSS_GETFMTS:
		*ip = AFMT_U8 | AFMT_S16_LE;
		return 0;

	case OSS_SETFMT:
		bits = (*ip == AFMT_U8) ? 8 : 16;
		*ip = (bits == 8) ? AFMT_U8 : AFMT_S16_LE;
		return 0;

	case OSS_STEREO:
		channels = (*ip != 0) ? 2 : 1;
		return 0;

	case OSS_CHANNELS:
		channels = (*ip >= 2) ? 2 : 1;
		*ip = channels;
		return 0;

	case OSS_SPEED:
		if (*ip > 0)
			rate = *ip;
		*ip = rate;
		return 0;

	case OSS_SETFRAGMENT:
		{
			int want_size = 1 << (*ip & 0xffff);
			int want_count = (*ip >> 16) & 0x7fff;
			if (want_size >= 256 && want_size <= 65536)
				frag_size = want_size;
			if (want_count >= 2 && want_count <= 64)
				frag_count = want_count;
			logmsg("setfragment: %d x %d", frag_count, frag_size);
		}
		return 0;

	case OSS_GETBLKSIZE:
		*ip = frag_size;
		return 0;

	case OSS_GETOSPACE:
		{
			struct oss_buf_info *bi = (struct oss_buf_info *) arg;
			bi->fragsize = frag_size;
			bi->fragstotal = frag_count;
			bi->fragments = frag_count;
			bi->bytes = frag_size * frag_count;
		}
		return 0;

	case OSS_SETTRIGGER:
		pthread_mutex_lock(&lock);
		triggered = ((*ip & PCM_ENABLE_OUTPUT) != 0);
		if (triggered && !worker_started)
		{
			worker_started = 1;
			pthread_create(&worker, NULL, worker_main, NULL);
		}
		pthread_mutex_unlock(&lock);
		logmsg("trigger -> %d", triggered);
		return 0;

	case OSS_GETTRIGGER:
		*ip = triggered ? PCM_ENABLE_OUTPUT : 0;
		return 0;

	case OSS_GETOPTR:
		{
			/* What we have copied out, not what is audible: the engine repaints anything before it. */
			struct oss_count_info *ci = (struct oss_count_info *) arg;
			pthread_mutex_lock(&lock);
			unsigned long long p = played;
			size_t sz = (dma_size != 0) ? dma_size : 1;
			pthread_mutex_unlock(&lock);
			ci->bytes = (int) (p & 0x7fffffffULL);
			ci->blocks = (frag_size != 0) ? (int) (p / (unsigned long long) frag_size) : 0;
			ci->ptr = (int) (p % (unsigned long long) sz);
		}
		return 0;

	case OSS_GETODELAY:
		*ip = frag_size;
		return 0;

	case OSS_RESET:
	case OSS_SYNC:
	case OSS_POST:
	case OSS_NONBLOCK:
	case OSS_SUBDIVIDE:
		return 0;

	default:
		/* Unknown DSP ioctls are better acknowledged than failed. */
		logmsg("unhandled ioctl 0x%lx", request);
		return 0;
	}
}


/* ------------------------------------------------------------------ X11 cursor */
typedef unsigned long XID;
typedef XID KPWindow;
typedef XID KPCursor;
typedef XID KPPixmap;
typedef XID KPTime;

struct kp_xcolor
{
	unsigned long pixel;
	unsigned short red, green, blue;
	char flags;
	char pad;
};

static int (*real_XGrabPointer)(void *, KPWindow, int, unsigned int, int, int,
                                KPWindow, KPCursor, KPTime);
static KPPixmap (*x_XCreateBitmapFromData)(void *, KPWindow, char const *,
                                           unsigned int, unsigned int);
static KPCursor (*x_XCreatePixmapCursor)(void *, KPPixmap, KPPixmap,
                                         struct kp_xcolor *, struct kp_xcolor *,
                                         unsigned int, unsigned int);

static int pointer_grabbed;

static KPCursor blank_cursor(void *dpy, KPWindow win)
{
	static KPCursor cached;
	static void *cached_dpy;

	if (cached != 0 && cached_dpy == dpy)
		return cached;

	if (x_XCreateBitmapFromData == NULL)
	{
		void *x11 = dlopen("libX11.so.6", RTLD_NOW | RTLD_GLOBAL);
		if (x11 == NULL)
			return 0;
		x_XCreateBitmapFromData = dlsym(x11, "XCreateBitmapFromData");
		x_XCreatePixmapCursor = dlsym(x11, "XCreatePixmapCursor");
	}
	if (x_XCreateBitmapFromData == NULL || x_XCreatePixmapCursor == NULL)
		return 0;

	char const zero[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
	KPPixmap pm = x_XCreateBitmapFromData(dpy, win, zero, 8, 8);
	if (pm == 0)
		return 0;

	struct kp_xcolor black;
	memset(&black, 0, sizeof black);
	cached = x_XCreatePixmapCursor(dpy, pm, pm, &black, &black, 0, 0);
	cached_dpy = dpy;
	logmsg("created blank cursor %lu for the pointer grab", (unsigned long) cached);
	return cached;
}

int XGrabPointer(void *dpy, KPWindow grab_window, int owner_events,
                 unsigned int event_mask, int pointer_mode, int keyboard_mode,
                 KPWindow confine_to, KPCursor cursor, KPTime time)
{
	init_real();
	if (real_XGrabPointer == NULL)
	{
		void *x11 = dlopen("libX11.so.6", RTLD_NOW | RTLD_GLOBAL);
		if (x11 != NULL)
			real_XGrabPointer = dlsym(x11, "XGrabPointer");
		if (real_XGrabPointer == NULL)
			return 1;                        /* AlreadyGrabbed */
	}

	if (cursor == 0 && getenv("KP_SHOW_CURSOR") == NULL)
		cursor = blank_cursor(dpy, grab_window);

	pointer_grabbed = 1;
	return real_XGrabPointer(dpy, grab_window, owner_events, event_mask,
	                         pointer_mode, keyboard_mode, confine_to, cursor, time);
}


/* ------------------------------------------------------- X11 window recycling */
static KPWindow (*real_XCreateWindow)(void *, KPWindow, int, int, unsigned int,
                                      unsigned int, unsigned int, int, unsigned int,
                                      void *, unsigned long, void *);
static int (*x_XDestroyWindow)(void *, KPWindow);
static int (*x_XUngrabPointer)(void *, KPTime);
static int (*x_XUngrabKeyboard)(void *, KPTime);
static KPWindow (*x_XDefaultRootWindow)(void *);
static unsigned long (*x_XInternAtom)(void *, char const *, int);
static int (*x_XSendEvent)(void *, KPWindow, int, long, void *);
static int (*x_XFlush)(void *);
static int (*x_XDisplayWidth)(void *, int);
static int (*x_XDisplayHeight)(void *, int);
static int (*x_XDefaultScreen)(void *);
static char *(*x_XDisplayString)(void *);
static int (*x_XEventsQueued)(void *, int);

static KPWindow game_window;
static void *game_dpy;               /* the renderer opens a new Display per window */
static int game_window_fullscreen;
static unsigned int game_window_w, game_window_h;
static int screen_w, screen_h;


static void load_x11_win(void)
{
	if (real_XCreateWindow != NULL)
		return;
	void *x11 = dlopen("libX11.so.6", RTLD_NOW | RTLD_GLOBAL);
	if (x11 == NULL)
		return;
	real_XCreateWindow = dlsym(x11, "XCreateWindow");
	x_XDisplayWidth = dlsym(x11, "XDisplayWidth");
	x_XDisplayHeight = dlsym(x11, "XDisplayHeight");
	x_XDefaultScreen = dlsym(x11, "XDefaultScreen");
	x_XDestroyWindow = dlsym(x11, "XDestroyWindow");
	x_XUngrabPointer = dlsym(x11, "XUngrabPointer");
	x_XUngrabKeyboard = dlsym(x11, "XUngrabKeyboard");
	x_XDefaultRootWindow = dlsym(x11, "XDefaultRootWindow");
	x_XInternAtom = dlsym(x11, "XInternAtom");
	x_XSendEvent = dlsym(x11, "XSendEvent");
	x_XFlush = dlsym(x11, "XFlush");
	x_XDisplayString = dlsym(x11, "XDisplayString");
	x_XEventsQueued = dlsym(x11, "XEventsQueued");
}

KPWindow XCreateWindow(void *dpy, KPWindow parent, int x, int y,
                       unsigned int width, unsigned int height,
                       unsigned int border_width, int depth, unsigned int class,
                       void *visual, unsigned long valuemask, void *attributes)
{
	init_real();
	load_x11_win();
	if (real_XCreateWindow == NULL)
		return 0;

	/* Only track top-level windows; the renderer also makes children we must not touch. */
	int top_level = (x_XDefaultRootWindow != NULL && parent == x_XDefaultRootWindow(dpy));

	/* Destroy the old window first: alive beside the new one, it passes on its fullscreen state. */
	if (top_level && game_window != 0)
	{
		/* Release the grabs the doomed window is holding, or input goes nowhere. */
		if (x_XUngrabPointer != NULL)
			x_XUngrabPointer(dpy, 0);
		pointer_grabbed = 0;
		if (x_XUngrabKeyboard != NULL)
			x_XUngrabKeyboard(dpy, 0);
		if (x_XDestroyWindow != NULL)
			x_XDestroyWindow(dpy, game_window);
		logmsg("destroyed leaked window %lu on mode change",
		       (unsigned long) game_window);
		game_window = 0;
	}

	KPWindow w = real_XCreateWindow(dpy, parent, x, y, width, height, border_width,
	                                depth, class, visual, valuemask, attributes);

	if (top_level)
	{
		game_window = w;
		game_dpy = dpy;
		game_window_w = width;
		game_window_h = height;

		char const *force = getenv("KP_FULLSCREEN");
		if (force != NULL && *force != '\0')
			game_window_fullscreen = (*force != '0');
		else
			game_window_fullscreen = (renderer_fullscreen > 0);

		if (x_XDisplayWidth != NULL && x_XDefaultScreen != NULL)
		{
			int scr = x_XDefaultScreen(dpy);
			screen_w = x_XDisplayWidth(dpy, scr);
			screen_h = x_XDisplayHeight(dpy, scr);
		}
		logmsg("window %ux%u at %d,%d -> %s", width, height, x, y,
		       game_window_fullscreen ? "fullscreen" : "windowed");
	}
	return w;
}


/* ----------------------------------------------------------- X11 fullscreen */
static int (*x_XChangeProperty)(void *, KPWindow, unsigned long, unsigned long, int,
                                int, unsigned char const *, int);
static int (*real_XMapWindow)(void *, KPWindow);
static int (*x_XSetWMNormalHints)(void *, KPWindow, void *);

/* Only the leading fields matter for what we set; the rest must exist for the size. */
struct kp_size_hints
{
	long flags;
	int x, y, width, height;
	int min_width, min_height;
	int max_width, max_height;
	int width_inc, height_inc;
	int min_aspect_x, min_aspect_y;
	int max_aspect_x, max_aspect_y;
	int base_width, base_height;
	int win_gravity;
};
#define KP_P_MIN_SIZE 16
#define KP_P_MAX_SIZE 32

/* Xlib's XClientMessageEvent; XSendEvent takes an XEvent, so the union below pads it. */
struct kp_client_message
{
	int type;
	unsigned long serial;
	int send_event;
	void *display;
	KPWindow window;
	unsigned long message_type;
	int format;
	long data[5];
};
#define KP_CLIENT_MESSAGE        33
#define KP_NET_WM_STATE_REMOVE   0
#define KP_SUBSTRUCTURE_NOTIFY   (1L << 19)
#define KP_SUBSTRUCTURE_REDIRECT (1L << 20)

/* Mutter promotes a non-resizable window that fills the monitor to fullscreen; this undoes it. */
static void drop_fullscreen_state(void *dpy, KPWindow w)
{
	if (x_XSendEvent == NULL || x_XInternAtom == NULL || x_XDefaultRootWindow == NULL)
		return;

	unsigned long state = x_XInternAtom(dpy, "_NET_WM_STATE", 0);
	unsigned long full = x_XInternAtom(dpy, "_NET_WM_STATE_FULLSCREEN", 0);
	if (state == 0 || full == 0)
		return;

	union
	{
		struct kp_client_message ev;
		long pad[24];
	} e;

	memset(&e, 0, sizeof e);
	e.ev.type = KP_CLIENT_MESSAGE;
	e.ev.display = dpy;
	e.ev.window = w;
	e.ev.message_type = state;
	e.ev.format = 32;
	e.ev.data[0] = KP_NET_WM_STATE_REMOVE;
	e.ev.data[1] = (long) full;
	e.ev.data[3] = 1;   /* source indication: a normal application */

	/* EWMH state changes go to the root window, not to the window itself. */
	x_XSendEvent(dpy, x_XDefaultRootWindow(dpy), 0,
	             KP_SUBSTRUCTURE_REDIRECT | KP_SUBSTRUCTURE_NOTIFY, &e);
	if (x_XFlush != NULL)
		x_XFlush(dpy);
	logmsg("told the window manager this window is not fullscreen");
}

int XMapWindow(void *dpy, KPWindow w)
{
	init_real();
	if (real_XMapWindow == NULL)
	{
		void *x11 = dlopen("libX11.so.6", RTLD_NOW | RTLD_GLOBAL);
		if (x11 != NULL)
		{
			real_XMapWindow = dlsym(x11, "XMapWindow");
			x_XSetWMNormalHints = dlsym(x11, "XSetWMNormalHints");
			x_XChangeProperty = dlsym(x11, "XChangeProperty");
			x_XInternAtom = dlsym(x11, "XInternAtom");
		}
		if (real_XMapWindow == NULL)
			return 0;
	}

	/* Atoms 31 STRING, 37 WM_ICON_NAME, 39 WM_NAME, 67 WM_CLASS, 6 CARDINAL; mode 0 Replace. */
	if (w == game_window && x_XChangeProperty != NULL && x_XInternAtom != NULL)
	{
		static char const title[] = "Kingpin: Life of Crime";
		/* instance then class, each terminated - this is what StartupWMClass matches */
		static char const wmclass[] = "kingpin\0Kingpin";
		unsigned long utf8 = x_XInternAtom(dpy, "UTF8_STRING", 0);
		unsigned long netname = x_XInternAtom(dpy, "_NET_WM_NAME", 0);
		unsigned long netpid = x_XInternAtom(dpy, "_NET_WM_PID", 0);
		unsigned long pid = (unsigned long) getpid();

		x_XChangeProperty(dpy, w, 39, 31, 8, 0,
		                  (unsigned char const *) title, (int) sizeof title - 1);
		x_XChangeProperty(dpy, w, 37, 31, 8, 0,
		                  (unsigned char const *) title, (int) sizeof title - 1);
		x_XChangeProperty(dpy, w, 67, 31, 8, 0,
		                  (unsigned char const *) wmclass, (int) sizeof wmclass);
		if (netname != 0 && utf8 != 0)
			x_XChangeProperty(dpy, w, netname, utf8, 8, 0,
			                  (unsigned char const *) title, (int) sizeof title - 1);
		if (netpid != 0)
			x_XChangeProperty(dpy, w, netpid, 6, 32, 0,
			                  (unsigned char const *) &pid, 1);
		logmsg("gave the window a name, a class and a pid");
	}

	/* Set before mapping, when the window manager reads _NET_WM_STATE: no client message needed. */
	if (w == game_window && game_window_fullscreen
	    && x_XChangeProperty != NULL && x_XInternAtom != NULL)
	{
		unsigned long state = x_XInternAtom(dpy, "_NET_WM_STATE", 0);
		unsigned long full = x_XInternAtom(dpy, "_NET_WM_STATE_FULLSCREEN", 0);
		if (state != 0 && full != 0)
		{
			/* 4 == XA_ATOM, 0 == PropModeReplace */
			x_XChangeProperty(dpy, w, state, 4, 32, 0,
			                  (unsigned char const *) &full, 1);
			logmsg("requested fullscreen from the window manager");
		}
	}
	/* The engine ignores ConfigureNotify: a resized window would show the game in a corner. */
	if (w == game_window && !game_window_fullscreen && game_window_w != 0
	    && x_XSetWMNormalHints != NULL)
	{
		struct kp_size_hints h;
		memset(&h, 0, sizeof h);
		h.flags = KP_P_MIN_SIZE | KP_P_MAX_SIZE;
		h.min_width = h.max_width = (int) game_window_w;
		h.min_height = h.max_height = (int) game_window_h;
		x_XSetWMNormalHints(dpy, w, &h);
		logmsg("pinned window at %ux%u (the engine cannot handle a resize)",
		       game_window_w, game_window_h);
	}

	return real_XMapWindow(dpy, w);
}


/* Mutter promotes on the renderer's move after the map, so undo it after every move. */
static int (*real_XMoveWindow)(void *, KPWindow, int, int);

int XMoveWindow(void *dpy, KPWindow w, int x, int y)
{
	init_real();
	if (real_XMoveWindow == NULL)
	{
		void *x11 = dlopen("libX11.so.6", RTLD_NOW | RTLD_GLOBAL);
		if (x11 != NULL)
			real_XMoveWindow = dlsym(x11, "XMoveWindow");
		if (real_XMoveWindow == NULL)
			return 0;
	}

	int moved = real_XMoveWindow(dpy, w, x, y);

	if (w == game_window && !game_window_fullscreen)
		drop_fullscreen_state(dpy, w);

	return moved;
}


/* ------------------------------------------------------------ X11 input */
#define KP_KEY_PRESS            2
#define KP_KEY_RELEASE          3
#define KP_MOTION_NOTIFY        6
#define KP_FOCUS_IN             9
#define KP_FOCUS_OUT            10
#define KP_GENERIC_EVENT        35
#define KP_FOCUS_CHANGE_MASK    (1L << 21)
#define KP_CONTROL_MASK         (1U << 2)
#define KP_QUEUED_ALREADY       0
#define KP_XI_DEVICE_CHANGED    1
#define KP_XI_HIERARCHY_CHANGED 11
#define KP_XI_RAW_MOTION        17
#define KP_RAW_STALE_MS         250

struct kp_xcb_extension
{
	char const *name;
	int global_id;
};

struct kp_xcb_request
{
	size_t count;
	struct kp_xcb_extension *ext;
	unsigned char opcode;
	unsigned char isvoid;
};

/* Xlib's XKeyEvent on i386; XButtonEvent and XMotionEvent share it up to state. */
struct kp_xkey
{
	int type;
	unsigned long serial;
	int send_event;
	void *display;
	KPWindow window;
	KPWindow root;
	KPWindow subwindow;
	KPTime time;
	int x, y;
	int x_root, y_root;
	unsigned int state;
	unsigned int keycode;
	int same_screen;
};

/* XNextEvent fills a whole XEvent. */
union kp_xevent
{
	struct kp_xkey xkey;
	long pad[24];
};

/* The renderer's exported viddef; its warp target is the centre of this, not of the window. */
struct kp_viddef
{
	unsigned int width, height;
};

typedef struct kp_xcb kp_xcb;

static kp_xcb *(*x_xcb_connect)(char const *, int *);
static int (*x_xcb_connection_has_error)(kp_xcb *);
static int (*x_xcb_flush)(kp_xcb *);
static unsigned int (*x_xcb_send_request)(kp_xcb *, int, struct iovec *,
                                          struct kp_xcb_request const *);
static void *(*x_xcb_wait_for_reply)(kp_xcb *, unsigned int, void **);
static void *(*x_xcb_poll_for_event)(kp_xcb *);
static unsigned char const *(*x_xcb_get_extension_data)(kp_xcb *, struct kp_xcb_extension *);

static int (*real_XPending)(void *);
static int (*real_XNextEvent)(void *, void *);

static kp_xcb *xc;
static int xc_state;                 /* 0 not tried, 1 connected, -1 unavailable */
static KPWindow focus_window;
static unsigned char key_down[256];
static unsigned int key_state[256];
static unsigned char release_owed[256];
static int releases_owed;
static unsigned long last_serial;
static KPTime last_time;
static int focused = 1;

static struct kp_viddef *renderer_vid;
static struct kp_xcb_extension xinput_ext = { "XInputExtension", 0 };
static int xi_opcode;                /* 0: no raw input */
static unsigned long atom_rel_x, atom_rel_y;
static signed char dev_kind[256];    /* 1 relative pointer, -1 ignored, 0 unknown */
static unsigned char dev_x[256], dev_y[256];   /* valuator numbers of the X and Y axes */
static int raw_on;
static int motion_owed;
static double acc_x, acc_y;
static long long core_alone_since;

static struct
{
	long long since;
	int raw_events, core_events, frames, most;
	double raw_x, engine_x, pointer_x;
	int drain_events;
	double drain_sum_x, drain_last_x;
} st;

static int load_xcb(void)
{
	void *h = dlopen("libxcb.so.1", RTLD_NOW);
	if (h == NULL)
	{
		fprintf(stderr, "[kp-compat] libxcb.so.1 not found: %s\n", dlerror());
		return 0;
	}
	x_xcb_connect = dlsym(h, "xcb_connect");
	x_xcb_connection_has_error = dlsym(h, "xcb_connection_has_error");
	x_xcb_flush = dlsym(h, "xcb_flush");
	x_xcb_send_request = dlsym(h, "xcb_send_request");
	x_xcb_wait_for_reply = dlsym(h, "xcb_wait_for_reply");
	x_xcb_poll_for_event = dlsym(h, "xcb_poll_for_event");
	x_xcb_get_extension_data = dlsym(h, "xcb_get_extension_data");
	if (x_xcb_connect && x_xcb_connection_has_error && x_xcb_flush && x_xcb_send_request
	    && x_xcb_wait_for_reply && x_xcb_poll_for_event && x_xcb_get_extension_data)
		return 1;
	fprintf(stderr, "[kp-compat] libxcb is missing expected symbols\n");
	return 0;
}

/* Requests go out in the client's own byte order; the server converts. */
static void put16(unsigned char *p, unsigned int v)
{
	unsigned short u = (unsigned short) v;
	memcpy(p, &u, 2);
}

static void put32(unsigned char *p, unsigned long v)
{
	unsigned int u = (unsigned int) v;
	memcpy(p, &u, 4);
}

static unsigned int get16(unsigned char const *p)
{
	unsigned short u;
	memcpy(&u, p, 2);
	return u;
}

static unsigned long get32(unsigned char const *p)
{
	unsigned int u;
	memcpy(&u, p, 4);
	return u;
}

static double get_fp3232(unsigned char const *p)
{
	int integral;
	unsigned int frac;
	memcpy(&integral, p, 4);
	memcpy(&frac, p + 4, 4);
	return (double) integral + (double) frac / 4294967296.0;
}

static long long now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (long long) t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* xcb fills in the opcodes and length, and needs two spare iovec slots before ours. */
static unsigned int xc_send(unsigned char *req, size_t len, struct kp_xcb_extension *ext,
                            unsigned char opcode, int reply)
{
	struct iovec parts[3];
	struct kp_xcb_request r;

	parts[2].iov_base = req;
	parts[2].iov_len = len;
	r.count = 1;
	r.ext = ext;
	r.opcode = opcode;
	r.isvoid = (unsigned char) (reply ? 0 : 1);
	return x_xcb_send_request(xc, reply ? 1 : 0, parts + 2, &r);   /* 1: XCB_REQUEST_CHECKED */
}

static unsigned char *xc_reply(unsigned int seq)
{
	void *err = NULL;
	unsigned char *rep = x_xcb_wait_for_reply(xc, seq, &err);
	free(err);
	return rep;
}

static unsigned long xc_atom(char const *name)
{
	unsigned char req[16];
	size_t n = strlen(name);

	if (n > sizeof req - 8)
		return 0;
	memset(req, 0, sizeof req);
	req[1] = 1;                          /* only_if_exists */
	put16(req + 4, (unsigned int) n);
	memcpy(req + 8, name, n);
	unsigned char *rep = xc_reply(xc_send(req, 8 + ((n + 3) & ~(size_t) 3), NULL, 16, 1));
	unsigned long atom = (rep != NULL) ? get32(rep + 8) : 0;
	free(rep);
	return atom;
}

static void xc_select(KPWindow w, unsigned long mask)
{
	unsigned char req[16];

	memset(req, 0, sizeof req);
	put32(req + 4, w);
	put32(req + 8, 1UL << 11);           /* CWEventMask */
	put32(req + 12, mask);
	xc_send(req, sizeof req, NULL, 2, 0);   /* ChangeWindowAttributes */
}

/* Only a slave with relative X and Y axes gives motion we can use as it stands. */
static void xi_scan(void)
{
	unsigned char req[8];
	unsigned char *rep;

	memset(req, 0, sizeof req);          /* XIQueryDevice, deviceid 0: all devices */
	rep = xc_reply(xc_send(req, sizeof req, &xinput_ext, 48, 1));
	if (rep == NULL)
		return;
	memset(dev_kind, 0, sizeof dev_kind);

	size_t end = 32 + (size_t) get32(rep + 4) * 4;
	size_t off = 32;
	unsigned int ndev = get16(rep + 8);
	unsigned int d;

	for (d = 0; d < ndev && off + 12 <= end; d++)
	{
		unsigned char const *dev = rep + off;
		unsigned int id = get16(dev);
		unsigned int use = get16(dev + 2);
		unsigned int nclass = get16(dev + 6);
		unsigned int nlen = get16(dev + 8);
		char name[64];
		int x_axis = -1, y_axis = -1, x_rel = 0, y_rel = 0;
		unsigned int c;

		size_t shown = nlen < sizeof name - 1 ? nlen : sizeof name - 1;
		if (off + 12 + nlen > end)
			break;
		memcpy(name, dev + 12, shown);
		name[shown] = '\0';
		off += 12 + ((nlen + 3) & ~3u);

		for (c = 0; c < nclass && off + 6 <= end; c++)
		{
			unsigned char const *cl = rep + off;
			size_t clen = (size_t) get16(cl + 2) * 4;
			if (clen < 8 || off + clen > end)
				break;
			if (get16(cl) == 2 && clen >= 44)       /* ValuatorClass */
			{
				unsigned int number = get16(cl + 6);
				unsigned long label = get32(cl + 8);
				int relative = (cl[40] == 0);
				if (label == atom_rel_x || (atom_rel_x == 0 && number == 0))
				{
					x_axis = (int) number;
					x_rel = relative;
				}
				else if (label == atom_rel_y || (atom_rel_y == 0 && number == 1))
				{
					y_axis = (int) number;
					y_rel = relative;
				}
			}
			off += clen;
		}

		if (id >= 256)
			continue;
		if (use == 3 && x_rel && y_rel && x_axis < 256 && y_axis < 256
		    && strstr(name, "XTEST") == NULL)
		{
			dev_kind[id] = 1;
			dev_x[id] = (unsigned char) x_axis;
			dev_y[id] = (unsigned char) y_axis;
			logmsg("raw mouse: device %u \"%s\" is a relative pointer", id, name);
		}
		else
		{
			dev_kind[id] = -1;
			if (use == 3)
				logmsg("raw mouse: device %u \"%s\" ignored", id, name);
		}
	}
	free(rep);
}

static void xi_setup(void)
{
	unsigned char const *ext = x_xcb_get_extension_data(xc, &xinput_ext);
	unsigned char req[28];
	unsigned char *rep;

	if (ext == NULL || ext[8] == 0)
	{
		fprintf(stderr, "[kp-compat] no XInput extension; the mouse stays accelerated\n");
		return;
	}

	memset(req, 0, 8);                   /* XIQueryVersion 2.2 */
	put16(req + 4, 2);
	put16(req + 6, 2);
	rep = xc_reply(xc_send(req, 8, &xinput_ext, 47, 1));
	if (rep == NULL || get16(rep + 8) < 2 || (get16(rep + 8) == 2 && get16(rep + 10) < 1))
	{
		fprintf(stderr, "[kp-compat] XInput older than 2.1; the mouse stays accelerated\n");
		free(rep);
		return;
	}
	logmsg("raw mouse: XInput %u.%u", get16(rep + 8), get16(rep + 10));
	free(rep);

	atom_rel_x = xc_atom("Rel X");
	atom_rel_y = xc_atom("Rel Y");

	/* Raw events may only be selected on the root window. */
	memset(req, 0, sizeof req);
	put32(req + 4, x_XDefaultRootWindow(game_dpy));
	put16(req + 8, 2);                   /* num_masks */
	put16(req + 12, 1);                  /* XIAllMasterDevices */
	put16(req + 14, 1);
	req[16 + (KP_XI_RAW_MOTION >> 3)] = (unsigned char) (1 << (KP_XI_RAW_MOTION & 7));
	put16(req + 20, 0);                  /* XIAllDevices */
	put16(req + 22, 1);
	req[24 + (KP_XI_DEVICE_CHANGED >> 3)] |= (unsigned char) (1 << (KP_XI_DEVICE_CHANGED & 7));
	req[24 + (KP_XI_HIERARCHY_CHANGED >> 3)] |=
		(unsigned char) (1 << (KP_XI_HIERARCHY_CHANGED & 7));
	xc_send(req, sizeof req, &xinput_ext, 46, 0);   /* XISelectEvents */

	xi_opcode = ext[9];
	xi_scan();
}

static void raw_off(char const *why)
{
	if (raw_on)
		logmsg("raw mouse off: %s", why);
	raw_on = 0;
	motion_owed = 0;
	acc_x = acc_y = 0;
	core_alone_since = 0;
}

/* The mask is sparse, the values dense: an axis's slot is the number of set bits before it. */
static int raw_axis(unsigned char const *mask, unsigned int mbytes, unsigned int axis,
                    unsigned char const *values, double *out)
{
	unsigned int i, slot = 0;

	if ((axis >> 3) >= mbytes || !(mask[axis >> 3] & (1 << (axis & 7))))
		return 0;
	for (i = 0; i < axis; i++)
		if (mask[i >> 3] & (1 << (i & 7)))
			slot++;
	*out = get_fp3232(values + slot * 8);
	return 1;
}

/* xcb stores a generic event's 32-byte head, its full_sequence, then the rest. */
static void xi_event(unsigned char const *e)
{
	unsigned int evtype = get16(e + 8);

	if (evtype == KP_XI_HIERARCHY_CHANGED || (evtype == KP_XI_DEVICE_CHANGED && e[20] == 2))
	{
		xi_scan();
		return;
	}
	if (evtype != KP_XI_RAW_MOTION)
		return;

	unsigned int source = get16(e + 20);
	unsigned int mbytes = get16(e + 22) * 4;
	unsigned char const *mask = e + 36;
	unsigned int i, nset = 0;
	double dx = 0, dy = 0;

	if (source >= 256)
		return;
	if (dev_kind[source] == 0)
	{
		xi_scan();
		if (dev_kind[source] == 0)
			dev_kind[source] = -1;
	}
	if (dev_kind[source] != 1)
		return;

	for (i = 0; i < mbytes * 8; i++)
		if (mask[i >> 3] & (1 << (i & 7)))
			nset++;
	/* Past the processed values lie the raw ones: before the desktop's acceleration. */
	unsigned char const *raw = mask + mbytes + nset * 8;
	raw_axis(mask, mbytes, dev_x[source], raw, &dx);
	raw_axis(mask, mbytes, dev_y[source], raw, &dy);

	st.raw_events++;
	st.raw_x += dx < 0 ? -dx : dx;
	core_alone_since = 0;

	if (!raw_on)
	{
		if (!pointer_grabbed || !focused || renderer_vid == NULL)
			return;
		raw_on = 1;
		logmsg("raw mouse on (device %u)", source);
		return;
	}
	acc_x += dx;
	acc_y += dy;
}

static void input_connect(void)
{
	int screen = 0;
	char const *name;
	char const *raw = getenv("KP_RAW_MOUSE");

	xc_state = -1;
	if (!load_xcb())
		return;
	name = (x_XDisplayString != NULL) ? x_XDisplayString(game_dpy) : NULL;
	xc = x_xcb_connect(name, &screen);
	if (xc == NULL || x_xcb_connection_has_error(xc))
	{
		fprintf(stderr, "[kp-compat] no second X connection; focus changes stay unseen\n");
		return;
	}
	xc_state = 1;
	logmsg("second X connection up for focus changes");
	if (raw != NULL && *raw == '0')
		logmsg("raw mouse disabled by KP_RAW_MOUSE=0");
	else
		xi_setup();
}

static void focus_lost(void)
{
	int kc;
	int n = 0;

	for (kc = 0; kc < 256; kc++)
	{
		if (key_down[kc])
		{
			key_down[kc] = 0;
			release_owed[kc] = 1;
			n++;
		}
	}
	releases_owed += n;
	if (n > 0)
		logmsg("window lost focus: releasing %d held key(s)", n);
}

static void input_event(unsigned char const *e)
{
	unsigned int type = e[0] & 0x7f;

	/* Inferior, Pointer, PointerRoot and None are not the window gaining or losing the keyboard. */
	if ((type == KP_FOCUS_IN || type == KP_FOCUS_OUT) && get32(e + 4) == game_window
	    && (e[1] <= 1 || e[1] == 3 || e[1] == 4))
	{
		focused = (type == KP_FOCUS_IN);
		if (!focused)
		{
			focus_lost();
			raw_off("focus lost");
		}
	}
	else if (type == KP_GENERIC_EVENT && xi_opcode != 0 && e[1] == xi_opcode)
		xi_event(e);
}

static void log_stats(void)
{
	long long now = now_ms();

	if (st.since == 0)
		st.since = now;
	if (now - st.since < 3000)
		return;
	if (st.raw_events != 0 || st.core_events != 0)
		logmsg("mouse %s: %d raw events, %d core motions in %d frames (at most %d), "
		       "x travel: raw %.0f, %s %.0f for %.0f of pointer movement",
		       raw_on ? "raw" : "legacy", st.raw_events, st.core_events, st.frames, st.most,
		       st.raw_x, raw_on ? "legacy would sum" : "engine summed", st.engine_x, st.pointer_x);
	memset(&st, 0, sizeof st);
	st.since = now;
}

/* One drain's core motions were all measured against the same centre before any warp. */
static void end_drain(void)
{
	if (st.drain_events == 0)
		return;
	st.frames++;
	if (st.drain_events > st.most)
		st.most = st.drain_events;
	st.engine_x += st.drain_sum_x < 0 ? -st.drain_sum_x : st.drain_sum_x;
	st.pointer_x += st.drain_last_x < 0 ? -st.drain_last_x : st.drain_last_x;
	st.drain_events = 0;
	st.drain_sum_x = st.drain_last_x = 0;
}

static void input_pump(void)
{
	unsigned char *e;

	if (xc_state == 0)
		input_connect();
	if (xc_state != 1)
		return;

	if (focus_window != game_window)
	{
		focus_window = game_window;
		xc_select(focus_window, KP_FOCUS_CHANGE_MASK);
		x_xcb_flush(xc);
		raw_off("new window");
	}
	if (!pointer_grabbed)
		raw_off("pointer released");

	end_drain();
	while ((e = x_xcb_poll_for_event(xc)) != NULL)
	{
		input_event(e);
		free(e);
	}
	if (raw_on && ((int) acc_x != 0 || (int) acc_y != 0))
		motion_owed = 1;
	if (verbose)
		log_stats();

	if (x_xcb_connection_has_error(xc))
	{
		fprintf(stderr, "[kp-compat] lost the second X connection\n");
		xc_state = -1;
		raw_off("connection lost");
	}
}

/* The engine keeps warping under raw input: that is what holds XWayland's pointer lock. */
static void core_motion(struct kp_xkey *m)
{
	double dx;

	if (renderer_vid == NULL)
		return;
	dx = (double) m->x - (double) (renderer_vid->width >> 1);
	st.core_events++;
	st.drain_events++;
	st.drain_sum_x += dx;
	st.drain_last_x = dx;

	if (!raw_on)
		return;
	if (m->x != (int) (renderer_vid->width >> 1) || m->y != (int) (renderer_vid->height >> 1))
	{
		long long now = now_ms();
		if (core_alone_since == 0)
			core_alone_since = now;
		else if (now - core_alone_since >= KP_RAW_STALE_MS)
		{
			raw_off("core motion without raw input");
			return;
		}
	}
	m->x = (int) (renderer_vid->width >> 1);
	m->y = (int) (renderer_vid->height >> 1);
}

static void track_event(void *ev)
{
	struct kp_xkey *k = ev;

	if (k->type < KP_KEY_PRESS || k->type > KP_MOTION_NOTIFY)
		return;
	last_serial = k->serial;
	last_time = k->time;
	if (k->type == KP_MOTION_NOTIFY)
		core_motion(k);
	if ((k->type == KP_KEY_PRESS || k->type == KP_KEY_RELEASE) && k->keycode < 256)
	{
		key_down[k->keycode] = (unsigned char) (k->type == KP_KEY_PRESS);
		key_state[k->keycode] = k->state;
		if (release_owed[k->keycode])
		{
			release_owed[k->keycode] = 0;
			releases_owed--;
		}
	}
}

static void owed_motion(void *dpy, union kp_xevent *ev)
{
	int ix = (int) acc_x;
	int iy = (int) acc_y;

	motion_owed = 0;
	acc_x -= ix;
	acc_y -= iy;

	memset(ev, 0, sizeof *ev);
	ev->xkey.type = KP_MOTION_NOTIFY;
	ev->xkey.serial = last_serial;
	ev->xkey.display = dpy;
	ev->xkey.window = game_window;
	ev->xkey.root = (x_XDefaultRootWindow != NULL) ? x_XDefaultRootWindow(dpy) : 0;
	ev->xkey.time = last_time;
	ev->xkey.x = ev->xkey.x_root = (int) (renderer_vid->width >> 1) + ix;
	ev->xkey.y = ev->xkey.y_root = (int) (renderer_vid->height >> 1) + iy;
	ev->xkey.same_screen = 1;
}

/* The press's state, so XLookupString finds the same keysym for the release. */
static void owed_release(void *dpy, union kp_xevent *ev)
{
	int kc = 0;

	while (kc < 255 && !release_owed[kc])
		kc++;
	release_owed[kc] = 0;
	releases_owed--;

	memset(ev, 0, sizeof *ev);
	ev->xkey.type = KP_KEY_RELEASE;
	ev->xkey.serial = last_serial;
	ev->xkey.display = dpy;
	ev->xkey.window = game_window;
	ev->xkey.root = (x_XDefaultRootWindow != NULL) ? x_XDefaultRootWindow(dpy) : 0;
	ev->xkey.time = last_time;
	ev->xkey.state = key_state[kc];
	ev->xkey.keycode = (unsigned int) kc;
	ev->xkey.same_screen = 1;
}

/* RTLD_NEXT first, so a tool preloaded after us that hooks the same call still runs. */
static void *x11_next(char const *name)
{
	void *f = dlsym(RTLD_NEXT, name);
	if (f == NULL)
	{
		void *x11 = dlopen("libX11.so.6", RTLD_NOW | RTLD_GLOBAL);
		if (x11 != NULL)
			f = dlsym(x11, name);
	}
	return f;
}

/* Xlib reads the socket only once its queue is empty, so that ends the engine's per-frame drain. */
int XPending(void *dpy)
{
	init_real();
	if (real_XPending == NULL)
	{
		real_XPending = x11_next("XPending");
		if (real_XPending == NULL)
			return 0;
	}

	int n = real_XPending(dpy);
	if (dpy != game_dpy)
		return n;
	if (n == 0)
		input_pump();
	return n + releases_owed + motion_owed;
}

/* Our events go out only once the real queue is empty, which never blocks. */
int XNextEvent(void *dpy, void *ev)
{
	init_real();
	if (real_XNextEvent == NULL)
	{
		real_XNextEvent = x11_next("XNextEvent");
		if (real_XNextEvent == NULL)
			return 0;
	}

	if (dpy == game_dpy && (releases_owed > 0 || motion_owed) && x_XEventsQueued != NULL
	    && x_XEventsQueued(dpy, KP_QUEUED_ALREADY) == 0)
	{
		if (releases_owed > 0)
			owed_release(dpy, ev);
		else
			owed_motion(dpy, ev);
		return 0;
	}

	int r = real_XNextEvent(dpy, ev);
	if (dpy == game_dpy)
		track_event(ev);
	return r;
}

/* The renderer names a key by the text this returns, which Ctrl turns into a control code. */
int XLookupString(void *ev, char *buf, int len, unsigned long *keysym, void *status)
{
	static int (*real_XLookupString)(void *, char *, int, unsigned long *, void *);
	struct kp_xkey k = *(struct kp_xkey *) ev;

	init_real();
	if (real_XLookupString == NULL)
	{
		real_XLookupString = x11_next("XLookupString");
		if (real_XLookupString == NULL)
			return 0;
	}
	k.state &= ~KP_CONTROL_MASK;
	return real_XLookupString(&k, buf, len, keysym, status);
}

int XUngrabPointer(void *dpy, KPTime time)
{
	static int (*real_XUngrabPointer)(void *, KPTime);

	init_real();
	if (real_XUngrabPointer == NULL)
	{
		real_XUngrabPointer = x11_next("XUngrabPointer");
		if (real_XUngrabPointer == NULL)
			return 0;
	}
	pointer_grabbed = 0;
	return real_XUngrabPointer(dpy, time);
}


/* ------------------------------------------------------ renderer ownership */
/* The engine loads only a root-owned ref_*.so, and otherwise says "Hardware Device not found". */
static int (*real_xstat)(int, char const *, void *);
static int (*real_xstat64)(int, char const *, void *);
static int (*real_stat)(char const *, void *);

/* offsetof(struct stat, st_uid) on 32-bit glibc. */
#define KP_STAT_UID_OFF   24
#define KP_STAT64_UID_OFF 24

static int is_renderer(char const *path)
{
	if (path == NULL)
		return 0;
	char const *base = strrchr(path, '/');
	base = (base != NULL) ? base + 1 : path;
	return strcmp(base, "ref_gl.so") == 0 || strcmp(base, "ref_glx.so") == 0;
}

int __xstat(int ver, char const *path, void *buf)
{
	init_real();
	if (real_xstat == NULL)
		real_xstat = dlsym(RTLD_NEXT, "__xstat");
	if (real_xstat == NULL)
	{
		errno = ENOSYS;
		return -1;
	}

	int r = real_xstat(ver, path, buf);
	if (r == 0 && is_renderer(path) && getenv("KP_NO_ROOT_SPOOF") == NULL)
	{
		*(unsigned int *) ((char *) buf + KP_STAT_UID_OFF) = 0;
		logmsg("reported %s as root-owned", path);
	}
	return r;
}

int __xstat64(int ver, char const *path, void *buf)
{
	init_real();
	if (real_xstat64 == NULL)
		real_xstat64 = dlsym(RTLD_NEXT, "__xstat64");
	if (real_xstat64 == NULL)
	{
		errno = ENOSYS;
		return -1;
	}

	int r = real_xstat64(ver, path, buf);
	if (r == 0 && is_renderer(path) && getenv("KP_NO_ROOT_SPOOF") == NULL)
		*(unsigned int *) ((char *) buf + KP_STAT64_UID_OFF) = 0;
	return r;
}

int stat(char const *path, void *buf)
{
	init_real();
	if (real_stat == NULL)
		real_stat = dlsym(RTLD_NEXT, "stat");
	if (real_stat == NULL)
		return __xstat(3, path, buf);

	int r = real_stat(path, buf);
	if (r == 0 && is_renderer(path) && getenv("KP_NO_ROOT_SPOOF") == NULL)
		*(unsigned int *) ((char *) buf + KP_STAT_UID_OFF) = 0;
	return r;
}


/* ----------------------------------------------------- GL stack alignment */
/* ref_glx.so calls GL on a 4-byte-aligned stack; a libGL built with -march=native faults on it. */
#define GL_STUBS     512
#define GL_STUB_SIZE 16
#define KP_STR_(x) #x
#define KP_STR(x) KP_STR_(x)

static void *gl_targets[GL_STUBS] __attribute__((used));
static int gl_stubs_used;
extern char kp_gl_stubs[] __attribute__((visibility("hidden")));

/* 64 bytes of arguments covers every GL 1.x call: the largest, glMap2d, takes 56. */
__asm__(
	"	.text\n"
	"	.p2align 4\n"
	"	.type kp_gl_stub_common, @function\n"
	"kp_gl_stub_common:\n"
	"	.cfi_startproc\n"
	"	.cfi_def_cfa_offset 8\n"
	"	lea 8(%esp), %eax\n"
	"	test $15, %eax\n"
	"	jnz 1f\n"
	"	pop %eax\n"
	"	.cfi_def_cfa_offset 4\n"
	"	call kp_gl_pc\n"
	"	add $_GLOBAL_OFFSET_TABLE_, %ecx\n"
	"	jmp *gl_targets@GOTOFF(%ecx,%eax,4)\n"
	"1:\n"
	"	.cfi_def_cfa_offset 8\n"
	"	push %ebp\n"
	"	.cfi_def_cfa_offset 12\n"
	"	.cfi_offset %ebp, -12\n"
	"	mov %esp, %ebp\n"
	"	.cfi_def_cfa_register %ebp\n"
	"	and $-16, %esp\n"
	"	sub $64, %esp\n"
	"	.set kp_off, 0\n"
	"	.rept 16\n"
	"	mov 12+kp_off(%ebp), %eax\n"
	"	mov %eax, kp_off(%esp)\n"
	"	.set kp_off, kp_off + 4\n"
	"	.endr\n"
	"	call kp_gl_pc\n"
	"	add $_GLOBAL_OFFSET_TABLE_, %ecx\n"
	"	mov 4(%ebp), %eax\n"
	"	call *gl_targets@GOTOFF(%ecx,%eax,4)\n"
	"	leave\n"
	"	.cfi_def_cfa %esp, 8\n"
	"	.cfi_restore %ebp\n"
	"	lea 4(%esp), %esp\n"
	"	.cfi_def_cfa_offset 4\n"
	"	ret\n"
	"	.cfi_endproc\n"
	"	.size kp_gl_stub_common, .-kp_gl_stub_common\n"
	"kp_gl_pc:\n"
	"	mov (%esp), %ecx\n"
	"	ret\n"
	"	.balign " KP_STR(GL_STUB_SIZE) "\n"
	"	.globl kp_gl_stubs\n"
	"	.hidden kp_gl_stubs\n"
	"kp_gl_stubs:\n"
	"	.set kp_slot, 0\n"
	"	.rept " KP_STR(GL_STUBS) "\n"
	"	.balign " KP_STR(GL_STUB_SIZE) "\n"
	"	push $kp_slot\n"
	"	jmp kp_gl_stub_common\n"
	"	.set kp_slot, kp_slot + 1\n"
	"	.endr\n"
);

/* The renderer looks everything up again on each mode change, so a known target keeps its stub. */
static void *gl_aligned(void *fn)
{
	if (fn == NULL)
		return NULL;
	for (int i = 0; i < gl_stubs_used; i++)
	{
		if (gl_targets[i] == fn)
			return kp_gl_stubs + i * GL_STUB_SIZE;
	}
	if (gl_stubs_used == GL_STUBS)
	{
		logmsg("warning: out of GL stubs; %p runs on the renderer's unaligned stack", fn);
		return fn;
	}
	gl_targets[gl_stubs_used] = fn;
	return kp_gl_stubs + gl_stubs_used++ * GL_STUB_SIZE;
}


/* -------------------------------------------------------- viewport centring */
static void (*real_glViewport)(int, int, int, int);
static void (*real_glScissor)(int, int, int, int);
static void *gl_handle;
static char gl_token;

static void centre_offset(int *dx, int *dy)
{
	*dx = 0;
	*dy = 0;
	if (!game_window_fullscreen || screen_w <= 0 || game_window_w == 0)
		return;
	if ((int) game_window_w < screen_w)
		*dx = (screen_w - (int) game_window_w) / 2;
	if ((int) game_window_h < screen_h)
		*dy = (screen_h - (int) game_window_h) / 2;
}

static void kp_glViewport(int x, int y, int w, int h)
{
	int dx, dy;
	centre_offset(&dx, &dy);
	if (real_glViewport != NULL)
		real_glViewport(x + dx, y + dy, w, h);
}

static void kp_glScissor(int x, int y, int w, int h)
{
	int dx, dy;
	centre_offset(&dx, &dy);
	if (real_glScissor != NULL)
		real_glScissor(x + dx, y + dy, w, h);
}

static int is_gl_library(char const *path)
{
	if (path == NULL)
		return 0;
	char const *base = strrchr(path, '/');
	base = (base != NULL) ? base + 1 : path;
	return strncmp(base, "libGL.so", 8) == 0;
}

static int is_renderer_library(char const *path)
{
	if (path == NULL)
		return 0;
	char const *base = strrchr(path, '/');
	base = (base != NULL) ? base + 1 : path;
	return strncmp(base, "ref_", 4) == 0;
}

/* The live vid_fullscreen: the engine writes config.cfg only when the Options menu closes. */
int GLimp_SetMode(int *pwidth, int *pheight, int mode, int fullscreen)
{
	init_real();
	renderer_fullscreen = (fullscreen != 0);
	if (real_GLimp_SetMode == NULL)
	{
		logmsg("error: the renderer's GLimp_SetMode was never captured");
		return 0;               /* rserr_ok - refusing here would kill the window */
	}
	return real_GLimp_SetMode(pwidth, pheight, mode, fullscreen);
}

/* Realigned here because library constructors run on the caller's stack: LLVM's fault on it. */
__attribute__((force_align_arg_pointer))
void *dlopen(char const *file, int mode)
{
	static void *(*real_dlopen)(char const *, int);

	init_real();
	if (real_dlopen == NULL)
		real_dlopen = dlsym(RTLD_NEXT, "dlopen");
	if (real_dlopen == NULL)
		return NULL;

	void *h = real_dlopen(file, mode);
	/* The renderer is loaded without RTLD_GLOBAL, out of RTLD_NEXT's reach: take its symbols now. */
	if (h != NULL && is_renderer_library(file))
	{
		renderer_vid = dlsym(h, "vid");
		real_GLimp_SetMode = dlsym(h, "GLimp_SetMode");
		if (real_GLimp_SetMode == NULL)
			logmsg("warning: %s exports no GLimp_SetMode; the window will be "
			       "windowed and a mode change will fail", file);
	}
	if (h != NULL && is_gl_library(file))
	{
		gl_handle = h;
		if (getenv("KP_NO_PILLARBOX") == NULL)
		{
			real_glViewport = dlsym(h, "glViewport");
			real_glScissor = dlsym(h, "glScissor");
			if (real_glViewport != NULL)
				logmsg("wrapping glViewport for pillarboxing");
		}
		return &gl_token;          /* the renderer will look symbols up through us */
	}
	return h;
}

void *dlsym(void *handle, char const *symbol)
{
	static void *(*real_dlsym)(void *, char const *);

	if (real_dlsym == NULL)
	{
		/* dlvsym is not interposed here, so it can locate the genuine dlsym. */
		real_dlsym = dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.0");
		if (real_dlsym == NULL)
			return NULL;
	}

	if (handle == &gl_token)
	{
		if (real_glViewport != NULL && strcmp(symbol, "glViewport") == 0)
			return gl_aligned((void *) kp_glViewport);
		if (real_glViewport != NULL && strcmp(symbol, "glScissor") == 0)
			return gl_aligned((void *) kp_glScissor);
		return gl_aligned(real_dlsym(gl_handle, symbol));
	}
	return real_dlsym(handle, symbol);
}

/* Handed our token, glibc's dlclose would read a link_map from whatever follows it in memory. */
int dlclose(void *handle)
{
	static int (*real_dlclose)(void *);

	if (handle == &gl_token)
		return 0;
	if (real_dlclose == NULL)
		real_dlclose = dlsym(RTLD_NEXT, "dlclose");
	if (real_dlclose == NULL)
		return -1;
	return real_dlclose(handle);
}



/*
 * Stream an Annex B HEVC file through /dev/mondrian-video (server mode) and
 * read the decoded NV12 frames back.
 *
 *   mondrian-video-stream [FILE] [EXPECTED_FRAMES]
 *
 * Defaults to /private/var/vm/venus.hevc. One pthread reads frames while the
 * main thread writes access units, so the kernel's two input slots (which
 * block on write) and four-frame output ring never deadlock.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "mondrian_video.h"

static int devfd = -1;
static volatile unsigned got_frames;
static volatile int read_failed;

static ssize_t
read_full(int fd, void *buf, size_t len)
{
	uint8_t *p = buf;
	size_t done = 0;

	while (done < len) {
		ssize_t n = read(fd, p + done, len - done);
		if (n < 0) {
			if (errno == EINTR) {
				continue;
			}
			return -1;
		}
		if (n == 0) {
			break;
		}
		done += (size_t)n;
	}
	return (ssize_t)done;
}

static void *
reader_thread(void *unused)
{
	(void)unused;
	for (;;) {
		struct mv_hdr h;
		uint8_t *data;
		ssize_t n = read_full(devfd, &h, sizeof(h));
		uint64_t sum = 0;
		uint32_t ybytes;

		if (n == 0) {
			break;
		}
		if (n != (ssize_t)sizeof(h) || h.magic != MV_MAGIC) {
			printf("MONDRIAN VIDEO STREAM: bad header n=%zd magic=0x%x\n",
			    n, n == (ssize_t)sizeof(h) ? h.magic : 0);
			read_failed = 1;
			break;
		}
		if (h.data_size == 0 || h.data_size > (16u << 20)) {
			printf("MONDRIAN VIDEO STREAM: bad size %u\n", h.data_size);
			read_failed = 1;
			break;
		}
		data = malloc(h.data_size);
		if (data == NULL) {
			read_failed = 1;
			break;
		}
		n = read_full(devfd, data, h.data_size);
		if (n != (ssize_t)h.data_size) {
			printf("MONDRIAN VIDEO STREAM: short data %zd/%u\n",
			    n, h.data_size);
			free(data);
			read_failed = 1;
			break;
		}
		ybytes = h.stride * h.scanlines;
		if (ybytes > h.data_size) {
			ybytes = h.data_size;
		}
		for (uint32_t i = 0; i < ybytes; i++) {
			sum += data[i];
		}
		printf("MONDRIAN VIDEO STREAM: frame %u %ux%u stride=%u scan=%u "
		    "size=%u flags=0x%x Y[0]=%02x Ymean=%llu\n",
		    h.frame, h.width, h.height, h.stride, h.scanlines,
		    h.data_size, h.flags, data[0],
		    ybytes ? (unsigned long long)(sum / ybytes) : 0ULL);
		fflush(stdout);
		free(data);
		got_frames++;
	}
	return NULL;
}

static uint32_t
split_aus(const uint8_t *p, uint32_t len, uint32_t *offs, uint32_t *lens,
    uint32_t max)
{
	uint32_t pos = 0, sc, au_start = 0, seen_vcl = 0, pending = 0;
	uint32_t count = 0;

	while (pos + 3u < len && !(p[pos] == 0 && p[pos + 1] == 0 &&
	    (p[pos + 2] == 1 || (p[pos + 2] == 0 && p[pos + 3] == 1)))) {
		pos++;
	}
	while (pos + 3u < len) {
		uint32_t nal, type, next, j;

		if (p[pos + 2] == 0) {
			if (pos + 3u >= len || p[pos + 3] != 1) {
				pos++;
				continue;
			}
			sc = 4u;
		} else if (p[pos + 2] == 1) {
			sc = 3u;
		} else {
			pos++;
			continue;
		}
		nal = pos + sc;
		if (nal + 2u >= len) {
			break;
		}
		type = (p[nal] >> 1) & 0x3fu;
		j = nal + 2u;
		next = len;
		while (j + 3u <= len) {
			if (p[j] == 0 && p[j + 1] == 0 && p[j + 2] == 1) {
				next = (j > 0 && p[j - 1] == 0) ? j - 1u : j;
				break;
			}
			j++;
		}
		if (type <= 31u) {
			int first = (nal + 2u < len) &&
			    (p[nal + 2u] & 0x80u) != 0;

			if (seen_vcl && first) {
				uint32_t b = pending != 0 ? pending : pos;

				if (b > au_start && count < max) {
					offs[count] = au_start;
					lens[count] = b - au_start;
					count++;
				}
				au_start = b;
				pending = 0;
				seen_vcl = 0;
			}
			seen_vcl = 1;
		} else if (seen_vcl && pending == 0) {
			pending = pos;
		}
		pos = next;
	}
	if (seen_vcl && au_start < len && count < max) {
		offs[count] = au_start;
		lens[count] = len - au_start;
		count++;
	}
	if (count == 0) {
		offs[0] = 0;
		lens[0] = len;
		count = 1;
	}
	return count;
}

int
main(int argc, char **argv)
{
	const char *path = argc > 1 ? argv[1] : "/private/var/mobile/venus.hevc";
	unsigned want = argc > 2 ? (unsigned)strtoul(argv[2], NULL, 0) : 0;
	struct mv_open_req req;
	uint8_t *buf;
	uint32_t *offs, *lens;
	uint32_t count, i;
	off_t size;
	ssize_t n;
	pthread_t thread;
	int rc;

	devfd = open("/dev/mondrian-video", O_RDWR);
	if (devfd < 0) {
		printf("MONDRIAN VIDEO STREAM: open failed errno %d\n", errno);
		return 1;
	}
	memset(&req, 0, sizeof(req));
	req.codec = MV_CODEC_HEVC;
	req.width = 1280;
	req.height = 720;
	rc = ioctl(devfd, MV_IOC_OPEN, &req);
	if (rc != 0) {
		printf("MONDRIAN VIDEO STREAM: OPEN failed errno %d\n", errno);
		return 1;
	}
	printf("MONDRIAN VIDEO STREAM: open ok\n");

	buf = malloc(4u << 20);
	offs = malloc(256u * sizeof(*offs));
	lens = malloc(256u * sizeof(*lens));
	if (buf == NULL || offs == NULL || lens == NULL) {
		printf("MONDRIAN VIDEO STREAM: malloc failed\n");
		return 1;
	}
	{
		int fd = open(path, O_RDONLY);
		if (fd < 0) {
			printf("MONDRIAN VIDEO STREAM: no input %s errno %d\n",
			    path, errno);
			return 1;
		}
		n = read(fd, buf, 4u << 20);
		close(fd);
		if (n <= 0) {
			printf("MONDRIAN VIDEO STREAM: read input failed\n");
			return 1;
		}
		size = n;
	}
	count = split_aus(buf, (uint32_t)size, offs, lens, 256);
	printf("MONDRIAN VIDEO STREAM: input %ld bytes -> %u AUs\n",
	    (long)size, count);

	if (pthread_create(&thread, NULL, reader_thread, NULL) != 0) {
		printf("MONDRIAN VIDEO STREAM: pthread_create failed\n");
		return 1;
	}
	for (i = 0; i < count; i++) {
		ssize_t off = 0;

		while (off < (ssize_t)lens[i]) {
			n = write(devfd, buf + offs[i] + off,
			    lens[i] - (size_t)off);
			if (n <= 0) {
				printf("MONDRIAN VIDEO STREAM: write AU %u failed "
				    "errno %d\n", i, errno);
				ioctl(devfd, MV_IOC_EOS);
				pthread_join(thread, NULL);
				return 1;
			}
			off += n;
		}
		printf("MONDRIAN VIDEO STREAM: wrote AU %u (%u bytes)\n", i,
		    lens[i]);
		fflush(stdout);
	}
	rc = ioctl(devfd, MV_IOC_EOS);
	printf("MONDRIAN VIDEO STREAM: EOS rc=%d errno=%d\n", rc, errno);
	if (want != 0) {
		for (int secs = 0; got_frames < want && !read_failed &&
		    secs < 30; secs++) {
			sleep(1);
		}
	}
	ioctl(devfd, MV_IOC_CLOSE);
	pthread_join(thread, NULL);
	printf("MONDRIAN VIDEO STREAM: done frames=%u expected=%u%s\n",
	    got_frames, want, read_failed ? " READ_FAILED" : "");
	close(devfd);
	return got_frames == count && !read_failed ? 0 : 2;
}

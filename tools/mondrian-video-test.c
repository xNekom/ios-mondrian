/*
 * Read decoded NV12 frames from /dev/mondrian-video and verify their layout.
 *
 * The kernel worker reads /private/var/vm/venus.hevc, captures filled raw
 * slots when mondrianvideo=1, and the device serializes each frame as a
 * 32-byte header followed by NV12 pixels. This client prints one line per
 * frame: geometry, size, and checksum/mean of the Y plane.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MV_MAGIC 0x56494445u /* "VIDE" */

struct mv_hdr {
	uint32_t magic, frame, width, height;
	uint32_t stride, scanlines, data_size, flags;
};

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

int
main(int argc, char **argv)
{
	int fd, waited = 0;
	unsigned frames = 0;
	unsigned want = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 8;

	fd = open("/dev/mondrian-video", O_RDONLY);
	if (fd < 0) {
		printf("MONDRIAN VIDEO TEST: open failed errno %d\n", errno);
		return 1;
	}
	printf("MONDRIAN VIDEO TEST: open ok\n");
	for (;;) {
		struct mv_hdr h;
		uint8_t *data;
		ssize_t n = read_full(fd, &h, sizeof(h));

		if (n == 0) {
			if (++waited > 45) {
				printf("MONDRIAN VIDEO TEST: no frames after %d s\n",
				    waited - 1);
				break;
			}
			sleep(1);
			continue;
		}
		if (n != (ssize_t)sizeof(h) || h.magic != MV_MAGIC) {
			printf("MONDRIAN VIDEO TEST: bad header n=%zd magic=0x%x\n",
			    n, h.magic);
			break;
		}
		if (h.data_size == 0 || h.data_size > (16u << 20)) {
			printf("MONDRIAN VIDEO TEST: bad size %u\n", h.data_size);
			break;
		}
		data = malloc(h.data_size);
		if (data == NULL) {
			printf("MONDRIAN VIDEO TEST: malloc failed\n");
			break;
		}
		n = read_full(fd, data, h.data_size);
		if (n != (ssize_t)h.data_size) {
			printf("MONDRIAN VIDEO TEST: short data %zd/%u\n", n,
			    h.data_size);
			free(data);
			break;
		}
		uint64_t sum = 0;
		uint32_t ybytes = h.stride * h.scanlines;
		for (uint32_t i = 0; i < ybytes && i < h.data_size; i++) {
			sum += data[i];
		}
		printf("MONDRIAN VIDEO TEST: frame %u %ux%u stride=%u scan=%u "
		    "size=%u flags=0x%x Y[0]=%02x Ymean=%llu\n",
		    h.frame, h.width, h.height, h.stride, h.scanlines,
		    h.data_size, h.flags, data[0],
		    ybytes != 0 ? (unsigned long long)(sum / ybytes) : 0ULL);
		fflush(stdout);
		free(data);
		frames++;
		if (frames >= want) {
			break;
		}
	}
	printf("MONDRIAN VIDEO TEST: done frames=%u\n", frames);
	close(fd);
	return frames != 0 ? 0 : 2;
}

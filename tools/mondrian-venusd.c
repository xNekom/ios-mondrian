/*
 * mondrian-venusd: the userspace decode daemon for /dev/mondrian-video.
 *
 * Implements the venusd socket protocol (research/donors/video/venus_proto.h,
 * DenialOfGravity/ios-redfin MIT) on top of the kernel streaming decode
 * service in xnu patch 0420, so the unmodified ws-vtvenus VideoToolbox
 * decoder plugin can drive the Venus hardware.
 *
 * Supported: OPEN (HEVC only; H.264 is refused so VideoToolbox falls back to
 * the Apple software decoder), FRAME, EOS, CLOSE, DECODED, EOS_DONE, ERROR,
 * CREDIT/UNCREDIT (credits are always returned -ENOTSUP, the socket copy path).
 * Zero-copy IOSurface placement is left for a later step.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "venus_proto.h"
#include "mondrian_video.h"

#ifndef VENUSD_SOCK
#define VENUSD_SOCK "/private/var/tmp/venusd.sock"
#endif

#define MAX_INPUT_META 4096

struct input_meta {
	uint64_t pts;
	uint32_t seq;
};

static int devfd = -1;
static int connfd = -1;
static pthread_mutex_t send_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t meta_mu = PTHREAD_MUTEX_INITIALIZER;
static struct input_meta meta[MAX_INPUT_META];
static uint32_t meta_head, meta_tail;
static volatile int reader_stop;
static volatile int reader_done;
static volatile int reader_failed;
static volatile unsigned frames_sent;
static pthread_t reader;

static int
send_all(int fd, const void *buf, size_t len)
{
	const uint8_t *p = buf;

	while (len > 0) {
		ssize_t n = send(fd, p, len, 0);
		if (n < 0) {
			if (errno == EINTR) {
				continue;
			}
			return -1;
		}
		p += n;
		len -= (size_t)n;
	}
	return 0;
}

static int
send_msg(int fd, const struct venusd_msg *m, const void *payload)
{
	int rc;

	pthread_mutex_lock(&send_mu);
	rc = send_all(fd, m, sizeof(*m));
	if (rc == 0 && m->len != 0 && payload != NULL) {
		rc = send_all(fd, payload, m->len);
	}
	pthread_mutex_unlock(&send_mu);
	return rc;
}

static ssize_t
recv_full(int fd, void *buf, size_t len)
{
	uint8_t *p = buf;
	size_t done = 0;

	while (done < len) {
		ssize_t n = recv(fd, p + done, len - done, 0);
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

static int
frame_read_full(void *buf, size_t len)
{
	uint8_t *p = buf;
	size_t done = 0;

	while (done < len) {
		ssize_t n = read(devfd, p + done, len - done);
		if (n < 0) {
			if (errno == EINTR) {
				continue;
			}
			return -1;
		}
		if (n == 0) {
			/* EOS done: the kernel read returns 0 bytes. Returning 0
			 * here would leave the previous header in h and resend the
			 * last frame in a tight loop. */
			return -1;
		}
		done += (size_t)n;
	}
	return 0;
}

static void *
frame_reader(void *unused)
{
	(void)unused;
	while (!reader_stop) {
		struct mv_hdr h;
		struct venusd_msg m;
		struct input_meta im;
		uint8_t *data;
		int rc, kfd;

		rc = frame_read_full(&h, sizeof(h));
		if (rc != 0) {
			break;
		}
		if (h.magic != MV_MAGIC || h.data_size == 0 ||
		    h.data_size > (16u << 20)) {
			reader_failed = 1;
			break;
		}
		data = malloc(h.data_size);
		if (data == NULL) {
			reader_failed = 1;
			break;
		}
		rc = frame_read_full(data, h.data_size);
		if (rc != 0) {
			free(data);
			reader_failed = 1;
			break;
		}
		pthread_mutex_lock(&meta_mu);
		if (meta_head == meta_tail) {
			im.pts = 0;
			im.seq = frames_sent;
		} else {
			im = meta[meta_head % MAX_INPUT_META];
			meta_head++;
		}
		pthread_mutex_unlock(&meta_mu);
		memset(&m, 0, sizeof(m));
		m.magic = VENUSD_MAGIC;
		m.type = VD_DECODED;
		m.version = VENUSD_VERSION;
		m.len = h.data_size;
		m.status = 0;
		m.pts = im.pts;
		m.flags = h.flags;
		m.width = h.width;
		m.height = h.height;
		m.stride = h.stride;
		m.scanlines = h.scanlines;
		m.crop_x = 0;
		m.crop_y = 0;
		m.filled = h.data_size;
		m.pic_type = 0;
		m.seq = im.seq;
		m.fbd_w = h.width;
		m.fbd_h = h.height;
		m.fbd_x = 0;
		m.fbd_y = 0;
		kfd = connfd;
		if (send_msg(kfd, &m, data) != 0) {
			free(data);
			reader_failed = 1;
			break;
		}
		free(data);
		frames_sent++;
	}
	reader_done = 1;
	return NULL;
}

static int
start_session(const struct venusd_msg *req)
{
	struct mv_open_req r;

	memset(&r, 0, sizeof(r));
	if (req->codec == VD_CODEC_HEVC) {
		r.codec = MV_CODEC_HEVC;
	} else if (req->codec == VD_CODEC_H264 || req->codec == 0) {
		return -ENOTSUP;
	} else {
		return -EINVAL;
	}
	r.width = req->width;
	r.height = req->height;
	if (ioctl(devfd, MV_IOC_OPEN, &r) != 0) {
		return -errno;
	}
	return 0;
}

static int
stop_session(void)
{
	if (devfd >= 0) {
		(void)ioctl(devfd, MV_IOC_CLOSE);
	}
	if (reader_done == 0) {
		/* The kernel returns EOF/error once the session stops. */
		for (int i = 0; i < 200 && !reader_done; i++) {
			usleep(5000);
		}
	}
	if (reader_done && !reader_stop) {
		pthread_join(reader, NULL);
	} else if (!reader_done) {
		reader_stop = 1;
		pthread_join(reader, NULL);
	}
	reader_stop = 0;
	reader_done = 0;
	reader_failed = 0;
	return 0;
}

static void
send_error(int fd, int32_t status, uint32_t seq)
{
	struct venusd_msg m;

	memset(&m, 0, sizeof(m));
	m.magic = VENUSD_MAGIC;
	m.type = VD_ERROR;
	m.version = VENUSD_VERSION;
	m.status = status;
	m.seq = seq;
	(void)send_msg(fd, &m, NULL);
}

static void
serve_client(int fd)
{
	int active = 0, eos = 0;
	int rc = 0;

	connfd = fd;
	reader_done = 1;
	printf("mondrian-venusd: client connected pid %d\n", (int)getpid());
	fflush(stdout);
	for (;;) {
		struct venusd_msg m;
		uint8_t *payload = NULL;
		struct venusd_msg r;

		ssize_t n = recv_full(fd, &m, sizeof(m));
		if (n != (ssize_t)sizeof(m)) {
			break;
		}
		if (m.type != VD_FRAME) {
			printf("mondrian-venusd: msg type %u len %u seq %u codec %u %ux%u\n",
			    m.type, m.len, m.seq, m.codec, m.width, m.height);
			fflush(stdout);
		}
		if (m.magic != VENUSD_MAGIC || m.len > VENUSD_MAX_AU) {
			break;
		}
		if (m.len != 0) {
			payload = malloc(m.len);
			if (payload == NULL) {
				break;
			}
			if (recv_full(fd, payload, m.len) != (ssize_t)m.len) {
				free(payload);
				break;
			}
		}
		rc = 0;
		switch (m.type) {
		case VD_OPEN:
			if (active) {
				rc = -EBUSY;
			} else {
				rc = start_session(&m);
				if (rc == 0) {
					active = 1;
					eos = 0;
					meta_head = meta_tail = 0;
					frames_sent = 0;
					reader_stop = 0;
					reader_failed = 0;
					reader_done = 0;
					if (pthread_create(&reader, NULL, frame_reader,
					    NULL) != 0) {
						(void)ioctl(devfd, MV_IOC_CLOSE);
						active = 0;
						reader_done = 1;
						rc = -EIO;
					}
				}
			}
			break;
		case VD_FRAME:
			if (!active || eos) {
				rc = -EINVAL;
				break;
			}
			pthread_mutex_lock(&meta_mu);
			if (meta_tail - meta_head < MAX_INPUT_META) {
				meta[meta_tail % MAX_INPUT_META].pts = m.pts;
				meta[meta_tail % MAX_INPUT_META].seq = m.seq;
				meta_tail++;
			}
			pthread_mutex_unlock(&meta_mu);
			if (payload == NULL || m.len == 0) {
				rc = -EINVAL;
				break;
			}
			{
				size_t off = 0;
				while (off < m.len) {
					ssize_t w = write(devfd, payload + off,
					    m.len - off);
					if (w <= 0) {
						rc = -EIO;
						break;
					}
					off += (size_t)w;
				}
			}
			if (rc != 0) {
				send_error(fd, rc, m.seq);
				active = 0;
				stop_session();
			}
			break;
		case VD_CREDIT:
			memset(&r, 0, sizeof(r));
			r.magic = VENUSD_MAGIC;
			r.type = VD_UNCREDIT;
			r.version = VENUSD_VERSION;
			r.status = -ENOTSUP;
			r.surface = m.surface;
			r.width = m.width;
			r.height = m.height;
			(void)send_msg(fd, &r, NULL);
			break;
		case VD_UNCREDIT:
			memset(&r, 0, sizeof(r));
			r.magic = VENUSD_MAGIC;
			r.type = VD_UNCREDIT;
			r.version = VENUSD_VERSION;
			r.frames = 0;
			(void)send_msg(fd, &r, NULL);
			break;
		case VD_EOS:
			if (!active || eos) {
				rc = -EINVAL;
				break;
			}
			eos = 1;
			(void)ioctl(devfd, MV_IOC_EOS);
			for (int i = 0; i < 30000 && !reader_done; i++) {
				usleep(1000);
			}
			memset(&r, 0, sizeof(r));
			r.magic = VENUSD_MAGIC;
			r.type = VD_EOS_DONE;
			r.version = VENUSD_VERSION;
			r.status = reader_failed ? -EIO : 0;
			r.frames = frames_sent;
			(void)send_msg(fd, &r, NULL);
			break;
		case VD_CLOSE:
			if (active || !reader_done) {
				stop_session();
			}
			active = 0;
			eos = 0;
			memset(&r, 0, sizeof(r));
			r.magic = VENUSD_MAGIC;
			r.type = VD_CLOSE;
			r.version = VENUSD_VERSION;
			r.frames = frames_sent;
			(void)send_msg(fd, &r, NULL);
			break;
		default:
			rc = -EINVAL;
			break;
		}
		if (m.type == VD_OPEN) {
			memset(&r, 0, sizeof(r));
			r.magic = VENUSD_MAGIC;
			r.type = VD_OPEN;
			r.version = VENUSD_VERSION;
			r.status = rc;
			r.codec = m.codec;
			r.width = m.width;
			r.height = m.height;
			(void)send_msg(fd, &r, NULL);
		}
		free(payload);
		if (reader_failed && active) {
			send_error(fd, -EIO, 0);
			stop_session();
			active = 0;
		}
	}
	if (active || !reader_done) {
		stop_session();
	}
	printf("mondrian-venusd: client disconnected frames %u\n", frames_sent);
	fflush(stdout);
	connfd = -1;
}

int
main(int argc, char **argv)
{
	const char *sockpath = VENUSD_SOCK;
	struct sockaddr_un sun;
	int sfd;

	if (argc > 1) {
		sockpath = argv[1];
	}
	signal(SIGPIPE, SIG_IGN);
	devfd = open("/dev/mondrian-video", O_RDWR);
	if (devfd < 0) {
		fprintf(stderr, "mondrian-venusd: open video node: %s\n",
		    strerror(errno));
		return 1;
	}
	unlink(sockpath);
	sfd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (sfd < 0) {
		fprintf(stderr, "mondrian-venusd: socket: %s\n", strerror(errno));
		return 1;
	}
	memset(&sun, 0, sizeof(sun));
	sun.sun_family = AF_UNIX;
	if (strlen(sockpath) >= sizeof(sun.sun_path)) {
		fprintf(stderr, "mondrian-venusd: socket path too long\n");
		return 1;
	}
	strcpy(sun.sun_path, sockpath);
	if (bind(sfd, (struct sockaddr *)&sun, sizeof(sun)) != 0) {
		fprintf(stderr, "mondrian-venusd: bind %s: %s\n", sockpath,
		    strerror(errno));
		return 1;
	}
	chmod(sockpath, 0666);
	if (listen(sfd, 4) != 0) {
		fprintf(stderr, "mondrian-venusd: listen: %s\n", strerror(errno));
		return 1;
	}
	printf("mondrian-venusd: listening on %s\n", sockpath);
	fflush(stdout);
	for (;;) {
		int cfd = accept(sfd, NULL, NULL);
		if (cfd < 0) {
			if (errno == EINTR) {
				continue;
			}
			break;
		}
		serve_client(cfd);
		close(cfd);
	}
	return 0;
}

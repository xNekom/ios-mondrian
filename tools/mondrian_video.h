/*
 * /dev/mondrian-video ABI.
 *
 * Probe capture mode (mondrianvenus=1 mondrianvideo=1): read() returns the
 * frames captured by the boot probe as a 32-byte mv_hdr followed by NV12.
 * Server mode (mondrianvideo=1 without mondrianvenus=1): MV_IOC_OPEN starts a
 * decode session, each write() is one Annex B access unit, MV_IOC_EOS flushes
 * and read() returns decoded frames in display order with the same header.
 */
#ifndef MONDRIAN_VIDEO_H
#define MONDRIAN_VIDEO_H

#include <stdint.h>
#include <sys/ioccom.h>

#define MV_MAGIC 0x56494445u /* "VIDE" */

struct mv_hdr {
	uint32_t magic, frame, width, height;
	uint32_t stride, scanlines, data_size, flags;
};

struct mv_open_req {
	uint32_t codec, width, height;
};

struct mv_geom {
	uint32_t width, height, stride, scanlines;
};

#define MV_IOC_OPEN  _IOW('V', 1, struct mv_open_req)
#define MV_IOC_EOS   _IO('V', 2)
#define MV_IOC_CLOSE _IO('V', 3)
#define MV_IOC_GEOM  _IOR('V', 4, struct mv_geom)

#define MV_CODEC_H264 1u
#define MV_CODEC_HEVC 2u

#endif

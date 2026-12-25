// SPDX-License-Identifier: GPL-2.0-only
/*
 * V4L2 stateful M2M encode + decode verification for Exynos9820 MFCv13
 * (auto-discovers s5p-mfc-dec and s5p-mfc-enc, or takes [dec_dev enc_dev]).
 */

#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define MAX_CHUNKS 64
#define MAX_CAP_BUFS 32

struct bs_chunk {
	uint8_t *data;
	size_t len;
};

static int xioctl(int fd, unsigned long req, void *arg)
{
	int r;

	do {
		r = ioctl(fd, req, arg);
	} while (r == -1 && errno == EINTR);
	return r;
}

static double now_sec(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec * 1e-9;
}

/* Fill an NV12M frame with 4 vertical luma/chroma bars that shift per index. */
static void fill_nv12_bars(uint8_t *y, uint32_t y_stride, uint8_t *uv,
			   uint32_t uv_stride, int w, int h, int idx)
{
	static const uint8_t y_bars[4] = { 235, 160, 90, 32 };
	int bar_w = w / 4;

	if (bar_w < 16)
		bar_w = 16;

	for (int r = 0; r < h; r++) {
		uint8_t *row = y + (size_t)r * y_stride;

		for (int c = 0; c < w; c++) {
			int bar = ((c + idx * 32) / bar_w) & 3;

			row[c] = y_bars[bar];
		}
	}
	for (int r = 0; r < h / 2; r++) {
		uint8_t *row = uv + (size_t)r * uv_stride;

		for (int c = 0; c < w; c += 2) {
			int bar = ((c + idx * 32) / bar_w) & 3;

			row[c] = (bar & 1) ? 180 : 80;
			row[c + 1] = (bar & 2) ? 180 : 80;
		}
	}
}

static int verify_bar_samples(const uint8_t *y, int w, int frame_idx)
{
	static const uint8_t expected[4] = { 235, 160, 90, 32 };
	int bar_w = w / 4;

	if (bar_w < 16)
		bar_w = 16;

	for (int b = 0; b < 4; b++) {
		int x = b * bar_w + bar_w / 2;
		int bar = ((x + frame_idx * 32) / bar_w) & 3;
		uint8_t got = y[x];
		uint8_t exp = expected[bar];
		int diff = abs((int)got - (int)exp);

		if (diff > 20) {
			fprintf(stderr,
				"bar %d mismatch at x=%d: got=%u expected~=%u\n",
				b, x, got, exp);
			return -1;
		}
	}
	return 0;
}

static int run_encode(const char *dev_path, uint32_t codec_fourcc,
		      const char *name, int w, int h, int nframes,
		      int joined_hdr, struct bs_chunk *chunks, int *nchunks)
{
	int fd = open(dev_path, O_RDWR);
	void *out_map[2][2] = { { 0 } };
	uint32_t out_sz[2][2] = { { 0 } };
	void *cap_map[2] = { 0 };
	uint32_t cap_sz[2] = { 0 };
	struct v4l2_format fmt_out = { 0 };
	struct v4l2_format fmt_cap = { 0 };
	struct v4l2_requestbuffers req_out = {
		.count = 2,
		.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE,
		.memory = V4L2_MEMORY_MMAP,
	};
	struct v4l2_requestbuffers req_cap = {
		.count = 2,
		.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE,
		.memory = V4L2_MEMORY_MMAP,
	};
	int type, rc = -1;
	int c = 0;
	double t0;

	if (fd < 0) {
		perror("open encoder");
		return -1;
	}

	if (joined_hdr) {
		struct v4l2_control hdr_ctrl = {
			.id = V4L2_CID_MPEG_VIDEO_HEADER_MODE,
			.value = V4L2_MPEG_VIDEO_HEADER_MODE_JOINED_WITH_1ST_FRAME,
		};

		if (xioctl(fd, VIDIOC_S_CTRL, &hdr_ctrl) < 0) {
			perror("enc S_CTRL HEADER_MODE");
			goto out;
		}
	}

	fmt_out.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	fmt_out.fmt.pix_mp.width = w;
	fmt_out.fmt.pix_mp.height = h;
	fmt_out.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV12M;
	fmt_out.fmt.pix_mp.num_planes = 2;
	if (xioctl(fd, VIDIOC_S_FMT, &fmt_out) < 0) {
		perror("enc S_FMT OUT");
		goto out;
	}

	fmt_cap.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	fmt_cap.fmt.pix_mp.width = w;
	fmt_cap.fmt.pix_mp.height = h;
	fmt_cap.fmt.pix_mp.pixelformat = codec_fourcc;
	fmt_cap.fmt.pix_mp.num_planes = 1;
	fmt_cap.fmt.pix_mp.plane_fmt[0].sizeimage = 4 * 1024 * 1024;
	if (xioctl(fd, VIDIOC_S_FMT, &fmt_cap) < 0) {
		perror("enc S_FMT CAP");
		goto out;
	}

	if (xioctl(fd, VIDIOC_REQBUFS, &req_out) < 0 ||
	    xioctl(fd, VIDIOC_REQBUFS, &req_cap) < 0) {
		perror("enc REQBUFS");
		goto out;
	}

	for (unsigned int i = 0; i < req_out.count; i++) {
		struct v4l2_plane planes[2] = { 0 };
		struct v4l2_buffer buf = {
			.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE,
			.memory = V4L2_MEMORY_MMAP,
			.index = i,
			.length = 2,
			.m.planes = planes,
		};

		if (xioctl(fd, VIDIOC_QUERYBUF, &buf) < 0) {
			perror("enc QUERYBUF OUT");
			goto out;
		}
		for (int p = 0; p < 2; p++) {
			out_sz[i][p] = planes[p].length;
			out_map[i][p] = mmap(NULL, planes[p].length,
					     PROT_READ | PROT_WRITE, MAP_SHARED,
					     fd, planes[p].m.mem_offset);
			if (out_map[i][p] == MAP_FAILED) {
				out_map[i][p] = NULL;
				goto out;
			}
		}
	}

	for (unsigned int i = 0; i < req_cap.count; i++) {
		struct v4l2_plane planes[1] = { 0 };
		struct v4l2_buffer buf = {
			.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE,
			.memory = V4L2_MEMORY_MMAP,
			.index = i,
			.length = 1,
			.m.planes = planes,
		};

		if (xioctl(fd, VIDIOC_QUERYBUF, &buf) < 0) {
			perror("enc QUERYBUF CAP");
			goto out;
		}
		cap_sz[i] = planes[0].length;
		cap_map[i] = mmap(NULL, planes[0].length,
				  PROT_READ | PROT_WRITE, MAP_SHARED,
				  fd, planes[0].m.mem_offset);
		if (cap_map[i] == MAP_FAILED) {
			cap_map[i] = NULL;
			goto out;
		}
		if (xioctl(fd, VIDIOC_QBUF, &buf) < 0) {
			perror("enc QBUF CAP");
			goto out;
		}
	}

	type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	if (xioctl(fd, VIDIOC_STREAMON, &type) < 0) {
		perror("enc STREAMON CAP");
		goto out;
	}
	type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	if (xioctl(fd, VIDIOC_STREAMON, &type) < 0) {
		perror("enc STREAMON OUT");
		goto out;
	}

	t0 = now_sec();
	for (int f = 0; f < nframes && c < MAX_CHUNKS; f++) {
		int idx = f % req_out.count;
		struct v4l2_plane planes[2] = { 0 };
		struct v4l2_buffer buf = {
			.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE,
			.memory = V4L2_MEMORY_MMAP,
			.index = idx,
			.length = 2,
			.m.planes = planes,
		};
		struct v4l2_plane cplanes[1] = { 0 };
		struct v4l2_buffer cbuf = {
			.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE,
			.memory = V4L2_MEMORY_MMAP,
			.length = 1,
			.m.planes = cplanes,
		};
		struct v4l2_plane dplanes[2] = { 0 };
		struct v4l2_buffer dbuf = {
			.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE,
			.memory = V4L2_MEMORY_MMAP,
			.length = 2,
			.m.planes = dplanes,
		};
		uint32_t got;

		fill_nv12_bars(out_map[idx][0],
			       fmt_out.fmt.pix_mp.plane_fmt[0].bytesperline,
			       out_map[idx][1],
			       fmt_out.fmt.pix_mp.plane_fmt[1].bytesperline,
			       w, h, f);
		planes[0].bytesused = fmt_out.fmt.pix_mp.plane_fmt[0].sizeimage;
		planes[1].bytesused = fmt_out.fmt.pix_mp.plane_fmt[1].sizeimage;
		if (xioctl(fd, VIDIOC_QBUF, &buf) < 0) {
			perror("enc QBUF OUT");
			goto out_streamoff;
		}
		if (xioctl(fd, VIDIOC_DQBUF, &cbuf) < 0) {
			perror("enc DQBUF CAP");
			goto out_streamoff;
		}
		got = cplanes[0].bytesused;
		chunks[c].data = malloc(got);
		if (!chunks[c].data)
			goto out_streamoff;
		memcpy(chunks[c].data, cap_map[cbuf.index], got);
		chunks[c].len = got;
		c++;

		cplanes[0].bytesused = 0;
		if (xioctl(fd, VIDIOC_QBUF, &cbuf) < 0 ||
		    xioctl(fd, VIDIOC_DQBUF, &dbuf) < 0) {
			perror("enc requeue/DQBUF OUT");
			goto out_streamoff;
		}
	}

	*nchunks = c;
	printf("[%s %dx%d enc] %d chunks in %.3fs\n",
	       name, w, h, c, now_sec() - t0);
	rc = 0;

out_streamoff:
	type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	xioctl(fd, VIDIOC_STREAMOFF, &type);
	type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	xioctl(fd, VIDIOC_STREAMOFF, &type);
out:
	for (unsigned int i = 0; i < req_out.count; i++)
		for (int p = 0; p < 2; p++)
			if (out_map[i][p])
				munmap(out_map[i][p], out_sz[i][p]);
	for (unsigned int i = 0; i < req_cap.count; i++)
		if (cap_map[i])
			munmap(cap_map[i], cap_sz[i]);
	close(fd);
	return rc;
}

static int run_decode(const char *dev_path, uint32_t codec_fourcc,
		      const char *name, int w, int h, int expected_frames,
		      const struct bs_chunk *chunks, int nchunks)
{
	int fd = open(dev_path, O_RDWR);
	void *out_map[2] = { 0 };
	uint32_t out_sz[2] = { 0 };
	void *cap_map[MAX_CAP_BUFS][2] = { { 0 } };
	uint32_t cap_sz[MAX_CAP_BUFS][2] = { { 0 } };
	struct v4l2_format fmt_out = { 0 };
	struct v4l2_format fmt_cap = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE };
	struct v4l2_requestbuffers req_out = {
		.count = 2,
		.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE,
		.memory = V4L2_MEMORY_MMAP,
	};
	struct v4l2_requestbuffers req_cap = { 0 };
	struct v4l2_plane oplanes[1] = { { .bytesused = chunks[0].len } };
	struct v4l2_buffer obuf = {
		.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE,
		.memory = V4L2_MEMORY_MMAP,
		.index = 0,
		.length = 1,
		.m.planes = oplanes,
	};
	struct v4l2_control ctrl = { .id = V4L2_CID_MIN_BUFFERS_FOR_CAPTURE };
	struct v4l2_decoder_cmd stop_cmd = { .cmd = V4L2_DEC_CMD_STOP };
	struct v4l2_plane dq_op[1] = { 0 };
	struct v4l2_buffer dq_ob = {
		.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE,
		.memory = V4L2_MEMORY_MMAP,
		.length = 1,
		.m.planes = dq_op,
	};
	int min_bufs = 4;
	int decoded = 0;
	int type, rc = -1;
	double t0;

	if (fd < 0) {
		perror("open decoder");
		return -1;
	}

	fmt_out.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	fmt_out.fmt.pix_mp.pixelformat = codec_fourcc;
	fmt_out.fmt.pix_mp.num_planes = 1;
	fmt_out.fmt.pix_mp.plane_fmt[0].sizeimage = 4 * 1024 * 1024;
	if (xioctl(fd, VIDIOC_S_FMT, &fmt_out) < 0) {
		perror("dec S_FMT OUT");
		goto out;
	}

	if (xioctl(fd, VIDIOC_REQBUFS, &req_out) < 0) {
		perror("dec REQBUFS OUT");
		goto out;
	}
	for (unsigned int i = 0; i < req_out.count; i++) {
		struct v4l2_plane planes[1] = { 0 };
		struct v4l2_buffer buf = {
			.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE,
			.memory = V4L2_MEMORY_MMAP,
			.index = i,
			.length = 1,
			.m.planes = planes,
		};

		if (xioctl(fd, VIDIOC_QUERYBUF, &buf) < 0) {
			perror("dec QUERYBUF OUT");
			goto out;
		}
		out_sz[i] = planes[0].length;
		out_map[i] = mmap(NULL, planes[0].length,
				  PROT_READ | PROT_WRITE, MAP_SHARED,
				  fd, planes[0].m.mem_offset);
		if (out_map[i] == MAP_FAILED) {
			out_map[i] = NULL;
			goto out;
		}
	}

	memcpy(out_map[0], chunks[0].data, chunks[0].len);
	if (xioctl(fd, VIDIOC_QBUF, &obuf) < 0) {
		perror("dec QBUF header");
		goto out;
	}
	type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	if (xioctl(fd, VIDIOC_STREAMON, &type) < 0) {
		perror("dec STREAMON OUT");
		goto out;
	}

	for (int i = 0; i < 40; i++) {
		if (xioctl(fd, VIDIOC_G_FMT, &fmt_cap) == 0 &&
		    fmt_cap.fmt.pix_mp.width > 0)
			break;
		usleep(10000);
	}
	if (fmt_cap.fmt.pix_mp.width < (unsigned int)w ||
	    fmt_cap.fmt.pix_mp.height < (unsigned int)h) {
		fprintf(stderr, "[%s %dx%d dec] unexpected CAP fmt %ux%u\n",
			name, w, h, fmt_cap.fmt.pix_mp.width,
			fmt_cap.fmt.pix_mp.height);
		goto out_streamoff;
	}

	if (xioctl(fd, VIDIOC_G_CTRL, &ctrl) == 0 && ctrl.value > 0)
		min_bufs = ctrl.value;
	if (min_bufs + 2 > MAX_CAP_BUFS)
		min_bufs = MAX_CAP_BUFS - 2;

	req_cap.count = min_bufs + 2;
	req_cap.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	req_cap.memory = V4L2_MEMORY_MMAP;
	if (xioctl(fd, VIDIOC_REQBUFS, &req_cap) < 0) {
		perror("dec REQBUFS CAP");
		goto out_streamoff;
	}

	for (unsigned int i = 0; i < req_cap.count; i++) {
		struct v4l2_plane planes[2] = { 0 };
		struct v4l2_buffer buf = {
			.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE,
			.memory = V4L2_MEMORY_MMAP,
			.index = i,
			.length = 2,
			.m.planes = planes,
		};

		if (xioctl(fd, VIDIOC_QUERYBUF, &buf) < 0) {
			perror("dec QUERYBUF CAP");
			goto out_streamoff;
		}
		for (int p = 0; p < 2; p++) {
			cap_sz[i][p] = planes[p].length;
			cap_map[i][p] = mmap(NULL, planes[p].length,
					     PROT_READ | PROT_WRITE, MAP_SHARED,
					     fd, planes[p].m.mem_offset);
			if (cap_map[i][p] == MAP_FAILED) {
				cap_map[i][p] = NULL;
				goto out_streamoff;
			}
		}
		if (xioctl(fd, VIDIOC_QBUF, &buf) < 0) {
			perror("dec QBUF CAP");
			goto out_streamoff;
		}
	}

	type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	if (xioctl(fd, VIDIOC_STREAMON, &type) < 0) {
		perror("dec STREAMON CAP");
		goto out_streamoff;
	}

	t0 = now_sec();
	if (xioctl(fd, VIDIOC_DQBUF, &dq_ob) < 0) {
		perror("dec DQBUF header");
		goto out_streamoff;
	}

	for (int c = 1; c < nchunks; c++) {
		int idx = dq_ob.index;
		struct pollfd dpfd = { .fd = fd, .events = POLLIN };

		memcpy(out_map[idx], chunks[c].data, chunks[c].len);
		oplanes[0].bytesused = chunks[c].len;
		obuf.index = idx;
		if (xioctl(fd, VIDIOC_QBUF, &obuf) < 0 ||
		    xioctl(fd, VIDIOC_DQBUF, &dq_ob) < 0) {
			perror("dec feed frame");
			goto out_streamoff;
		}

		while (poll(&dpfd, 1, 0) > 0 && (dpfd.revents & POLLIN)) {
			struct v4l2_plane planes[2] = { 0 };
			struct v4l2_buffer buf = {
				.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE,
				.memory = V4L2_MEMORY_MMAP,
				.length = 2,
				.m.planes = planes,
			};

			if (xioctl(fd, VIDIOC_DQBUF, &buf) < 0)
				break;
			if (planes[0].bytesused > 0) {
				if (verify_bar_samples(cap_map[buf.index][0],
						       w, decoded) != 0)
					goto out_streamoff;
				decoded++;
			}
			planes[0].bytesused = 0;
			planes[1].bytesused = 0;
			xioctl(fd, VIDIOC_QBUF, &buf);
		}
	}

	xioctl(fd, VIDIOC_DECODER_CMD, &stop_cmd);
	for (int iter = 0; iter < 64; iter++) {
		struct pollfd dpfd = { .fd = fd, .events = POLLIN };
		struct v4l2_plane planes[2] = { 0 };
		struct v4l2_buffer buf = {
			.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE,
			.memory = V4L2_MEMORY_MMAP,
			.length = 2,
			.m.planes = planes,
		};

		if (poll(&dpfd, 1, 500) <= 0)
			break;
		if (xioctl(fd, VIDIOC_DQBUF, &buf) < 0)
			break;
		if (planes[0].bytesused > 0) {
			if (verify_bar_samples(cap_map[buf.index][0],
					       w, decoded) != 0)
				goto out_streamoff;
			decoded++;
		}
		if (buf.flags & V4L2_BUF_FLAG_LAST)
			break;
		planes[0].bytesused = 0;
		planes[1].bytesused = 0;
		xioctl(fd, VIDIOC_QBUF, &buf);
	}

	printf("[%s %dx%d dec] coded=%ux%u min_bufs=%d decoded=%d/%d in %.3fs\n",
	       name, w, h, fmt_cap.fmt.pix_mp.width, fmt_cap.fmt.pix_mp.height,
	       min_bufs, decoded, expected_frames, now_sec() - t0);
	rc = (decoded == expected_frames) ? 0 : -1;

out_streamoff:
	type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	xioctl(fd, VIDIOC_STREAMOFF, &type);
	type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	xioctl(fd, VIDIOC_STREAMOFF, &type);
out:
	for (unsigned int i = 0; i < req_out.count; i++)
		if (out_map[i])
			munmap(out_map[i], out_sz[i]);
	for (unsigned int i = 0; i < req_cap.count; i++)
		for (int p = 0; p < 2; p++)
			if (cap_map[i][p])
				munmap(cap_map[i][p], cap_sz[i][p]);
	close(fd);
	return rc;
}

static int run_encode_eos_empty_dst(const char *dev_path)
{
	int fd = open(dev_path, O_RDWR);
	struct v4l2_format fmt_out = { 0 };
	struct v4l2_format fmt_cap = { 0 };
	struct v4l2_requestbuffers req_out = {
		.count = 2,
		.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE,
		.memory = V4L2_MEMORY_MMAP,
	};
	struct v4l2_requestbuffers req_cap = {
		.count = 1,
		.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE,
		.memory = V4L2_MEMORY_MMAP,
	};
	struct v4l2_plane oplanes[2] = { 0 };
	struct v4l2_buffer obuf = {
		.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE,
		.memory = V4L2_MEMORY_MMAP,
		.index = 0,
		.length = 2,
		.m.planes = oplanes,
	};
	struct v4l2_plane cplanes[1] = { 0 };
	struct v4l2_buffer cbuf = {
		.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE,
		.memory = V4L2_MEMORY_MMAP,
		.index = 0,
		.length = 1,
		.m.planes = cplanes,
	};
	struct v4l2_control hdr_ctrl = {
		.id = V4L2_CID_MPEG_VIDEO_HEADER_MODE,
		.value = V4L2_MPEG_VIDEO_HEADER_MODE_JOINED_WITH_1ST_FRAME,
	};
	struct v4l2_encoder_cmd stop_cmd = { .cmd = V4L2_ENC_CMD_STOP };
	struct pollfd pfd = { 0 };
	int type, rc = -1;

	if (fd < 0) {
		perror("open encoder");
		return -1;
	}

	if (xioctl(fd, VIDIOC_S_CTRL, &hdr_ctrl) < 0) {
		perror("eos S_CTRL HEADER_MODE");
		goto out;
	}

	fmt_out.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	fmt_out.fmt.pix_mp.width = 320;
	fmt_out.fmt.pix_mp.height = 240;
	fmt_out.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV12M;
	fmt_out.fmt.pix_mp.num_planes = 2;
	if (xioctl(fd, VIDIOC_S_FMT, &fmt_out) < 0) {
		perror("eos S_FMT OUT");
		goto out;
	}

	fmt_cap.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	fmt_cap.fmt.pix_mp.width = 320;
	fmt_cap.fmt.pix_mp.height = 240;
	fmt_cap.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_H264;
	fmt_cap.fmt.pix_mp.num_planes = 1;
	fmt_cap.fmt.pix_mp.plane_fmt[0].sizeimage = 1024 * 1024;
	if (xioctl(fd, VIDIOC_S_FMT, &fmt_cap) < 0) {
		perror("eos S_FMT CAP");
		goto out;
	}

	if (xioctl(fd, VIDIOC_REQBUFS, &req_out) < 0 ||
	    xioctl(fd, VIDIOC_REQBUFS, &req_cap) < 0) {
		perror("eos REQBUFS");
		goto out;
	}

	if (xioctl(fd, VIDIOC_QBUF, &cbuf) < 0) {
		perror("eos QBUF CAP");
		goto out;
	}
	type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	if (xioctl(fd, VIDIOC_STREAMON, &type) < 0) {
		perror("eos STREAMON CAP");
		goto out;
	}
	type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	if (xioctl(fd, VIDIOC_STREAMON, &type) < 0) {
		perror("eos STREAMON OUT");
		goto out;
	}

	/*
	 * Case 1: issue V4L2_ENC_CMD_STOP while the single capture buffer is
	 * being consumed by frame 0, so handle_stream_complete() fires with an
	 * empty dst_queue and sets eos_pending until capture requeue.
	 */
	oplanes[0].bytesused = fmt_out.fmt.pix_mp.plane_fmt[0].sizeimage;
	oplanes[1].bytesused = fmt_out.fmt.pix_mp.plane_fmt[1].sizeimage;
	if (xioctl(fd, VIDIOC_QBUF, &obuf) < 0) {
		perror("eos QBUF OUT");
		goto out_streamoff;
	}
	if (xioctl(fd, VIDIOC_ENCODER_CMD, &stop_cmd) < 0) {
		perror("eos ENCODER_CMD STOP");
		goto out_streamoff;
	}
	if (xioctl(fd, VIDIOC_DQBUF, &cbuf) < 0 ||
	    xioctl(fd, VIDIOC_DQBUF, &obuf) < 0) {
		perror("eos DQBUF frame0");
		goto out_streamoff;
	}
	if (cplanes[0].bytesused == 0) {
		fprintf(stderr, "[H264 320x240 eos-empty-dst] expected encoded frame0\n");
		goto out_streamoff;
	}

	cplanes[0].bytesused = 0;
	if (xioctl(fd, VIDIOC_QBUF, &cbuf) < 0) {
		perror("eos requeue CAP");
		goto out_streamoff;
	}

	pfd.fd = fd;
	pfd.events = POLLIN;
	if (poll(&pfd, 1, 2000) <= 0) {
		fprintf(stderr, "[H264 320x240 eos-empty-dst] poll timeout\n");
		goto out_streamoff;
	}

	memset(&cbuf, 0, sizeof(cbuf));
	memset(cplanes, 0, sizeof(cplanes));
	cbuf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	cbuf.memory = V4L2_MEMORY_MMAP;
	cbuf.length = 1;
	cbuf.m.planes = cplanes;
	if (xioctl(fd, VIDIOC_DQBUF, &cbuf) < 0) {
		perror("eos DQBUF LAST");
		goto out_streamoff;
	}
	if (cplanes[0].bytesused != 0 || !(cbuf.flags & V4L2_BUF_FLAG_LAST)) {
		fprintf(stderr,
			"[H264 320x240 eos-empty-dst] unexpected bytesused=%u flags=0x%x\n",
			cplanes[0].bytesused, cbuf.flags);
		goto out_streamoff;
	}

	printf("[H264 320x240 eos-empty-dst] V4L2_BUF_FLAG_LAST OK\n");
	rc = 0;

out_streamoff:
	type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	xioctl(fd, VIDIOC_STREAMOFF, &type);
	type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	xioctl(fd, VIDIOC_STREAMOFF, &type);
out:
	close(fd);
	return rc;
}

static int run_enc_cap_size_check(const char *enc_dev)
{
	int fd = open(enc_dev, O_RDWR);
	struct v4l2_format fmt = { 0 };
	uint32_t sz;

	if (fd < 0) {
		perror("open encoder");
		return -1;
	}
	fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	fmt.fmt.pix_mp.width = 1280;
	fmt.fmt.pix_mp.height = 720;
	fmt.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_H264;
	fmt.fmt.pix_mp.num_planes = 1;
	fmt.fmt.pix_mp.plane_fmt[0].sizeimage = 262144;
	if (xioctl(fd, VIDIOC_TRY_FMT, &fmt) < 0) {
		perror("enc TRY_FMT CAP");
		close(fd);
		return -1;
	}
	close(fd);
	sz = fmt.fmt.pix_mp.plane_fmt[0].sizeimage;
	if (sz < 2 * 1024 * 1024) {
		fprintf(stderr, "[H264 1280x720 try_fmt] sizeimage=%u < 2MiB\n",
			sz);
		return -1;
	}
	printf("[H264 1280x720 try_fmt] sizeimage=%u OK\n", sz);
	return 0;
}

static int run_dec_src_size_check(const char *dec_dev)
{
	int fd = open(dec_dev, O_RDWR);
	struct v4l2_format fmt = { 0 };
	uint32_t sz;

	if (fd < 0) {
		perror("open decoder");
		return -1;
	}
	fmt.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	fmt.fmt.pix_mp.width = 2016;
	fmt.fmt.pix_mp.height = 1512;
	fmt.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_H264;
	fmt.fmt.pix_mp.num_planes = 1;
	fmt.fmt.pix_mp.plane_fmt[0].sizeimage = 262144;
	if (xioctl(fd, VIDIOC_TRY_FMT, &fmt) < 0) {
		perror("dec TRY_FMT OUT");
		close(fd);
		return -1;
	}
	close(fd);
	sz = fmt.fmt.pix_mp.plane_fmt[0].sizeimage;
	if (sz < 4 * 1024 * 1024) {
		fprintf(stderr, "[H264 dec 2016x1512 try_fmt] sizeimage=%u < 4MiB\n",
			sz);
		return -1;
	}
	printf("[H264 dec 2016x1512 try_fmt] sizeimage=%u OK\n", sz);
	return 0;
}

static int run_codec_case(const char *enc_dev, const char *dec_dev,
			  uint32_t fourcc, const char *name,
			  int w, int h, int nframes, int joined_hdr)
{
	struct bs_chunk chunks[MAX_CHUNKS] = { 0 };
	int nchunks = 0;
	int expected;
	int rc;

	rc = run_encode(enc_dev, fourcc, name, w, h, nframes, joined_hdr,
			chunks, &nchunks);
	if (rc == 0 && fourcc == V4L2_PIX_FMT_VP8) {
		if (nchunks < 1 || chunks[0].len < 10 ||
		    chunks[0].data[3] != 0x9d ||
		    chunks[0].data[4] != 0x01 ||
		    chunks[0].data[5] != 0x2a) {
			fprintf(stderr,
				"[%s %dx%d] expected raw VP8 keyframe without IVF header\n",
				name, w, h);
			rc = -1;
		}
	}
	expected = (joined_hdr || fourcc == V4L2_PIX_FMT_VP8) ?
		nchunks : (nchunks - 1);
	if (rc == 0)
		rc = run_decode(dec_dev, fourcc, name, w, h, expected,
				chunks, nchunks);
	for (int i = 0; i < nchunks; i++)
		free(chunks[i].data);
	return rc;
}

static int find_mfc_dev(const char *card_name, char *buf, size_t len)
{
	for (int i = 0; i < 32; i++) {
		char path[32];
		struct v4l2_capability cap = { 0 };
		int fd, rc;

		snprintf(path, sizeof(path), "/dev/video%d", i);
		fd = open(path, O_RDWR | O_NONBLOCK);
		if (fd < 0)
			continue;
		rc = xioctl(fd, VIDIOC_QUERYCAP, &cap);
		close(fd);
		if (rc == 0 && strcmp((const char *)cap.card, card_name) == 0) {
			snprintf(buf, len, "%s", path);
			return 0;
		}
	}
	return -1;
}

int main(int argc, char **argv)
{
	char dec_buf[32], enc_buf[32];
	const char *dec_dev = argc > 1 ? argv[1] : NULL;
	const char *enc_dev = argc > 2 ? argv[2] : NULL;
	int rc = 0;

	if (!dec_dev) {
		if (find_mfc_dev("s5p-mfc-dec", dec_buf, sizeof(dec_buf)) < 0) {
			fprintf(stderr, "s5p-mfc-dec not found in /dev/video*\n");
			return 1;
		}
		dec_dev = dec_buf;
	}
	if (!enc_dev) {
		if (find_mfc_dev("s5p-mfc-enc", enc_buf, sizeof(enc_buf)) < 0) {
			fprintf(stderr, "s5p-mfc-enc not found in /dev/video*\n");
			return 1;
		}
		enc_dev = enc_buf;
	}

	rc |= run_codec_case(enc_dev, dec_dev, V4L2_PIX_FMT_H264,
			     "H264", 128, 128, 4, 0);
	rc |= run_codec_case(enc_dev, dec_dev, V4L2_PIX_FMT_HEVC,
			     "HEVC", 128, 128, 4, 0);
	rc |= run_codec_case(enc_dev, dec_dev, V4L2_PIX_FMT_HEVC,
			     "HEVC-joined", 320, 240, 4, 1);
	rc |= run_codec_case(enc_dev, dec_dev, V4L2_PIX_FMT_VP8,
			     "VP8", 320, 240, 4, 0);
	rc |= run_codec_case(enc_dev, dec_dev, V4L2_PIX_FMT_H264,
			     "H264", 1920, 1080, 10, 0);
	rc |= run_codec_case(enc_dev, dec_dev, V4L2_PIX_FMT_HEVC,
			     "HEVC", 1920, 1080, 10, 0);
	rc |= run_codec_case(enc_dev, dec_dev, V4L2_PIX_FMT_H264,
			     "H264", 3840, 2160, 4, 0);
	rc |= run_codec_case(enc_dev, dec_dev, V4L2_PIX_FMT_HEVC,
			     "HEVC", 3840, 2160, 4, 0);
	rc |= run_enc_cap_size_check(enc_dev);
	rc |= run_dec_src_size_check(dec_dev);
	rc |= run_encode_eos_empty_dst(enc_dev);
	return rc ? 1 : 0;
}

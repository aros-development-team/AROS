#ifndef HARDWARE_BCM2708_VIDEO_H
#define HARDWARE_BCM2708_VIDEO_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    The SoC's video devices: camera receivers and image processors.

    An image processor is a memory-to-memory device: every OpenDevice()
    gets its own context with two queues. The OUTPUT queue takes data to
    the device (Bayer frames for the ISP), the CAPTURE queue returns the
    results. A camera only has a CAPTURE queue.

    io_Data points at the command's structure and io_Length holds its
    size. VCMD_QBUF stays with the device until the buffer is done:
    replying a VCMD_QBUF hands the buffer back to the client.
    Buffers are client memory; keep one IORequest per buffer in flight.
    Pixel formats are FOURCC codes.
*/

#include <exec/types.h>
#include <exec/io.h>

#define VIDEO_FOURCC(a, b, c, d) \
    ((ULONG)(a) | ((ULONG)(b) << 8) | ((ULONG)(c) << 16) | ((ULONG)(d) << 24))

/* Commands */
#define VCMD_QUERYCAP       (CMD_NONSTD + 0)    /* struct VideoCapability */
#define VCMD_ENUM_FMT       (CMD_NONSTD + 1)    /* struct VideoFmtDesc */
#define VCMD_G_FMT          (CMD_NONSTD + 2)    /* struct VideoFormat */
#define VCMD_S_FMT          (CMD_NONSTD + 3)    /* struct VideoFormat */
#define VCMD_TRY_FMT        (CMD_NONSTD + 4)    /* struct VideoFormat */
#define VCMD_REQBUFS        (CMD_NONSTD + 5)    /* struct VideoRequestBuffers */
#define VCMD_QBUF           (CMD_NONSTD + 6)    /* struct VideoBuffer */
#define VCMD_STREAMON       (CMD_NONSTD + 7)    /* io_Length: VIDEO_BUF_TYPE_* */
#define VCMD_STREAMOFF      (CMD_NONSTD + 8)    /* io_Length: VIDEO_BUF_TYPE_* */
#define VCMD_G_CTRL         (CMD_NONSTD + 9)    /* struct VideoControl */
#define VCMD_S_CTRL         (CMD_NONSTD + 10)   /* struct VideoControl */
#define VCMD_S_EXT_CTRL     (CMD_NONSTD + 11)   /* struct VideoExtControl */
#define VCMD_QUERYCTRL      (CMD_NONSTD + 12)   /* struct VideoQueryControl */

/* io_Error; buffers flushed by VCMD_STREAMOFF come back with IOERR_ABORTED */
#define VIDEOERR_NOTSUPP    1
#define VIDEOERR_INVAL      2
#define VIDEOERR_BUSY       3
#define VIDEOERR_NOMEM      4
#define VIDEOERR_IO         5

/* Queues */
#define VIDEO_BUF_TYPE_CAPTURE  1
#define VIDEO_BUF_TYPE_OUTPUT   2
#define VIDEO_BUF_TYPE_META_CAPTURE 13          /* statistics and other metadata */

/* Capabilities */
#define VIDEO_CAP_VIDEO_CAPTURE 0x00000001
#define VIDEO_CAP_VIDEO_OUTPUT  0x00000002
#define VIDEO_CAP_VIDEO_M2M     0x00008000
#define VIDEO_CAP_STREAMING     0x04000000

struct VideoCapability {
    char driver[16];
    char card[32];
    ULONG version;
    ULONG capabilities;
    ULONG reserved[4];
};

/* Pixel formats */
#define VIDEO_PIX_FMT_YUV420    VIDEO_FOURCC('Y','U','1','2')   /* planar Y, U, V */
#define VIDEO_PIX_FMT_YVU420    VIDEO_FOURCC('Y','V','1','2')
#define VIDEO_PIX_FMT_NV12      VIDEO_FOURCC('N','V','1','2')
#define VIDEO_PIX_FMT_YUYV      VIDEO_FOURCC('Y','U','Y','V')
#define VIDEO_PIX_FMT_RGB24     VIDEO_FOURCC('R','G','B','3')
/* Bayer, 10 bits packed as CSI-2 sends them: 4 pixels in 5 bytes */
#define VIDEO_PIX_FMT_SBGGR10P  VIDEO_FOURCC('p','B','A','A')
#define VIDEO_PIX_FMT_SGBRG10P  VIDEO_FOURCC('p','G','A','A')
#define VIDEO_PIX_FMT_SGRBG10P  VIDEO_FOURCC('p','g','A','A')
#define VIDEO_PIX_FMT_SRGGB10P  VIDEO_FOURCC('p','R','A','A')

struct VideoFmtDesc {
    ULONG index;            /* in: 0, 1, ... until VIDEOERR_INVAL */
    ULONG type;             /* in: VIDEO_BUF_TYPE_* */
    ULONG flags;
    ULONG pixelformat;
    char description[32];
    ULONG reserved[4];
};

#define VIDEO_FIELD_NONE        1

#define VIDEO_COLORSPACE_DEFAULT    0
#define VIDEO_COLORSPACE_SMPTE170M  1
#define VIDEO_COLORSPACE_REC709     3
#define VIDEO_COLORSPACE_JPEG       7

/* Single-planar: all planes of a frame live in one buffer */
struct VideoFormat {
    ULONG type;
    ULONG width;
    ULONG height;
    ULONG pixelformat;
    ULONG field;
    ULONG bytesperline;     /* of the first plane */
    ULONG sizeimage;        /* buffer size needed */
    ULONG colorspace;
    ULONG reserved[4];
};

struct VideoRequestBuffers {
    ULONG type;
    ULONG count;            /* in: wanted; out: what the device needs */
    ULONG reserved[2];
};

/* Buffer flags */
#define VIDEO_BUF_FLAG_ERROR    0x00000040

struct VideoBuffer {
    ULONG type;
    ULONG flags;
    APTR data;
    ULONG length;           /* size of data */
    ULONG bytesused;        /* OUTPUT: filled in by the client; CAPTURE: by the device */
    UQUAD timestamp;        /* microseconds, copied from OUTPUT to CAPTURE */
    ULONG sequence;
    ULONG field;
    APTR userdata;          /* the client's */
    ULONG reserved[4];
};

/* Controls: camera sensors */
#define VIDEO_CID_RED_BALANCE               0x0098090e
#define VIDEO_CID_BLUE_BALANCE              0x0098090f
#define VIDEO_CID_EXPOSURE                  0x00980911  /* lines */
#define VIDEO_CID_HFLIP                     0x00980914
#define VIDEO_CID_VFLIP                     0x00980915
#define VIDEO_CID_FOCUS_ABSOLUTE            0x009a090a
#define VIDEO_CID_VBLANK                    0x009e0901  /* lines */
#define VIDEO_CID_HBLANK                    0x009e0902  /* pixels */
#define VIDEO_CID_ANALOGUE_GAIN             0x009e0903  /* the sensor's code */
#define VIDEO_CID_LINK_FREQ                 0x009f0901
#define VIDEO_CID_PIXEL_RATE                0x009f0902
#define VIDEO_CID_TEST_PATTERN              0x009f0903
#define VIDEO_CID_DIGITAL_GAIN              0x009f0905

struct VideoControl {
    ULONG id;
    LONG value;
};

/* A control's range (VCMD_QUERYCTRL), for the current format */
struct VideoQueryControl {
    ULONG id;
    LONG minimum;
    LONG maximum;
    LONG default_value;
    ULONG reserved[2];
};

/* A control with a structure for its value (VCMD_S_EXT_CTRL) */
struct VideoExtControl {
    ULONG id;
    ULONG size;             /* of data */
    APTR data;
    ULONG reserved[2];
};

#endif /* HARDWARE_BCM2708_VIDEO_H */

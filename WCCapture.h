/*
 * Copyright (C) 2026 Joseph Maloney <pkgdemonteam@gmail.com>
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * WCCapture: the cameras and their pictures, as a plain C interface the
 * app sees instead of any one capture API. A backend lists its cameras
 * and, once one is opened, hands back frames as packed 8-bit RGB. There
 * are two:
 *
 *   - camerad (WCCaptureCamerad.c): USB (UVC) webcams through camerad,
 *     NextBSD's camera daemon (nextbsd/nextbsd#657), which owns the
 *     cameras and hands frames over in shared memory; YUYV or MJPEG,
 *     turned into RGB here. The user's consent and the indicator while a
 *     camera is on (nextbsd/nextbsd#658) are camerad's;
 *   - the test pattern (WCCaptureTestPattern.c): colour bars, a moving
 *     ball and the time, listed only when no camera is, so the app can
 *     be used and tested without one. WCCaptureProblem says why there's
 *     no camera.
 *
 * Nothing here blocks: WCCaptureRead says whether a new frame is in. The
 * app watches WCCaptureEventDescriptor from its run loop and calls
 * WCCaptureHandleEvents when it's readable, which says when to list the
 * cameras again or read a frame; asking for frames on a timer works too.
 */

#ifndef _WC_CAPTURE_H_
#define _WC_CAPTURE_H_

#include <stddef.h>

#define WCCaptureMaxCameras 16

/* Where a camera's pictures come from. */
#define WCCameraCamerad 0
#define WCCameraTestPattern 1

typedef struct
{
  int backend;			/* WCCamera* */
  char ident[64];		/* "camerad:046d:094c:<serial>",
				   "testpattern": unique, and kept */
  char name[128];		/* "Brio 100" */
  int mirror;			/* shown as a mirror by default */
  unsigned int handle;		/* the backend's: camerad's camera id */
} WCCameraInfo;

/* A picture: rgb is width * height pixels of R, G, B, stride bytes
   apart. The memory is the capture's or the caller's, as said. */
typedef struct
{
  int width;
  int height;
  size_t stride;
  unsigned char *rgb;
  size_t capacity;		/* bytes malloc'd at rgb (WCFrameAlloc) */
} WCFrame;

typedef struct WCCapture WCCapture;

/* Every camera of every backend, up to max; the test pattern alone if
   there's none. Returns how many. */
int WCCaptureListCameras (WCCameraInfo *cameras, int max);

/* Why WCCaptureListCameras found no camera ("No camera is connected",
   "The camera service (camerad) isn't running"); "" when it found one. */
const char *WCCaptureProblem (void);

/* The descriptor to watch for reading, -1 for none. It may change after
   WCCaptureListCameras (camerad restarted), so watch it anew then. */
int WCCaptureEventDescriptor (void);

/* Reads what has come in without blocking. Says, as bits, to list the
   cameras again and to read a frame. */
#define WCCaptureCamerasChanged 1
#define WCCaptureFrameReady 2
int WCCaptureHandleEvents (void);

/* At the end, after every capture is closed. */
void WCCaptureShutdown (void);

/* Starts the camera. NULL on failure, with why in error. */
WCCapture *WCCaptureOpen (const WCCameraInfo *camera, char *error,
                          size_t errorSize);

/* 1: a new frame is in frame, its memory the capture's until the next
   read or the close; 0: none yet; -1: the camera is gone or failing,
   with why in error. */
int WCCaptureRead (WCCapture *capture, WCFrame *frame, char *error,
                   size_t errorSize);

/* What it delivers, for the window: "MJPEG 1280×720". */
const char *WCCaptureDescription (WCCapture *capture);

void WCCaptureClose (WCCapture *capture);

/* ---- for the backends ---- */

typedef struct
{
  int (*list) (WCCameraInfo *cameras, int max);
  WCCapture *(*open) (const WCCameraInfo *camera, char *error,
                      size_t errorSize);
  int (*read) (WCCapture *capture, WCFrame *frame, char *error,
               size_t errorSize);
  void (*close) (WCCapture *capture);
} WCCaptureBackend;

/* Each backend's capture starts with this. */
struct WCCapture
{
  const WCCaptureBackend *backend;
  char description[64];
};

extern const WCCaptureBackend WCCaptureCameradBackend;
extern const WCCaptureBackend WCCaptureTestPatternBackend;

/* The camerad backend's WCCaptureProblem. */
const char *WCCaptureCameradProblem (void);

#endif /* _WC_CAPTURE_H_ */

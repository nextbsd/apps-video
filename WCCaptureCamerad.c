/*
 * Copyright (C) 2026 Joseph Maloney <pkgdemonteam@gmail.com>
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * The camerad backend: cameras through camerad, NextBSD's camera daemon
 * (nextbsd/nextbsd#657), with libCameraClient. camerad owns the USB (UVC)
 * cameras; the app never opens a device. It connects once, keeps the
 * list camerad sends (cameras plugged in and out come as events), opens a
 * stream on a camera, and gets each frame in a slot of shared memory,
 * which it hands back as soon as it's decoded: a stream has only four.
 *
 * Events come on one descriptor (WCCaptureEventDescriptor), which the app
 * watches from its run loop; WCCaptureHandleEvents reads them. List and
 * Read read them too, so an app that only polls works as well.
 *
 * Of the frames that come in between two reads only the newest is kept;
 * the others are handed back undecoded. The camera's MJPEG is preferred,
 * since it reaches 720p over USB 2; otherwise YUYV.
 *
 * Built without camerad (no CameraClient where it was compiled), the
 * backend lists no cameras and says so.
 */

#include "WCCapture.h"
#include "WCImage.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char WCCameradWhy[128];

const char *
WCCaptureCameradProblem (void)
{
  return WCCameradWhy;
}

#ifdef WC_HAVE_CAMERAD

#include <CameraClient/CameraClient.h>

#define WCCameradWidth 1280	/* MJPEG: asked for; the nearest is taken */
#define WCCameradHeight 720
#define WCCameradYUYVWidth 640	/* YUYV is 2 bytes a pixel: smaller */
#define WCCameradYUYVHeight 480
#define WCCameradInterval 333333	/* 30 a second, in 100 ns */

typedef struct WCCamerad
{
  WCCapture capture;
  struct WCCamerad *next;
  uint32_t stream;		/* 0 once it has ended */
  uint32_t format;		/* what it runs, as far as known */
  int width;
  int height;
  camera_frame_t held;		/* the newest frame, not yet read */
  int holding;
  int failed;
  char why[128];
  WCFrame frame;
} WCCamerad;

static camera_connection_t *WCConnection;
static int WCConnectionDead;	/* camerad went away; reconnect on a list */
static int WCPending;		/* WCCaptureCamerasChanged | FrameReady */
static WCCamerad *WCOpen;	/* the streams open */

static WCCamerad *
WCCameradFind (uint32_t stream)
{
  WCCamerad *d;

  for (d = WCOpen; d != NULL; d = d->next)
    if (d->stream != 0 && d->stream == stream)
      return d;
  return NULL;
}

static void
WCCameradRelease (WCCamerad *d)
{
  if (d->holding && WCConnection != NULL && !WCConnectionDead)
    camera_frame_release (WCConnection, &d->held);
  d->holding = 0;
}

static void
WCCameradFail (WCCamerad *d, const char *why)
{
  WCCameradRelease (d);
  d->failed = 1;
  d->stream = 0;
  snprintf (d->why, sizeof (d->why), "%s", why);
}

static const char *
WCCameradFormatName (uint32_t format)
{
  return format == CAMERA_FORMAT_MJPEG ? "MJPEG"
    : format == CAMERA_FORMAT_YUYV ? "YUYV" : "?";
}

static void
WCCameradDescribe (WCCamerad *d)
{
  snprintf (d->capture.description, sizeof (d->capture.description),
            "%s %d×%d", WCCameradFormatName (d->format), d->width,
            d->height);
}

static void
WCCameradEvent (camera_connection_t *c, const camera_event_t *ev, void *ctx)
{
  WCCamerad *d;

  switch (ev->type)
    {
    case CAMERA_EVENT_ADDED:
    case CAMERA_EVENT_REMOVED:
      WCPending |= WCCaptureCamerasChanged;
      break;

    case CAMERA_EVENT_STREAM:
      d = WCCameradFind (ev->stream.stream);
      if (d == NULL)
        break;
      switch (ev->stream.state)
        {
        case CAMERA_STREAM_RUNNING:
          d->format = ev->stream.mode.format;
          d->width = (int) ev->stream.mode.width;
          d->height = (int) ev->stream.mode.height;
          WCCameradDescribe (d);
          break;
        case CAMERA_STREAM_STOPPED:
          WCCameradFail (d, ev->stream.error == ENODEV
                         ? "The camera was unplugged"
                         : ev->stream.error == ECANCELED
                         ? "The camera was taken away"
                         : ev->stream.error == EBUSY
                         ? "Another app is using the camera in another mode"
                         : ev->stream.error == 0
                         ? "The camera was turned off"
                         : "The camera stopped working");
          break;
        case CAMERA_STREAM_DENIED:
          WCCameradFail (d, "Not allowed to use the camera");
          break;
        default:
          break;
        }
      WCPending |= WCCaptureFrameReady;	/* a read tells */
      break;

    case CAMERA_EVENT_FRAME:
      d = WCCameradFind (ev->frame.stream);
      if (d == NULL)
        {
          camera_frame_release (c, &ev->frame);
          break;
        }
      WCCameradRelease (d);
      d->held = ev->frame;
      d->holding = 1;
      WCPending |= WCCaptureFrameReady;
      break;
    }
}

/* Reads what camerad has sent. */
static void
WCCameradPump (void)
{
  WCCamerad *d;

  if (WCConnection == NULL || WCConnectionDead)
    return;
  if (camera_dispatch (WCConnection, WCCameradEvent, NULL) >= 0)
    return;
  /* camerad went away: its slots and streams with it. The connection is
     closed on the next list, which the app is told to do. */
  WCConnectionDead = 1;
  WCPending |= WCCaptureCamerasChanged;
  for (d = WCOpen; d != NULL; d = d->next)
    if (!d->failed)
      {
        d->holding = 0;
        WCCameradFail (d, "The camera service (camerad) stopped");
      }
}

static void
WCCameradDisconnect (void)
{
  WCCamerad *d;

  for (d = WCOpen; d != NULL; d = d->next)
    {
      d->holding = 0;
      if (!d->failed)
        WCCameradFail (d, "The camera service (camerad) stopped");
    }
  camera_disconnect (WCConnection);
  WCConnection = NULL;
  WCConnectionDead = 0;
}

int
WCCaptureEventDescriptor (void)
{
  return WCConnection != NULL ? camera_connection_fd (WCConnection) : -1;
}

int
WCCaptureHandleEvents (void)
{
  int pending;

  WCCameradPump ();
  pending = WCPending;
  WCPending = 0;
  return pending;
}

void
WCCaptureShutdown (void)
{
  if (WCConnection != NULL)
    WCCameradDisconnect ();
}

static int
WCCameradList (WCCameraInfo *cameras, int max)
{
  size_t i, n;
  int count = 0;

  if (WCConnection != NULL && WCConnectionDead)
    WCCameradDisconnect ();
  if (WCConnection == NULL)
    {
      /* camerad names the app to the user by this: "Webcam", "Video". */
      WCConnection = camera_connect (getprogname (), 0);
      if (WCConnection == NULL)
        {
          if (errno == ENOENT)
            snprintf (WCCameradWhy, sizeof (WCCameradWhy),
                      "The camera service (camerad) isn't running");
          else
            snprintf (WCCameradWhy, sizeof (WCCameradWhy),
                      "Can't reach the camera service (camerad): %s",
                      strerror (errno));
          return 0;
        }
    }
  WCCameradPump ();
  if (WCConnectionDead)
    {
      snprintf (WCCameradWhy, sizeof (WCCameradWhy),
                "The camera service (camerad) stopped");
      return 0;
    }

  n = camera_count (WCConnection);
  for (i = 0; i < n && count < max; i++)
    {
      const camera_info_t *info = camera_at (WCConnection, i);
      WCCameraInfo *cam = &cameras[count];

      if (info == NULL)
        continue;
      memset (cam, 0, sizeof (*cam));
      cam->backend = WCCameraCamerad;
      cam->mirror = 1;
      cam->handle = info->id;
      /* Kept as the camera chosen, so it says which camera, not which
         plugging in: the serial number, or the port without one. */
      snprintf (cam->ident, sizeof (cam->ident), "camerad:%04x:%04x:%s",
                info->vendor_id, info->product_id,
                info->serial != NULL && info->serial[0] != '\0'
                ? info->serial
                : info->location != NULL ? info->location : "");
      if (info->name != NULL && info->name[0] != '\0')
        snprintf (cam->name, sizeof (cam->name), "%s", info->name);
      else
        snprintf (cam->name, sizeof (cam->name), "USB Camera %04x:%04x",
                  info->vendor_id, info->product_id);
      count++;
    }
  if (count == 0)
    snprintf (WCCameradWhy, sizeof (WCCameradWhy),
              "No camera is connected");
  else
    WCCameradWhy[0] = '\0';
  return count;
}

/* MJPEG near 720p, else YUYV near 480p, at 30 a second or the nearest
   slower. 0, or -1 if the camera has neither. */
static int
WCCameradChooseMode (const camera_info_t *info, camera_mode_t *mode)
{
  const camera_format_t *best = NULL;
  long bestKey[3] = { 0, 0, 0 };
  size_t i;

  for (i = 0; i < info->format_count; i++)
    {
      const camera_format_t *f = &info->formats[i];
      long rank, tw, th, area, key[3];
      int fits;

      if (f->format == CAMERA_FORMAT_MJPEG)
        rank = 2, tw = WCCameradWidth, th = WCCameradHeight;
      else if (f->format == CAMERA_FORMAT_YUYV)
        rank = 1, tw = WCCameradYUYVWidth, th = WCCameradYUYVHeight;
      else
        continue;
      fits = (long) f->width <= tw && (long) f->height <= th;
      area = (long) f->width * (long) f->height;
      /* One that fits first, then MJPEG, then the biggest that fits or
         the smallest that doesn't. */
      key[0] = fits;
      key[1] = rank;
      key[2] = fits ? area : -area;
      if (best == NULL || key[0] > bestKey[0]
          || (key[0] == bestKey[0] && (key[1] > bestKey[1]
                                       || (key[1] == bestKey[1]
                                           && key[2] > bestKey[2]))))
        {
          best = f;
          memcpy (bestKey, key, sizeof (key));
        }
    }
  if (best == NULL)
    return -1;

  memset (mode, 0, sizeof (*mode));
  mode->format = best->format;
  mode->width = best->width;
  mode->height = best->height;
  mode->interval = best->default_interval;
  for (i = 0; i < best->interval_count && i < CAMERA_MAX_INTERVALS; i++)
    {
      /* Fastest first: the first no faster than 30 a second, else the
         slowest. */
      mode->interval = best->intervals[i];
      if (best->intervals[i] >= WCCameradInterval)
        break;
    }
  return 0;
}

static void
WCCameradClose (WCCapture *capture)
{
  WCCamerad *d = (WCCamerad *) capture, **p;

  WCCameradRelease (d);
  if (d->stream != 0 && WCConnection != NULL && !WCConnectionDead)
    (void) camera_close (WCConnection, d->stream);
  for (p = &WCOpen; *p != NULL; p = &(*p)->next)
    if (*p == d)
      {
        *p = d->next;
        break;
      }
  WCFrameFree (&d->frame);
  free (d);
}

static WCCapture *
WCCameradOpenCamera (const WCCameraInfo *camera, char *error,
                     size_t errorSize)
{
  const camera_info_t *info;
  camera_mode_t mode, any;
  WCCamerad *d;
  uint32_t stream;

  if (WCConnection == NULL || WCConnectionDead)
    {
      snprintf (error, errorSize, "The camera service (camerad) isn't "
                "running");
      return NULL;
    }
  info = camera_find (WCConnection, camera->handle);
  if (info == NULL)
    {
      snprintf (error, errorSize, "The camera was unplugged");
      return NULL;
    }
  if (WCCameradChooseMode (info, &mode) != 0)
    {
      snprintf (error, errorSize, "The camera sends neither MJPEG nor YUYV");
      return NULL;
    }
  d = calloc (1, sizeof (*d));
  if (d == NULL)
    {
      snprintf (error, errorSize, "Out of memory");
      return NULL;
    }

  stream = camera_open (WCConnection, camera->handle, &mode);
  if (stream == 0 && errno == EBUSY)
    {
      /* Another app has it in another mode: take the one it runs. */
      memset (&any, 0, sizeof (any));
      stream = camera_open (WCConnection, camera->handle, &any);
      if (stream != 0)
        memset (&mode, 0, sizeof (mode));
    }
  if (stream == 0)
    {
      snprintf (error, errorSize, "%s",
                errno == ENOENT ? "The camera was unplugged"
                : errno == EPERM ? "Not allowed to use the camera"
                : errno == EBUSY ? "Another app is using the camera"
                : errno == EINVAL ? "The camera can't run in that mode"
                : strerror (errno));
      free (d);
      return NULL;
    }

  d->capture.backend = &WCCaptureCameradBackend;
  d->stream = stream;
  d->format = mode.format;
  d->width = (int) mode.width;
  d->height = (int) mode.height;
  if (mode.format != 0)
    WCCameradDescribe (d);
  else
    snprintf (d->capture.description, sizeof (d->capture.description),
              "Shared with another app");
  d->next = WCOpen;
  WCOpen = d;
  /* Its first events may be in already. */
  WCCameradPump ();
  return &d->capture;
}

static int
WCCameradRead (WCCapture *capture, WCFrame *frame, char *error,
               size_t errorSize)
{
  WCCamerad *d = (WCCamerad *) capture;
  camera_frame_t f;
  const unsigned char *data;
  int decoded;

  WCCameradPump ();
  if (d->failed)
    {
      snprintf (error, errorSize, "%s", d->why);
      return -1;
    }
  if (!d->holding)
    return 0;

  f = d->held;
  data = camera_frame_data (WCConnection, &f);
  if (data == NULL)
    decoded = -1;
  else if (f.format == CAMERA_FORMAT_MJPEG)
    decoded = WCImageFromJPEG (data, f.size, 1, &d->frame);
  else if (f.format == CAMERA_FORMAT_YUYV)
    decoded = WCImageFromYUYV (data, f.size, (int) f.width,
                               (int) f.height, (size_t) f.width * 2,
                               &d->frame);
  else
    {
      WCCameradRelease (d);
      snprintf (error, errorSize, "The camera sends neither MJPEG nor YUYV");
      return -1;
    }
  WCCameradRelease (d);
  /* A frame that didn't decode (a bad MJPEG, a short one) is skipped. */
  if (decoded != 0)
    return 0;
  if (f.format != d->format || (int) f.width != d->width
      || (int) f.height != d->height)
    {
      d->format = f.format;
      d->width = (int) f.width;
      d->height = (int) f.height;
      WCCameradDescribe (d);
    }
  *frame = d->frame;
  frame->capacity = 0;
  return 1;
}

#else /* !WC_HAVE_CAMERAD */

int
WCCaptureEventDescriptor (void)
{
  return -1;
}

int
WCCaptureHandleEvents (void)
{
  return 0;
}

void
WCCaptureShutdown (void)
{
}

static int
WCCameradList (WCCameraInfo *cameras, int max)
{
  snprintf (WCCameradWhy, sizeof (WCCameradWhy),
            "Built without camerad: no cameras");
  return 0;
}

static WCCapture *
WCCameradOpenCamera (const WCCameraInfo *camera, char *error,
                     size_t errorSize)
{
  snprintf (error, errorSize, "Built without camerad");
  return NULL;
}

static int
WCCameradRead (WCCapture *capture, WCFrame *frame, char *error,
               size_t errorSize)
{
  return -1;
}

static void
WCCameradClose (WCCapture *capture)
{
}

#endif /* WC_HAVE_CAMERAD */

const WCCaptureBackend WCCaptureCameradBackend = {
  WCCameradList,
  WCCameradOpenCamera,
  WCCameradRead,
  WCCameradClose,
};

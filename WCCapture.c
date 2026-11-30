/*
 * Copyright (C) 2026 Joseph Maloney <pkgdemonteam@gmail.com>
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "WCCapture.h"

#include <stdio.h>

/* By WCCamera*. */
static const WCCaptureBackend *const WCBackends[] = {
  &WCCaptureCameradBackend,
  &WCCaptureTestPatternBackend,
};

#define WCBackendCount ((int) (sizeof (WCBackends) / sizeof (WCBackends[0])))

static const char *WCProblem = "";

int
WCCaptureListCameras (WCCameraInfo *cameras, int max)
{
  int count;

  count = WCCaptureCameradBackend.list (cameras, max);
  WCProblem = count > 0 ? "" : WCCaptureCameradProblem ();
  if (count == 0)
    count = WCCaptureTestPatternBackend.list (cameras, max);
  return count;
}

const char *
WCCaptureProblem (void)
{
  return WCProblem;
}

WCCapture *
WCCaptureOpen (const WCCameraInfo *camera, char *error, size_t errorSize)
{
  if (camera->backend < 0 || camera->backend >= WCBackendCount)
    {
      snprintf (error, errorSize, "No such camera");
      return NULL;
    }
  return WCBackends[camera->backend]->open (camera, error, errorSize);
}

int
WCCaptureRead (WCCapture *capture, WCFrame *frame, char *error,
               size_t errorSize)
{
  return capture->backend->read (capture, frame, error, errorSize);
}

const char *
WCCaptureDescription (WCCapture *capture)
{
  return capture->description;
}

void
WCCaptureClose (WCCapture *capture)
{
  if (capture != NULL)
    capture->backend->close (capture);
}

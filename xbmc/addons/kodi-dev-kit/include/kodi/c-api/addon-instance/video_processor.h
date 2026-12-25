// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

/*
 * Experimental in-process video processing ABI. C types only: no Kodi,
 * FFmpeg, GL headers, STL objects or allocator ownership cross the boundary.
 * Version 2 covers temporal processing of 8-bit planar YUV in a GLES context.
 */
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KODI_VP_ABI_VERSION 2u
#define KODI_VP_QUERY_SYMBOL "kodi_video_processor_query"
#define KODI_VP_MAX_FIELDS 6u

enum KODI_VP_PIXEL_FORMAT { KODI_VP_I420 = 1 };
enum KODI_VP_LAYOUT
{
  KODI_VP_LAYOUT_MONO,
  KODI_VP_LAYOUT_SBS,
  KODI_VP_LAYOUT_TB,
  KODI_VP_LAYOUT_FRAME_PACKED
};
enum KODI_VP_LOG_LEVEL { KODI_VP_INFO, KODI_VP_WARNING, KODI_VP_ERROR };
enum KODI_VP_EYE { KODI_VP_MONO, KODI_VP_LEFT, KODI_VP_RIGHT };
enum KODI_VP_PAIR_FLAGS
{
  KODI_VP_DUPLICATE_VIEW = 1u << 0,
  KODI_VP_DISPLAY_CLOCKED = 1u << 1,
  KODI_VP_SCENE_CUT = 1u << 2,
  KODI_VP_HELD = 1u << 3,
  KODI_VP_PREPARED = 1u << 4,
  KODI_VP_SWAP_EYES = 1u << 5
};

typedef struct KODI_VP_PLANE
{
  const uint8_t* data;
  int32_t stride;
  int32_t dma_fd; /* -1 when unavailable; borrowed, never close */
  uint32_t offset;
} KODI_VP_PLANE;

typedef struct KODI_VP_FRAME
{
  uint64_t serial;
  KODI_VP_PLANE planes[3];
  void* buffer;
  /* Only call inside render(), on its caller's thread. begin: 1/0. */
  void (*sync_cpu)(void* buffer, uint32_t begin);
} KODI_VP_FRAME;

typedef struct KODI_VP_PAIR
{
  KODI_VP_FRAME current;
  KODI_VP_FRAME future;
  uint32_t format;
  uint32_t width;
  uint32_t height;
  uint32_t views;
  uint32_t layout; /* layout of decoded buffers; AM9 module accepts MONO/SBS */
  uint32_t presentation_layout; /* desired layout for Kodi composition */
  uint32_t flags;
  uint32_t quality;
} KODI_VP_PAIR;

typedef struct KODI_VP_STREAM_INFO
{
  uint32_t quality;
  uint32_t views;
  double source_fps;
  uint32_t format;
  uint32_t width;
  uint32_t height;
  uint32_t layout;
  double target_fps;
} KODI_VP_STREAM_INFO;

typedef struct KODI_VP_PREPARE_REQUEST
{
  KODI_VP_PAIR pair;
  double next_pts_us;
  double interval_us;
  double start_pts_us;
  double end_pts_us;
} KODI_VP_PREPARE_REQUEST;

typedef struct KODI_VP_FIELD
{
  void* handle;
  float phase;
  uint32_t exact;
} KODI_VP_FIELD;

typedef struct KODI_VP_RENDER_REQUEST
{
  KODI_VP_PAIR pair;
  uint64_t stream_id;
  uint64_t output_id;
  uint64_t presentation_id;
  double target_fps;
  /* Only queried as needed for adaptation, never a per-frame requirement. */
  double (*display_fps)(void);
  float phase;
  uint32_t film_steps;
  uint32_t eye;
  const void* prepared_field; /* optional handle from prepare_submit */
} KODI_VP_RENDER_REQUEST;

typedef struct KODI_VP_TEXTURES
{
  uint32_t ids[3]; /* GLES texture names; borrowed until next render/clear */
  uint32_t layout;
} KODI_VP_TEXTURES;

typedef struct KODI_VP_HOST
{
  uint32_t version;
  uint32_t size;
  void (*log)(uint32_t level, const char* message);
} KODI_VP_HOST;

/*
 * A prepare context belongs to a decoder stream/thread. submit may read
 * the planes during the call (host supplies CPU-synchronized planes), but
 * must not retain them. It returns immediately after queuing inference,
 * never waits for inference results. Each field handle remains owned by
 * the host until field_release, even after prepare_destroy.
 *
 * A render context belongs to the render thread/current GLES context.
 * render never waits for a prepared field; it may return 0 for normal
 * source rendering. DMA imports must retain their own descriptor/fence
 * lifetime. clear/destroy are called with the same current context.
 * No exceptions may propagate across these callbacks.
 */
typedef struct KODI_VP_API
{
  uint32_t version;
  uint32_t size;
  const char* name;
  uint32_t (*supports_stream)(const KODI_VP_STREAM_INFO* stream);
  void* (*prepare_create)(const KODI_VP_STREAM_INFO* stream);
  void (*prepare_destroy)(void* context);
  uint32_t (*prepare_reuses)(void* context, uint64_t serial, uint32_t views);
  uint32_t (*prepare_submit)(void* context, const KODI_VP_PREPARE_REQUEST* request,
                             KODI_VP_FIELD fields[KODI_VP_MAX_FIELDS]);
  void (*field_release)(void* field);
  void* (*render_create)(void);
  void (*render_clear)(void* context);
  void (*render_destroy)(void* context);
  uint32_t (*render)(void* context, const KODI_VP_RENDER_REQUEST* request,
                     KODI_VP_TEXTURES* textures);
} KODI_VP_API;

typedef const KODI_VP_API* (*KODI_VP_QUERY)(const KODI_VP_HOST* host);

#ifdef __cplusplus
}
#endif

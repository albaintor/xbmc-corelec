// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

/*
 * Experimental in-process video processing ABI. C types only: no Kodi,
 * FFmpeg, GL headers, STL objects or allocator ownership cross the boundary.
 * Version 3 covers temporal processing of 8-bit planar YUV in a GLES context.
 */
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KODI_VP_ABI_VERSION 3u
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

/* Called once per stream, using the add-on's own settings. */
typedef struct KODI_VP_SETTINGS
{
  void* context;
  int32_t (*get_int)(void* context, const char* key, int32_t fallback);
} KODI_VP_SETTINGS;

typedef struct KODI_VP_CONFIGURATION
{
  uint32_t quality;
  double preferred_fps;
  double fallback_fps;
  /* Distinct requested rate, with a cadence-preserving fallback if allowed. */
  uint32_t repeat_fallback;
  uint32_t notify_fallback;
} KODI_VP_CONFIGURATION;

/* An optional software stereo decoder exposes borrowed views until pop().
 * Kodi retains buffer allocation, PTS and playback scheduling. */
typedef struct KODI_VP_STEREO_FRAME
{
  const uint8_t* planes[2][3];
  int32_t strides[3];
  uint32_t width;
  uint32_t height;
  int64_t pts_us; /* INT64_MIN if unavailable */
  uint32_t duplicate;
} KODI_VP_STEREO_FRAME;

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
  uint32_t (*configure)(const KODI_VP_STREAM_INFO* stream, const KODI_VP_SETTINGS* settings,
                        KODI_VP_CONFIGURATION* configuration);
  uint32_t (*supports_stream)(const KODI_VP_STREAM_INFO* stream);
  void* (*prepare_create)(const KODI_VP_STREAM_INFO* stream);
  void (*prepare_destroy)(void* context);
  void (*prepare_reset)(void* context);
  uint32_t (*prepare_async)(void* context);
  uint32_t (*prepare_cut)(void* context, const KODI_VP_PAIR* pair);
  /* Optional compressed-packet inspection and stereo software fallback.
   * Return 0 if unsupported, never discard reference pictures. */
  uint32_t (*packet_disposable)(void* context, const uint8_t* data, uint32_t size, int32_t nal_length);
  void (*observe_decode)(void* context, double interval_us, uint32_t awaited, double source_us);
  double (*decode_pace)(void* context);
  uint32_t (*skip_packet)(void* context, double pts_us, double newest_us, double ahead_us, double source_us);
  uint32_t (*skipped_between)(void* context, double from_us, double to_us);
  uint32_t (*decoder_open)(void* context, const uint8_t* extra, uint32_t size, uint32_t annex);
  uint32_t (*decoder_feed)(void* context, const uint8_t* data, uint32_t size, int64_t pts_us);
  uint32_t (*decoder_end)(void* context);
  uint32_t (*decoder_peek)(void* context, uint32_t reverse, KODI_VP_STEREO_FRAME* frame);
  void (*decoder_pop)(void* context);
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

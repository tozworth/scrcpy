#ifndef SC_STREAM_OVERLAY_H
#define SC_STREAM_OVERLAY_H

#include "common.h"

#include <SDL3/SDL.h>
#include <libavcodec/codec_id.h>
#include <libavutil/buffer.h>

#include "util/tick.h"

struct sc_video_timing {
    sc_tick received; // The video regulator reads the first tick in opaque_ref.
    sc_tick decode_start;
    sc_tick decoded;
};

static inline struct sc_video_timing *
sc_stream_video_timing(const AVBufferRef *ref) {
    return ref && ref->size == sizeof(struct sc_video_timing)
           ? (struct sc_video_timing *) ref->data : NULL;
}

struct sc_overlay_timing {
    sc_tick total;
    sc_tick max;
    unsigned count;
};

struct sc_stream_overlay {
    SDL_Mutex *mutex;
    SDL_AtomicInt enabled;
    sc_tick enabled_since;
    sc_tick interval_start;
    sc_tick last_arrival;
    int64_t last_pts;
    enum AVCodecID codec;
    struct {
        unsigned received, decoded, presented, dropped;
        uint64_t bytes;
        struct sc_overlay_timing jitter, decoder_wait, decode, queue, render, client;
    } stats;

    // The render thread owns the snapshot and refresh state.
    bool dirty;
    bool was_paused;
    sc_tick pong_received, rtt;
    char lines[11][96];
    size_t columns;
};

static inline bool
sc_stream_overlay_enabled(struct sc_stream_overlay *overlay) {
    return overlay && SDL_GetAtomicInt(&overlay->enabled);
}

void
sc_stream_overlay_set_enabled(struct sc_stream_overlay *overlay, bool enabled);

void
sc_stream_overlay_received(struct sc_stream_overlay *overlay, sc_tick at,
                           int64_t pts, unsigned bytes);

void
sc_stream_overlay_decoded(struct sc_stream_overlay *overlay,
                          struct sc_video_timing *timing, sc_tick at);

void
sc_stream_overlay_drop(struct sc_stream_overlay *overlay, sc_tick decoded);

void
sc_stream_overlay_presented(struct sc_stream_overlay *overlay,
                            const struct sc_video_timing *timing,
                            sc_tick start, sc_tick finish);

bool
sc_stream_overlay_refresh(struct sc_stream_overlay *overlay, sc_tick now,
                          unsigned width, unsigned height, bool paused);

void
sc_stream_overlay_draw(const struct sc_stream_overlay *overlay,
                       SDL_Window *window, SDL_Renderer *renderer);

#endif

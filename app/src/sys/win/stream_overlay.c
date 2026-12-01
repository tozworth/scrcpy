#include "stream_overlay.h"

#include <libavcodec/avcodec.h>

#define SAMPLE_INTERVAL SC_TICK_FROM_SEC(1)

static void
add_time(struct sc_overlay_timing *timing, sc_tick elapsed) {
    timing->total += elapsed;
    timing->max = SDL_max(timing->max, elapsed);
    ++timing->count;
}

static bool
is_current(const struct sc_stream_overlay *overlay, sc_tick at) {
    return overlay->enabled_since && at >= overlay->enabled_since;
}

void
sc_stream_overlay_set_enabled(struct sc_stream_overlay *overlay, bool enabled) {
    if (enabled == sc_stream_overlay_enabled(overlay)) {
        return;
    }

    SDL_LockMutex(overlay->mutex);
    sc_tick now = sc_tick_now();
    overlay->enabled_since = enabled ? now : 0;
    overlay->interval_start = now;
    overlay->last_arrival = 0;
    SDL_zero(overlay->stats);
    SDL_SetAtomicInt(&overlay->enabled, enabled);
    SDL_UnlockMutex(overlay->mutex);
    overlay->dirty = true;
    overlay->pong_received = 0;
}

void
sc_stream_overlay_received(struct sc_stream_overlay *overlay, sc_tick at,
                           int64_t pts, unsigned bytes) {
    SDL_LockMutex(overlay->mutex);
    if (is_current(overlay, at)) {
        ++overlay->stats.received;
        overlay->stats.bytes += bytes;
        sc_tick spacing = SC_TICK_FROM_US(pts - overlay->last_pts);
        if (overlay->last_arrival && spacing > 0
                && spacing <= SC_TICK_FROM_MS(250)) {
            sc_tick delta = at - overlay->last_arrival - spacing;
            add_time(&overlay->stats.jitter, delta < 0 ? -delta : delta);
        }
        overlay->last_arrival = at;
        overlay->last_pts = pts;
    }
    SDL_UnlockMutex(overlay->mutex);
}

void
sc_stream_overlay_decoded(struct sc_stream_overlay *overlay,
                          struct sc_video_timing *timing, sc_tick at) {
    SDL_LockMutex(overlay->mutex);
    if (is_current(overlay, at)) {
        ++overlay->stats.decoded;
        if (timing && timing->decode_start && is_current(overlay, timing->received)) {
            add_time(&overlay->stats.decoder_wait,
                     timing->decode_start - timing->received);
            add_time(&overlay->stats.decode, at - timing->decode_start);
        }
    }
    SDL_UnlockMutex(overlay->mutex);
}

void
sc_stream_overlay_drop(struct sc_stream_overlay *overlay, sc_tick decoded) {
    SDL_LockMutex(overlay->mutex);
    if (is_current(overlay, decoded)) {
        ++overlay->stats.dropped;
    }
    SDL_UnlockMutex(overlay->mutex);
}

void
sc_stream_overlay_presented(struct sc_stream_overlay *overlay,
                            const struct sc_video_timing *timing,
                            sc_tick start, sc_tick finish) {
    SDL_LockMutex(overlay->mutex);
    if (is_current(overlay, start)) {
        ++overlay->stats.presented;
        add_time(&overlay->stats.render, finish - start);
        if (timing && is_current(overlay, timing->decoded)) {
            add_time(&overlay->stats.queue, start - timing->decoded);
            if (is_current(overlay, timing->received)) {
                add_time(&overlay->stats.client, finish - timing->received);
            }
        }
    }
    SDL_UnlockMutex(overlay->mutex);
}

static void
format_time(char *line, size_t size, const char *name,
            const struct sc_overlay_timing *timing) {
    if (timing->count) {
        SDL_snprintf(line, size, "%-19s%.1f / %.1f ms", name,
                     (double) timing->total / (1000.0 * timing->count),
                     timing->max / 1000.0);
    } else {
        SDL_snprintf(line, size, "%-19s--", name);
    }
}

bool
sc_stream_overlay_refresh(struct sc_stream_overlay *overlay, sc_tick now,
                          unsigned width, unsigned height, bool paused) {
    bool enabled = sc_stream_overlay_enabled(overlay);
    sc_tick elapsed = now - overlay->interval_start;
    if (!overlay->dirty && (!enabled || (elapsed < SAMPLE_INTERVAL
                                         && paused == overlay->was_paused))) {
        return false;
    }
    overlay->dirty = false;
    overlay->was_paused = paused;
    if (!enabled) {
        return true;
    }

    SDL_LockMutex(overlay->mutex);
    const char *codec = overlay->codec == AV_CODEC_ID_H264 ? "H.264"
                      : overlay->codec == AV_CODEC_ID_HEVC ? "H.265"
                      : overlay->codec == AV_CODEC_ID_AV1 ? "AV1"
                      : avcodec_get_name(overlay->codec);
    double rate = elapsed >= SAMPLE_INTERVAL ? (double) SAMPLE_INTERVAL / elapsed : 0;
#define LINE(i) overlay->lines[i], sizeof(overlay->lines[i])
    SDL_snprintf(LINE(0), "%s %ux%u%s", codec, width, height, paused ? " | Paused" : "");
    SDL_snprintf(LINE(1), "FPS in / dec / out  %.1f / %.1f / %.1f",
                 overlay->stats.received * rate, overlay->stats.decoded * rate,
                 overlay->stats.presented * rate);
    SDL_snprintf(LINE(2), "Video  %.2f Mb/s | %u client drops",
                 overlay->stats.bytes * rate * 0.000008, overlay->stats.dropped);
    if (overlay->pong_received && now - overlay->pong_received <= SC_TICK_FROM_SEC(2)) {
        SDL_snprintf(LINE(3), "Transport RTT      %.1f ms", overlay->rtt / 1000.0);
    } else {
        SDL_snprintf(LINE(3), "Transport RTT      --");
    }
    SDL_snprintf(LINE(4), "Latency (avg / max)");
    format_time(LINE(5), "Arrival jitter", &overlay->stats.jitter);
    format_time(LINE(6), "Decoder wait", &overlay->stats.decoder_wait);
    format_time(LINE(7), "Decode", &overlay->stats.decode);
    format_time(LINE(8), "Frame queue", &overlay->stats.queue);
    format_time(LINE(9), "Render + present", &overlay->stats.render);
    format_time(LINE(10), "Client total", &overlay->stats.client);
#undef LINE
    if (elapsed >= SAMPLE_INTERVAL) {
        overlay->interval_start = now;
        SDL_zero(overlay->stats);
    }
    SDL_UnlockMutex(overlay->mutex);

    overlay->columns = 0;
    for (unsigned i = 0; i < SDL_arraysize(overlay->lines); ++i) {
        size_t width = SDL_strlen(overlay->lines[i]);
        overlay->columns = SDL_max(overlay->columns, width);
    }
    return true;
}

void
sc_stream_overlay_draw(const struct sc_stream_overlay *overlay,
                       SDL_Window *window, SDL_Renderer *renderer) {
    int pixel_width, pixel_height;
    if (!overlay->columns || !SDL_GetCurrentRenderOutputSize(renderer, &pixel_width,
                                                            &pixel_height)) {
        return;
    }
    const float padding = 8;
    const float row_step = 11;
    float width = overlay->columns * SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE + 2 * padding;
    float height = SDL_arraysize(overlay->lines) * row_step + 2 * padding;
    float scale = SDL_max(1, 1.5f * SDL_GetWindowDisplayScale(window));
    scale = SDL_min(scale, SDL_min(pixel_width / (width + padding),
                                  pixel_height / (height + padding)));
    if (scale <= 0 || !SDL_SetRenderScale(renderer, scale, scale)) {
        return;
    }
    SDL_FRect panel = {4, 4, width, height};
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer, 15, 18, 24, 218);
    SDL_RenderFillRect(renderer, &panel);
    SDL_SetRenderDrawColor(renderer, 244, 246, 252, 255);
    for (unsigned i = 0; i < SDL_arraysize(overlay->lines); ++i) {
        SDL_RenderDebugText(renderer, panel.x + padding,
                            panel.y + padding + i * row_step, overlay->lines[i]);
    }
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
    SDL_SetRenderScale(renderer, 1, 1);
}

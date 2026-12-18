/* Standalone test addon. No client, account, network or production entry points.
 * Include the real bridge so the tests exercise its TSFN, worker and cleanup. */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include <uv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "webaiprovider/webaiprovider.h"

static wp_status_t produce(const wp_chat_send_options_t *opts,
                           wp_stream_event_cb emit, void *data) {
    if (opts->prompt.len == 5 && !memcmp(opts->prompt.data, "stall", 5)) {
        while (!wp_cancel_token_is_cancelled(opts->cancel_token)) uv_sleep(2);
        return WP_ERR_CANCELLED;
    }
    int fail = opts->prompt.len == 4 && !memcmp(opts->prompt.data, "fail", 4);
    char payload[512];
    memset(payload, 'x', sizeof(payload));
    wp_stream_event_t event = {0};
    event.kind = (wp_stream_event_kind_t)6;
    event.text.data = payload;
    event.text.len = sizeof(payload);
    for (int i = 0; i < (fail ? 257 : 50000); ++i) {
        snprintf(payload, 10, "%08d", i);
        payload[8] = ' ';
        if (emit(&event, data)) return WP_ERR_CANCELLED;
    }
    return fail ? WP_ERR_STREAM : WP_OK;
}

static wp_status_t produce_audio(uint8_t mode, wp_audio_event_fn emit, void *data,
                                 wp_cancel_token_t *cancel) {
    wp_transcription_event_t event = {0};
    char text[16];
    event.text.data = text;
    for (int n = 0; n < (mode == 1 ? 257 : 10000); ++n) {
        event.text.len = (size_t)snprintf(text, sizeof(text), "%d", n);
        emit(&event, data);
        if (wp_cancel_token_is_cancelled(cancel)) return WP_ERR_CANCELLED;
    }
    return mode == 1 ? WP_ERR_STREAM : WP_OK;
}

#define wp_audio_transcribe_stream(client, bytes, len, cfg, cb, data, cancel, out, err) \
    produce_audio((bytes)[0], cb, data, cancel)
struct wp_audio_stream {
    wp_audio_event_fn event;
    void *user;
    wp_cancel_token_t *token;
    unsigned next;
};

static wp_status_t fixture_open(wp_audio_event_fn cb, void *user, wp_cancel_token_t *token,
                                wp_audio_stream_t **out) {
    wp_audio_stream_t *stream = calloc(1, sizeof(*stream));
    if (!stream) return WP_ERR_OUT_OF_MEMORY;
    stream->event = cb;
    stream->user = user;
    stream->token = token;
    *out = stream;
    return WP_OK;
}

static wp_status_t fixture_write(wp_audio_stream_t *s, unsigned count) {
    wp_transcription_event_t event = {0};
    char text[32];
    event.text.data = text;
    for (unsigned i = 0; i < count; ++i) {
        if (wp_cancel_token_is_cancelled(s->token)) return WP_ERR_CANCELLED;
        event.text.len = (size_t)snprintf(text, sizeof(text), "%u", s->next++);
        s->event(&event, s->user);
    }
    return WP_OK;
}

#define wp_audio_open_stream(client,cfg,cb,user,token,out,err) fixture_open(cb,user,token,out)
#define wp_audio_stream_push(s,bytes,len,err) fixture_write(s, (unsigned)(len))
#define wp_audio_stream_finish(s,out,err) fixture_write(s, 43)
#define wp_audio_stream_cancel(s,err) (wp_cancel_token_cancel((s)->token), WP_OK)
#define wp_audio_stream_destroy(s) free(s)
#define wp_version_string() "offline-stream-fixture"
#define wp_client_create(...) WP_OK
#define wp_client_close(...) WP_OK
#define wp_chats_send_stream(client, opts, cb, data, timing, err) produce(opts, cb, data)
#include "../webaiprovider/wp_napi.c"

#include "handles.hpp"

#include <cstring>
#include <memory>

#include "audio/audio_pcm.hpp"
#include "audio/speech_engines.hpp"
#include "error.hpp"
#include "json/json.hpp"

struct wp_audio_stream {
    std::shared_ptr<wp::core::audio::AudioStreamSession> session;
    wp::core::Allocator allocator;
    wp_provider_type_t provider = WP_PROVIDER_UNKNOWN;
    wp_reactor_t *reactor = nullptr;
};

namespace {

wp_capability_mask_t capabilities_for_provider(wp_provider_type_t provider) noexcept {
    constexpr wp_capability_mask_t kCommonCore =
        WP_CAP_BIT(WP_CAP_CHAT) | WP_CAP_BIT(WP_CAP_TEMPORARY) | WP_CAP_BIT(WP_CAP_HISTORY) |
        WP_CAP_BIT(WP_CAP_RENAME) | WP_CAP_BIT(WP_CAP_DELETE) | WP_CAP_BIT(WP_CAP_AUTH) |
        WP_CAP_BIT(WP_CAP_ATTACHMENTS) | WP_CAP_BIT(WP_CAP_RESOURCES) | WP_CAP_BIT(WP_CAP_PROJECTS) |
        WP_CAP_BIT(WP_CAP_PROJECT_CREATE) | WP_CAP_BIT(WP_CAP_PROJECT_UPDATE) |
        WP_CAP_BIT(WP_CAP_PROJECT_DELETE) | WP_CAP_BIT(WP_CAP_MODELS) |
        WP_CAP_BIT(WP_CAP_MESSAGE_EDIT) | WP_CAP_BIT(WP_CAP_MESSAGE_RETRY) |
        WP_CAP_BIT(WP_CAP_WEB_SEARCH) | WP_CAP_BIT(WP_CAP_TRANSCRIBE);

    switch (provider) {
        case WP_PROVIDER_CHATGPT:
            return kCommonCore | WP_CAP_BIT(WP_CAP_TEMPORARY_MULTI_TURN) |
                   WP_CAP_BIT(WP_CAP_PROJECT_MEMBERSHIP) | WP_CAP_BIT(WP_CAP_EFFORT) |
                   WP_CAP_BIT(WP_CAP_CHAT_BRANCH) | WP_CAP_BIT(WP_CAP_IMAGE_GENERATION) |
                   WP_CAP_BIT(WP_CAP_DEEP_RESEARCH);
        case WP_PROVIDER_CLAUDE:
            return kCommonCore | WP_CAP_BIT(WP_CAP_TEMPORARY_MULTI_TURN) |
                   WP_CAP_BIT(WP_CAP_PROJECT_MEMBERSHIP) | WP_CAP_BIT(WP_CAP_EFFORT);
        case WP_PROVIDER_GEMINI:
            return kCommonCore | WP_CAP_BIT(WP_CAP_TEMPORARY_MULTI_TURN) |
                   WP_CAP_BIT(WP_CAP_EFFORT) | WP_CAP_BIT(WP_CAP_CHAT_BRANCH) |
                   WP_CAP_BIT(WP_CAP_IMAGE_GENERATION) | WP_CAP_BIT(WP_CAP_DEEP_RESEARCH);
        case WP_PROVIDER_GROK:
            return kCommonCore | WP_CAP_BIT(WP_CAP_TEMPORARY_MULTI_TURN) |
                   WP_CAP_BIT(WP_CAP_PROJECT_MEMBERSHIP) |
                   WP_CAP_BIT(WP_CAP_IMAGE_GENERATION);
        case WP_PROVIDER_UNKNOWN:
        default:
            return 0;
    }
}

wp::core::providers::ProviderEngine *require_open_engine(
    wp_client_t *client,
    wp_capability_t cap,
    wp_error_t *err,
    wp_status_t *out_rc
) {
    if (client == nullptr) {
        *out_rc = wp::core::set_error(err, WP_ERR_INVALID_ARG, "client must not be null");
        return nullptr;
    }
    const char *pname = wp_provider_type_name(client->provider);
    std::lock_guard<std::mutex> lock(client->mu);
    if (client->lifecycle.state() != WP_LIFECYCLE_OPEN || !client->engine) {
        *out_rc = wp::core::set_error(
            err,
            WP_ERR_INVALID_STATE,
            "Provider client must be open before invoking resource operations",
            pname
        );
        return nullptr;
    }
    if ((client->capabilities & WP_CAP_BIT(cap)) == 0) {
        *out_rc = wp::core::set_error(
            err,
            WP_ERR_FEATURE_UNAVAILABLE,
            "Requested capability is not supported by this provider",
            pname,
            0,
            -1,
            WP_TRISTATE_FALSE,
            cap,
            true
        );
        return nullptr;
    }
    *out_rc = WP_OK;
    return client->engine.get();
}

std::string sv_to_owned(wp_str_view_t v) {
    return (v.data != nullptr && v.len > 0) ? std::string(v.data, v.len) : std::string();
}

std::vector<uint8_t> bytes_to_vec(const uint8_t *data, size_t len) {
    std::vector<uint8_t> out;
    if (data != nullptr && len > 0) out.assign(data, data + len);
    return out;
}

wp_reactor_t *resolve_client_reactor(
    wp_client_t *client, wp_reactor_t *reactor, wp_error_t *err
) {
    wp_reactor_t *r = reactor;
    if (r == nullptr && client != nullptr) {
        std::lock_guard<std::mutex> lock(client->mu);
        r = client->reactor;
    }
    if (r == nullptr || !r->impl) {
        wp::core::set_error(
            err, WP_ERR_INVALID_ARG,
            "reactor must not be null (pass explicitly or attach via wp_client_attach_reactor)"
        );
        return nullptr;
    }
    return r;
}

wp_reactor_t *resolve_stream_reactor(
    wp_audio_stream_t *stream, wp_reactor_t *reactor, wp_error_t *err
) {
    wp_reactor_t *r = reactor ? reactor : (stream ? stream->reactor : nullptr);
    if (r == nullptr || !r->impl) {
        wp::core::set_error(
            err, WP_ERR_INVALID_ARG, "reactor must not be null for async audio stream operation"
        );
        return nullptr;
    }
    return r;
}

template <typename CoroFn>
wp::core::async::Task<void> run_status_coro(
    wp::core::providers::ProviderEngine *eng,
    wp_async_status_cb on_done,
    void *userdata,
    CoroFn fn
) {
    wp_error_t local_err;
    wp_error_init(&local_err);
    wp_status_t rc = co_await fn(eng, &local_err);
    if (on_done != nullptr) {
        on_done(rc, rc == WP_OK ? nullptr : &local_err, userdata);
    }
    wp_error_reset(&local_err);
    co_return;
}

template <typename CoroFn>
wp::core::async::Task<void> run_str_coro(
    wp::core::providers::ProviderEngine *eng,
    wp_async_str_cb on_done,
    void *userdata,
    CoroFn fn
) {
    wp_error_t local_err;
    wp_error_init(&local_err);
    std::string out_json;
    wp_status_t rc = co_await fn(eng, out_json, &local_err);
    if (on_done != nullptr) {
        wp_str_view_t view{
            (rc == WP_OK && !out_json.empty()) ? out_json.data() : nullptr,
            rc == WP_OK ? out_json.size() : 0
        };
        on_done(rc, view, rc == WP_OK ? nullptr : &local_err, userdata);
    }
    wp_error_reset(&local_err);
    co_return;
}

template <typename CoroFn>
wp::core::async::Task<void> run_bytes_coro(
    wp::core::providers::ProviderEngine *eng,
    wp_async_bytes_cb on_done,
    void *userdata,
    CoroFn fn
) {
    wp_error_t local_err;
    wp_error_init(&local_err);
    std::vector<uint8_t> bytes;
    std::string mime;
    wp_status_t rc = co_await fn(eng, bytes, mime, &local_err);
    if (on_done != nullptr) {
        wp_bytes_view_t bview{
            (rc == WP_OK && !bytes.empty()) ? bytes.data() : nullptr,
            rc == WP_OK ? bytes.size() : 0
        };
        wp_str_view_t mview{
            (rc == WP_OK && !mime.empty()) ? mime.data() : nullptr,
            rc == WP_OK ? mime.size() : 0
        };
        on_done(rc, bview, mview, rc == WP_OK ? nullptr : &local_err, userdata);
    }
    wp_error_reset(&local_err);
    co_return;
}

template <typename CoroFn>
wp_status_t submit_status_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_capability_t cap,
    wp_async_status_cb on_done,
    void *userdata,
    wp_error_t *err,
    CoroFn fn
) {
    wp_reactor_t *r = resolve_client_reactor(client, reactor, err);
    if (r == nullptr) return WP_ERR_INVALID_ARG;
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, cap, err, &rc);
    if (eng == nullptr) return rc;
    wp::core::async::spawn_task(
        *r->impl,
        run_status_coro(eng, on_done, userdata, std::move(fn)),
        [](std::exception_ptr) {}
    );
    return WP_OK;
}

template <typename CoroFn>
wp_status_t submit_str_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_capability_t cap,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err,
    CoroFn fn
) {
    wp_reactor_t *r = resolve_client_reactor(client, reactor, err);
    if (r == nullptr) return WP_ERR_INVALID_ARG;
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, cap, err, &rc);
    if (eng == nullptr) return rc;
    wp::core::async::spawn_task(
        *r->impl,
        run_str_coro(eng, on_done, userdata, std::move(fn)),
        [](std::exception_ptr) {}
    );
    return WP_OK;
}

wp::core::async::Task<void> client_open_coro(
    wp_client_t *client,
    wp::core::providers::ProviderEngine *eng,
    wp_async_status_cb on_done,
    void *userdata
) {
    wp_error_t local_err;
    wp_error_init(&local_err);
    wp_status_t rc = eng ? co_await eng->open_async(&local_err) : WP_ERR_INVALID_STATE;
    {
        std::lock_guard<std::mutex> lock(client->mu);
        if (rc == WP_OK) {
            client->lifecycle.transition(WP_LIFECYCLE_OPEN);
        } else {
            client->lifecycle.transition(WP_LIFECYCLE_OPEN_FAILED);
        }
    }
    if (on_done != nullptr) {
        on_done(rc, rc == WP_OK ? nullptr : &local_err, userdata);
    }
    wp_error_reset(&local_err);
    co_return;
}

wp::core::async::Task<void> client_close_coro(
    wp_client_t *client,
    wp::core::providers::ProviderEngine *eng,
    wp_async_status_cb on_done,
    void *userdata
) {
    wp_error_t local_err;
    wp_error_init(&local_err);
    wp_status_t rc = eng ? co_await eng->close_async(&local_err) : WP_OK;
    {
        std::lock_guard<std::mutex> lock(client->mu);
        if (rc == WP_OK) {
            client->lifecycle.transition(WP_LIFECYCLE_CLOSED);
        } else {
            client->lifecycle.transition(WP_LIFECYCLE_CLOSE_FAILED);
        }
    }
    if (on_done != nullptr) {
        on_done(rc, rc == WP_OK ? nullptr : &local_err, userdata);
    }
    wp_error_reset(&local_err);
    co_return;
}

wp::core::async::Task<void> client_already_ok_coro(wp_async_status_cb on_done, void *userdata) {
    if (on_done != nullptr) on_done(WP_OK, nullptr, userdata);
    co_return;
}

wp::core::async::Task<void> audio_open_coro(
    std::unique_ptr<wp_audio_stream> handle,
    wp_async_audio_stream_cb on_done,
    void *userdata
) {
    wp_error_t local_err;
    wp_error_init(&local_err);
    wp_status_t rc = co_await handle->session->open_async(&local_err);
    if (rc != WP_OK) {
        (void)co_await handle->session->cancel_async(nullptr);
        if (on_done != nullptr) on_done(rc, nullptr, &local_err, userdata);
        wp_error_reset(&local_err);
        co_return;
    }
    if (on_done != nullptr) {
        on_done(WP_OK, handle.release(), nullptr, userdata);
    }
    wp_error_reset(&local_err);
    co_return;
}

wp::core::async::Task<void> audio_push_coro(
    std::shared_ptr<wp::core::audio::AudioStreamSession> sess,
    std::vector<uint8_t> bytes,
    wp_async_status_cb on_done,
    void *userdata
) {
    wp_error_t local_err;
    wp_error_init(&local_err);
    wp_status_t rc = co_await sess->push_async(std::move(bytes), &local_err);
    if (on_done != nullptr) on_done(rc, rc == WP_OK ? nullptr : &local_err, userdata);
    wp_error_reset(&local_err);
    co_return;
}

wp::core::async::Task<void> audio_finish_coro(
    std::shared_ptr<wp::core::audio::AudioStreamSession> sess,
    wp_async_str_cb on_done,
    void *userdata
) {
    wp_error_t local_err;
    wp_error_init(&local_err);
    std::string json;
    wp_status_t rc = co_await sess->finish_async(json, &local_err);
    if (on_done != nullptr) {
        wp_str_view_t view{
            (rc == WP_OK && !json.empty()) ? json.data() : nullptr,
            rc == WP_OK ? json.size() : 0
        };
        on_done(rc, view, rc == WP_OK ? nullptr : &local_err, userdata);
    }
    wp_error_reset(&local_err);
    co_return;
}

wp::core::async::Task<void> audio_cancel_coro(
    std::shared_ptr<wp::core::audio::AudioStreamSession> sess,
    wp_async_status_cb on_done,
    void *userdata
) {
    wp_error_t local_err;
    wp_error_init(&local_err);
    wp_status_t rc = co_await sess->cancel_async(&local_err);
    if (on_done != nullptr) on_done(rc, rc == WP_OK ? nullptr : &local_err, userdata);
    wp_error_reset(&local_err);
    co_return;
}

wp::core::async::Task<void> audio_transcribe_coro(
    wp::core::audio::SpeechAuthContext auth,
    std::vector<uint8_t> bytes,
    wp_audio_config_t cfg,
    std::string lang_hint,
    wp_audio_event_fn on_event,
    void *user_data,
    wp_cancel_token_t *cancel,
    wp_async_str_cb on_done,
    void *userdata
) {
    cfg.language_hint = wp_str_view_t{
        lang_hint.empty() ? nullptr : lang_hint.data(), lang_hint.size()
    };
    wp_error_t local_err;
    wp_error_init(&local_err);
    std::string json;
    wp_status_t rc = co_await wp::core::audio::transcribe_audio_bytes_async(
        std::move(auth), std::move(bytes), cfg, on_event, user_data, cancel, json, &local_err
    );
    if (on_done != nullptr) {
        wp_str_view_t view{
            (rc == WP_OK && !json.empty()) ? json.data() : nullptr,
            rc == WP_OK ? json.size() : 0
        };
        on_done(rc, view, rc == WP_OK ? nullptr : &local_err, userdata);
    }
    wp_error_reset(&local_err);
    co_return;
}

}  // namespace

extern "C" {

void wp_transport_config_init(wp_transport_config_t *cfg) {
    if (cfg == nullptr) return;
    std::memset(cfg, 0, sizeof(*cfg));
    cfg->struct_size = sizeof(wp_transport_config_t);
    cfg->connect_timeout_ms = 10000u;
    cfg->read_timeout_ms = 50000u;
    cfg->max_response_bytes = 64u * 1024u * 1024u;
    cfg->max_stream_bytes = 0;
    cfg->allow_ipv6 = 1;
    cfg->verify_tls = 1;
    cfg->allow_private_ips = 0;
    cfg->trust_env_proxy = 1;
}

void wp_http_response_free(wp_http_response_t *resp) {
    if (resp == nullptr) return;
    wp_owned_bytes_free(&resp->body);
    wp_owned_kv_list_free(&resp->headers);
    resp->status_code = 0;
}

void wp_client_options_init(wp_client_options_t *opts) {
    if (opts == nullptr) return;
    std::memset(opts, 0, sizeof(*opts));
    opts->struct_size = sizeof(wp_client_options_t);
    wp_transport_config_init(&opts->transport);
}

void wp_chat_send_options_init(wp_chat_send_options_t *opts) {
    if (opts == nullptr) return;
    std::memset(opts, 0, sizeof(*opts));
    opts->struct_size = sizeof(wp_chat_send_options_t);
    opts->tool = WP_TOOL_NONE;
}

wp_status_t wp_client_create(
    wp_runtime_t *runtime,
    const wp_account_t *account,
    const wp_client_options_t *opts,
    wp_client_t **out_client,
    wp_error_t *err
) {
    if (out_client == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_client must not be null");
    }
    *out_client = nullptr;
    if (account == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "account must not be null");
    }
    wp_capability_mask_t caps = capabilities_for_provider(account->provider);
    if (caps == 0) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Account has unsupported provider");
    }

    wp_client_options_t effective{};
    wp_client_options_init(&effective);
    if (opts != nullptr) {
        if (opts->struct_size != sizeof(wp_client_options_t)) {
            return wp::core::set_error(
                err, WP_ERR_ABI_MISMATCH, "wp_client_options_t struct_size mismatch"
            );
        }
        if (opts->transport.struct_size != 0 &&
            opts->transport.struct_size != sizeof(wp_transport_config_t)) {
            return wp::core::set_error(
                err, WP_ERR_ABI_MISMATCH, "wp_transport_config_t struct_size mismatch"
            );
        }
        if (opts->custom_transport != nullptr &&
            opts->custom_transport->struct_size != sizeof(wp_transport_vtable_t)) {
            return wp::core::set_error(
                err, WP_ERR_ABI_MISMATCH, "wp_transport_vtable_t struct_size mismatch"
            );
        }
        effective = *opts;
        if (effective.transport.struct_size == 0) {
            wp_transport_config_init(&effective.transport);
        }
    }
    if (effective.transport.connect_timeout_ms == 0 ||
        effective.transport.read_timeout_ms == 0 ||
        effective.transport.max_response_bytes == 0) {
        return wp::core::set_error(
            err, WP_ERR_CONFIGURATION, "Transport timeouts and max_response_bytes must be positive"
        );
    }

    std::string origin_override;
    if (effective.origin_override.data != nullptr && effective.origin_override.len > 0) {
        origin_override.assign(effective.origin_override.data, effective.origin_override.len);
    }

    wp::core::Allocator alloc = runtime ? runtime->allocator : account->allocator;
    void *raw = alloc.allocate(sizeof(wp_client_t));
    if (raw == nullptr) {
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to allocate client");
    }
    try {
        auto *client = new (raw) wp_client{};
        client->allocator = alloc;
        client->provider = account->provider;
        client->capabilities = caps;
        client->engine = wp::core::providers::create_provider_engine(
            account->provider,
            std::move(origin_override),
            account->cookies,
            effective.transport,
            effective.custom_transport,
            err
        );
        if (!client->engine) {
            client->~wp_client();
            alloc.deallocate(client);
            return err && err->status != WP_OK ? err->status : WP_ERR_CONFIGURATION;
        }
        *out_client = client;
    } catch (...) {
        alloc.deallocate(raw);
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to construct client");
    }
    return WP_OK;
}

wp_status_t wp_client_attach_reactor(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_error_t *err
) {
    if (client == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "client must not be null");
    }
    if (reactor != nullptr && !reactor->impl) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Invalid reactor handle");
    }
    std::lock_guard<std::mutex> lock(client->mu);
    client->reactor = reactor;
    return WP_OK;
}

wp_reactor_t *wp_client_reactor(const wp_client_t *client) {
    if (client == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(client->mu);
    return client->reactor;
}

wp_status_t wp_client_open(wp_client_t *client, wp_error_t *err) {
    if (client == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "client must not be null");
    }
    wp::core::providers::ProviderEngine *eng = nullptr;
    {
        std::lock_guard<std::mutex> lock(client->mu);
        if (!client->lifecycle.transition(WP_LIFECYCLE_OPENING)) {
            return wp::core::set_error(
                err,
                WP_ERR_INVALID_STATE,
                "Invalid transition to OPENING state",
                wp_provider_type_name(client->provider)
            );
        }
        eng = client->engine.get();
    }

    wp_status_t open_rc = eng ? eng->open(err) : WP_ERR_INVALID_STATE;
    {
        std::lock_guard<std::mutex> lock(client->mu);
        if (open_rc == WP_OK) {
            client->lifecycle.transition(WP_LIFECYCLE_OPEN);
        } else {
            client->lifecycle.transition(WP_LIFECYCLE_OPEN_FAILED);
        }
    }
    return open_rc;
}

wp_status_t wp_client_close(wp_client_t *client, wp_error_t *err) {
    if (client == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "client must not be null");
    }
    wp::core::providers::ProviderEngine *eng = nullptr;
    {
        std::lock_guard<std::mutex> lock(client->mu);
        if (client->lifecycle.state() == WP_LIFECYCLE_CLOSED) {
            return WP_OK;
        }
        if (!client->lifecycle.transition(WP_LIFECYCLE_CLOSING)) {
            return wp::core::set_error(
                err,
                WP_ERR_INVALID_STATE,
                "Invalid transition to CLOSING state",
                wp_provider_type_name(client->provider)
            );
        }
        eng = client->engine.get();
    }

    wp_status_t close_rc = eng ? eng->close(err) : WP_OK;
    {
        std::lock_guard<std::mutex> lock(client->mu);
        if (close_rc == WP_OK) {
            client->lifecycle.transition(WP_LIFECYCLE_CLOSED);
        } else {
            client->lifecycle.transition(WP_LIFECYCLE_CLOSE_FAILED);
        }
    }
    return close_rc;
}

wp_lifecycle_state_t wp_client_lifecycle_state(const wp_client_t *client) {
    if (client == nullptr) return WP_LIFECYCLE_CLOSED;
    std::lock_guard<std::mutex> lock(client->mu);
    return client->lifecycle.state();
}

wp_provider_type_t wp_client_provider(const wp_client_t *client) {
    return client ? client->provider : WP_PROVIDER_UNKNOWN;
}

wp_capability_mask_t wp_client_capabilities(const wp_client_t *client) {
    return client ? client->capabilities : 0;
}

uint8_t wp_client_has_capability(const wp_client_t *client, wp_capability_t cap) {
    if (client == nullptr || cap == WP_CAP_NONE) return 0;
    return (client->capabilities & WP_CAP_BIT(cap)) != 0 ? 1 : 0;
}

void wp_client_destroy(wp_client_t *client) {
    if (client == nullptr) return;
    // Engine owns custom_transport and destroys its ctx inside wp_transport_destroy.
    wp::core::Allocator alloc = client->allocator;
    client->~wp_client();
    alloc.deallocate(client);
}

wp_status_t wp_chats_send_stream(
    wp_client_t *client,
    const wp_chat_send_options_t *opts,
    wp_stream_event_cb on_event,
    void *userdata,
    wp_timing_snapshot_t *out_timing,
    wp_error_t *err
) {
    if (opts == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "opts must not be null");
    }
    if (opts->struct_size != sizeof(wp_chat_send_options_t)) {
        return wp::core::set_error(
            err, WP_ERR_ABI_MISMATCH, "wp_chat_send_options_t struct_size mismatch"
        );
    }
    if (opts->cancel_token != nullptr && wp_cancel_token_is_cancelled(opts->cancel_token) != 0) {
        return wp::core::set_error(
            err,
            WP_ERR_CANCELLED,
            "Chat operation cancelled before sending",
            wp_provider_type_name(client ? client->provider : WP_PROVIDER_UNKNOWN),
            0,
            -1,
            WP_TRISTATE_FALSE
        );
    }
    wp_status_t rc = WP_OK;
    wp_capability_t req_cap = WP_CAP_CHAT;
    if (opts->action == WP_ACTION_EDIT) {
        req_cap = WP_CAP_MESSAGE_EDIT;
        if (!opts->chat_id.data || opts->chat_id.len == 0 ||
            !opts->target_message_id.data || opts->target_message_id.len == 0) {
            return wp::core::set_error(
                err, WP_ERR_INVALID_ARG, "chat_id and target_message_id are required for edit"
            );
        }
    } else if (opts->action == WP_ACTION_RETRY) {
        req_cap = WP_CAP_MESSAGE_RETRY;
        if (!opts->chat_id.data || opts->chat_id.len == 0 ||
            !opts->target_message_id.data || opts->target_message_id.len == 0) {
            return wp::core::set_error(
                err, WP_ERR_INVALID_ARG, "chat_id and target_message_id are required for retry"
            );
        }
    }
    auto *eng = require_open_engine(client, req_cap, err, &rc);
    if (eng == nullptr) return rc;
    return eng->send_stream(opts, on_event, userdata, out_timing, err);
}

wp_status_t wp_chats_list_page(
    wp_client_t *client,
    wp_str_view_t cursor,
    uint32_t limit,
    wp_owned_str_t *out_page_json,
    wp_error_t *err
) {
    if (out_page_json == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_page_json must not be null");
    }
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_HISTORY, err, &rc);
    if (eng == nullptr) return rc;
    std::string json;
    rc = eng->list_chats(
        (cursor.data && cursor.len > 0) ? std::string_view(cursor.data, cursor.len) : std::string_view{},
        limit,
        json,
        err
    );
    if (rc != WP_OK) return rc;
    return client->allocator.make_owned_str(json, out_page_json, err);
}

wp_status_t wp_chats_get(
    wp_client_t *client,
    wp_str_view_t chat_id,
    wp_owned_str_t *out_chat_json,
    wp_error_t *err
) {
    if (out_chat_json == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_chat_json must not be null");
    }
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_HISTORY, err, &rc);
    if (eng == nullptr) return rc;
    std::string json;
    rc = eng->get_chat(
        (chat_id.data && chat_id.len > 0) ? std::string_view(chat_id.data, chat_id.len) : std::string_view{},
        json,
        err
    );
    if (rc != WP_OK) return rc;
    return client->allocator.make_owned_str(json, out_chat_json, err);
}

wp_status_t wp_chats_rename(
    wp_client_t *client,
    wp_str_view_t chat_id,
    wp_str_view_t title,
    wp_error_t *err
) {
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_RENAME, err, &rc);
    if (eng == nullptr) return rc;
    return eng->rename_chat(
        (chat_id.data && chat_id.len > 0) ? std::string_view(chat_id.data, chat_id.len) : std::string_view{},
        (title.data && title.len > 0) ? std::string_view(title.data, title.len) : std::string_view{},
        err
    );
}

wp_status_t wp_chats_delete(wp_client_t *client, wp_str_view_t chat_id, wp_error_t *err) {
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_DELETE, err, &rc);
    if (eng == nullptr) return rc;
    return eng->delete_chat(
        (chat_id.data && chat_id.len > 0) ? std::string_view(chat_id.data, chat_id.len) : std::string_view{},
        err
    );
}

wp_status_t wp_chats_branch(
    wp_client_t *client,
    wp_str_view_t chat_id,
    wp_str_view_t message_id,
    wp_owned_str_t *out_chat_json,
    wp_error_t *err
) {
    if (out_chat_json == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_chat_json must not be null");
    }
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_CHAT_BRANCH, err, &rc);
    if (eng == nullptr) return rc;
    std::string json;
    rc = eng->branch_chat(
        (chat_id.data && chat_id.len > 0) ? std::string_view(chat_id.data, chat_id.len) : std::string_view{},
        (message_id.data && message_id.len > 0) ? std::string_view(message_id.data, message_id.len) : std::string_view{},
        json,
        err
    );
    if (rc != WP_OK) return rc;
    return client->allocator.make_owned_str(json, out_chat_json, err);
}

wp_status_t wp_chats_move_to_project(
    wp_client_t *client,
    wp_str_view_t chat_id,
    wp_str_view_t project_id,
    wp_error_t *err
) {
    if (!chat_id.data || chat_id.len == 0) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "chat_id must not be empty");
    }
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_PROJECT_MEMBERSHIP, err, &rc);
    if (eng == nullptr) return rc;
    return eng->move_chat_to_project(
        std::string_view(chat_id.data, chat_id.len),
        (project_id.data && project_id.len > 0) ? std::string_view(project_id.data, project_id.len)
                                                : std::string_view{},
        err
    );
}

wp_status_t wp_chats_download_resource(
    wp_client_t *client,
    wp_str_view_t chat_id,
    wp_str_view_t resource_uri,
    wp_owned_bytes_t *out_bytes,
    wp_owned_str_t *out_mime_type,
    wp_error_t *err
) {
    if (out_bytes == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_bytes must not be null");
    }
    if (!resource_uri.data || resource_uri.len == 0) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "resource_uri must not be empty");
    }
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_RESOURCES, err, &rc);
    if (eng == nullptr) return rc;
    std::vector<std::uint8_t> bytes;
    std::string mime;
    rc = eng->download_resource(
        (chat_id.data && chat_id.len > 0) ? std::string_view(chat_id.data, chat_id.len)
                                          : std::string_view{},
        std::string_view(resource_uri.data, resource_uri.len),
        bytes,
        mime,
        err
    );
    if (rc != WP_OK) return rc;
    rc = client->allocator.make_owned_bytes(bytes.data(), bytes.size(), out_bytes, err);
    if (rc != WP_OK) return rc;
    if (out_mime_type != nullptr) {
        rc = client->allocator.make_owned_str(mime, out_mime_type, err);
        if (rc != WP_OK) {
            wp_owned_bytes_free(out_bytes);
            return rc;
        }
    }
    return WP_OK;
}

wp_status_t wp_models_list(
    wp_client_t *client,
    uint8_t force_refresh,
    wp_owned_str_t *out_models_json,
    wp_error_t *err
) {
    if (out_models_json == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_models_json must not be null");
    }
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_MODELS, err, &rc);
    if (eng == nullptr) return rc;
    std::string json;
    rc = eng->list_models(force_refresh != 0, json, err);
    if (rc != WP_OK) return rc;
    return client->allocator.make_owned_str(json, out_models_json, err);
}

wp_status_t wp_projects_list_page(
    wp_client_t *client,
    wp_str_view_t cursor,
    uint32_t limit,
    wp_owned_str_t *out_page_json,
    wp_error_t *err
) {
    if (out_page_json == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_page_json must not be null");
    }
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_PROJECTS, err, &rc);
    if (eng == nullptr) return rc;
    std::string json;
    rc = eng->list_projects(
        (cursor.data && cursor.len > 0) ? std::string_view(cursor.data, cursor.len) : std::string_view{},
        limit,
        json,
        err
    );
    if (rc != WP_OK) return rc;
    return client->allocator.make_owned_str(json, out_page_json, err);
}

wp_status_t wp_projects_get(
    wp_client_t *client,
    wp_str_view_t project_id,
    wp_owned_str_t *out_project_json,
    wp_error_t *err
) {
    if (out_project_json == nullptr || !project_id.data || project_id.len == 0) {
        return wp::core::set_error(
            err, WP_ERR_INVALID_ARG, "project_id and out_project_json are required"
        );
    }
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_PROJECTS, err, &rc);
    if (eng == nullptr) return rc;
    std::string json;
    rc = eng->get_project(std::string_view(project_id.data, project_id.len), json, err);
    if (rc != WP_OK) return rc;
    return client->allocator.make_owned_str(json, out_project_json, err);
}

void wp_project_create_options_init(wp_project_create_options_t *opts) {
    if (opts == nullptr) return;
    std::memset(opts, 0, sizeof(*opts));
    opts->struct_size = static_cast<uint32_t>(sizeof(*opts));
    opts->memory_share = 1;
}

wp_status_t wp_projects_create(
    wp_client_t *client,
    wp_str_view_t name,
    wp_str_view_t instructions,
    wp_owned_str_t *out_project_json,
    wp_error_t *err
) {
    return wp_projects_create_with_options(client, name, instructions, nullptr, out_project_json, err);
}

wp_status_t wp_projects_create_with_options(
    wp_client_t *client,
    wp_str_view_t name,
    wp_str_view_t instructions,
    const wp_project_create_options_t *opts,
    wp_owned_str_t *out_project_json,
    wp_error_t *err
) {
    if (out_project_json == nullptr || !name.data || name.len == 0) {
        return wp::core::set_error(
            err, WP_ERR_INVALID_ARG, "name and out_project_json are required"
        );
    }
    if (opts != nullptr && opts->struct_size != sizeof(*opts)) {
        return wp::core::set_error(
            err, WP_ERR_ABI_MISMATCH, "Invalid wp_project_create_options_t struct_size"
        );
    }
    bool memory_share = opts != nullptr ? (opts->memory_share != 0) : true;
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_PROJECT_CREATE, err, &rc);
    if (eng == nullptr) return rc;
    std::string json;
    rc = eng->create_project_with_options(
        std::string_view(name.data, name.len),
        (instructions.data && instructions.len > 0)
            ? std::string_view(instructions.data, instructions.len)
            : std::string_view{},
        memory_share,
        json,
        err
    );
    if (rc != WP_OK) return rc;
    return client->allocator.make_owned_str(json, out_project_json, err);
}

wp_status_t wp_projects_update(
    wp_client_t *client,
    wp_str_view_t project_id,
    wp_str_view_t name,
    wp_str_view_t instructions,
    wp_owned_str_t *out_project_json,
    wp_error_t *err
) {
    if (out_project_json == nullptr || !project_id.data || project_id.len == 0) {
        return wp::core::set_error(
            err, WP_ERR_INVALID_ARG, "project_id and out_project_json are required"
        );
    }
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_PROJECT_UPDATE, err, &rc);
    if (eng == nullptr) return rc;
    std::string json;
    rc = eng->update_project(
        std::string_view(project_id.data, project_id.len),
        (name.data && name.len > 0) ? std::string_view(name.data, name.len) : std::string_view{},
        (instructions.data && instructions.len > 0)
            ? std::string_view(instructions.data, instructions.len)
            : std::string_view{},
        json,
        err
    );
    if (rc != WP_OK) return rc;
    return client->allocator.make_owned_str(json, out_project_json, err);
}

wp_status_t wp_projects_delete(
    wp_client_t *client,
    wp_str_view_t project_id,
    wp_error_t *err
) {
    if (!project_id.data || project_id.len == 0) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "project_id must not be empty");
    }
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_PROJECT_DELETE, err, &rc);
    if (eng == nullptr) return rc;
    return eng->delete_project(std::string_view(project_id.data, project_id.len), err);
}

wp_status_t wp_projects_attachments_list(
    wp_client_t *client,
    wp_str_view_t project_id,
    wp_owned_str_t *out_list_json,
    wp_error_t *err
) {
    if (out_list_json == nullptr || !project_id.data || project_id.len == 0) {
        return wp::core::set_error(
            err, WP_ERR_INVALID_ARG, "project_id and out_list_json are required"
        );
    }
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_ATTACHMENTS, err, &rc);
    if (eng == nullptr) return rc;
    std::string json;
    rc = eng->list_project_attachments(std::string_view(project_id.data, project_id.len), json, err);
    if (rc != WP_OK) return rc;
    return client->allocator.make_owned_str(json, out_list_json, err);
}

wp_status_t wp_projects_attachments_upload(
    wp_client_t *client,
    wp_str_view_t project_id,
    wp_str_view_t filename,
    wp_str_view_t mime_type,
    wp_bytes_view_t data,
    wp_owned_str_t *out_attachment_json,
    wp_error_t *err
) {
    if (out_attachment_json == nullptr || !project_id.data || project_id.len == 0 ||
        !filename.data || filename.len == 0) {
        return wp::core::set_error(
            err, WP_ERR_INVALID_ARG, "project_id, filename, and out_attachment_json are required"
        );
    }
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_ATTACHMENTS, err, &rc);
    if (eng == nullptr) return rc;
    std::string json;
    rc = eng->upload_project_attachment(
        std::string_view(project_id.data, project_id.len),
        std::string_view(filename.data, filename.len),
        (mime_type.data && mime_type.len > 0) ? std::string_view(mime_type.data, mime_type.len)
                                              : std::string_view{},
        data.data,
        data.len,
        json,
        err
    );
    if (rc != WP_OK) return rc;
    return client->allocator.make_owned_str(json, out_attachment_json, err);
}

wp_status_t wp_projects_attachments_delete(
    wp_client_t *client,
    wp_str_view_t project_id,
    wp_str_view_t attachment_id,
    wp_error_t *err
) {
    if (!project_id.data || project_id.len == 0 || !attachment_id.data || attachment_id.len == 0) {
        return wp::core::set_error(
            err, WP_ERR_INVALID_ARG, "project_id and attachment_id are required"
        );
    }
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_ATTACHMENTS, err, &rc);
    if (eng == nullptr) return rc;
    return eng->delete_project_attachment(
        std::string_view(project_id.data, project_id.len),
        std::string_view(attachment_id.data, attachment_id.len),
        err
    );
}

}  // extern "C"

namespace {

std::optional<std::string> serialize_audio_info_json(
    const wp::core::audio::AudioInfo &info
) {
    wp::core::json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "format", wp::core::audio::audio_format_name(info.format));
    jb.obj_add_i64(root, "size_bytes", static_cast<std::int64_t>(info.size_bytes));
    if (info.sample_rate_hz > 0) {
        jb.obj_add_i64(root, "sample_rate_hz", static_cast<std::int64_t>(info.sample_rate_hz));
    } else {
        jb.obj_add_null(root, "sample_rate_hz");
    }
    if (info.channels > 0) {
        jb.obj_add_i64(root, "channels", static_cast<std::int64_t>(info.channels));
    } else {
        jb.obj_add_null(root, "channels");
    }
    if (info.sample_width > 0) {
        jb.obj_add_i64(root, "sample_width", static_cast<std::int64_t>(info.sample_width));
    } else {
        jb.obj_add_null(root, "sample_width");
    }
    if (info.duration_seconds.has_value()) {
        jb.obj_add_val(root, "duration_seconds", yyjson_mut_real(jb.doc(), *info.duration_seconds));
    } else {
        jb.obj_add_null(root, "duration_seconds");
    }
    return jb.dump();
}

wp_audio_config_t normalize_audio_config_arg(const wp_audio_config_t *config) noexcept {
    wp_audio_config_t out{};
    wp_audio_config_init(&out);
    if (config == nullptr) return out;
    if (config->struct_size == 0 || config->struct_size >= sizeof(wp_audio_config_t)) {
        out = *config;
        out.struct_size = static_cast<uint32_t>(sizeof(wp_audio_config_t));
    } else {
        std::memcpy(&out, config, config->struct_size);
        out.struct_size = static_cast<uint32_t>(sizeof(wp_audio_config_t));
    }
    if (out.sample_rate_hz == 0) out.sample_rate_hz = 16000;
    if (out.channels == 0) out.channels = 1;
    if (out.bits_per_sample == 0) out.bits_per_sample = 16;
    return out;
}

}  // namespace

extern "C" {

void wp_audio_config_init(wp_audio_config_t *config) {
    if (config == nullptr) return;
    std::memset(config, 0, sizeof(*config));
    config->struct_size = static_cast<uint32_t>(sizeof(wp_audio_config_t));
    config->format = WP_AUDIO_PCM16;
    config->sample_rate_hz = 16000;
    config->channels = 1;
    config->bits_per_sample = 16;
}

wp_status_t wp_audio_inspect(
    const uint8_t *audio_bytes,
    size_t audio_len,
    wp_str_view_t filename,
    wp_audio_format_t format_hint,
    uint32_t sample_rate_hz,
    uint16_t channels,
    wp_owned_str_t *out_info_json,
    wp_error_t *err
) {
    if (out_info_json == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_info_json must not be null");
    }
    out_info_json->data = nullptr;
    out_info_json->len = 0;

    std::string_view fname =
        (filename.data != nullptr && filename.len > 0)
            ? std::string_view(filename.data, filename.len)
            : std::string_view{};
    bool has_hint = (format_hint != WP_AUDIO_UNKNOWN);
    wp_audio_format_t effective_hint = has_hint ? format_hint : WP_AUDIO_PCM16;

    auto info = wp::core::audio::inspect_audio_bytes(
        audio_bytes,
        audio_len,
        fname,
        effective_hint,
        has_hint,
        sample_rate_hz,
        channels,
        err
    );
    if (!info.has_value()) {
        return (err && err->status != WP_OK) ? err->status : WP_ERR_AUDIO_VALIDATION;
    }

    auto dumped = serialize_audio_info_json(*info);
    if (!dumped) {
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to serialize audio info");
    }
    return wp::core::Allocator::system().make_owned_str(*dumped, out_info_json, err);
}

wp_status_t wp_audio_limits_for_provider(
    wp_provider_type_t provider,
    wp_owned_str_t *out_limits_json,
    wp_error_t *err
) {
    if (out_limits_json == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_limits_json must not be null");
    }
    out_limits_json->data = nullptr;
    out_limits_json->len = 0;
    if (provider == WP_PROVIDER_UNKNOWN) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Unsupported provider");
    }
    std::string json = wp::core::audio::provider_audio_limits_json(provider);
    return wp::core::Allocator::system().make_owned_str(json, out_limits_json, err);
}

wp_status_t wp_audio_limits(
    wp_client_t *client,
    wp_owned_str_t *out_limits_json,
    wp_error_t *err
) {
    if (out_limits_json == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_limits_json must not be null");
    }
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_TRANSCRIBE, err, &rc);
    if (eng == nullptr) return rc;
    std::string json;
    rc = eng->audio_limits(json, err);
    if (rc != WP_OK) return rc;
    return client->allocator.make_owned_str(json, out_limits_json, err);
}

wp_status_t wp_audio_validate_for_provider(
    wp_provider_type_t provider,
    const uint8_t *audio_bytes,
    size_t audio_len,
    wp_str_view_t filename,
    wp_audio_format_t format_hint,
    uint32_t sample_rate_hz,
    uint16_t channels,
    wp_owned_str_t *out_info_json,
    wp_error_t *err
) {
    if (out_info_json != nullptr) {
        out_info_json->data = nullptr;
        out_info_json->len = 0;
    }
    if (provider == WP_PROVIDER_UNKNOWN) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Unsupported provider");
    }
    const char *pname = wp_provider_type_name(provider);
    std::string_view fname =
        (filename.data != nullptr && filename.len > 0)
            ? std::string_view(filename.data, filename.len)
            : std::string_view{};
    bool has_hint = (format_hint != WP_AUDIO_UNKNOWN);
    wp_audio_format_t effective_hint = has_hint ? format_hint : WP_AUDIO_PCM16;

    auto info = wp::core::audio::inspect_audio_bytes(
        audio_bytes,
        audio_len,
        fname,
        effective_hint,
        has_hint,
        sample_rate_hz,
        channels,
        err
    );
    if (!info.has_value()) {
        return (err && err->status != WP_OK) ? err->status : WP_ERR_AUDIO_VALIDATION;
    }

    std::string lim_json = wp::core::audio::provider_audio_limits_json(provider);
    auto doc = wp::core::json::JsonDoc::parse(lim_json, nullptr);
    if (doc.has_value() && yyjson_is_obj(doc->root())) {
        yyjson_val *root = doc->root();
        yyjson_val *fmts = yyjson_obj_get(root, "supported_formats");
        if (yyjson_is_arr(fmts) && yyjson_arr_size(fmts) > 0) {
            std::string_view actual = wp::core::audio::audio_format_name(info->format);
            bool found = false;
            size_t idx = 0, max = 0;
            yyjson_val *el = nullptr;
            yyjson_arr_foreach(fmts, idx, max, el) {
                auto s = wp::core::json::JsonDoc::as_str(el);
                if (s && *s == actual) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                return wp::core::set_error(
                    err,
                    WP_ERR_AUDIO_VALIDATION,
                    std::string(pname) + " does not support '" + std::string(actual) + "' audio",
                    pname
                );
            }
        }
        if (auto max_bytes = wp::core::json::JsonDoc::as_i64(yyjson_obj_get(root, "max_bytes"))) {
            if (*max_bytes > 0 && info->size_bytes > static_cast<size_t>(*max_bytes)) {
                return wp::core::set_error(
                    err,
                    WP_ERR_AUDIO_VALIDATION,
                    std::string(pname) + " audio size (" + std::to_string(info->size_bytes) +
                        " bytes) exceeds maximum (" + std::to_string(*max_bytes) + " bytes)",
                    pname
                );
            }
        }
        yyjson_val *max_dur_v = yyjson_obj_get(root, "max_duration_seconds");
        if (max_dur_v != nullptr && !yyjson_is_null(max_dur_v) && info->duration_seconds.has_value()) {
            double max_dur = yyjson_is_real(max_dur_v)
                                 ? yyjson_get_real(max_dur_v)
                                 : static_cast<double>(yyjson_get_sint(max_dur_v));
            if (max_dur > 0.0 && *info->duration_seconds > max_dur) {
                return wp::core::set_error(
                    err,
                    WP_ERR_AUDIO_VALIDATION,
                    std::string(pname) + " audio duration exceeds maximum (" +
                        std::to_string(static_cast<long long>(max_dur)) + "s)",
                    pname
                );
            }
        }
    }

    if (out_info_json != nullptr) {
        auto dumped = serialize_audio_info_json(*info);
        if (!dumped) {
            return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to serialize audio info");
        }
        return wp::core::Allocator::system().make_owned_str(*dumped, out_info_json, err);
    }
    return WP_OK;
}

wp_status_t wp_audio_validate(
    wp_client_t *client,
    const uint8_t *audio_bytes,
    size_t audio_len,
    wp_str_view_t filename,
    wp_audio_format_t format_hint,
    uint32_t sample_rate_hz,
    uint16_t channels,
    wp_owned_str_t *out_info_json,
    wp_error_t *err
) {
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_TRANSCRIBE, err, &rc);
    if (eng == nullptr) return rc;
    (void)eng;
    return wp_audio_validate_for_provider(
        client->provider, audio_bytes, audio_len, filename, format_hint, sample_rate_hz, channels,
        out_info_json, err
    );
}

wp_status_t wp_audio_open_stream(
    wp_client_t *client,
    const wp_audio_config_t *config,
    wp_audio_event_fn on_event,
    void *user_data,
    wp_cancel_token_t *cancel,
    wp_audio_stream_t **out_stream,
    wp_error_t *err
) {
    if (out_stream == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_stream must not be null");
    }
    *out_stream = nullptr;
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_TRANSCRIBE, err, &rc);
    if (eng == nullptr) return rc;

    wp::core::audio::SpeechAuthContext auth;
    rc = eng->speech_auth_context(auth, err);
    if (rc != WP_OK) return rc;

    wp_audio_config_t cfg = normalize_audio_config_arg(config);
    auto sess = wp::core::audio::create_speech_session(
        auth, &cfg, on_event, user_data, cancel, err
    );
    if (!sess) {
        return (err && err->status != WP_OK) ? err->status : WP_ERR_TRANSCRIPTION;
    }
    auto handle = std::make_unique<wp_audio_stream>();
    handle->session = std::move(sess);
    handle->allocator = client->allocator;
    handle->provider = client->provider;
    *out_stream = handle.release();
    return WP_OK;
}

wp_status_t wp_audio_stream_push(
    wp_audio_stream_t *stream,
    const uint8_t *audio_bytes,
    size_t audio_len,
    wp_error_t *err
) {
    if (stream == nullptr || !stream->session) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "stream must not be null");
    }
    return stream->session->push(audio_bytes, audio_len, err);
}

wp_status_t wp_audio_stream_finish(
    wp_audio_stream_t *stream,
    wp_owned_str_t *out_result_json,
    wp_error_t *err
) {
    if (stream == nullptr || !stream->session || out_result_json == nullptr) {
        return wp::core::set_error(
            err, WP_ERR_INVALID_ARG, "stream and out_result_json must not be null"
        );
    }
    std::string json;
    wp_status_t rc = stream->session->finish(json, err);
    if (rc != WP_OK) return rc;
    return stream->allocator.make_owned_str(json, out_result_json, err);
}

wp_status_t wp_audio_stream_cancel(
    wp_audio_stream_t *stream,
    wp_error_t *err
) {
    if (stream == nullptr || !stream->session) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "stream must not be null");
    }
    return stream->session->cancel(err);
}

void wp_audio_stream_destroy(wp_audio_stream_t *stream) {
    if (stream != nullptr && stream->session) {
        stream->session->request_stop();
    }
    delete stream;
}

wp_status_t wp_audio_transcribe(
    wp_client_t *client,
    const uint8_t *audio_bytes,
    size_t audio_len,
    const wp_audio_config_t *config,
    wp_cancel_token_t *cancel,
    wp_owned_str_t *out_result_json,
    wp_error_t *err
) {
    return wp_audio_transcribe_stream(
        client, audio_bytes, audio_len, config, nullptr, nullptr, cancel, out_result_json, err
    );
}

wp_status_t wp_audio_transcribe_stream(
    wp_client_t *client,
    const uint8_t *audio_bytes,
    size_t audio_len,
    const wp_audio_config_t *config,
    wp_audio_event_fn on_event,
    void *user_data,
    wp_cancel_token_t *cancel,
    wp_owned_str_t *out_result_json,
    wp_error_t *err
) {
    if (out_result_json == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_result_json must not be null");
    }
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_TRANSCRIBE, err, &rc);
    if (eng == nullptr) return rc;

    wp::core::audio::SpeechAuthContext auth;
    rc = eng->speech_auth_context(auth, err);
    if (rc != WP_OK) return rc;

    wp_audio_config_t cfg = normalize_audio_config_arg(config);
    std::string json;
    rc = wp::core::audio::transcribe_audio_bytes(
        auth, audio_bytes, audio_len, &cfg, on_event, user_data, cancel, json, err
    );
    if (rc != WP_OK) return rc;
    return client->allocator.make_owned_str(json, out_result_json, err);
}

wp_status_t wp_account_verify(
    wp_client_t *client,
    wp_owned_str_t *out_account_json,
    wp_error_t *err
) {
    if (out_account_json == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_account_json must not be null");
    }
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_AUTH, err, &rc);
    if (eng == nullptr) return rc;
    std::string json;
    rc = eng->verify_account(json, err);
    if (rc != WP_OK) return rc;
    return client->allocator.make_owned_str(json, out_account_json, err);
}

wp_status_t wp_chats_prepare(
    wp_client_t *client,
    wp_str_view_t chat_id,
    wp_owned_str_t *out_chat_json,
    wp_error_t *err
) {
    if (out_chat_json == nullptr || !chat_id.data || chat_id.len == 0) {
        return wp::core::set_error(
            err, WP_ERR_INVALID_ARG, "chat_id and out_chat_json are required"
        );
    }
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_CHAT, err, &rc);
    if (eng == nullptr) return rc;
    std::string json;
    rc = eng->prepare_chat(std::string_view(chat_id.data, chat_id.len), json, err);
    if (rc != WP_OK) return rc;
    return client->allocator.make_owned_str(json, out_chat_json, err);
}

wp_status_t wp_projects_list_chats(
    wp_client_t *client,
    wp_str_view_t project_id,
    uint32_t limit,
    wp_str_view_t cursor,
    wp_owned_str_t *out_chats_json,
    wp_error_t *err
) {
    if (out_chats_json == nullptr || !project_id.data || project_id.len == 0) {
        return wp::core::set_error(
            err, WP_ERR_INVALID_ARG, "project_id and out_chats_json are required"
        );
    }
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_PROJECTS, err, &rc);
    if (eng == nullptr) return rc;
    std::string json;
    rc = eng->list_project_chats(
        std::string_view(project_id.data, project_id.len),
        limit,
        (cursor.data && cursor.len > 0) ? std::string_view(cursor.data, cursor.len)
                                        : std::string_view{},
        json,
        err
    );
    if (rc != WP_OK) return rc;
    return client->allocator.make_owned_str(json, out_chats_json, err);
}

wp_status_t wp_projects_options(
    wp_client_t *client,
    wp_owned_str_t *out_options_json,
    wp_error_t *err
) {
    if (out_options_json == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_options_json must not be null");
    }
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_PROJECTS, err, &rc);
    if (eng == nullptr) return rc;
    std::string json;
    rc = eng->project_options(json, err);
    if (rc != WP_OK) return rc;
    return client->allocator.make_owned_str(json, out_options_json, err);
}

wp_status_t wp_research_start(
    wp_client_t *client,
    wp_str_view_t prompt,
    wp_str_view_t chat_id,
    wp_str_view_t model_id,
    wp_cancel_token_t *cancel,
    wp_owned_str_t *out_session_json,
    wp_error_t *err
) {
    if (cancel != nullptr && wp_cancel_token_is_cancelled(cancel)) {
        return wp::core::set_error(err, WP_ERR_CANCELLED, "Operation cancelled");
    }
    if (out_session_json == nullptr || !prompt.data || prompt.len == 0) {
        return wp::core::set_error(
            err, WP_ERR_INVALID_ARG, "prompt and out_session_json are required"
        );
    }
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_DEEP_RESEARCH, err, &rc);
    if (eng == nullptr) return rc;
    std::string json;
    rc = eng->research_start(
        std::string_view(prompt.data, prompt.len),
        (chat_id.data && chat_id.len > 0) ? std::string_view(chat_id.data, chat_id.len)
                                          : std::string_view{},
        (model_id.data && model_id.len > 0) ? std::string_view(model_id.data, model_id.len)
                                            : std::string_view{},
        json,
        err
    );
    if (rc != WP_OK) return rc;
    return client->allocator.make_owned_str(json, out_session_json, err);
}

wp_status_t wp_research_approve(
    wp_client_t *client,
    wp_str_view_t session_id,
    wp_str_view_t chat_id,
    wp_cancel_token_t *cancel,
    wp_owned_str_t *out_session_json,
    wp_error_t *err
) {
    if (cancel != nullptr && wp_cancel_token_is_cancelled(cancel)) {
        return wp::core::set_error(err, WP_ERR_CANCELLED, "Operation cancelled");
    }
    if (out_session_json == nullptr || !session_id.data || session_id.len == 0) {
        return wp::core::set_error(
            err, WP_ERR_INVALID_ARG, "session_id and out_session_json are required"
        );
    }
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_DEEP_RESEARCH, err, &rc);
    if (eng == nullptr) return rc;
    std::string json;
    rc = eng->research_approve(
        std::string_view(session_id.data, session_id.len),
        (chat_id.data && chat_id.len > 0) ? std::string_view(chat_id.data, chat_id.len)
                                          : std::string_view{},
        json,
        err
    );
    if (rc != WP_OK) return rc;
    return client->allocator.make_owned_str(json, out_session_json, err);
}

wp_status_t wp_research_poll(
    wp_client_t *client,
    wp_str_view_t session_id,
    wp_str_view_t chat_id,
    wp_cancel_token_t *cancel,
    wp_owned_str_t *out_session_json,
    wp_error_t *err
) {
    if (cancel != nullptr && wp_cancel_token_is_cancelled(cancel)) {
        return wp::core::set_error(err, WP_ERR_CANCELLED, "Operation cancelled");
    }
    if (out_session_json == nullptr || !session_id.data || session_id.len == 0) {
        return wp::core::set_error(
            err, WP_ERR_INVALID_ARG, "session_id and out_session_json are required"
        );
    }
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_DEEP_RESEARCH, err, &rc);
    if (eng == nullptr) return rc;
    std::string json;
    rc = eng->research_poll(
        std::string_view(session_id.data, session_id.len),
        (chat_id.data && chat_id.len > 0) ? std::string_view(chat_id.data, chat_id.len)
                                          : std::string_view{},
        json,
        err
    );
    if (rc != WP_OK) return rc;
    return client->allocator.make_owned_str(json, out_session_json, err);
}

wp_status_t wp_research_cancel(
    wp_client_t *client,
    wp_str_view_t session_id,
    wp_error_t *err
) {
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_DEEP_RESEARCH, err, &rc);
    if (eng == nullptr) return rc;
    return eng->research_cancel(
        (session_id.data && session_id.len > 0)
            ? std::string_view(session_id.data, session_id.len)
            : std::string_view{},
        err
    );
}

/* --- Reactor-bound Asynchronous Entrypoints --- */

wp_status_t wp_client_open_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_async_status_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    if (client == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "client must not be null");
    }
    wp_reactor_t *r = resolve_client_reactor(client, reactor, err);
    if (r == nullptr) return WP_ERR_INVALID_ARG;
    wp::core::providers::ProviderEngine *eng = nullptr;
    {
        std::lock_guard<std::mutex> lock(client->mu);
        if (!client->lifecycle.transition(WP_LIFECYCLE_OPENING)) {
            return wp::core::set_error(
                err,
                WP_ERR_INVALID_STATE,
                "Invalid transition to OPENING state",
                wp_provider_type_name(client->provider)
            );
        }
        eng = client->engine.get();
    }
    wp::core::async::spawn_task(
        *r->impl, client_open_coro(client, eng, on_done, userdata), [](std::exception_ptr) {}
    );
    return WP_OK;
}

wp_status_t wp_client_close_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_async_status_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    if (client == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "client must not be null");
    }
    wp_reactor_t *r = resolve_client_reactor(client, reactor, err);
    if (r == nullptr) return WP_ERR_INVALID_ARG;
    wp::core::providers::ProviderEngine *eng = nullptr;
    bool already_closed = false;
    {
        std::lock_guard<std::mutex> lock(client->mu);
        if (client->lifecycle.state() == WP_LIFECYCLE_CLOSED) {
            already_closed = true;
        } else if (!client->lifecycle.transition(WP_LIFECYCLE_CLOSING)) {
            return wp::core::set_error(
                err,
                WP_ERR_INVALID_STATE,
                "Invalid transition to CLOSING state",
                wp_provider_type_name(client->provider)
            );
        } else {
            eng = client->engine.get();
        }
    }
    if (already_closed) {
        wp::core::async::spawn_task(
            *r->impl, client_already_ok_coro(on_done, userdata), [](std::exception_ptr) {}
        );
        return WP_OK;
    }
    wp::core::async::spawn_task(
        *r->impl, client_close_coro(client, eng, on_done, userdata), [](std::exception_ptr) {}
    );
    return WP_OK;
}

wp_status_t wp_chats_list_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t cursor,
    uint32_t limit,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    std::string c = sv_to_owned(cursor);
    return submit_str_async(
        client, reactor, WP_CAP_HISTORY, on_done, userdata, err,
        [c = std::move(c), limit](wp::core::providers::ProviderEngine *e, std::string &out, wp_error_t *er) {
            return e->list_chats_async(c, limit, out, er);
        }
    );
}

wp_status_t wp_chats_get_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t chat_id,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    std::string cid = sv_to_owned(chat_id);
    return submit_str_async(
        client, reactor, WP_CAP_HISTORY, on_done, userdata, err,
        [cid = std::move(cid)](wp::core::providers::ProviderEngine *e, std::string &out, wp_error_t *er) {
            return e->get_chat_async(cid, out, er);
        }
    );
}

wp_status_t wp_chats_rename_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t chat_id,
    wp_str_view_t title,
    wp_async_status_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    std::string cid = sv_to_owned(chat_id);
    std::string ttl = sv_to_owned(title);
    return submit_status_async(
        client, reactor, WP_CAP_RENAME, on_done, userdata, err,
        [cid = std::move(cid), ttl = std::move(ttl)](wp::core::providers::ProviderEngine *e, wp_error_t *er) {
            return e->rename_chat_async(cid, ttl, er);
        }
    );
}

wp_status_t wp_chats_delete_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t chat_id,
    wp_async_status_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    std::string cid = sv_to_owned(chat_id);
    return submit_status_async(
        client, reactor, WP_CAP_DELETE, on_done, userdata, err,
        [cid = std::move(cid)](wp::core::providers::ProviderEngine *e, wp_error_t *er) {
            return e->delete_chat_async(cid, er);
        }
    );
}

wp_status_t wp_chats_branch_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t chat_id,
    wp_str_view_t message_id,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    std::string cid = sv_to_owned(chat_id);
    std::string mid = sv_to_owned(message_id);
    return submit_str_async(
        client, reactor, WP_CAP_CHAT_BRANCH, on_done, userdata, err,
        [cid = std::move(cid), mid = std::move(mid)](wp::core::providers::ProviderEngine *e, std::string &out, wp_error_t *er) {
            return e->branch_chat_async(cid, mid, out, er);
        }
    );
}

wp_status_t wp_chats_move_to_project_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t chat_id,
    wp_str_view_t project_id,
    wp_async_status_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    if (!chat_id.data || chat_id.len == 0) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "chat_id must not be empty");
    }
    std::string cid = sv_to_owned(chat_id);
    std::string pid = sv_to_owned(project_id);
    return submit_status_async(
        client, reactor, WP_CAP_PROJECT_MEMBERSHIP, on_done, userdata, err,
        [cid = std::move(cid), pid = std::move(pid)](wp::core::providers::ProviderEngine *e, wp_error_t *er) {
            return e->move_chat_to_project_async(cid, pid, er);
        }
    );
}

wp_status_t wp_chats_prepare_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t chat_id,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    if (!chat_id.data || chat_id.len == 0) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "chat_id is required");
    }
    std::string cid = sv_to_owned(chat_id);
    return submit_str_async(
        client, reactor, WP_CAP_CHAT, on_done, userdata, err,
        [cid = std::move(cid)](wp::core::providers::ProviderEngine *e, std::string &out, wp_error_t *er) {
            return e->prepare_chat_async(cid, out, er);
        }
    );
}

wp_status_t wp_chats_download_resource_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t chat_id,
    wp_str_view_t resource_uri,
    wp_async_bytes_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    if (!resource_uri.data || resource_uri.len == 0) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "resource_uri must not be empty");
    }
    wp_reactor_t *r = resolve_client_reactor(client, reactor, err);
    if (r == nullptr) return WP_ERR_INVALID_ARG;
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_RESOURCES, err, &rc);
    if (eng == nullptr) return rc;
    std::string cid = sv_to_owned(chat_id);
    std::string uri = sv_to_owned(resource_uri);
    wp::core::async::spawn_task(
        *r->impl,
        run_bytes_coro(
            eng, on_done, userdata,
            [cid = std::move(cid), uri = std::move(uri)](
                wp::core::providers::ProviderEngine *e,
                std::vector<uint8_t> &out_bytes,
                std::string &out_mime,
                wp_error_t *er
            ) {
                return e->download_resource_async(cid, uri, out_bytes, out_mime, er);
            }
        ),
        [](std::exception_ptr) {}
    );
    return WP_OK;
}

wp_status_t wp_models_list_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    uint8_t force_refresh,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    bool force = (force_refresh != 0);
    return submit_str_async(
        client, reactor, WP_CAP_MODELS, on_done, userdata, err,
        [force](wp::core::providers::ProviderEngine *e, std::string &out, wp_error_t *er) {
            return e->list_models_async(force, out, er);
        }
    );
}

wp_status_t wp_projects_list_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t cursor,
    uint32_t limit,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    std::string cur = sv_to_owned(cursor);
    return submit_str_async(
        client, reactor, WP_CAP_PROJECTS, on_done, userdata, err,
        [cur = std::move(cur), limit](wp::core::providers::ProviderEngine *e, std::string &out, wp_error_t *er) {
            return e->list_projects_async(cur, limit, out, er);
        }
    );
}

wp_status_t wp_projects_get_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t project_id,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    if (!project_id.data || project_id.len == 0) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "project_id is required");
    }
    std::string pid = sv_to_owned(project_id);
    return submit_str_async(
        client, reactor, WP_CAP_PROJECTS, on_done, userdata, err,
        [pid = std::move(pid)](wp::core::providers::ProviderEngine *e, std::string &out, wp_error_t *er) {
            return e->get_project_async(pid, out, er);
        }
    );
}

wp_status_t wp_projects_create_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t name,
    wp_str_view_t instructions,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    return wp_projects_create_with_options_async(
        client, reactor, name, instructions, nullptr, on_done, userdata, err
    );
}

wp_status_t wp_projects_create_with_options_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t name,
    wp_str_view_t instructions,
    const wp_project_create_options_t *opts,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    if (!name.data || name.len == 0) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "name is required");
    }
    if (opts != nullptr && opts->struct_size != sizeof(*opts)) {
        return wp::core::set_error(
            err, WP_ERR_ABI_MISMATCH, "Invalid wp_project_create_options_t struct_size"
        );
    }
    bool memory_share = opts != nullptr ? (opts->memory_share != 0) : true;
    std::string n = sv_to_owned(name);
    std::string ins = sv_to_owned(instructions);
    return submit_str_async(
        client, reactor, WP_CAP_PROJECT_CREATE, on_done, userdata, err,
        [n = std::move(n), ins = std::move(ins), memory_share](
            wp::core::providers::ProviderEngine *e, std::string &out, wp_error_t *er
        ) {
            return e->create_project_with_options_async(n, ins, memory_share, out, er);
        }
    );
}

wp_status_t wp_projects_update_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t project_id,
    wp_str_view_t name,
    wp_str_view_t instructions,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    if (!project_id.data || project_id.len == 0) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "project_id is required");
    }
    std::string pid = sv_to_owned(project_id);
    std::string n = sv_to_owned(name);
    std::string ins = sv_to_owned(instructions);
    return submit_str_async(
        client, reactor, WP_CAP_PROJECT_UPDATE, on_done, userdata, err,
        [pid = std::move(pid), n = std::move(n), ins = std::move(ins)](
            wp::core::providers::ProviderEngine *e, std::string &out, wp_error_t *er
        ) {
            return e->update_project_async(pid, n, ins, out, er);
        }
    );
}

wp_status_t wp_projects_delete_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t project_id,
    wp_async_status_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    if (!project_id.data || project_id.len == 0) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "project_id must not be empty");
    }
    std::string pid = sv_to_owned(project_id);
    return submit_status_async(
        client, reactor, WP_CAP_PROJECT_DELETE, on_done, userdata, err,
        [pid = std::move(pid)](wp::core::providers::ProviderEngine *e, wp_error_t *er) {
            return e->delete_project_async(pid, er);
        }
    );
}

wp_status_t wp_projects_attachments_list_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t project_id,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    if (!project_id.data || project_id.len == 0) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "project_id is required");
    }
    std::string pid = sv_to_owned(project_id);
    return submit_str_async(
        client, reactor, WP_CAP_ATTACHMENTS, on_done, userdata, err,
        [pid = std::move(pid)](wp::core::providers::ProviderEngine *e, std::string &out, wp_error_t *er) {
            return e->list_project_attachments_async(pid, out, er);
        }
    );
}

wp_status_t wp_projects_attachments_upload_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t project_id,
    wp_str_view_t filename,
    wp_str_view_t mime_type,
    wp_bytes_view_t data,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    if (!project_id.data || project_id.len == 0 || !filename.data || filename.len == 0) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "project_id and filename are required");
    }
    std::string pid = sv_to_owned(project_id);
    std::string fname = sv_to_owned(filename);
    std::string mime = sv_to_owned(mime_type);
    std::vector<uint8_t> buf = bytes_to_vec(data.data, data.len);
    return submit_str_async(
        client, reactor, WP_CAP_ATTACHMENTS, on_done, userdata, err,
        [pid = std::move(pid), fname = std::move(fname), mime = std::move(mime), buf = std::move(buf)](
            wp::core::providers::ProviderEngine *e, std::string &out, wp_error_t *er
        ) {
            return e->upload_project_attachment_async(pid, fname, mime, buf, out, er);
        }
    );
}

wp_status_t wp_projects_attachments_delete_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t project_id,
    wp_str_view_t attachment_id,
    wp_async_status_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    if (!project_id.data || project_id.len == 0 || !attachment_id.data || attachment_id.len == 0) {
        return wp::core::set_error(
            err, WP_ERR_INVALID_ARG, "project_id and attachment_id are required"
        );
    }
    std::string pid = sv_to_owned(project_id);
    std::string aid = sv_to_owned(attachment_id);
    return submit_status_async(
        client, reactor, WP_CAP_ATTACHMENTS, on_done, userdata, err,
        [pid = std::move(pid), aid = std::move(aid)](wp::core::providers::ProviderEngine *e, wp_error_t *er) {
            return e->delete_project_attachment_async(pid, aid, er);
        }
    );
}

wp_status_t wp_projects_list_chats_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t project_id,
    uint32_t limit,
    wp_str_view_t cursor,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    if (!project_id.data || project_id.len == 0) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "project_id is required");
    }
    std::string pid = sv_to_owned(project_id);
    std::string cur = sv_to_owned(cursor);
    return submit_str_async(
        client, reactor, WP_CAP_PROJECTS, on_done, userdata, err,
        [pid = std::move(pid), limit, cur = std::move(cur)](
            wp::core::providers::ProviderEngine *e, std::string &out, wp_error_t *er
        ) {
            return e->list_project_chats_async(pid, limit, cur, out, er);
        }
    );
}

wp_status_t wp_projects_options_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    return submit_str_async(
        client, reactor, WP_CAP_PROJECTS, on_done, userdata, err,
        [](wp::core::providers::ProviderEngine *e, std::string &out, wp_error_t *er) {
            return e->project_options_async(out, er);
        }
    );
}

wp_status_t wp_account_verify_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    return submit_str_async(
        client, reactor, WP_CAP_AUTH, on_done, userdata, err,
        [](wp::core::providers::ProviderEngine *e, std::string &out, wp_error_t *er) {
            return e->verify_account_async(out, er);
        }
    );
}

wp_status_t wp_research_start_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t prompt,
    wp_str_view_t chat_id,
    wp_str_view_t model_id,
    wp_cancel_token_t *cancel,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    if (cancel != nullptr && wp_cancel_token_is_cancelled(cancel)) {
        return wp::core::set_error(err, WP_ERR_CANCELLED, "Operation cancelled");
    }
    if (!prompt.data || prompt.len == 0) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "prompt is required");
    }
    std::string pr = sv_to_owned(prompt);
    std::string cid = sv_to_owned(chat_id);
    std::string mid = sv_to_owned(model_id);
    return submit_str_async(
        client, reactor, WP_CAP_DEEP_RESEARCH, on_done, userdata, err,
        [pr = std::move(pr), cid = std::move(cid), mid = std::move(mid)](
            wp::core::providers::ProviderEngine *e, std::string &out, wp_error_t *er
        ) {
            return e->research_start_async(pr, cid, mid, out, er);
        }
    );
}

wp_status_t wp_research_approve_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t session_id,
    wp_str_view_t chat_id,
    wp_cancel_token_t *cancel,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    if (cancel != nullptr && wp_cancel_token_is_cancelled(cancel)) {
        return wp::core::set_error(err, WP_ERR_CANCELLED, "Operation cancelled");
    }
    if (!session_id.data || session_id.len == 0) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "session_id is required");
    }
    std::string sid = sv_to_owned(session_id);
    std::string cid = sv_to_owned(chat_id);
    return submit_str_async(
        client, reactor, WP_CAP_DEEP_RESEARCH, on_done, userdata, err,
        [sid = std::move(sid), cid = std::move(cid)](
            wp::core::providers::ProviderEngine *e, std::string &out, wp_error_t *er
        ) {
            return e->research_approve_async(sid, cid, out, er);
        }
    );
}

wp_status_t wp_research_poll_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t session_id,
    wp_str_view_t chat_id,
    wp_cancel_token_t *cancel,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    if (cancel != nullptr && wp_cancel_token_is_cancelled(cancel)) {
        return wp::core::set_error(err, WP_ERR_CANCELLED, "Operation cancelled");
    }
    if (!session_id.data || session_id.len == 0) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "session_id is required");
    }
    std::string sid = sv_to_owned(session_id);
    std::string cid = sv_to_owned(chat_id);
    return submit_str_async(
        client, reactor, WP_CAP_DEEP_RESEARCH, on_done, userdata, err,
        [sid = std::move(sid), cid = std::move(cid)](
            wp::core::providers::ProviderEngine *e, std::string &out, wp_error_t *er
        ) {
            return e->research_poll_async(sid, cid, out, er);
        }
    );
}

wp_status_t wp_research_cancel_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t session_id,
    wp_async_status_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    if (!session_id.data || session_id.len == 0) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "session_id is required");
    }
    std::string sid = sv_to_owned(session_id);
    return submit_status_async(
        client, reactor, WP_CAP_DEEP_RESEARCH, on_done, userdata, err,
        [sid = std::move(sid)](wp::core::providers::ProviderEngine *e, wp_error_t *er) {
            return e->research_cancel_async(sid, er);
        }
    );
}

wp_status_t wp_audio_open_stream_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    const wp_audio_config_t *config,
    wp_audio_event_fn on_event,
    void *user_data,
    wp_cancel_token_t *cancel,
    wp_async_audio_stream_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    wp_reactor_t *r = resolve_client_reactor(client, reactor, err);
    if (r == nullptr) return WP_ERR_INVALID_ARG;
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_TRANSCRIBE, err, &rc);
    if (eng == nullptr) return rc;

    wp::core::audio::SpeechAuthContext auth;
    rc = eng->speech_auth_context(auth, err);
    if (rc != WP_OK) return rc;

    wp_audio_config_t cfg = normalize_audio_config_arg(config);
    auto sess = wp::core::audio::create_unopened_speech_session(
        auth, &cfg, on_event, user_data, cancel, err
    );
    if (!sess) return (err && err->status != WP_OK) ? err->status : WP_ERR_TRANSCRIPTION;

    auto handle = std::make_unique<wp_audio_stream>();
    handle->session = std::move(sess);
    handle->allocator = client->allocator;
    handle->provider = client->provider;
    handle->reactor = r;
    wp::core::async::spawn_task(
        *r->impl,
        audio_open_coro(std::move(handle), on_done, userdata),
        [](std::exception_ptr) {}
    );
    return WP_OK;
}

wp_status_t wp_audio_stream_push_async(
    wp_audio_stream_t *stream,
    wp_reactor_t *reactor,
    const uint8_t *audio_bytes,
    size_t audio_len,
    wp_async_status_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    if (stream == nullptr || !stream->session) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "stream must not be null");
    }
    wp_reactor_t *r = resolve_stream_reactor(stream, reactor, err);
    if (r == nullptr) return WP_ERR_INVALID_ARG;
    std::vector<uint8_t> buf = bytes_to_vec(audio_bytes, audio_len);
    wp::core::async::spawn_task(
        *r->impl,
        audio_push_coro(stream->session, std::move(buf), on_done, userdata),
        [](std::exception_ptr) {}
    );
    return WP_OK;
}

wp_status_t wp_audio_stream_finish_async(
    wp_audio_stream_t *stream,
    wp_reactor_t *reactor,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    if (stream == nullptr || !stream->session) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "stream must not be null");
    }
    wp_reactor_t *r = resolve_stream_reactor(stream, reactor, err);
    if (r == nullptr) return WP_ERR_INVALID_ARG;
    wp::core::async::spawn_task(
        *r->impl,
        audio_finish_coro(stream->session, on_done, userdata),
        [](std::exception_ptr) {}
    );
    return WP_OK;
}

wp_status_t wp_audio_stream_cancel_async(
    wp_audio_stream_t *stream,
    wp_reactor_t *reactor,
    wp_async_status_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    if (stream == nullptr || !stream->session) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "stream must not be null");
    }
    wp_reactor_t *r = resolve_stream_reactor(stream, reactor, err);
    if (r == nullptr) return WP_ERR_INVALID_ARG;
    stream->session->request_stop();
    wp::core::async::spawn_task(
        *r->impl,
        audio_cancel_coro(stream->session, on_done, userdata),
        [](std::exception_ptr) {}
    );
    return WP_OK;
}

wp_status_t wp_audio_transcribe_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    const uint8_t *audio_bytes,
    size_t audio_len,
    const wp_audio_config_t *config,
    wp_cancel_token_t *cancel,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    return wp_audio_transcribe_stream_async(
        client, reactor, audio_bytes, audio_len, config, nullptr, nullptr, cancel, on_done, userdata, err
    );
}

wp_status_t wp_audio_transcribe_stream_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    const uint8_t *audio_bytes,
    size_t audio_len,
    const wp_audio_config_t *config,
    wp_audio_event_fn on_event,
    void *user_data,
    wp_cancel_token_t *cancel,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
) {
    if (audio_bytes == nullptr || audio_len == 0) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Audio input must not be empty");
    }
    wp_reactor_t *r = resolve_client_reactor(client, reactor, err);
    if (r == nullptr) return WP_ERR_INVALID_ARG;
    wp_status_t rc = WP_OK;
    auto *eng = require_open_engine(client, WP_CAP_TRANSCRIBE, err, &rc);
    if (eng == nullptr) return rc;

    wp::core::audio::SpeechAuthContext auth;
    rc = eng->speech_auth_context(auth, err);
    if (rc != WP_OK) return rc;

    wp_audio_config_t cfg = normalize_audio_config_arg(config);
    std::string lang_hint = sv_to_owned(cfg.language_hint);
    cfg.language_hint = {};
    std::vector<uint8_t> buf = bytes_to_vec(audio_bytes, audio_len);
    wp::core::async::spawn_task(
        *r->impl,
        audio_transcribe_coro(
            std::move(auth),
            std::move(buf),
            cfg,
            std::move(lang_hint),
            on_event,
            user_data,
            cancel,
            on_done,
            userdata
        ),
        [](std::exception_ptr) {}
    );
    return WP_OK;
}

}  // extern "C"

#ifndef WEBAIPROVIDER_WEBAIPROVIDER_HPP
#define WEBAIPROVIDER_WEBAIPROVIDER_HPP

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "webaiprovider.h"

namespace wp {

struct Error {
    wp_status_t status = WP_OK;
    std::uint32_t http_status = 0;
    std::int64_t retry_after_ms = -1;
    wp_tristate_t message_submitted = WP_TRISTATE_UNKNOWN;
    wp_capability_t capability = WP_CAP_NONE;
    bool fatal = true;
    std::string code;
    std::string provider;
    std::string message;

    static Error from_c(const wp_error_t &err) {
        Error out;
        out.status = err.status;
        out.http_status = err.http_status;
        out.retry_after_ms = err.retry_after_ms;
        out.message_submitted = err.message_submitted;
        out.capability = static_cast<wp_capability_t>(err.capability);
        out.fatal = err.fatal != 0;
        out.code = err.code[0] != '\0' ? std::string(err.code) : std::string(wp_status_code_name(err.status));
        out.provider = err.provider[0] != '\0' ? std::string(err.provider) : std::string();
        if (err.message != nullptr && err.message_len > 0) {
            out.message.assign(err.message, err.message_len);
        }
        return out;
    }
};

namespace detail {

class ErrorGuard {
public:
    ErrorGuard() { wp_error_init(&err_); }
    ~ErrorGuard() { wp_error_reset(&err_); }
    ErrorGuard(const ErrorGuard &) = delete;
    ErrorGuard &operator=(const ErrorGuard &) = delete;

    wp_error_t *ptr() noexcept { return &err_; }
    Error to_error() const { return Error::from_c(err_); }

private:
    wp_error_t err_{};
};

inline wp_str_view_t to_view(std::string_view sv) noexcept {
    return wp_str_view_t{sv.data(), sv.size()};
}

inline wp_bytes_view_t to_bytes(std::span<const std::uint8_t> bytes) noexcept {
    return wp_bytes_view_t{bytes.data(), bytes.size()};
}

}  // namespace detail

template <typename T>
class Result {
public:
    Result(T value) : storage_(std::move(value)) {}
    Result(Error error) : storage_(std::move(error)) {}

    [[nodiscard]] bool has_value() const noexcept { return std::holds_alternative<T>(storage_); }
    explicit operator bool() const noexcept { return has_value(); }

    T &value() & { return std::get<T>(storage_); }
    const T &value() const & { return std::get<T>(storage_); }
    T &&value() && { return std::move(std::get<T>(storage_)); }

    Error &error() & { return std::get<Error>(storage_); }
    const Error &error() const & { return std::get<Error>(storage_); }

private:
    std::variant<T, Error> storage_;
};

template <>
class Result<void> {
public:
    Result() = default;
    Result(Error error) : error_(std::move(error)), ok_(false) {}

    static Result ok() { return Result{}; }

    [[nodiscard]] bool has_value() const noexcept { return ok_; }
    explicit operator bool() const noexcept { return ok_; }
    const Error &error() const & { return error_; }

private:
    Error error_;
    bool ok_ = true;
};

struct DownloadedResource {
    std::vector<std::uint8_t> bytes;
    std::string mime_type;
};

struct SseFrame {
    std::string data;
    std::string event;
    std::string id;
    bool has_id = false;
    std::int64_t retry_ms = 0;
    bool has_retry = false;
};

class CancelToken {
public:
    CancelToken() = default;
    ~CancelToken() { reset(); }

    CancelToken(const CancelToken &) = delete;
    CancelToken &operator=(const CancelToken &) = delete;

    CancelToken(CancelToken &&other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    CancelToken &operator=(CancelToken &&other) noexcept {
        if (this != &other) {
            reset();
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }

    static Result<CancelToken> create(const wp_allocator_t *allocator = nullptr) {
        detail::ErrorGuard guard;
        wp_cancel_token_t *tok = nullptr;
        if (wp_cancel_token_create(allocator, &tok, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return CancelToken(tok);
    }

    Result<CancelToken> child(const wp_allocator_t *allocator = nullptr) const {
        detail::ErrorGuard guard;
        wp_cancel_token_t *tok = nullptr;
        if (wp_cancel_token_create_child(handle_, allocator, &tok, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return CancelToken(tok);
    }

    void cancel() noexcept {
        if (handle_ != nullptr) {
            wp_cancel_token_cancel(handle_);
        }
    }

    [[nodiscard]] bool is_cancelled() const noexcept {
        return handle_ != nullptr && wp_cancel_token_is_cancelled(handle_) != 0;
    }

    [[nodiscard]] wp_cancel_token_t *raw() const noexcept { return handle_; }

    void reset() noexcept {
        if (handle_ != nullptr) {
            wp_cancel_token_destroy(handle_);
            handle_ = nullptr;
        }
    }

private:
    explicit CancelToken(wp_cancel_token_t *handle) noexcept : handle_(handle) {}
    wp_cancel_token_t *handle_ = nullptr;
};

class Runtime {
public:
    Runtime() = default;
    ~Runtime() { reset(); }

    Runtime(const Runtime &) = delete;
    Runtime &operator=(const Runtime &) = delete;

    Runtime(Runtime &&other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    Runtime &operator=(Runtime &&other) noexcept {
        if (this != &other) {
            reset();
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }

    static Result<Runtime> create(std::uint32_t worker_threads = 0, const wp_allocator_t *allocator = nullptr) {
        wp_runtime_options_t opts{};
        wp_runtime_options_init(&opts);
        opts.worker_threads = worker_threads;
        opts.allocator = allocator;
        detail::ErrorGuard guard;
        wp_runtime_t *rt = nullptr;
        if (wp_runtime_create(&opts, &rt, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return Runtime(rt);
    }

    [[nodiscard]] wp_runtime_t *raw() const noexcept { return handle_; }

    void reset() noexcept {
        if (handle_ != nullptr) {
            wp_runtime_destroy(handle_);
            handle_ = nullptr;
        }
    }

private:
    explicit Runtime(wp_runtime_t *handle) noexcept : handle_(handle) {}
    wp_runtime_t *handle_ = nullptr;
};

class Account {
public:
    Account() = default;
    ~Account() { reset(); }

    Account(const Account &) = delete;
    Account &operator=(const Account &) = delete;

    Account(Account &&other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    Account &operator=(Account &&other) noexcept {
        if (this != &other) {
            reset();
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }

    static Result<Account> from_cookies(
        const Runtime &runtime,
        wp_provider_type_t provider,
        const std::vector<std::pair<std::string_view, std::string_view>> &cookies,
        std::string_view id = {},
        std::string_view name = {}
    ) {
        std::vector<wp_kv_t> kv;
        kv.reserve(cookies.size());
        for (const auto &entry : cookies) {
            kv.push_back(wp_kv_t{detail::to_view(entry.first), detail::to_view(entry.second)});
        }
        wp_account_options_t opts{};
        wp_account_options_init(&opts);
        opts.provider = provider;
        opts.id = detail::to_view(id);
        opts.name = detail::to_view(name);
        opts.cookies = wp_kv_list_t{kv.data(), kv.size()};
        opts.is_active = 1;

        detail::ErrorGuard guard;
        wp_account_t *acc = nullptr;
        if (wp_account_create(runtime.raw(), &opts, &acc, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return Account(acc);
    }

    [[nodiscard]] wp_provider_type_t provider() const noexcept {
        return handle_ != nullptr ? wp_account_provider(handle_) : WP_PROVIDER_UNKNOWN;
    }

    [[nodiscard]] std::string_view id() const noexcept {
        if (handle_ == nullptr) return {};
        wp_str_view_t v = wp_account_id(handle_);
        return v.data ? std::string_view(v.data, v.len) : std::string_view{};
    }

    Result<std::string> session_fingerprint() const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_account_session_fingerprint(handle_, &out, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        std::string hex(out.data ? out.data : "", out.len);
        wp_owned_str_free(&out);
        return hex;
    }

    [[nodiscard]] wp_account_t *raw() const noexcept { return handle_; }

    void reset() noexcept {
        if (handle_ != nullptr) {
            wp_account_destroy(handle_);
            handle_ = nullptr;
        }
    }

private:
    explicit Account(wp_account_t *handle) noexcept : handle_(handle) {}
    wp_account_t *handle_ = nullptr;
};

struct StreamEvent {
    wp_stream_event_kind_t kind = WP_EVENT_OUTPUT_DELTA;
    wp_operation_state_t operation_state = WP_OP_STREAMING;
    std::string part_id;
    std::string text;
    std::string metadata_json;
    wp_research_status_t research_status = WP_RESEARCH_PLANNING;
};

class Client {
public:
    class ChatsView {
    public:
        explicit ChatsView(wp_client_t *handle) noexcept : handle_(handle) {}

        template <typename EventCb>
        Result<void> send_stream(
            std::string_view prompt,
            EventCb &&on_event,
            std::string_view chat_id = {},
            std::string_view model = {},
            std::string_view effort = {},
            wp_tool_kind_t tool = WP_TOOL_NONE,
            bool temporary = false,
            const CancelToken *cancel = nullptr,
            wp_timing_snapshot_t *out_timing = nullptr
        ) const {
            wp_chat_send_options_t opts{};
            wp_chat_send_options_init(&opts);
            opts.chat_id = detail::to_view(chat_id);
            opts.prompt = detail::to_view(prompt);
            opts.model = detail::to_view(model);
            opts.effort = detail::to_view(effort);
            opts.tool = tool;
            opts.temporary = temporary ? 1 : 0;
            opts.cancel_token = cancel ? cancel->raw() : nullptr;

            struct Trampoline {
                EventCb &fn;
                static int on_ev(const wp_stream_event_t *ev, void *ud) {
                    auto *self = static_cast<Trampoline *>(ud);
                    StreamEvent out;
                    out.kind = ev->kind;
                    out.operation_state = ev->operation_state;
                    if (ev->part_id.data && ev->part_id.len) {
                        out.part_id.assign(ev->part_id.data, ev->part_id.len);
                    }
                    if (ev->text.data && ev->text.len) {
                        out.text.assign(ev->text.data, ev->text.len);
                    }
                    if (ev->metadata_json.data && ev->metadata_json.len) {
                        out.metadata_json.assign(ev->metadata_json.data, ev->metadata_json.len);
                    }
                    out.research_status = ev->research_status;
                    return self->fn(out) ? 0 : 1;
                }
            } tramp{on_event};

            detail::ErrorGuard guard;
            if (wp_chats_send_stream(
                    handle_, &opts, &Trampoline::on_ev, &tramp, out_timing, guard.ptr()
                ) != WP_OK) {
                return guard.to_error();
            }
            return Result<void>::ok();
        }

        Result<std::string> list_page(
            std::string_view cursor = {}, std::uint32_t limit = 50
        ) const {
            wp_owned_str_t out{};
            detail::ErrorGuard guard;
            if (wp_chats_list_page(
                    handle_, detail::to_view(cursor), limit, &out, guard.ptr()
                ) != WP_OK) {
                return guard.to_error();
            }
            std::string s(out.data ? out.data : "", out.len);
            wp_owned_str_free(&out);
            return s;
        }

        Result<std::string> get(std::string_view chat_id) const {
            wp_owned_str_t out{};
            detail::ErrorGuard guard;
            if (wp_chats_get(handle_, detail::to_view(chat_id), &out, guard.ptr()) != WP_OK) {
                return guard.to_error();
            }
            std::string s(out.data ? out.data : "", out.len);
            wp_owned_str_free(&out);
            return s;
        }

        Result<void> rename(std::string_view chat_id, std::string_view title) const {
            detail::ErrorGuard guard;
            if (wp_chats_rename(
                    handle_, detail::to_view(chat_id), detail::to_view(title), guard.ptr()
                ) != WP_OK) {
                return guard.to_error();
            }
            return Result<void>::ok();
        }

        Result<void> remove(std::string_view chat_id) const {
            detail::ErrorGuard guard;
            if (wp_chats_delete(handle_, detail::to_view(chat_id), guard.ptr()) != WP_OK) {
                return guard.to_error();
            }
            return Result<void>::ok();
        }

        Result<std::string> branch(std::string_view chat_id, std::string_view message_id) const {
            wp_owned_str_t out{};
            detail::ErrorGuard guard;
            if (wp_chats_branch(
                    handle_,
                    detail::to_view(chat_id),
                    detail::to_view(message_id),
                    &out,
                    guard.ptr()
                ) != WP_OK) {
                return guard.to_error();
            }
            std::string s(out.data ? out.data : "", out.len);
            wp_owned_str_free(&out);
            return s;
        }

        template <typename Callback>
        Result<void> edit_stream(
            std::string_view chat_id,
            std::string_view message_id,
            std::string_view new_prompt,
            Callback &&cb,
            std::string_view model = {},
            std::string_view effort = {},
            wp_tool_kind_t tool = WP_TOOL_NONE,
            const CancelToken *cancel_token = nullptr,
            wp_timing_snapshot_t *out_timing = nullptr
        ) const {
            return action_stream(
                WP_ACTION_EDIT,
                chat_id,
                message_id,
                new_prompt,
                std::forward<Callback>(cb),
                model,
                effort,
                tool,
                cancel_token,
                out_timing
            );
        }

        template <typename Callback>
        Result<void> retry_stream(
            std::string_view chat_id,
            std::string_view message_id,
            Callback &&cb,
            std::string_view model = {},
            std::string_view effort = {},
            wp_tool_kind_t tool = WP_TOOL_NONE,
            const CancelToken *cancel_token = nullptr,
            wp_timing_snapshot_t *out_timing = nullptr
        ) const {
            return action_stream(
                WP_ACTION_RETRY,
                chat_id,
                message_id,
                {},
                std::forward<Callback>(cb),
                model,
                effort,
                tool,
                cancel_token,
                out_timing
            );
        }

        Result<void> move_to_project(
            std::string_view chat_id, std::string_view project_id = {}
        ) const {
            detail::ErrorGuard guard;
            if (wp_chats_move_to_project(
                    handle_, detail::to_view(chat_id), detail::to_view(project_id), guard.ptr()
                ) != WP_OK) {
                return guard.to_error();
            }
            return Result<void>::ok();
        }

        Result<DownloadedResource> download_resource(
            std::string_view chat_id, std::string_view resource_uri
        ) const {
            wp_owned_bytes_t bytes{};
            wp_owned_str_t mime{};
            detail::ErrorGuard guard;
            if (wp_chats_download_resource(
                    handle_,
                    detail::to_view(chat_id),
                    detail::to_view(resource_uri),
                    &bytes,
                    &mime,
                    guard.ptr()
                ) != WP_OK) {
                return guard.to_error();
            }
            DownloadedResource res;
            if (bytes.data && bytes.len > 0) {
                res.bytes.assign(bytes.data, bytes.data + bytes.len);
            }
            if (mime.data && mime.len > 0) {
                res.mime_type.assign(mime.data, mime.len);
            }
            wp_owned_bytes_free(&bytes);
            wp_owned_str_free(&mime);
            return res;
        }

    private:
        template <typename Callback>
        Result<void> action_stream(
            wp_message_action_t action,
            std::string_view chat_id,
            std::string_view message_id,
            std::string_view prompt,
            Callback &&cb,
            std::string_view model,
            std::string_view effort,
            wp_tool_kind_t tool,
            const CancelToken *cancel_token,
            wp_timing_snapshot_t *out_timing
        ) const {
            struct Trampoline {
                Callback &fn;
                static int call(const wp_stream_event_t *ev, void *userdata) {
                    auto *self = static_cast<Trampoline *>(userdata);
                    StreamEvent out;
                    out.kind = ev->kind;
                    out.operation_state = ev->operation_state;
                    if (ev->part_id.data && ev->part_id.len) {
                        out.part_id.assign(ev->part_id.data, ev->part_id.len);
                    }
                    if (ev->text.data && ev->text.len) {
                        out.text.assign(ev->text.data, ev->text.len);
                    }
                    if (ev->metadata_json.data && ev->metadata_json.len) {
                        out.metadata_json.assign(ev->metadata_json.data, ev->metadata_json.len);
                    }
                    out.research_status = ev->research_status;
                    return self->fn(out) ? 0 : 1;
                }
            } tramp{cb};

            wp_chat_send_options_t opts{};
            wp_chat_send_options_init(&opts);
            opts.chat_id = detail::to_view(chat_id);
            opts.prompt = detail::to_view(prompt);
            opts.model = detail::to_view(model);
            opts.effort = detail::to_view(effort);
            opts.tool = tool;
            opts.cancel_token = cancel_token ? cancel_token->raw() : nullptr;
            opts.action = action;
            opts.target_message_id = detail::to_view(message_id);

            detail::ErrorGuard guard;
            if (wp_chats_send_stream(
                    handle_, &opts, &Trampoline::call, &tramp, out_timing, guard.ptr()
                ) != WP_OK) {
                return guard.to_error();
            }
            return Result<void>::ok();
        }

        public:
        template <typename Callback>
        Result<void> send_with_options(
            const wp_chat_send_options_t &opts,
            Callback &&cb,
            wp_timing_snapshot_t *out_timing = nullptr
        ) const {
            struct Trampoline {
                Callback &fn;
                static int call(const wp_stream_event_t *ev, void *userdata) {
                    auto *self = static_cast<Trampoline *>(userdata);
                    StreamEvent out;
                    out.kind = ev->kind;
                    out.operation_state = ev->operation_state;
                    if (ev->part_id.data && ev->part_id.len) {
                        out.part_id.assign(ev->part_id.data, ev->part_id.len);
                    }
                    if (ev->text.data && ev->text.len) {
                        out.text.assign(ev->text.data, ev->text.len);
                    }
                    if (ev->metadata_json.data && ev->metadata_json.len) {
                        out.metadata_json.assign(ev->metadata_json.data, ev->metadata_json.len);
                    }
                    out.research_status = ev->research_status;
                    return self->fn(out) ? 0 : 1;
                }
            } tramp{cb};

            detail::ErrorGuard guard;
            if (wp_chats_send_stream(
                    handle_, &opts, &Trampoline::call, &tramp, out_timing, guard.ptr()
                ) != WP_OK) {
                return guard.to_error();
            }
            return Result<void>::ok();
        }

        Result<std::string> prepare(std::string_view chat_id) const {
            wp_owned_str_t out{};
            detail::ErrorGuard guard;
            if (wp_chats_prepare(handle_, detail::to_view(chat_id), &out, guard.ptr()) != WP_OK) {
                return guard.to_error();
            }
            std::string s(out.data ? out.data : "", out.len);
            wp_owned_str_free(&out);
            return s;
        }

        private:
        wp_client_t *handle_;
    };

    class ModelsView {
    public:
        explicit ModelsView(wp_client_t *handle) noexcept : handle_(handle) {}

        Result<std::string> list(bool force_refresh = false) const {
            wp_owned_str_t out{};
            detail::ErrorGuard guard;
            if (wp_models_list(
                    handle_, force_refresh ? 1 : 0, &out, guard.ptr()
                ) != WP_OK) {
                return guard.to_error();
            }
            std::string s(out.data ? out.data : "", out.len);
            wp_owned_str_free(&out);
            return s;
        }

    private:
        wp_client_t *handle_;
    };

    class ProjectsView {
    public:
        explicit ProjectsView(wp_client_t *handle) noexcept : handle_(handle) {}

        Result<std::string> list_page(
            std::string_view cursor = {}, std::uint32_t limit = 50
        ) const {
            wp_owned_str_t out{};
            detail::ErrorGuard guard;
            if (wp_projects_list_page(
                    handle_, detail::to_view(cursor), limit, &out, guard.ptr()
                ) != WP_OK) {
                return guard.to_error();
            }
            std::string s(out.data ? out.data : "", out.len);
            wp_owned_str_free(&out);
            return s;
        }

        Result<std::string> get(std::string_view project_id) const {
            wp_owned_str_t out{};
            detail::ErrorGuard guard;
            if (wp_projects_get(handle_, detail::to_view(project_id), &out, guard.ptr()) != WP_OK) {
                return guard.to_error();
            }
            std::string s(out.data ? out.data : "", out.len);
            wp_owned_str_free(&out);
            return s;
        }

        Result<std::string> create(
            std::string_view name, std::string_view instructions = {}
        ) const {
            wp_owned_str_t out{};
            detail::ErrorGuard guard;
            if (wp_projects_create(
                    handle_, detail::to_view(name), detail::to_view(instructions), &out, guard.ptr()
                ) != WP_OK) {
                return guard.to_error();
            }
            std::string s(out.data ? out.data : "", out.len);
            wp_owned_str_free(&out);
            return s;
        }

        Result<std::string> update(
            std::string_view project_id,
            std::string_view name = {},
            std::string_view instructions = {}
        ) const {
            wp_owned_str_t out{};
            detail::ErrorGuard guard;
            if (wp_projects_update(
                    handle_,
                    detail::to_view(project_id),
                    detail::to_view(name),
                    detail::to_view(instructions),
                    &out,
                    guard.ptr()
                ) != WP_OK) {
                return guard.to_error();
            }
            std::string s(out.data ? out.data : "", out.len);
            wp_owned_str_free(&out);
            return s;
        }

        Result<void> remove(std::string_view project_id) const {
            detail::ErrorGuard guard;
            if (wp_projects_delete(handle_, detail::to_view(project_id), guard.ptr()) != WP_OK) {
                return guard.to_error();
            }
            return Result<void>::ok();
        }

        Result<std::string> list_attachments(std::string_view project_id) const {
            wp_owned_str_t out{};
            detail::ErrorGuard guard;
            if (wp_projects_attachments_list(
                    handle_, detail::to_view(project_id), &out, guard.ptr()
                ) != WP_OK) {
                return guard.to_error();
            }
            std::string s(out.data ? out.data : "", out.len);
            wp_owned_str_free(&out);
            return s;
        }

        Result<std::string> upload_attachment(
            std::string_view project_id,
            std::string_view filename,
            std::string_view mime_type,
            std::span<const std::uint8_t> data
        ) const {
            wp_owned_str_t out{};
            detail::ErrorGuard guard;
            if (wp_projects_attachments_upload(
                    handle_,
                    detail::to_view(project_id),
                    detail::to_view(filename),
                    detail::to_view(mime_type),
                    detail::to_bytes(data),
                    &out,
                    guard.ptr()
                ) != WP_OK) {
                return guard.to_error();
            }
            std::string s(out.data ? out.data : "", out.len);
            wp_owned_str_free(&out);
            return s;
        }

        Result<void> delete_attachment(
            std::string_view project_id, std::string_view attachment_id
        ) const {
            detail::ErrorGuard guard;
            if (wp_projects_attachments_delete(
                    handle_, detail::to_view(project_id), detail::to_view(attachment_id), guard.ptr()
                ) != WP_OK) {
                return guard.to_error();
            }
            return Result<void>::ok();
        }

        Result<std::string> list_chats(
            std::string_view project_id, std::uint32_t limit = 50, std::string_view cursor = {}
        ) const {
            wp_owned_str_t out{};
            detail::ErrorGuard guard;
            if (wp_projects_list_chats(
                    handle_, detail::to_view(project_id), limit, detail::to_view(cursor), &out,
                    guard.ptr()
                ) != WP_OK) {
                return guard.to_error();
            }
            std::string s(out.data ? out.data : "", out.len);
            wp_owned_str_free(&out);
            return s;
        }

        Result<std::string> options() const {
            wp_owned_str_t out{};
            detail::ErrorGuard guard;
            if (wp_projects_options(handle_, &out, guard.ptr()) != WP_OK) {
                return guard.to_error();
            }
            std::string s(out.data ? out.data : "", out.len);
            wp_owned_str_free(&out);
            return s;
        }

    private:
        wp_client_t *handle_;
    };

    class AudioStream {
    public:
        AudioStream() = default;
        explicit AudioStream(wp_audio_stream_t *h) noexcept : handle_(h) {}
        ~AudioStream() { reset(); }

        AudioStream(const AudioStream &) = delete;
        AudioStream &operator=(const AudioStream &) = delete;
        AudioStream(AudioStream &&o) noexcept : handle_(std::exchange(o.handle_, nullptr)) {}
        AudioStream &operator=(AudioStream &&o) noexcept {
            if (this != &o) {
                reset();
                handle_ = std::exchange(o.handle_, nullptr);
            }
            return *this;
        }

        Result<void> push(std::span<const std::uint8_t> bytes) {
            detail::ErrorGuard guard;
            if (wp_audio_stream_push(handle_, bytes.data(), bytes.size(), guard.ptr()) != WP_OK) {
                return guard.to_error();
            }
            return Result<void>::ok();
        }

        Result<std::string> finish() {
            wp_owned_str_t out{};
            detail::ErrorGuard guard;
            if (wp_audio_stream_finish(handle_, &out, guard.ptr()) != WP_OK) {
                return guard.to_error();
            }
            std::string s(out.data ? out.data : "", out.len);
            wp_owned_str_free(&out);
            return s;
        }

        Result<void> cancel() {
            detail::ErrorGuard guard;
            if (wp_audio_stream_cancel(handle_, guard.ptr()) != WP_OK) {
                return guard.to_error();
            }
            return Result<void>::ok();
        }

        void reset() noexcept {
            if (handle_ != nullptr) {
                wp_audio_stream_destroy(handle_);
                handle_ = nullptr;
            }
        }

    private:
        wp_audio_stream_t *handle_ = nullptr;
    };

    class AudioView {
    public:
        explicit AudioView(wp_client_t *handle) noexcept : handle_(handle) {}

        Result<std::string> limits() const {
            wp_owned_str_t out{};
            detail::ErrorGuard guard;
            if (wp_audio_limits(handle_, &out, guard.ptr()) != WP_OK) {
                return guard.to_error();
            }
            std::string s(out.data ? out.data : "", out.len);
            wp_owned_str_free(&out);
            return s;
        }

        Result<AudioStream> open_stream(
            const wp_audio_config_t *cfg = nullptr,
            wp_audio_event_fn on_event = nullptr,
            void *user_data = nullptr,
            const CancelToken *cancel = nullptr
        ) const {
            wp_audio_stream_t *raw = nullptr;
            detail::ErrorGuard guard;
            if (wp_audio_open_stream(
                    handle_, cfg, on_event, user_data, cancel ? cancel->raw() : nullptr, &raw,
                    guard.ptr()
                ) != WP_OK) {
                return guard.to_error();
            }
            return AudioStream(raw);
        }

        Result<std::string> transcribe(
            std::span<const std::uint8_t> audio_bytes,
            const wp_audio_config_t *cfg = nullptr,
            const CancelToken *cancel = nullptr
        ) const {
            wp_owned_str_t out{};
            detail::ErrorGuard guard;
            if (wp_audio_transcribe(
                    handle_, audio_bytes.data(), audio_bytes.size(), cfg,
                    cancel ? cancel->raw() : nullptr, &out, guard.ptr()
                ) != WP_OK) {
                return guard.to_error();
            }
            std::string s(out.data ? out.data : "", out.len);
            wp_owned_str_free(&out);
            return s;
        }

        Result<std::string> transcribe_stream(
            std::span<const std::uint8_t> audio_bytes,
            const wp_audio_config_t *cfg,
            wp_audio_event_fn on_event,
            void *user_data,
            const CancelToken *cancel = nullptr
        ) const {
            wp_owned_str_t out{};
            detail::ErrorGuard guard;
            if (wp_audio_transcribe_stream(
                    handle_, audio_bytes.data(), audio_bytes.size(), cfg, on_event, user_data,
                    cancel ? cancel->raw() : nullptr, &out, guard.ptr()
                ) != WP_OK) {
                return guard.to_error();
            }
            std::string s(out.data ? out.data : "", out.len);
            wp_owned_str_free(&out);
            return s;
        }

    private:
        wp_client_t *handle_;
    };

    class ResearchView {
    public:
        explicit ResearchView(wp_client_t *handle) noexcept : handle_(handle) {}

        Result<std::string> start(
            std::string_view prompt,
            std::string_view chat_id = {},
            std::string_view model_id = {},
            const CancelToken *cancel = nullptr
        ) const {
            wp_owned_str_t out{};
            detail::ErrorGuard guard;
            if (wp_research_start(
                    handle_, detail::to_view(prompt), detail::to_view(chat_id),
                    detail::to_view(model_id), cancel ? cancel->raw() : nullptr, &out, guard.ptr()
                ) != WP_OK) {
                return guard.to_error();
            }
            std::string s(out.data ? out.data : "", out.len);
            wp_owned_str_free(&out);
            return s;
        }

        Result<std::string> approve(
            std::string_view session_id,
            std::string_view chat_id = {},
            const CancelToken *cancel = nullptr
        ) const {
            wp_owned_str_t out{};
            detail::ErrorGuard guard;
            if (wp_research_approve(
                    handle_, detail::to_view(session_id), detail::to_view(chat_id),
                    cancel ? cancel->raw() : nullptr, &out, guard.ptr()
                ) != WP_OK) {
                return guard.to_error();
            }
            std::string s(out.data ? out.data : "", out.len);
            wp_owned_str_free(&out);
            return s;
        }

        Result<std::string> poll(
            std::string_view session_id,
            std::string_view chat_id = {},
            const CancelToken *cancel = nullptr
        ) const {
            wp_owned_str_t out{};
            detail::ErrorGuard guard;
            if (wp_research_poll(
                    handle_, detail::to_view(session_id), detail::to_view(chat_id),
                    cancel ? cancel->raw() : nullptr, &out, guard.ptr()
                ) != WP_OK) {
                return guard.to_error();
            }
            std::string s(out.data ? out.data : "", out.len);
            wp_owned_str_free(&out);
            return s;
        }

        Result<void> cancel(std::string_view session_id) const {
            detail::ErrorGuard guard;
            if (wp_research_cancel(handle_, detail::to_view(session_id), guard.ptr()) != WP_OK) {
                return guard.to_error();
            }
            return Result<void>::ok();
        }

    private:
        wp_client_t *handle_;
    };

    Client() = default;
    ~Client() { reset(); }

    Client(const Client &) = delete;
    Client &operator=(const Client &) = delete;

    Client(Client &&other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    Client &operator=(Client &&other) noexcept {
        if (this != &other) {
            reset();
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }

    static Result<Client> create(
        const Runtime &runtime,
        const Account &account,
        const wp_client_options_t *opts = nullptr
    ) {
        detail::ErrorGuard guard;
        wp_client_t *client = nullptr;
        if (wp_client_create(runtime.raw(), account.raw(), opts, &client, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return Client(client);
    }

    Result<void> open() {
        detail::ErrorGuard guard;
        if (wp_client_open(handle_, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return Result<void>::ok();
    }

    Result<void> close() {
        detail::ErrorGuard guard;
        if (wp_client_close(handle_, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return Result<void>::ok();
    }

    Result<std::string> verify_account() const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_account_verify(handle_, &out, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        std::string s(out.data ? out.data : "", out.len);
        wp_owned_str_free(&out);
        return s;
    }

    [[nodiscard]] ChatsView chats() const noexcept { return ChatsView(handle_); }
    [[nodiscard]] ModelsView models() const noexcept { return ModelsView(handle_); }
    [[nodiscard]] ProjectsView projects() const noexcept { return ProjectsView(handle_); }
    [[nodiscard]] AudioView audio() const noexcept { return AudioView(handle_); }
    [[nodiscard]] ResearchView research() const noexcept { return ResearchView(handle_); }

    [[nodiscard]] wp_lifecycle_state_t lifecycle_state() const noexcept {
        return handle_ != nullptr ? wp_client_lifecycle_state(handle_) : WP_LIFECYCLE_CLOSED;
    }

    [[nodiscard]] wp_capability_mask_t capabilities() const noexcept {
        return handle_ != nullptr ? wp_client_capabilities(handle_) : 0;
    }

    [[nodiscard]] bool has_capability(wp_capability_t cap) const noexcept {
        return handle_ != nullptr && wp_client_has_capability(handle_, cap) != 0;
    }

    [[nodiscard]] wp_client_t *raw() const noexcept { return handle_; }

    void reset() noexcept {
        if (handle_ != nullptr) {
            wp_client_destroy(handle_);
            handle_ = nullptr;
        }
    }

private:
    explicit Client(wp_client_t *handle) noexcept : handle_(handle) {}
    wp_client_t *handle_ = nullptr;
};

class SseDecoder {
public:
    SseDecoder() = default;
    ~SseDecoder() { reset(); }

    SseDecoder(const SseDecoder &) = delete;
    SseDecoder &operator=(const SseDecoder &) = delete;

    SseDecoder(SseDecoder &&other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    SseDecoder &operator=(SseDecoder &&other) noexcept {
        if (this != &other) {
            reset();
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }

    static Result<SseDecoder> create(const wp_sse_config_t *cfg = nullptr, const wp_allocator_t *allocator = nullptr) {
        detail::ErrorGuard guard;
        wp_sse_decoder_t *dec = nullptr;
        if (wp_sse_decoder_create(cfg, allocator, &dec, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return SseDecoder(dec);
    }

    template <typename Callback>
    Result<void> feed(std::span<const std::uint8_t> chunk, bool final_chunk, Callback &&cb) {
        struct Trampoline {
            Callback &fn;
            static int call(const wp_sse_frame_t *frame, void *userdata) {
                auto *self = static_cast<Trampoline *>(userdata);
                SseFrame out;
                out.data.assign(frame->data.data, frame->data.len);
                out.event.assign(frame->event.data, frame->event.len);
                if (frame->has_id && frame->id.data) {
                    out.has_id = true;
                    out.id.assign(frame->id.data, frame->id.len);
                }
                out.has_retry = frame->has_retry != 0;
                out.retry_ms = frame->retry_ms;
                return self->fn(out) ? 0 : 1;
            }
        } tramp{cb};

        detail::ErrorGuard guard;
        if (wp_sse_decoder_feed(
                handle_,
                detail::to_bytes(chunk),
                final_chunk ? 1 : 0,
                &Trampoline::call,
                &tramp,
                guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        return Result<void>::ok();
    }

    void reset() noexcept {
        if (handle_ != nullptr) {
            wp_sse_decoder_destroy(handle_);
            handle_ = nullptr;
        }
    }

private:
    explicit SseDecoder(wp_sse_decoder_t *handle) noexcept : handle_(handle) {}
    wp_sse_decoder_t *handle_ = nullptr;
};

class JspbDecoder {
public:
    JspbDecoder() = default;
    ~JspbDecoder() { reset(); }

    JspbDecoder(const JspbDecoder &) = delete;
    JspbDecoder &operator=(const JspbDecoder &) = delete;

    JspbDecoder(JspbDecoder &&other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    JspbDecoder &operator=(JspbDecoder &&other) noexcept {
        if (this != &other) {
            reset();
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }

    static Result<JspbDecoder> create(const wp_jspb_config_t *cfg = nullptr, const wp_allocator_t *allocator = nullptr) {
        detail::ErrorGuard guard;
        wp_jspb_decoder_t *dec = nullptr;
        if (wp_jspb_decoder_create(cfg, allocator, &dec, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return JspbDecoder(dec);
    }

    template <typename Callback>
    Result<void> feed(std::span<const std::uint8_t> chunk, bool final_chunk, Callback &&cb) {
        struct Trampoline {
            Callback &fn;
            static int call(wp_str_view_t payload, void *userdata) {
                auto *self = static_cast<Trampoline *>(userdata);
                std::string_view sv(payload.data ? payload.data : "", payload.len);
                return self->fn(sv) ? 0 : 1;
            }
        } tramp{cb};

        detail::ErrorGuard guard;
        if (wp_jspb_decoder_feed(
                handle_,
                detail::to_bytes(chunk),
                final_chunk ? 1 : 0,
                &Trampoline::call,
                &tramp,
                guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        return Result<void>::ok();
    }

    void reset() noexcept {
        if (handle_ != nullptr) {
            wp_jspb_decoder_destroy(handle_);
            handle_ = nullptr;
        }
    }

private:
    explicit JspbDecoder(wp_jspb_decoder_t *handle) noexcept : handle_(handle) {}
    wp_jspb_decoder_t *handle_ = nullptr;
};

struct HttpResponse {
    wp_http_response_t raw{};

    HttpResponse() { raw.struct_size = sizeof(wp_http_response_t); }
    ~HttpResponse() { wp_http_response_free(&raw); }

    HttpResponse(const HttpResponse &) = delete;
    HttpResponse &operator=(const HttpResponse &) = delete;

    HttpResponse(HttpResponse &&other) noexcept : raw(other.raw) {
        other.raw = {};
        other.raw.struct_size = sizeof(wp_http_response_t);
    }
    HttpResponse &operator=(HttpResponse &&other) noexcept {
        if (this != &other) {
            wp_http_response_free(&raw);
            raw = other.raw;
            other.raw = {};
            other.raw.struct_size = sizeof(wp_http_response_t);
        }
        return *this;
    }

    [[nodiscard]] std::uint32_t status_code() const noexcept { return raw.status_code; }
    [[nodiscard]] std::span<const std::uint8_t> body_bytes() const noexcept {
        return {raw.body.data, raw.body.len};
    }
    [[nodiscard]] std::string_view text() const noexcept {
        if (raw.body.data == nullptr || raw.body.len == 0) return {};
        return std::string_view(reinterpret_cast<const char *>(raw.body.data), raw.body.len);
    }
    [[nodiscard]] std::string_view header(std::string_view name) const noexcept {
        wp_str_view_t v = wp_http_response_header(&raw, detail::to_view(name));
        return v.data ? std::string_view(v.data, v.len) : std::string_view{};
    }
};

class Transport {
public:
    Transport() = default;
    ~Transport() { reset(); }

    Transport(const Transport &) = delete;
    Transport &operator=(const Transport &) = delete;

    Transport(Transport &&other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    Transport &operator=(Transport &&other) noexcept {
        if (this != &other) {
            reset();
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }

    static Result<Transport> create(
        const Runtime &runtime,
        std::string_view origin,
        const wp_transport_config_t *cfg = nullptr,
        const wp_transport_vtable_t *custom_vtable = nullptr
    ) {
        detail::ErrorGuard guard;
        wp_transport_t *tp = nullptr;
        if (wp_transport_create(runtime.raw(), detail::to_view(origin), cfg, custom_vtable, &tp, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return Transport(tp);
    }

    Result<HttpResponse> send(
        std::string_view method,
        std::string_view url,
        const std::vector<std::pair<std::string_view, std::string_view>> &headers = {},
        const std::vector<std::pair<std::string_view, std::string_view>> &cookies = {},
        std::span<const std::uint8_t> body = {},
        const CancelToken *cancel = nullptr,
        bool check_status = true,
        wp_timing_snapshot_t *out_timing = nullptr
    ) {
        std::vector<wp_kv_t> hkvs;
        hkvs.reserve(headers.size());
        for (const auto &p : headers) hkvs.push_back({detail::to_view(p.first), detail::to_view(p.second)});

        std::vector<wp_kv_t> ckvs;
        ckvs.reserve(cookies.size());
        for (const auto &p : cookies) ckvs.push_back({detail::to_view(p.first), detail::to_view(p.second)});

        wp_http_request_t req{};
        wp_http_request_init(&req);
        req.method = detail::to_view(method);
        req.url = detail::to_view(url);
        req.headers = wp_kv_list_t{hkvs.empty() ? nullptr : hkvs.data(), hkvs.size()};
        req.cookies = wp_kv_list_t{ckvs.empty() ? nullptr : ckvs.data(), ckvs.size()};
        req.body = detail::to_bytes(body);
        req.check_status = check_status ? 1 : 0;

        HttpResponse resp;
        detail::ErrorGuard guard;
        if (wp_transport_send(handle_, &req, cancel ? cancel->raw() : nullptr, &resp.raw, out_timing, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return resp;
    }

    template <typename ChunkCb>
    Result<void> stream(
        std::string_view method,
        std::string_view url,
        ChunkCb &&on_chunk,
        const std::vector<std::pair<std::string_view, std::string_view>> &headers = {},
        std::span<const std::uint8_t> body = {},
        const CancelToken *cancel = nullptr,
        bool check_status = true,
        wp_timing_snapshot_t *out_timing = nullptr
    ) {
        std::vector<wp_kv_t> hkvs;
        hkvs.reserve(headers.size());
        for (const auto &p : headers) hkvs.push_back({detail::to_view(p.first), detail::to_view(p.second)});

        wp_http_request_t req{};
        wp_http_request_init(&req);
        req.method = detail::to_view(method);
        req.url = detail::to_view(url);
        req.headers = wp_kv_list_t{hkvs.empty() ? nullptr : hkvs.data(), hkvs.size()};
        req.body = detail::to_bytes(body);
        req.check_status = check_status ? 1 : 0;

        struct Trampoline {
            ChunkCb &fn;
            static int on_bytes(wp_bytes_view_t bytes, void *ud) {
                auto *self = static_cast<Trampoline *>(ud);
                return self->fn(std::span<const std::uint8_t>(bytes.data, bytes.len)) ? 0 : 1;
            }
        } tramp{on_chunk};

        detail::ErrorGuard guard;
        if (wp_transport_stream(
                handle_,
                &req,
                cancel ? cancel->raw() : nullptr,
                nullptr,
                &Trampoline::on_bytes,
                &tramp,
                out_timing,
                guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        return Result<void>::ok();
    }

    [[nodiscard]] wp_transport_t *raw() const noexcept { return handle_; }

    void reset() noexcept {
        if (handle_ != nullptr) {
            wp_transport_destroy(handle_);
            handle_ = nullptr;
        }
    }

private:
    explicit Transport(wp_transport_t *handle) noexcept : handle_(handle) {}
    wp_transport_t *handle_ = nullptr;
};

class WebSocket {
public:
    WebSocket() = default;
    ~WebSocket() { reset(); }

    WebSocket(const WebSocket &) = delete;
    WebSocket &operator=(const WebSocket &) = delete;

    WebSocket(WebSocket &&other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    WebSocket &operator=(WebSocket &&other) noexcept {
        if (this != &other) {
            reset();
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }

    static Result<WebSocket> connect(
        const Runtime &runtime,
        std::string_view url,
        const wp_transport_config_t *cfg = nullptr,
        const std::vector<std::pair<std::string_view, std::string_view>> &headers = {},
        const CancelToken *cancel = nullptr
    ) {
        std::vector<wp_kv_t> hkvs;
        hkvs.reserve(headers.size());
        for (const auto &p : headers) hkvs.push_back({detail::to_view(p.first), detail::to_view(p.second)});
        wp_kv_list_t hlist{hkvs.empty() ? nullptr : hkvs.data(), hkvs.size()};

        detail::ErrorGuard guard;
        wp_ws_t *ws = nullptr;
        if (wp_ws_connect(runtime.raw(), detail::to_view(url), hlist, cfg, cancel ? cancel->raw() : nullptr, &ws, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return WebSocket(ws);
    }

    Result<void> send_text(std::string_view text) {
        detail::ErrorGuard guard;
        wp_bytes_view_t view{
            text.empty() ? nullptr : reinterpret_cast<const std::uint8_t *>(text.data()),
            text.size(),
        };
        if (wp_ws_send(handle_, view, WP_WS_TEXT, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return Result<void>::ok();
    }

    Result<void> send_binary(std::span<const std::uint8_t> bytes) {
        detail::ErrorGuard guard;
        if (wp_ws_send(handle_, detail::to_bytes(bytes), WP_WS_BINARY, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return Result<void>::ok();
    }

    Result<std::pair<std::vector<std::uint8_t>, std::uint32_t>> recv(
        std::uint32_t timeout_ms = 5000,
        const CancelToken *cancel = nullptr
    ) {
        wp_owned_bytes_t buf{};
        std::uint32_t flags = 0;
        detail::ErrorGuard guard;
        if (wp_ws_recv(handle_, timeout_ms, cancel ? cancel->raw() : nullptr, &buf, &flags, guard.ptr()) != WP_OK) {
            wp_owned_bytes_free(&buf);
            return guard.to_error();
        }
        std::vector<std::uint8_t> out;
        if (buf.data != nullptr && buf.len > 0) {
            out.assign(buf.data, buf.data + buf.len);
        }
        wp_owned_bytes_free(&buf);
        return std::make_pair(std::move(out), flags);
    }

    Result<void> close() {
        detail::ErrorGuard guard;
        if (wp_ws_close(handle_, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return Result<void>::ok();
    }

    void reset() noexcept {
        if (handle_ != nullptr) {
            wp_ws_destroy(handle_);
            handle_ = nullptr;
        }
    }

private:
    explicit WebSocket(wp_ws_t *handle) noexcept : handle_(handle) {}
    wp_ws_t *handle_ = nullptr;
};

class SentinelRuntime {
public:
    SentinelRuntime() = default;
    ~SentinelRuntime() { reset(); }

    SentinelRuntime(const SentinelRuntime &) = delete;
    SentinelRuntime &operator=(const SentinelRuntime &) = delete;
    SentinelRuntime(SentinelRuntime &&o) noexcept : handle_(std::exchange(o.handle_, nullptr)) {}
    SentinelRuntime &operator=(SentinelRuntime &&o) noexcept {
        if (this != &o) {
            reset();
            handle_ = std::exchange(o.handle_, nullptr);
        }
        return *this;
    }

    static Result<SentinelRuntime> create() {
        detail::ErrorGuard guard;
        wp_sentinel_runtime_t *rt = nullptr;
        if (wp_sentinel_runtime_create(&rt, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return SentinelRuntime(rt);
    }

    Result<std::string> build_requirement_token(
        std::string_view persona = {},
        std::string_view flow = {},
        std::string_view user_agent = {}
    ) {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_sentinel_runtime_build_requirement_token(
                handle_, detail::to_view(persona), detail::to_view(flow),
                detail::to_view(user_agent), &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        std::string s(out.data ? out.data : "", out.len);
        wp_owned_str_free(&out);
        return s;
    }

    Result<std::string> solve_challenge(
        std::string_view req_json,
        std::string_view user_agent = {},
        std::string_view cached_token = {}
    ) {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_sentinel_runtime_solve_challenge(
                handle_, detail::to_view(req_json), detail::to_view(user_agent),
                detail::to_view(cached_token), &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        std::string s(out.data ? out.data : "", out.len);
        wp_owned_str_free(&out);
        return s;
    }

    Result<std::string> prepare_turn(
        wp_transport_t *transport,
        std::string_view base_url,
        std::string_view headers_json = {},
        std::string_view flow = {},
        std::string_view cached_token = {},
        bool force_refresh = false,
        const CancelToken *cancel = nullptr
    ) {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_sentinel_runtime_prepare_turn(
                handle_, transport, detail::to_view(base_url), detail::to_view(headers_json),
                detail::to_view(flow), detail::to_view(cached_token), force_refresh ? 1 : 0,
                cancel ? cancel->raw() : nullptr, &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        std::string s(out.data ? out.data : "", out.len);
        wp_owned_str_free(&out);
        return s;
    }

    Result<void> clear() {
        if (wp_sentinel_runtime_clear(handle_) != WP_OK) {
            Error e;
            e.status = WP_ERR_INVALID_ARG;
            e.message = "Invalid sentinel runtime handle";
            return e;
        }
        return Result<void>::ok();
    }

    [[nodiscard]] wp_sentinel_runtime_t *raw() const noexcept { return handle_; }

    void reset() noexcept {
        if (handle_ != nullptr) {
            wp_sentinel_runtime_destroy(handle_);
            handle_ = nullptr;
        }
    }

private:
    explicit SentinelRuntime(wp_sentinel_runtime_t *handle) noexcept : handle_(handle) {}
    wp_sentinel_runtime_t *handle_ = nullptr;
};

}  // namespace wp

#endif /* WEBAIPROVIDER_WEBAIPROVIDER_HPP */

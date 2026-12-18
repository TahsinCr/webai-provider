#ifndef WEBAIPROVIDER_CORE_SENTINEL_VM_HPP
#define WEBAIPROVIDER_CORE_SENTINEL_VM_HPP

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

#include "async/task.hpp"
#include "webaiprovider/errors.h"
#include "webaiprovider/transport.h"
#include "webaiprovider/types.h"
#include "webaiprovider/webaiprovider.h"

namespace wp::core::sentinel {

struct SentinelSpec {
    std::string sdk_version = "20260810913b";
    std::string bootstrap_url = "https://chatgpt.com/backend-api/sentinel/sdk.js";
    std::string sdk_url = "https://chatgpt.com/sentinel/20260810913b/sdk.js";
    std::string initial_prefix = "gAAAAAC";
    std::string enforcement_prefix = "gAAAAAB";
    std::string proof_suffix = "~S";
    std::string initial_difficulty = "0";
    std::uint64_t max_attempts = 500000;
    std::size_t nonce_index = 3;
    std::size_t elapsed_index = 9;
    std::size_t min_context_length = 10;
    std::int64_t screen_sum = 3000;
    std::int64_t heap_size_limit = 2172649472LL;
    int hardware_concurrency = 8;
    int device_memory = 8;
    std::string language = "en-US";
    std::vector<std::string> languages = {"en-US"};
    std::vector<std::string> window_probe_keys = {
        "ai", "createPRNG", "cache", "data", "solana", "dump", "InstallTrigger",
    };
    std::vector<std::string> navigator_keys = {
        "userAgent", "language", "languages", "platform", "hardwareConcurrency", "deviceMemory",
    };
    std::vector<std::string> document_keys = {
        "cookie",
        "currentScript",
        "scripts",
        "location",
        "documentElement",
        "body",
        "head",
        "createElement",
        "addEventListener",
        "removeEventListener",
        "querySelector",
    };
    std::vector<std::string> window_keys = {
        "window",
        "self",
        "top",
        "parent",
        "crypto",
        "performance",
        "document",
        "navigator",
        "location",
        "screen",
        "console",
        "SentinelSDK",
        "__sentinel_token_pending",
        "__sentinel_init_pending",
        "__sentinel_script_loads",
    };
    std::map<std::string, int> vm_opcodes;
    int vm_queue_register = 9;
    int vm_window_register = 10;
    int vm_key_register = 16;
    std::size_t max_vm_steps = 10000;

    [[nodiscard]] std::vector<std::string> scripts() const;
    static const SentinelSpec &default_spec();
    static std::optional<SentinelSpec> from_sdk_source(
        std::string_view source,
        std::string_view sdk_url = {},
        std::string_view bootstrap_url = {},
        wp_error_t *err = nullptr
    );
};

// Lightweight JS-compatible dynamic value model for the Sentinel VM
struct JsVal;
struct JsObject;
using JsArray = std::vector<JsVal>;

struct JsCallable {
    std::string name;
    std::function<JsVal(const std::vector<JsVal> &)> fn;
    std::map<std::string, std::shared_ptr<JsVal>> props;
};

struct JsUndefined {};
struct JsNull {};

struct JsObject {
    std::vector<std::pair<std::string, JsVal>> entries;

    [[nodiscard]] bool has(std::string_view key) const;
    [[nodiscard]] const JsVal *get(std::string_view key) const;
    [[nodiscard]] JsVal *get_mut(std::string_view key);
    void set(std::string key, JsVal val);
    bool remove(std::string_view key);
};

struct JsVal {
    using Storage = std::variant<
        JsUndefined,
        JsNull,
        bool,
        double,
        std::string,
        std::shared_ptr<JsArray>,
        std::shared_ptr<JsObject>,
        std::shared_ptr<JsCallable>
    >;

    Storage v;

    JsVal() : v(JsUndefined{}) {}
    explicit JsVal(JsUndefined) : v(JsUndefined{}) {}
    explicit JsVal(JsNull) : v(JsNull{}) {}
    explicit JsVal(bool b) : v(b) {}
    explicit JsVal(int i) : v(static_cast<double>(i)) {}
    explicit JsVal(std::int64_t i) : v(static_cast<double>(i)) {}
    explicit JsVal(double d) : v(d) {}
    explicit JsVal(std::string s) : v(std::move(s)) {}
    explicit JsVal(std::string_view s) : v(std::string(s)) {}
    explicit JsVal(const char *s) : v(s ? std::string(s) : std::string()) {}
    explicit JsVal(std::shared_ptr<JsArray> a) : v(std::move(a)) {}
    explicit JsVal(std::shared_ptr<JsObject> o) : v(std::move(o)) {}
    explicit JsVal(std::shared_ptr<JsCallable> c) : v(std::move(c)) {}

    static JsVal undefined() { return JsVal(JsUndefined{}); }
    static JsVal null_val() { return JsVal(JsNull{}); }
    static JsVal make_array(std::vector<JsVal> items = {}) {
        return JsVal(std::make_shared<JsArray>(std::move(items)));
    }
    static JsVal make_object() { return JsVal(std::make_shared<JsObject>()); }
    static JsVal make_fn(
        std::string name, std::function<JsVal(const std::vector<JsVal> &)> fn
    ) {
        auto c = std::make_shared<JsCallable>();
        c->name = std::move(name);
        c->fn = std::move(fn);
        return JsVal(std::move(c));
    }

    [[nodiscard]] bool is_undefined() const noexcept {
        return std::holds_alternative<JsUndefined>(v);
    }
    [[nodiscard]] bool is_null() const noexcept { return std::holds_alternative<JsNull>(v); }
    [[nodiscard]] bool is_nullish() const noexcept { return is_undefined() || is_null(); }
    [[nodiscard]] bool is_bool() const noexcept { return std::holds_alternative<bool>(v); }
    [[nodiscard]] bool is_num() const noexcept { return std::holds_alternative<double>(v); }
    [[nodiscard]] bool is_str() const noexcept { return std::holds_alternative<std::string>(v); }
    [[nodiscard]] bool is_arr() const noexcept {
        return std::holds_alternative<std::shared_ptr<JsArray>>(v);
    }
    [[nodiscard]] bool is_obj() const noexcept {
        return std::holds_alternative<std::shared_ptr<JsObject>>(v);
    }
    [[nodiscard]] bool is_fn() const noexcept {
        return std::holds_alternative<std::shared_ptr<JsCallable>>(v);
    }
};

// Serialization and helper primitives
std::string js_number_string(double value);
std::string js_to_string(const JsVal &val);
double js_to_number(const JsVal &val);
bool js_equals(const JsVal &left, const JsVal &right);
std::optional<std::string> js_json_stringify(const JsVal &val, wp_error_t *err = nullptr);
std::optional<JsVal> js_json_parse(std::string_view json_text, wp_error_t *err = nullptr);

std::optional<std::string> btoa_latin1(std::string_view text, wp_error_t *err = nullptr);
std::optional<std::string> atob_latin1(std::string_view encoded, wp_error_t *err = nullptr);
std::optional<std::string> xor_utf32_strings(
    std::string_view data, std::string_view key, wp_error_t *err = nullptr
);
std::optional<std::string> fnv1a_avalanche(std::string_view utf8, wp_error_t *err = nullptr);
std::string format_js_date();
std::string platform_for_user_agent(std::string_view ua);

std::optional<std::string> solve_pow_context(
    std::vector<JsVal> &context,
    std::string_view seed,
    std::string_view difficulty,
    const SentinelSpec &spec,
    std::optional<std::int64_t> started_ns = std::nullopt,
    std::optional<std::uint64_t> nonce_override = std::nullopt,
    wp_error_t *err = nullptr
);

std::optional<std::string> generate_enforcement_proof(
    std::string_view initial_proof,
    const JsVal &requirements_obj,
    const SentinelSpec &spec = SentinelSpec::default_spec(),
    wp_error_t *err = nullptr
);

std::shared_ptr<JsObject> build_virtual_window(
    std::string_view user_agent,
    const SentinelSpec &spec,
    double time_origin_ms,
    std::int64_t started_ns
);

class SentinelVM {
public:
    SentinelVM(std::shared_ptr<JsObject> window_env, SentinelSpec spec = SentinelSpec::default_spec());

    std::optional<std::string> execute(
        std::string_view dx,
        std::string_view key,
        bool allow_empty_resolve = false,
        wp_error_t *err = nullptr
    );

private:
    std::shared_ptr<JsObject> window_env_;
    SentinelSpec spec_;
};

struct SentinelTokensBundle {
    std::string initial_proof;
    std::string prepare_token;
    std::string proof_token;
    std::optional<std::string> turnstile_token;
    std::optional<std::string> so_token;
};

class SentinelRuntime {
public:
    explicit SentinelRuntime(
        std::string user_agent = {}, SentinelSpec spec = SentinelSpec::default_spec()
    );
    ~SentinelRuntime() { close(); }

    SentinelRuntime(const SentinelRuntime &) = delete;
    SentinelRuntime &operator=(const SentinelRuntime &) = delete;

    [[nodiscard]] const std::string &user_agent() const noexcept { return user_agent_; }
    [[nodiscard]] const SentinelSpec &spec() const noexcept { return spec_; }

    static std::string default_user_agent();

    std::optional<std::string> create_initial_proof(wp_error_t *err = nullptr);
    std::optional<std::string> build_requirement_token(
        std::string_view persona,
        std::string_view flow,
        std::string_view user_agent,
        wp_error_t *err = nullptr
    );
    std::optional<SentinelTokensBundle> solve_challenge(
        std::string_view req_json,
        std::string_view user_agent,
        std::string_view cached_token,
        wp_error_t *err = nullptr
    );
    std::optional<SentinelTokensBundle> prepare_turn(
        wp_transport_t *transport,
        std::string_view base_url,
        const std::vector<std::pair<std::string, std::string>> &headers,
        const std::map<std::string, std::string> &cookies,
        std::string_view flow,
        std::string_view cached_token,
        bool force_refresh,
        wp_cancel_token_t *cancel,
        wp_error_t *err = nullptr
    );
    static async::Task<std::optional<SentinelTokensBundle>> prepare_turn_async(
        std::shared_ptr<SentinelRuntime> self,
        wp_transport_t *transport,
        std::string base_url,
        std::vector<std::pair<std::string, std::string>> headers,
        std::map<std::string, std::string> cookies,
        std::string flow,
        std::string cached_token,
        bool force_refresh,
        wp_cancel_token_t *cancel,
        wp_error_t *err = nullptr
    );

    void clear();
    void close();
    [[nodiscard]] bool is_closed() const;

    // Serialize a bundle to JSON matching prepare_turn/solve_challenge C ABI output
    static std::string serialize_bundle_json(const SentinelTokensBundle &bundle);

private:
    bool prepare_turn_build_request(
        std::string_view base_url,
        const std::vector<std::pair<std::string, std::string>> &headers,
        std::string_view flow,
        std::string_view cached_token,
        bool force_refresh,
        std::string &out_initial,
        std::string &out_url,
        std::vector<std::pair<std::string, std::string>> &out_headers,
        std::string &out_body,
        wp_error_t *err
    );
    std::vector<JsVal> build_fingerprint_config_locked() const;
    std::optional<std::string> create_initial_proof_locked(wp_error_t *err);
    bool validate_supported_challenges(const JsVal &requirements, wp_error_t *err) const;
    std::optional<std::string> execute_so_locked(
        const JsVal &so_obj, std::string_view initial_proof, wp_error_t *err
    );
    std::string random_navigator_fingerprint_locked() const;
    std::optional<std::string> data_build() const;

    mutable std::mutex mu_;
    bool closed_ = false;
    SentinelSpec spec_;
    std::string user_agent_;
    std::string sid_;
    std::string requirements_seed_;
    double time_origin_ms_ = 0.0;
    std::int64_t started_ns_ = 0;
    std::optional<std::string> data_build_value_;
    std::shared_ptr<JsObject> window_;
    std::unique_ptr<SentinelVM> vm_;
    std::optional<std::string> last_initial_proof_;
};

}  // namespace wp::core::sentinel

#endif  // WEBAIPROVIDER_CORE_SENTINEL_VM_HPP

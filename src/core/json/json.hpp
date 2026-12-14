#ifndef WEBAIPROVIDER_CORE_JSON_JSON_HPP
#define WEBAIPROVIDER_CORE_JSON_JSON_HPP

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <yyjson.h>

#include "webaiprovider/errors.h"

namespace wp::core::json {

class JsonDoc {
public:
    JsonDoc() = default;
    ~JsonDoc();

    JsonDoc(const JsonDoc &) = delete;
    JsonDoc &operator=(const JsonDoc &) = delete;

    JsonDoc(JsonDoc &&other) noexcept : doc_(other.doc_) { other.doc_ = nullptr; }
    JsonDoc &operator=(JsonDoc &&other) noexcept {
        if (this != &other) {
            reset();
            doc_ = other.doc_;
            other.doc_ = nullptr;
        }
        return *this;
    }

    static std::optional<JsonDoc> parse(std::string_view input, wp_error_t *err = nullptr);

    [[nodiscard]] yyjson_val *root() const noexcept {
        return doc_ ? yyjson_doc_get_root(doc_) : nullptr;
    }
    [[nodiscard]] yyjson_val *ptr(const char *json_pointer) const noexcept {
        yyjson_val *r = root();
        return (r && json_pointer) ? yyjson_ptr_get(r, json_pointer) : nullptr;
    }

    static std::optional<std::string_view> as_str(yyjson_val *v) noexcept;
    static std::optional<std::int64_t> as_i64(yyjson_val *v) noexcept;
    static std::optional<double> as_num(yyjson_val *v) noexcept;
    static std::optional<bool> as_bool(yyjson_val *v) noexcept;
    static std::string stringify(yyjson_val *v);

    void reset() noexcept;

private:
    explicit JsonDoc(yyjson_doc *doc) noexcept : doc_(doc) {}
    yyjson_doc *doc_ = nullptr;
};

class JsonBuilder {
public:
    JsonBuilder();
    ~JsonBuilder();

    JsonBuilder(const JsonBuilder &) = delete;
    JsonBuilder &operator=(const JsonBuilder &) = delete;

    [[nodiscard]] yyjson_mut_doc *doc() const noexcept { return doc_; }
    yyjson_mut_val *make_root_obj();
    yyjson_mut_val *make_root_arr();

    yyjson_mut_val *new_obj();
    yyjson_mut_val *new_arr();
    yyjson_mut_val *new_str(std::string_view val);
    yyjson_mut_val *new_null();

    bool obj_add_str(yyjson_mut_val *obj, const char *key, std::string_view val);
    bool obj_add_i64(yyjson_mut_val *obj, const char *key, std::int64_t val);
    bool obj_add_bool(yyjson_mut_val *obj, const char *key, bool val);
    bool obj_add_null(yyjson_mut_val *obj, const char *key);
    bool obj_add_val(yyjson_mut_val *obj, const char *key, yyjson_mut_val *val);

    bool arr_append(yyjson_mut_val *arr, yyjson_mut_val *val);
    bool arr_append_str(yyjson_mut_val *arr, std::string_view val);
    bool arr_append_i64(yyjson_mut_val *arr, std::int64_t val);
    bool arr_append_null(yyjson_mut_val *arr);

    [[nodiscard]] std::optional<std::string> dump() const;

private:
    yyjson_mut_doc *doc_ = nullptr;
};

}  // namespace wp::core::json

#endif  // WEBAIPROVIDER_CORE_JSON_JSON_HPP

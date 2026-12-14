#include "core/json/json.hpp"

#include <cstdlib>

#include "core/error.hpp"

namespace wp::core::json {

JsonDoc::~JsonDoc() { reset(); }

void JsonDoc::reset() noexcept {
    if (doc_ != nullptr) {
        yyjson_doc_free(doc_);
        doc_ = nullptr;
    }
}

std::optional<JsonDoc> JsonDoc::parse(std::string_view input, wp_error_t *err) {
    if (input.empty()) {
        set_error(err, WP_ERR_PROVIDER, "JSON payload is empty");
        return std::nullopt;
    }
    yyjson_read_err read_err{};
    yyjson_doc *doc = yyjson_read_opts(
        const_cast<char *>(input.data()),
        input.size(),
        YYJSON_READ_NOFLAG,
        nullptr,
        &read_err
    );
    if (doc == nullptr) {
        set_error(
            err,
            WP_ERR_PROVIDER,
            read_err.msg ? read_err.msg : "Provider response JSON format is invalid"
        );
        return std::nullopt;
    }
    return JsonDoc(doc);
}

std::optional<std::string_view> JsonDoc::as_str(yyjson_val *v) noexcept {
    if (v == nullptr || !yyjson_is_str(v)) return std::nullopt;
    return std::string_view(yyjson_get_str(v), yyjson_get_len(v));
}

std::optional<std::int64_t> JsonDoc::as_i64(yyjson_val *v) noexcept {
    if (v == nullptr || !yyjson_is_int(v)) return std::nullopt;
    return yyjson_get_sint(v);
}

std::optional<double> JsonDoc::as_num(yyjson_val *v) noexcept {
    if (v == nullptr || !yyjson_is_num(v)) return std::nullopt;
    return yyjson_get_num(v);
}

std::optional<bool> JsonDoc::as_bool(yyjson_val *v) noexcept {
    if (v == nullptr || !yyjson_is_bool(v)) return std::nullopt;
    return yyjson_get_bool(v);
}

std::string JsonDoc::stringify(yyjson_val *v) {
    if (v == nullptr) return {};
    size_t len = 0;
    char *raw = yyjson_val_write(v, YYJSON_WRITE_NOFLAG, &len);
    if (raw == nullptr) return {};
    std::string out(raw, len);
    std::free(raw);
    return out;
}

JsonBuilder::JsonBuilder() : doc_(yyjson_mut_doc_new(nullptr)) {}

JsonBuilder::~JsonBuilder() {
    if (doc_ != nullptr) {
        yyjson_mut_doc_free(doc_);
        doc_ = nullptr;
    }
}

yyjson_mut_val *JsonBuilder::make_root_obj() {
    if (doc_ == nullptr) return nullptr;
    yyjson_mut_val *obj = yyjson_mut_obj(doc_);
    yyjson_mut_doc_set_root(doc_, obj);
    return obj;
}

yyjson_mut_val *JsonBuilder::make_root_arr() {
    if (doc_ == nullptr) return nullptr;
    yyjson_mut_val *arr = yyjson_mut_arr(doc_);
    yyjson_mut_doc_set_root(doc_, arr);
    return arr;
}

yyjson_mut_val *JsonBuilder::new_obj() { return doc_ ? yyjson_mut_obj(doc_) : nullptr; }
yyjson_mut_val *JsonBuilder::new_arr() { return doc_ ? yyjson_mut_arr(doc_) : nullptr; }
yyjson_mut_val *JsonBuilder::new_str(std::string_view val) {
    return doc_ ? yyjson_mut_strncpy(doc_, val.data() ? val.data() : "", val.size()) : nullptr;
}
yyjson_mut_val *JsonBuilder::new_null() { return doc_ ? yyjson_mut_null(doc_) : nullptr; }

bool JsonBuilder::obj_add_str(yyjson_mut_val *obj, const char *key, std::string_view val) {
    if (doc_ == nullptr || obj == nullptr || key == nullptr) return false;
    yyjson_mut_val *k = yyjson_mut_str(doc_, key);
    yyjson_mut_val *v = new_str(val);
    return k != nullptr && v != nullptr && yyjson_mut_obj_add(obj, k, v);
}

bool JsonBuilder::obj_add_i64(yyjson_mut_val *obj, const char *key, std::int64_t val) {
    if (doc_ == nullptr || obj == nullptr || key == nullptr) return false;
    return yyjson_mut_obj_add_sint(doc_, obj, key, val);
}

bool JsonBuilder::obj_add_bool(yyjson_mut_val *obj, const char *key, bool val) {
    if (doc_ == nullptr || obj == nullptr || key == nullptr) return false;
    return yyjson_mut_obj_add_bool(doc_, obj, key, val);
}

bool JsonBuilder::obj_add_null(yyjson_mut_val *obj, const char *key) {
    if (doc_ == nullptr || obj == nullptr || key == nullptr) return false;
    return yyjson_mut_obj_add_null(doc_, obj, key);
}

bool JsonBuilder::obj_add_val(yyjson_mut_val *obj, const char *key, yyjson_mut_val *val) {
    if (doc_ == nullptr || obj == nullptr || key == nullptr || val == nullptr) return false;
    yyjson_mut_val *k = yyjson_mut_str(doc_, key);
    return k != nullptr && yyjson_mut_obj_add(obj, k, val);
}

bool JsonBuilder::arr_append(yyjson_mut_val *arr, yyjson_mut_val *val) {
    return doc_ != nullptr && arr != nullptr && val != nullptr && yyjson_mut_arr_append(arr, val);
}

bool JsonBuilder::arr_append_str(yyjson_mut_val *arr, std::string_view val) {
    return arr_append(arr, new_str(val));
}

bool JsonBuilder::arr_append_i64(yyjson_mut_val *arr, std::int64_t val) {
    return doc_ != nullptr && arr != nullptr && yyjson_mut_arr_add_sint(doc_, arr, val);
}

bool JsonBuilder::arr_append_null(yyjson_mut_val *arr) {
    return doc_ != nullptr && arr != nullptr && yyjson_mut_arr_add_null(doc_, arr);
}

std::optional<std::string> JsonBuilder::dump() const {
    if (doc_ == nullptr) return std::nullopt;
    size_t len = 0;
    char *raw = yyjson_mut_write(doc_, YYJSON_WRITE_NOFLAG, &len);
    if (raw == nullptr) return std::nullopt;
    std::string out(raw, len);
    std::free(raw);
    return out;
}

}  // namespace wp::core::json

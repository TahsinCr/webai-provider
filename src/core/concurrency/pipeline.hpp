#ifndef WEBAIPROVIDER_CORE_CONCURRENCY_PIPELINE_HPP
#define WEBAIPROVIDER_CORE_CONCURRENCY_PIPELINE_HPP

#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include "core/concurrency/cancel_token.hpp"
#include "core/error.hpp"

namespace wp::core::concurrency {

template <typename Context>
class Pipeline {
public:
    using StageFn = std::function<wp_status_t(Context &, wp_error_t *)>;

    Pipeline &add_stage(StageFn fn) {
        stages_.push_back(std::move(fn));
        return *this;
    }

    wp_status_t run(
        Context &ctx,
        const std::shared_ptr<CancelTokenState> &cancel = nullptr,
        wp_error_t *err = nullptr
    ) const {
        for (const auto &stage : stages_) {
            if (cancel && cancel->is_cancelled()) {
                return set_error(err, WP_ERR_CANCELLED, "Pipeline execution cancelled");
            }
            wp_status_t rc = stage(ctx, err);
            if (rc != WP_OK) {
                return rc;
            }
        }
        return WP_OK;
    }

private:
    std::vector<StageFn> stages_;
};

}  // namespace wp::core::concurrency

#endif  // WEBAIPROVIDER_CORE_CONCURRENCY_PIPELINE_HPP

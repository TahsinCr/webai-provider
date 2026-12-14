#include "core/state_machine.hpp"

namespace wp::core {

StateMachine<wp_lifecycle_state_t> make_lifecycle_machine() {
    return StateMachine<wp_lifecycle_state_t>(
        WP_LIFECYCLE_CREATED,
        {
            {WP_LIFECYCLE_CREATED, {WP_LIFECYCLE_OPENING, WP_LIFECYCLE_CLOSING}},
            {WP_LIFECYCLE_OPENING, {WP_LIFECYCLE_OPEN, WP_LIFECYCLE_OPEN_FAILED}},
            {WP_LIFECYCLE_OPEN, {WP_LIFECYCLE_CLOSING}},
            {WP_LIFECYCLE_OPEN_FAILED, {WP_LIFECYCLE_OPENING, WP_LIFECYCLE_CLOSING}},
            {WP_LIFECYCLE_CLOSING, {WP_LIFECYCLE_CLOSED, WP_LIFECYCLE_CLOSE_FAILED}},
            {WP_LIFECYCLE_CLOSED, {}},
            {WP_LIFECYCLE_CLOSE_FAILED, {WP_LIFECYCLE_CLOSING, WP_LIFECYCLE_CLOSED}},
        },
        {WP_LIFECYCLE_CLOSED}
    );
}

StateMachine<wp_operation_state_t> make_operation_machine() {
    return StateMachine<wp_operation_state_t>(
        WP_OP_PENDING,
        {
            {WP_OP_PENDING, {WP_OP_PREPARING, WP_OP_CANCELLED}},
            {WP_OP_PREPARING, {WP_OP_SENDING, WP_OP_FAILED, WP_OP_CANCELLED}},
            {WP_OP_SENDING, {WP_OP_STREAMING, WP_OP_COMPLETED, WP_OP_FAILED, WP_OP_CANCELLED}},
            {WP_OP_STREAMING, {WP_OP_COMPLETED, WP_OP_FAILED, WP_OP_CANCELLED}},
            {WP_OP_COMPLETED, {}},
            {WP_OP_FAILED, {}},
            {WP_OP_CANCELLED, {}},
        },
        {WP_OP_COMPLETED, WP_OP_FAILED, WP_OP_CANCELLED}
    );
}

}  // namespace wp::core

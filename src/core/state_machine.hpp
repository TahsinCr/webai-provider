#ifndef WEBAIPROVIDER_CORE_STATE_MACHINE_HPP
#define WEBAIPROVIDER_CORE_STATE_MACHINE_HPP

#include <initializer_list>
#include <vector>

#include "webaiprovider/types.h"

namespace wp::core {

template <typename EnumT>
class StateMachine {
public:
    struct Rule {
        EnumT from;
        std::initializer_list<EnumT> to;
    };

    StateMachine(EnumT initial, std::initializer_list<Rule> rules, std::initializer_list<EnumT> terminal)
        : state_(initial) {
        for (const auto &r : rules) {
            rules_.push_back({r.from, std::vector<EnumT>(r.to)});
        }
        terminal_.assign(terminal.begin(), terminal.end());
    }

    [[nodiscard]] EnumT state() const noexcept { return state_; }

    [[nodiscard]] bool is_terminal() const noexcept {
        for (EnumT term : terminal_) {
            if (term == state_) return true;
        }
        return false;
    }

    [[nodiscard]] bool can_transition(EnumT target) const noexcept {
        if (is_terminal()) return false;
        for (const auto &rule : rules_) {
            if (rule.from == state_) {
                for (EnumT allowed : rule.to) {
                    if (allowed == target) return true;
                }
                return false;
            }
        }
        return false;
    }

    bool transition(EnumT target) noexcept {
        if (!can_transition(target)) return false;
        state_ = target;
        return true;
    }

private:
    struct StoredRule {
        EnumT from;
        std::vector<EnumT> to;
    };

    EnumT state_;
    std::vector<StoredRule> rules_;
    std::vector<EnumT> terminal_;
};

StateMachine<wp_lifecycle_state_t> make_lifecycle_machine();
StateMachine<wp_operation_state_t> make_operation_machine();

}  // namespace wp::core

#endif  // WEBAIPROVIDER_CORE_STATE_MACHINE_HPP

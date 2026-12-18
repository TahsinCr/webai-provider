#ifndef WEBAIPROVIDER_CORE_HANDLES_HPP
#define WEBAIPROVIDER_CORE_HANDLES_HPP

#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "memory.hpp"
#include "providers/provider_engine.hpp"
#include "state_machine.hpp"
#include "webaiprovider/webaiprovider.h"

struct wp_runtime {
    wp::core::Allocator allocator;
    uint32_t worker_threads = 0;
};

struct wp_account {
    wp::core::Allocator allocator;
    wp_provider_type_t provider = WP_PROVIDER_UNKNOWN;
    std::string id;
    std::string name;
    std::map<std::string, std::string> cookies;
    bool is_active = true;
};

struct wp_client {
    wp::core::Allocator allocator;
    wp_provider_type_t provider = WP_PROVIDER_UNKNOWN;
    wp_capability_mask_t capabilities = 0;
    wp::core::StateMachine<wp_lifecycle_state_t> lifecycle = wp::core::make_lifecycle_machine();
    std::unique_ptr<wp::core::providers::ProviderEngine> engine;
    wp_reactor_t *reactor = nullptr;  /* non-owning */
    mutable std::mutex mu;
};

#endif  // WEBAIPROVIDER_CORE_HANDLES_HPP

#ifndef WEBAIPROVIDER_PROVIDERS_GROK_HPP
#define WEBAIPROVIDER_PROVIDERS_GROK_HPP

#include <array>
#include <span>
#include <string_view>
#include <vector>

#include "../webaiprovider.hpp"

namespace wp {

struct Grok {
    static constexpr wp_provider_type_t type = WP_PROVIDER_GROK;
    static constexpr std::string_view name = "grok";
    static constexpr bool supports_branch = false;
    static constexpr bool supports_move_to = true;
    static constexpr bool supports_memory_share = false;
    static constexpr bool supports_deep_research = false;
    static constexpr bool supports_image_generation = true;
    static constexpr bool supports_web_search = true;
    static constexpr bool supports_notebooks = false;
};

struct GrokModels {
    static constexpr wp_provider_type_t provider = WP_PROVIDER_GROK;

    static constexpr ModelRef<> AUTO{
        WP_PROVIDER_GROK, "auto", "Grok Auto", {}, {}
    };
    static constexpr ModelRef<> GROK_3{
        WP_PROVIDER_GROK, "fast", "Grok 3", {}, {}
    };
    static constexpr ModelRef<> GROK_4_7_EXPERT{
        WP_PROVIDER_GROK, "expert", "Grok 4.7 Expert", {}, {}
    };
    static constexpr ModelRef<> GROK_4_7_HEAVY{
        WP_PROVIDER_GROK, "heavy", "Grok 4.7 Heavy", {}, {}
    };

    static constexpr std::array<StaticModelInfo, 4> ALL{{
        AUTO.erase(),
        GROK_3.erase(),
        GROK_4_7_EXPERT.erase(),
        GROK_4_7_HEAVY.erase(),
    }};

    static constexpr std::span<const StaticModelInfo> all() noexcept { return ALL; }

    static Result<std::optional<StaticModelInfo>> find(
        std::string_view query,
        wp_match_mode_t mode = WP_MATCH_CONTAINS,
        bool require_single = false
    ) {
        return detail::static_models_find(ALL, query, mode, require_single);
    }

    static std::vector<StaticModelInfo> search(
        std::string_view query,
        wp_match_mode_t mode = WP_MATCH_CONTAINS,
        std::size_t limit = 0
    ) {
        return detail::static_models_search(ALL, query, mode, limit);
    }
};

using GrokChat = Chat<Grok>;
using GrokProject = Project<Grok>;
using GrokChatsCollection = ChatsCollection<Grok>;
using GrokProjectsCollection = ProjectsCollection<Grok>;
using GrokAudio = Audio;
using GrokWebAIProvider = WebAIProvider<Grok>;

}  // namespace wp

#endif /* WEBAIPROVIDER_PROVIDERS_GROK_HPP */

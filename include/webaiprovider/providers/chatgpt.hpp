#ifndef WEBAIPROVIDER_PROVIDERS_CHATGPT_HPP
#define WEBAIPROVIDER_PROVIDERS_CHATGPT_HPP

#include <array>
#include <span>
#include <string_view>
#include <vector>

#include "../webaiprovider.hpp"

namespace wp {

struct ChatGPT {
    static constexpr wp_provider_type_t type = WP_PROVIDER_CHATGPT;
    static constexpr std::string_view name = "chatgpt";
    static constexpr bool supports_branch = true;
    static constexpr bool supports_move_to = true;
    static constexpr bool supports_memory_share = true;
    static constexpr bool supports_deep_research = true;
    static constexpr bool supports_image_generation = true;
    static constexpr bool supports_web_search = true;
    static constexpr bool supports_notebooks = false;
};

struct GPT56ThinkingEfforts {
    static constexpr EffortRef MEDIUM{WP_PROVIDER_CHATGPT, "gpt-5-6-thinking", "standard", "Medium", 0};
    static constexpr EffortRef HIGH{WP_PROVIDER_CHATGPT, "gpt-5-6-thinking", "extended", "High", 1};
    static constexpr std::array<EffortRef, 2> ALL{{MEDIUM, HIGH}};
};

struct GPT6ThinkingEfforts {
    static constexpr EffortRef MEDIUM{WP_PROVIDER_CHATGPT, "gpt-6-thinking", "standard", "Medium", 0};
    static constexpr EffortRef HIGH{WP_PROVIDER_CHATGPT, "gpt-6-thinking", "extended", "High", 1};
    static constexpr std::array<EffortRef, 2> ALL{{MEDIUM, HIGH}};
};

struct GPT62ThinkingEfforts {
    static constexpr EffortRef MEDIUM{WP_PROVIDER_CHATGPT, "gpt-6-2-thinking", "standard", "Medium", 0};
    static constexpr EffortRef HIGH{WP_PROVIDER_CHATGPT, "gpt-6-2-thinking", "extended", "High", 1};
    static constexpr std::array<EffortRef, 2> ALL{{MEDIUM, HIGH}};
};

struct ChatGPTModels {
    static constexpr wp_provider_type_t provider = WP_PROVIDER_CHATGPT;

    static constexpr ModelRef<> GPT_5_6_INSTANT{
        WP_PROVIDER_CHATGPT, "gpt-5-6-instant", "GPT-5.6 Instant", {}, {}
    };
    static constexpr ModelRef<GPT56ThinkingEfforts> GPT_5_6_THINKING{
        WP_PROVIDER_CHATGPT, "gpt-5-6-thinking", "GPT-5.6 Thinking", {}, GPT56ThinkingEfforts::ALL
    };
    static constexpr ModelRef<> GPT_5_6_THINKING_MINI{
        WP_PROVIDER_CHATGPT, "gpt-5-6-t-mini", "GPT-5.6 Thinking Mini", {}, {}
    };
    static constexpr ModelRef<> GPT_6_INSTANT{
        WP_PROVIDER_CHATGPT, "gpt-6-instant", "GPT-6 Instant", {}, {}
    };
    static constexpr ModelRef<GPT6ThinkingEfforts> GPT_6_THINKING{
        WP_PROVIDER_CHATGPT, "gpt-6-thinking", "GPT-6 Thinking", {}, GPT6ThinkingEfforts::ALL
    };
    static constexpr ModelRef<> GPT_6_THINKING_MINI{
        WP_PROVIDER_CHATGPT, "gpt-6-t-mini", "GPT-6 Thinking Mini", {}, {}
    };
    static constexpr ModelRef<> GPT_6_2_AUTO{
        WP_PROVIDER_CHATGPT, "gpt-6-2", "GPT-6.2 Auto", {}, {}
    };
    static constexpr ModelRef<> GPT_6_2_INSTANT{
        WP_PROVIDER_CHATGPT, "gpt-6-2-instant", "GPT-6.2 Instant", {}, {}
    };
    static constexpr ModelRef<GPT62ThinkingEfforts> GPT_6_2_THINKING{
        WP_PROVIDER_CHATGPT, "gpt-6-2-thinking", "GPT-6.2 Thinking", {}, GPT62ThinkingEfforts::ALL
    };

    static constexpr std::array<StaticModelInfo, 9> ALL{{
        GPT_5_6_INSTANT.erase(),
        GPT_5_6_THINKING.erase(),
        GPT_5_6_THINKING_MINI.erase(),
        GPT_6_INSTANT.erase(),
        GPT_6_THINKING.erase(),
        GPT_6_THINKING_MINI.erase(),
        GPT_6_2_AUTO.erase(),
        GPT_6_2_INSTANT.erase(),
        GPT_6_2_THINKING.erase(),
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

using ChatGPTChat = Chat<ChatGPT>;
using ChatGPTProject = Project<ChatGPT>;
using ChatGPTChatsCollection = ChatsCollection<ChatGPT>;
using ChatGPTProjectsCollection = ProjectsCollection<ChatGPT>;
using ChatGPTAudio = Audio;
using ChatGPTWebAIProvider = WebAIProvider<ChatGPT>;

}  // namespace wp

#endif /* WEBAIPROVIDER_PROVIDERS_CHATGPT_HPP */

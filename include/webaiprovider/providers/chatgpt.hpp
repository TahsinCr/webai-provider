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

#define WP_GPT_WM_EFFORTS(StructName, ModelId)                                                \
    struct StructName {                                                                       \
        static constexpr EffortRef MIN{WP_PROVIDER_CHATGPT, ModelId, "min", "Min", 0};        \
        static constexpr EffortRef STANDARD{WP_PROVIDER_CHATGPT, ModelId, "standard", "Standard", 1}; \
        static constexpr EffortRef EXTENDED{WP_PROVIDER_CHATGPT, ModelId, "extended", "Extended", 2}; \
        static constexpr EffortRef XHIGH{WP_PROVIDER_CHATGPT, ModelId, "xhigh", "Extra High", 3}; \
        static constexpr EffortRef MAX{WP_PROVIDER_CHATGPT, ModelId, "max", "Max", 4};        \
        static constexpr std::array<EffortRef, 5> ALL{{MIN, STANDARD, EXTENDED, XHIGH, MAX}}; \
    }

WP_GPT_WM_EFFORTS(GPT56SolWmEfforts, "gpt-5.6-sol-wm");
WP_GPT_WM_EFFORTS(GPT56TerraWmEfforts, "gpt-5.6-terra-wm");
WP_GPT_WM_EFFORTS(GPT56LunaWmEfforts, "gpt-5.6-luna-wm");
WP_GPT_WM_EFFORTS(GPT6AstraWmEfforts, "gpt-6-astra-wm");
WP_GPT_WM_EFFORTS(GPT6SolWmEfforts, "gpt-6-sol-wm");
WP_GPT_WM_EFFORTS(GPT6LunaWmEfforts, "gpt-6-luna-wm");
WP_GPT_WM_EFFORTS(GPT61SolWmEfforts, "gpt-6.1-sol-wm");
WP_GPT_WM_EFFORTS(GPT61TerraWmEfforts, "gpt-6.1-terra-wm");
WP_GPT_WM_EFFORTS(GPT62ThinkingWmEfforts, "gpt-6-2-thinking-wm");
WP_GPT_WM_EFFORTS(GPT62SolWmEfforts, "gpt-6.2-sol-wm");
WP_GPT_WM_EFFORTS(GPT62AstraWmEfforts, "gpt-6.2-astra-wm");
WP_GPT_WM_EFFORTS(GPT63AstraWmEfforts, "gpt-6.3-astra-wm");
#undef WP_GPT_WM_EFFORTS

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
    static constexpr ModelRef<GPT56SolWmEfforts> GPT_5_6_SOL_WM{
        WP_PROVIDER_CHATGPT, "gpt-5.6-sol-wm", "GPT-5.6 Sol", "min", GPT56SolWmEfforts::ALL
    };
    static constexpr ModelRef<GPT56TerraWmEfforts> GPT_5_6_TERRA_WM{
        WP_PROVIDER_CHATGPT, "gpt-5.6-terra-wm", "GPT-5.6 Terra", "standard", GPT56TerraWmEfforts::ALL
    };
    static constexpr ModelRef<GPT56LunaWmEfforts> GPT_5_6_LUNA_WM{
        WP_PROVIDER_CHATGPT, "gpt-5.6-luna-wm", "GPT-5.6 Luna", "standard", GPT56LunaWmEfforts::ALL
    };
    static constexpr ModelRef<GPT6AstraWmEfforts> GPT_6_ASTRA_WM{
        WP_PROVIDER_CHATGPT, "gpt-6-astra-wm", "GPT-6 Astra", "min", GPT6AstraWmEfforts::ALL
    };
    static constexpr ModelRef<GPT6SolWmEfforts> GPT_6_SOL_WM{
        WP_PROVIDER_CHATGPT, "gpt-6-sol-wm", "GPT-6 Sol", "min", GPT6SolWmEfforts::ALL
    };
    static constexpr ModelRef<GPT6LunaWmEfforts> GPT_6_LUNA_WM{
        WP_PROVIDER_CHATGPT, "gpt-6-luna-wm", "GPT-6 Luna", "standard", GPT6LunaWmEfforts::ALL
    };
    static constexpr ModelRef<GPT61SolWmEfforts> GPT_6_1_SOL_WM{
        WP_PROVIDER_CHATGPT, "gpt-6.1-sol-wm", "GPT-6.1 Sol", "min", GPT61SolWmEfforts::ALL
    };
    static constexpr ModelRef<GPT61TerraWmEfforts> GPT_6_1_TERRA_WM{
        WP_PROVIDER_CHATGPT, "gpt-6.1-terra-wm", "GPT-6.1 Terra", "min", GPT61TerraWmEfforts::ALL
    };
    static constexpr ModelRef<GPT62ThinkingWmEfforts> GPT_6_2_THINKING_WM{
        WP_PROVIDER_CHATGPT, "gpt-6-2-thinking-wm", "GPT-6.2", "standard", GPT62ThinkingWmEfforts::ALL
    };
    static constexpr ModelRef<GPT62SolWmEfforts> GPT_6_2_SOL_WM{
        WP_PROVIDER_CHATGPT, "gpt-6.2-sol-wm", "GPT-6.2 Sol", "min", GPT62SolWmEfforts::ALL
    };
    static constexpr ModelRef<GPT62AstraWmEfforts> GPT_6_2_ASTRA_WM{
        WP_PROVIDER_CHATGPT, "gpt-6.2-astra-wm", "GPT-6.2 Astra", "min", GPT62AstraWmEfforts::ALL
    };
    static constexpr ModelRef<GPT63AstraWmEfforts> GPT_6_3_ASTRA_WM{
        WP_PROVIDER_CHATGPT, "gpt-6.3-astra-wm", "GPT-6.3 Astra", "min", GPT63AstraWmEfforts::ALL
    };

    static constexpr std::array<StaticModelInfo, 21> ALL{{
        GPT_5_6_INSTANT.erase(),
        GPT_5_6_THINKING.erase(),
        GPT_5_6_THINKING_MINI.erase(),
        GPT_6_INSTANT.erase(),
        GPT_6_THINKING.erase(),
        GPT_6_THINKING_MINI.erase(),
        GPT_6_2_AUTO.erase(),
        GPT_6_2_INSTANT.erase(),
        GPT_6_2_THINKING.erase(),
        GPT_5_6_SOL_WM.erase(),
        GPT_5_6_TERRA_WM.erase(),
        GPT_5_6_LUNA_WM.erase(),
        GPT_6_ASTRA_WM.erase(),
        GPT_6_SOL_WM.erase(),
        GPT_6_LUNA_WM.erase(),
        GPT_6_1_SOL_WM.erase(),
        GPT_6_1_TERRA_WM.erase(),
        GPT_6_2_THINKING_WM.erase(),
        GPT_6_2_SOL_WM.erase(),
        GPT_6_2_ASTRA_WM.erase(),
        GPT_6_3_ASTRA_WM.erase(),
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

#ifndef WEBAIPROVIDER_PROVIDERS_CLAUDE_HPP
#define WEBAIPROVIDER_PROVIDERS_CLAUDE_HPP

#include <array>
#include <span>
#include <string_view>
#include <vector>

#include "../webaiprovider.hpp"

namespace wp {

struct Claude {
    static constexpr wp_provider_type_t type = WP_PROVIDER_CLAUDE;
    static constexpr std::string_view name = "claude";
    static constexpr bool supports_branch = false;
    static constexpr bool supports_move_to = true;
    static constexpr bool supports_memory_share = false;
    static constexpr bool supports_deep_research = false;
    static constexpr bool supports_image_generation = false;
    static constexpr bool supports_web_search = true;
    static constexpr bool supports_notebooks = false;
};

struct ClaudeOpus46Efforts {
    static constexpr EffortRef LOW{WP_PROVIDER_CLAUDE, "claude-opus-4-6", "low", "Low", 0};
    static constexpr EffortRef MEDIUM{WP_PROVIDER_CLAUDE, "claude-opus-4-6", "medium", "Medium", 1};
    static constexpr EffortRef HIGH{WP_PROVIDER_CLAUDE, "claude-opus-4-6", "high", "High", 2};
    static constexpr EffortRef MAX{WP_PROVIDER_CLAUDE, "claude-opus-4-6", "max", "Max", 3};
    static constexpr std::array<EffortRef, 4> ALL{{LOW, MEDIUM, HIGH, MAX}};
};

struct ClaudeOpus47Efforts {
    static constexpr EffortRef LOW{WP_PROVIDER_CLAUDE, "claude-opus-4-7", "low", "Low", 0};
    static constexpr EffortRef MEDIUM{WP_PROVIDER_CLAUDE, "claude-opus-4-7", "medium", "Medium", 1};
    static constexpr EffortRef HIGH{WP_PROVIDER_CLAUDE, "claude-opus-4-7", "high", "High", 2};
    static constexpr EffortRef XHIGH{WP_PROVIDER_CLAUDE, "claude-opus-4-7", "xhigh", "Xhigh", 3};
    static constexpr EffortRef MAX{WP_PROVIDER_CLAUDE, "claude-opus-4-7", "max", "Max", 4};
    static constexpr std::array<EffortRef, 5> ALL{{LOW, MEDIUM, HIGH, XHIGH, MAX}};
};

struct ClaudeOpus48Efforts {
    static constexpr EffortRef LOW{WP_PROVIDER_CLAUDE, "claude-opus-4-8", "low", "Low", 0};
    static constexpr EffortRef MEDIUM{WP_PROVIDER_CLAUDE, "claude-opus-4-8", "medium", "Medium", 1};
    static constexpr EffortRef HIGH{WP_PROVIDER_CLAUDE, "claude-opus-4-8", "high", "High", 2};
    static constexpr EffortRef XHIGH{WP_PROVIDER_CLAUDE, "claude-opus-4-8", "xhigh", "Xhigh", 3};
    static constexpr EffortRef MAX{WP_PROVIDER_CLAUDE, "claude-opus-4-8", "max", "Max", 4};
    static constexpr std::array<EffortRef, 5> ALL{{LOW, MEDIUM, HIGH, XHIGH, MAX}};
};

struct ClaudeOpus5Efforts {
    static constexpr EffortRef LOW{WP_PROVIDER_CLAUDE, "claude-opus-5", "low", "Low", 0};
    static constexpr EffortRef MEDIUM{WP_PROVIDER_CLAUDE, "claude-opus-5", "medium", "Medium", 1};
    static constexpr EffortRef HIGH{WP_PROVIDER_CLAUDE, "claude-opus-5", "high", "High", 2};
    static constexpr EffortRef XHIGH{WP_PROVIDER_CLAUDE, "claude-opus-5", "xhigh", "Xhigh", 3};
    static constexpr EffortRef MAX{WP_PROVIDER_CLAUDE, "claude-opus-5", "max", "Max", 4};
    static constexpr std::array<EffortRef, 5> ALL{{LOW, MEDIUM, HIGH, XHIGH, MAX}};
};

struct ClaudeOpus55Efforts {
    static constexpr EffortRef LOW{WP_PROVIDER_CLAUDE, "claude-opus-5-5", "low", "Low", 0};
    static constexpr EffortRef MEDIUM{WP_PROVIDER_CLAUDE, "claude-opus-5-5", "medium", "Medium", 1};
    static constexpr EffortRef HIGH{WP_PROVIDER_CLAUDE, "claude-opus-5-5", "high", "High", 2};
    static constexpr EffortRef XHIGH{WP_PROVIDER_CLAUDE, "claude-opus-5-5", "xhigh", "Xhigh", 3};
    static constexpr EffortRef MAX{WP_PROVIDER_CLAUDE, "claude-opus-5-5", "max", "Max", 4};
    static constexpr std::array<EffortRef, 5> ALL{{LOW, MEDIUM, HIGH, XHIGH, MAX}};
};

struct ClaudeFable52Efforts {
    static constexpr std::string_view DEFAULT_EFFORT_ID = "medium";
    static constexpr EffortRef LOW{WP_PROVIDER_CLAUDE, "claude-fable-5-2", "low", "Low", 0};
    static constexpr EffortRef MEDIUM{WP_PROVIDER_CLAUDE, "claude-fable-5-2", "medium", "Medium", 1};
    static constexpr EffortRef HIGH{WP_PROVIDER_CLAUDE, "claude-fable-5-2", "high", "High", 2};
    static constexpr EffortRef XHIGH{WP_PROVIDER_CLAUDE, "claude-fable-5-2", "xhigh", "Xhigh", 3};
    static constexpr EffortRef MAX{WP_PROVIDER_CLAUDE, "claude-fable-5-2", "max", "Max", 4};
    static constexpr std::array<EffortRef, 5> ALL{{LOW, MEDIUM, HIGH, XHIGH, MAX}};
};

struct ClaudeFable51Efforts {
    static constexpr std::string_view DEFAULT_EFFORT_ID = "medium";
    static constexpr EffortRef LOW{WP_PROVIDER_CLAUDE, "claude-fable-5-1", "low", "Low", 0};
    static constexpr EffortRef MEDIUM{WP_PROVIDER_CLAUDE, "claude-fable-5-1", "medium", "Medium", 1};
    static constexpr EffortRef HIGH{WP_PROVIDER_CLAUDE, "claude-fable-5-1", "high", "High", 2};
    static constexpr EffortRef XHIGH{WP_PROVIDER_CLAUDE, "claude-fable-5-1", "xhigh", "Xhigh", 3};
    static constexpr EffortRef MAX{WP_PROVIDER_CLAUDE, "claude-fable-5-1", "max", "Max", 4};
    static constexpr std::array<EffortRef, 5> ALL{{LOW, MEDIUM, HIGH, XHIGH, MAX}};
};

struct ClaudeFable5Efforts {
    static constexpr std::string_view DEFAULT_EFFORT_ID = "medium";
    static constexpr EffortRef LOW{WP_PROVIDER_CLAUDE, "claude-fable-5", "low", "Low", 0};
    static constexpr EffortRef MEDIUM{WP_PROVIDER_CLAUDE, "claude-fable-5", "medium", "Medium", 1};
    static constexpr EffortRef HIGH{WP_PROVIDER_CLAUDE, "claude-fable-5", "high", "High", 2};
    static constexpr EffortRef XHIGH{WP_PROVIDER_CLAUDE, "claude-fable-5", "xhigh", "Xhigh", 3};
    static constexpr EffortRef MAX{WP_PROVIDER_CLAUDE, "claude-fable-5", "max", "Max", 4};
    static constexpr std::array<EffortRef, 5> ALL{{LOW, MEDIUM, HIGH, XHIGH, MAX}};
};

struct ClaudeSonnet56Efforts {
    static constexpr std::string_view DEFAULT_EFFORT_ID = "medium";
    static constexpr EffortRef LOW{WP_PROVIDER_CLAUDE, "claude-sonnet-5-6", "low", "Low", 0};
    static constexpr EffortRef MEDIUM{WP_PROVIDER_CLAUDE, "claude-sonnet-5-6", "medium", "Medium", 1};
    static constexpr EffortRef HIGH{WP_PROVIDER_CLAUDE, "claude-sonnet-5-6", "high", "High", 2};
    static constexpr EffortRef XHIGH{WP_PROVIDER_CLAUDE, "claude-sonnet-5-6", "xhigh", "Xhigh", 3};
    static constexpr EffortRef MAX{WP_PROVIDER_CLAUDE, "claude-sonnet-5-6", "max", "Max", 4};
    static constexpr std::array<EffortRef, 5> ALL{{LOW, MEDIUM, HIGH, XHIGH, MAX}};
};

struct ClaudeSonnet55Efforts {
    static constexpr std::string_view DEFAULT_EFFORT_ID = "medium";
    static constexpr EffortRef LOW{WP_PROVIDER_CLAUDE, "claude-sonnet-5-5", "low", "Low", 0};
    static constexpr EffortRef MEDIUM{WP_PROVIDER_CLAUDE, "claude-sonnet-5-5", "medium", "Medium", 1};
    static constexpr EffortRef HIGH{WP_PROVIDER_CLAUDE, "claude-sonnet-5-5", "high", "High", 2};
    static constexpr EffortRef XHIGH{WP_PROVIDER_CLAUDE, "claude-sonnet-5-5", "xhigh", "Xhigh", 3};
    static constexpr EffortRef MAX{WP_PROVIDER_CLAUDE, "claude-sonnet-5-5", "max", "Max", 4};
    static constexpr std::array<EffortRef, 5> ALL{{LOW, MEDIUM, HIGH, XHIGH, MAX}};
};

struct ClaudeHaiku55Efforts {
    static constexpr std::string_view DEFAULT_EFFORT_ID = "medium";
    static constexpr EffortRef LOW{WP_PROVIDER_CLAUDE, "claude-haiku-5-5", "low", "Low", 0};
    static constexpr EffortRef MEDIUM{WP_PROVIDER_CLAUDE, "claude-haiku-5-5", "medium", "Medium", 1};
    static constexpr EffortRef HIGH{WP_PROVIDER_CLAUDE, "claude-haiku-5-5", "high", "High", 2};
    static constexpr EffortRef XHIGH{WP_PROVIDER_CLAUDE, "claude-haiku-5-5", "xhigh", "Xhigh", 3};
    static constexpr EffortRef MAX{WP_PROVIDER_CLAUDE, "claude-haiku-5-5", "max", "Max", 4};
    static constexpr std::array<EffortRef, 5> ALL{{LOW, MEDIUM, HIGH, XHIGH, MAX}};
};

struct ClaudeSonnet5Efforts {
    static constexpr std::string_view DEFAULT_EFFORT_ID = "medium:auto";
    static constexpr EffortRef LOW_AUTO{WP_PROVIDER_CLAUDE, "claude-sonnet-5", "low:auto", "Low Auto", 0};
    static constexpr EffortRef LOW_OFF{WP_PROVIDER_CLAUDE, "claude-sonnet-5", "low:off", "Low Off", 1};
    static constexpr EffortRef MEDIUM_AUTO{WP_PROVIDER_CLAUDE, "claude-sonnet-5", "medium:auto", "Medium Auto", 2};
    static constexpr EffortRef MEDIUM_OFF{WP_PROVIDER_CLAUDE, "claude-sonnet-5", "medium:off", "Medium Off", 3};
    static constexpr EffortRef HIGH_AUTO{WP_PROVIDER_CLAUDE, "claude-sonnet-5", "high:auto", "High Auto", 4};
    static constexpr EffortRef HIGH_OFF{WP_PROVIDER_CLAUDE, "claude-sonnet-5", "high:off", "High Off", 5};
    static constexpr EffortRef XHIGH_AUTO{WP_PROVIDER_CLAUDE, "claude-sonnet-5", "xhigh:auto", "Extra High Auto", 6};
    static constexpr EffortRef XHIGH_OFF{WP_PROVIDER_CLAUDE, "claude-sonnet-5", "xhigh:off", "Extra High Off", 7};
    static constexpr EffortRef MAX_AUTO{WP_PROVIDER_CLAUDE, "claude-sonnet-5", "max:auto", "Max Auto", 8};
    static constexpr EffortRef MAX_OFF{WP_PROVIDER_CLAUDE, "claude-sonnet-5", "max:off", "Max Off", 9};
    static constexpr std::array<EffortRef, 10> ALL{{
        LOW_AUTO, LOW_OFF, MEDIUM_AUTO, MEDIUM_OFF, HIGH_AUTO,
        HIGH_OFF, XHIGH_AUTO, XHIGH_OFF, MAX_AUTO, MAX_OFF
    }};
};

struct ClaudeSonnet46Efforts {
    static constexpr std::string_view DEFAULT_EFFORT_ID = "medium:auto";
    static constexpr EffortRef LOW_AUTO{WP_PROVIDER_CLAUDE, "claude-sonnet-4-6", "low:auto", "Low Auto", 0};
    static constexpr EffortRef LOW_OFF{WP_PROVIDER_CLAUDE, "claude-sonnet-4-6", "low:off", "Low Off", 1};
    static constexpr EffortRef MEDIUM_AUTO{WP_PROVIDER_CLAUDE, "claude-sonnet-4-6", "medium:auto", "Medium Auto", 2};
    static constexpr EffortRef MEDIUM_OFF{WP_PROVIDER_CLAUDE, "claude-sonnet-4-6", "medium:off", "Medium Off", 3};
    static constexpr EffortRef HIGH_AUTO{WP_PROVIDER_CLAUDE, "claude-sonnet-4-6", "high:auto", "High Auto", 4};
    static constexpr EffortRef HIGH_OFF{WP_PROVIDER_CLAUDE, "claude-sonnet-4-6", "high:off", "High Off", 5};
    static constexpr EffortRef MAX_AUTO{WP_PROVIDER_CLAUDE, "claude-sonnet-4-6", "max:auto", "Max Auto", 6};
    static constexpr EffortRef MAX_OFF{WP_PROVIDER_CLAUDE, "claude-sonnet-4-6", "max:off", "Max Off", 7};
    static constexpr std::array<EffortRef, 8> ALL{{
        LOW_AUTO, LOW_OFF, MEDIUM_AUTO, MEDIUM_OFF, HIGH_AUTO, HIGH_OFF, MAX_AUTO, MAX_OFF
    }};
};

struct ClaudeOpus45Efforts {
    static constexpr std::string_view DEFAULT_EFFORT_ID = "high:extended";
    static constexpr EffortRef LOW_EXTENDED{WP_PROVIDER_CLAUDE, "claude-opus-4-5-20251101", "low:extended", "Low Extended", 0};
    static constexpr EffortRef LOW_OFF{WP_PROVIDER_CLAUDE, "claude-opus-4-5-20251101", "low:off", "Low Off", 1};
    static constexpr EffortRef MEDIUM_EXTENDED{WP_PROVIDER_CLAUDE, "claude-opus-4-5-20251101", "medium:extended", "Medium Extended", 2};
    static constexpr EffortRef MEDIUM_OFF{WP_PROVIDER_CLAUDE, "claude-opus-4-5-20251101", "medium:off", "Medium Off", 3};
    static constexpr EffortRef HIGH_EXTENDED{WP_PROVIDER_CLAUDE, "claude-opus-4-5-20251101", "high:extended", "High Extended", 4};
    static constexpr EffortRef HIGH_OFF{WP_PROVIDER_CLAUDE, "claude-opus-4-5-20251101", "high:off", "High Off", 5};
    static constexpr std::array<EffortRef, 6> ALL{{
        LOW_EXTENDED, LOW_OFF, MEDIUM_EXTENDED, MEDIUM_OFF, HIGH_EXTENDED, HIGH_OFF
    }};
};

struct ClaudeOpus41Efforts {
    static constexpr EffortRef EXTENDED{WP_PROVIDER_CLAUDE, "claude-opus-4-1-20250805-claude-ai", "extended", "Extended", 0};
    static constexpr EffortRef OFF{WP_PROVIDER_CLAUDE, "claude-opus-4-1-20250805-claude-ai", "off", "Off", 1};
    static constexpr std::array<EffortRef, 2> ALL{{EXTENDED, OFF}};
};

struct ClaudeModels {
    static constexpr wp_provider_type_t provider = WP_PROVIDER_CLAUDE;

    static constexpr ModelRef<ClaudeFable52Efforts> FABLE_5_2{
        WP_PROVIDER_CLAUDE, "claude-fable-5-2", "Claude Fable 5.2",
        ClaudeFable52Efforts::DEFAULT_EFFORT_ID, ClaudeFable52Efforts::ALL
    };
    static constexpr ModelRef<ClaudeOpus55Efforts> OPUS_5_5{
        WP_PROVIDER_CLAUDE, "claude-opus-5-5", "Claude Opus 5.5", {}, ClaudeOpus55Efforts::ALL
    };
    static constexpr ModelRef<ClaudeSonnet56Efforts> SONNET_5_6{
        WP_PROVIDER_CLAUDE, "claude-sonnet-5-6", "Claude Sonnet 5.6",
        ClaudeSonnet56Efforts::DEFAULT_EFFORT_ID, ClaudeSonnet56Efforts::ALL
    };
    static constexpr ModelRef<ClaudeSonnet55Efforts> SONNET_5_5{
        WP_PROVIDER_CLAUDE, "claude-sonnet-5-5", "Claude Sonnet 5.5",
        ClaudeSonnet55Efforts::DEFAULT_EFFORT_ID, ClaudeSonnet55Efforts::ALL
    };
    static constexpr ModelRef<ClaudeHaiku55Efforts> HAIKU_5_5{
        WP_PROVIDER_CLAUDE, "claude-haiku-5-5", "Claude Haiku 5.5",
        ClaudeHaiku55Efforts::DEFAULT_EFFORT_ID, ClaudeHaiku55Efforts::ALL
    };
    static constexpr ModelRef<ClaudeFable51Efforts> FABLE_5_1{
        WP_PROVIDER_CLAUDE, "claude-fable-5-1", "Claude Fable 5.1",
        ClaudeFable51Efforts::DEFAULT_EFFORT_ID, ClaudeFable51Efforts::ALL
    };
    static constexpr ModelRef<ClaudeFable5Efforts> FABLE_5{
        WP_PROVIDER_CLAUDE, "claude-fable-5", "Claude Fable 5",
        ClaudeFable5Efforts::DEFAULT_EFFORT_ID, ClaudeFable5Efforts::ALL
    };
    static constexpr ModelRef<ClaudeOpus5Efforts> OPUS_5{
        WP_PROVIDER_CLAUDE, "claude-opus-5", "Claude Opus 5", {}, ClaudeOpus5Efforts::ALL
    };
    static constexpr ModelRef<ClaudeOpus48Efforts> OPUS_4_8{
        WP_PROVIDER_CLAUDE, "claude-opus-4-8", "Claude Opus 4.8", {}, ClaudeOpus48Efforts::ALL
    };
    static constexpr ModelRef<ClaudeOpus47Efforts> OPUS_4_7{
        WP_PROVIDER_CLAUDE, "claude-opus-4-7", "Claude Opus 4.7", {}, ClaudeOpus47Efforts::ALL
    };
    static constexpr ModelRef<ClaudeOpus46Efforts> OPUS_4_6{
        WP_PROVIDER_CLAUDE, "claude-opus-4-6", "Claude Opus 4.6", {}, ClaudeOpus46Efforts::ALL
    };
    static constexpr ModelRef<ClaudeOpus45Efforts> OPUS_4_5{
        WP_PROVIDER_CLAUDE, "claude-opus-4-5-20251101", "Claude Opus 4.5",
        ClaudeOpus45Efforts::DEFAULT_EFFORT_ID, ClaudeOpus45Efforts::ALL
    };
    static constexpr ModelRef<ClaudeOpus41Efforts> OPUS_4_1{
        WP_PROVIDER_CLAUDE, "claude-opus-4-1-20250805-claude-ai", "Claude Opus 4.1",
        {}, ClaudeOpus41Efforts::ALL
    };
    static constexpr ModelRef<> OPUS_3{
        WP_PROVIDER_CLAUDE, "claude-3-opus-20240229", "Claude Opus 3", {}, {}
    };
    static constexpr ModelRef<ClaudeSonnet5Efforts> SONNET_5{
        WP_PROVIDER_CLAUDE, "claude-sonnet-5", "Claude Sonnet 5",
        ClaudeSonnet5Efforts::DEFAULT_EFFORT_ID, ClaudeSonnet5Efforts::ALL
    };
    static constexpr ModelRef<ClaudeSonnet46Efforts> SONNET_4_6{
        WP_PROVIDER_CLAUDE, "claude-sonnet-4-6", "Claude Sonnet 4.6",
        ClaudeSonnet46Efforts::DEFAULT_EFFORT_ID, ClaudeSonnet46Efforts::ALL
    };

    static constexpr std::array<StaticModelInfo, 16> ALL{{
        FABLE_5_2.erase(),
        OPUS_5_5.erase(),
        SONNET_5_6.erase(),
        SONNET_5_5.erase(),
        HAIKU_5_5.erase(),
        FABLE_5_1.erase(),
        FABLE_5.erase(),
        OPUS_5.erase(),
        OPUS_4_8.erase(),
        OPUS_4_7.erase(),
        OPUS_4_6.erase(),
        OPUS_4_5.erase(),
        OPUS_4_1.erase(),
        OPUS_3.erase(),
        SONNET_5.erase(),
        SONNET_4_6.erase(),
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

using ClaudeChat = Chat<Claude>;
using ClaudeProject = Project<Claude>;
using ClaudeChatsCollection = ChatsCollection<Claude>;
using ClaudeProjectsCollection = ProjectsCollection<Claude>;
using ClaudeAudio = Audio;
using ClaudeWebAIProvider = WebAIProvider<Claude>;

}  // namespace wp

#endif /* WEBAIPROVIDER_PROVIDERS_CLAUDE_HPP */

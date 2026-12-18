#ifndef WEBAIPROVIDER_PROVIDERS_GEMINI_HPP
#define WEBAIPROVIDER_PROVIDERS_GEMINI_HPP

#include <array>
#include <span>
#include <string_view>
#include <vector>

#include "../webaiprovider.hpp"

namespace wp {

struct Gemini {
    static constexpr wp_provider_type_t type = WP_PROVIDER_GEMINI;
    static constexpr std::string_view name = "gemini";
    static constexpr bool supports_branch = true;
    static constexpr bool supports_move_to = false;
    static constexpr bool supports_memory_share = false;
    static constexpr bool supports_deep_research = true;
    static constexpr bool supports_image_generation = true;
    static constexpr bool supports_web_search = true;
    static constexpr bool supports_notebooks = true;
};

struct GeminiHydrogenEfforts {
    static constexpr EffortRef STANDARD{WP_PROVIDER_GEMINI, "gemini-hydrogen", "standard", "Standard", 0};
    static constexpr EffortRef MEDIUM{WP_PROVIDER_GEMINI, "gemini-hydrogen", "medium", "Medium", 1};
    static constexpr EffortRef EXTENDED{WP_PROVIDER_GEMINI, "gemini-hydrogen", "extended", "Extended", 2};
    static constexpr std::array<EffortRef, 3> ALL{{STANDARD, MEDIUM, EXTENDED}};
};

struct GeminiNeonEfforts {
    static constexpr EffortRef STANDARD{WP_PROVIDER_GEMINI, "gemini-neon", "standard", "Standard", 0};
    static constexpr EffortRef MEDIUM{WP_PROVIDER_GEMINI, "gemini-neon", "medium", "Medium", 1};
    static constexpr EffortRef EXTENDED{WP_PROVIDER_GEMINI, "gemini-neon", "extended", "Extended", 2};
    static constexpr std::array<EffortRef, 3> ALL{{STANDARD, MEDIUM, EXTENDED}};
};

struct GeminiCarbonEfforts {
    static constexpr EffortRef STANDARD{WP_PROVIDER_GEMINI, "gemini-carbon", "standard", "Standard", 0};
    static constexpr EffortRef MEDIUM{WP_PROVIDER_GEMINI, "gemini-carbon", "medium", "Medium", 1};
    static constexpr EffortRef EXTENDED{WP_PROVIDER_GEMINI, "gemini-carbon", "extended", "Extended", 2};
    static constexpr std::array<EffortRef, 3> ALL{{STANDARD, MEDIUM, EXTENDED}};
};

struct GeminiModels {
    static constexpr wp_provider_type_t provider = WP_PROVIDER_GEMINI;

    static constexpr ModelRef<GeminiHydrogenEfforts> HYDROGEN{
        WP_PROVIDER_GEMINI, "gemini-hydrogen", "Gemini 4 Hydrogen", {}, GeminiHydrogenEfforts::ALL
    };
    static constexpr ModelRef<GeminiNeonEfforts> NEON{
        WP_PROVIDER_GEMINI, "gemini-neon", "Gemini 4 Neon", {}, GeminiNeonEfforts::ALL
    };
    static constexpr ModelRef<GeminiCarbonEfforts> CARBON{
        WP_PROVIDER_GEMINI, "gemini-carbon", "Gemini 4 Carbon", {}, GeminiCarbonEfforts::ALL
    };

    static constexpr std::array<StaticModelInfo, 3> ALL{{
        HYDROGEN.erase(),
        NEON.erase(),
        CARBON.erase(),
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

using GeminiChat = Chat<Gemini>;
using GeminiProject = Project<Gemini>;
using GeminiChatsCollection = ChatsCollection<Gemini>;
using GeminiProjectsCollection = ProjectsCollection<Gemini>;
using GeminiAudio = Audio;
using GeminiWebAIProvider = WebAIProvider<Gemini>;

}  // namespace wp

#endif /* WEBAIPROVIDER_PROVIDERS_GEMINI_HPP */

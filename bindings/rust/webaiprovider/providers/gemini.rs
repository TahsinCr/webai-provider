//! Static typed Gemini model and effort catalog.

use crate::providers::{EffortRef, ModelRef};
use crate::ProviderType;

macro_rules! gemini_efforts {
    ($name:ident, $model_id:literal) => {
        pub const $name: &[EffortRef] = &[
            EffortRef {
                provider: ProviderType::Gemini,
                model_id: $model_id,
                id: "standard",
                name: "Standard",
                rank: 0,
            },
            EffortRef {
                provider: ProviderType::Gemini,
                model_id: $model_id,
                id: "medium",
                name: "Medium",
                rank: 1,
            },
            EffortRef {
                provider: ProviderType::Gemini,
                model_id: $model_id,
                id: "extended",
                name: "Extended",
                rank: 2,
            },
        ];
    };
}

gemini_efforts!(GEMINI_HYDROGEN_EFFORTS, "gemini-hydrogen");
gemini_efforts!(GEMINI_NEON_EFFORTS, "gemini-neon");
gemini_efforts!(GEMINI_CARBON_EFFORTS, "gemini-carbon");

pub struct GeminiModels;

impl GeminiModels {
    pub const HYDROGEN: ModelRef = ModelRef {
        provider: ProviderType::Gemini,
        id: "gemini-hydrogen",
        name: "Gemini 4 Hydrogen",
        rank: 0,
        efforts: GEMINI_HYDROGEN_EFFORTS,
        default_effort_id: None,
    };
    pub const NEON: ModelRef = ModelRef {
        provider: ProviderType::Gemini,
        id: "gemini-neon",
        name: "Gemini 4 Neon",
        rank: 1,
        efforts: GEMINI_NEON_EFFORTS,
        default_effort_id: None,
    };
    pub const CARBON: ModelRef = ModelRef {
        provider: ProviderType::Gemini,
        id: "gemini-carbon",
        name: "Gemini 4 Carbon",
        rank: 2,
        efforts: GEMINI_CARBON_EFFORTS,
        default_effort_id: None,
    };

    pub const ALL: &'static [ModelRef] = &[Self::HYDROGEN, Self::NEON, Self::CARBON];

    pub fn all() -> &'static [ModelRef] {
        Self::ALL
    }

    pub fn find(id: &str) -> Option<ModelRef> {
        Self::ALL.iter().copied().find(|m| m.id == id)
    }
}

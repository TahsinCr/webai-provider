//! Static typed Grok model catalog.

use crate::providers::ModelRef;
use crate::ProviderType;

pub struct GrokModels;

impl GrokModels {
    pub const AUTO: ModelRef = ModelRef {
        provider: ProviderType::Grok,
        id: "auto",
        name: "Grok Auto",
        rank: 0,
        efforts: &[],
        default_effort_id: None,
    };
    pub const GROK_3: ModelRef = ModelRef {
        provider: ProviderType::Grok,
        id: "fast",
        name: "Grok 3",
        rank: 1,
        efforts: &[],
        default_effort_id: None,
    };
    pub const GROK_4_7_EXPERT: ModelRef = ModelRef {
        provider: ProviderType::Grok,
        id: "expert",
        name: "Grok 4.7 Expert",
        rank: 2,
        efforts: &[],
        default_effort_id: None,
    };
    pub const GROK_4_7_HEAVY: ModelRef = ModelRef {
        provider: ProviderType::Grok,
        id: "heavy",
        name: "Grok 4.7 Heavy",
        rank: 3,
        efforts: &[],
        default_effort_id: None,
    };

    pub const ALL: &'static [ModelRef] = &[
        Self::AUTO,
        Self::GROK_3,
        Self::GROK_4_7_EXPERT,
        Self::GROK_4_7_HEAVY,
    ];

    pub fn all() -> &'static [ModelRef] {
        Self::ALL
    }

    pub fn find(id: &str) -> Option<ModelRef> {
        Self::ALL.iter().copied().find(|m| m.id == id)
    }
}

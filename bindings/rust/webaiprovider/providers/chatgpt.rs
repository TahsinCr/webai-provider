//! Static typed ChatGPT model and effort catalog.

use crate::providers::{EffortRef, ModelRef};
use crate::ProviderType;

pub const GPT_5_6_THINKING_EFFORTS: &[EffortRef] = &[
    EffortRef {
        provider: ProviderType::ChatGPT,
        model_id: "gpt-5-6-thinking",
        id: "standard",
        name: "Medium",
        rank: 0,
    },
    EffortRef {
        provider: ProviderType::ChatGPT,
        model_id: "gpt-5-6-thinking",
        id: "extended",
        name: "High",
        rank: 1,
    },
];

pub const GPT_6_THINKING_EFFORTS: &[EffortRef] = &[
    EffortRef {
        provider: ProviderType::ChatGPT,
        model_id: "gpt-6-thinking",
        id: "standard",
        name: "Medium",
        rank: 0,
    },
    EffortRef {
        provider: ProviderType::ChatGPT,
        model_id: "gpt-6-thinking",
        id: "extended",
        name: "High",
        rank: 1,
    },
];

pub const GPT_6_2_THINKING_EFFORTS: &[EffortRef] = &[
    EffortRef {
        provider: ProviderType::ChatGPT,
        model_id: "gpt-6-2-thinking",
        id: "standard",
        name: "Medium",
        rank: 0,
    },
    EffortRef {
        provider: ProviderType::ChatGPT,
        model_id: "gpt-6-2-thinking",
        id: "extended",
        name: "High",
        rank: 1,
    },
];

pub struct ChatGPTModels;

impl ChatGPTModels {
    pub const GPT_5_6_INSTANT: ModelRef = ModelRef {
        provider: ProviderType::ChatGPT,
        id: "gpt-5-6-instant",
        name: "GPT-5.6 Instant",
        rank: 0,
        efforts: &[],
        default_effort_id: None,
    };
    pub const GPT_5_6_THINKING: ModelRef = ModelRef {
        provider: ProviderType::ChatGPT,
        id: "gpt-5-6-thinking",
        name: "GPT-5.6 Thinking",
        rank: 1,
        efforts: GPT_5_6_THINKING_EFFORTS,
        default_effort_id: None,
    };
    pub const GPT_5_6_THINKING_MINI: ModelRef = ModelRef {
        provider: ProviderType::ChatGPT,
        id: "gpt-5-6-t-mini",
        name: "GPT-5.6 Thinking Mini",
        rank: 2,
        efforts: &[],
        default_effort_id: None,
    };
    pub const GPT_6_INSTANT: ModelRef = ModelRef {
        provider: ProviderType::ChatGPT,
        id: "gpt-6-instant",
        name: "GPT-6 Instant",
        rank: 3,
        efforts: &[],
        default_effort_id: None,
    };
    pub const GPT_6_THINKING: ModelRef = ModelRef {
        provider: ProviderType::ChatGPT,
        id: "gpt-6-thinking",
        name: "GPT-6 Thinking",
        rank: 4,
        efforts: GPT_6_THINKING_EFFORTS,
        default_effort_id: None,
    };
    pub const GPT_6_THINKING_MINI: ModelRef = ModelRef {
        provider: ProviderType::ChatGPT,
        id: "gpt-6-t-mini",
        name: "GPT-6 Thinking Mini",
        rank: 5,
        efforts: &[],
        default_effort_id: None,
    };
    pub const GPT_6_2_AUTO: ModelRef = ModelRef {
        provider: ProviderType::ChatGPT,
        id: "gpt-6-2",
        name: "GPT-6.2 Auto",
        rank: 6,
        efforts: &[],
        default_effort_id: None,
    };
    pub const GPT_6_2_INSTANT: ModelRef = ModelRef {
        provider: ProviderType::ChatGPT,
        id: "gpt-6-2-instant",
        name: "GPT-6.2 Instant",
        rank: 7,
        efforts: &[],
        default_effort_id: None,
    };
    pub const GPT_6_2_THINKING: ModelRef = ModelRef {
        provider: ProviderType::ChatGPT,
        id: "gpt-6-2-thinking",
        name: "GPT-6.2 Thinking",
        rank: 8,
        efforts: GPT_6_2_THINKING_EFFORTS,
        default_effort_id: None,
    };

    pub const ALL: &'static [ModelRef] = &[
        Self::GPT_5_6_INSTANT,
        Self::GPT_5_6_THINKING,
        Self::GPT_5_6_THINKING_MINI,
        Self::GPT_6_INSTANT,
        Self::GPT_6_THINKING,
        Self::GPT_6_THINKING_MINI,
        Self::GPT_6_2_AUTO,
        Self::GPT_6_2_INSTANT,
        Self::GPT_6_2_THINKING,
    ];

    pub fn all() -> &'static [ModelRef] {
        Self::ALL
    }

    pub fn find(id: &str) -> Option<ModelRef> {
        Self::ALL.iter().copied().find(|m| m.id == id)
    }
}

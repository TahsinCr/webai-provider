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

macro_rules! chatgpt_wm_efforts {
    ($name:ident, $model_id:literal) => {
        pub const $name: &[EffortRef] = &[
            EffortRef {
                provider: ProviderType::ChatGPT,
                model_id: $model_id,
                id: "min",
                name: "Min",
                rank: 0,
            },
            EffortRef {
                provider: ProviderType::ChatGPT,
                model_id: $model_id,
                id: "standard",
                name: "Standard",
                rank: 1,
            },
            EffortRef {
                provider: ProviderType::ChatGPT,
                model_id: $model_id,
                id: "extended",
                name: "Extended",
                rank: 2,
            },
            EffortRef {
                provider: ProviderType::ChatGPT,
                model_id: $model_id,
                id: "xhigh",
                name: "Extra High",
                rank: 3,
            },
            EffortRef {
                provider: ProviderType::ChatGPT,
                model_id: $model_id,
                id: "max",
                name: "Max",
                rank: 4,
            },
        ];
    };
}

chatgpt_wm_efforts!(GPT_5_6_SOL_WM_EFFORTS, "gpt-5.6-sol-wm");
chatgpt_wm_efforts!(GPT_5_6_TERRA_WM_EFFORTS, "gpt-5.6-terra-wm");
chatgpt_wm_efforts!(GPT_5_6_LUNA_WM_EFFORTS, "gpt-5.6-luna-wm");
chatgpt_wm_efforts!(GPT_6_ASTRA_WM_EFFORTS, "gpt-6-astra-wm");
chatgpt_wm_efforts!(GPT_6_SOL_WM_EFFORTS, "gpt-6-sol-wm");
chatgpt_wm_efforts!(GPT_6_LUNA_WM_EFFORTS, "gpt-6-luna-wm");
chatgpt_wm_efforts!(GPT_6_1_SOL_WM_EFFORTS, "gpt-6.1-sol-wm");
chatgpt_wm_efforts!(GPT_6_1_TERRA_WM_EFFORTS, "gpt-6.1-terra-wm");
chatgpt_wm_efforts!(GPT_6_2_THINKING_WM_EFFORTS, "gpt-6-2-thinking-wm");
chatgpt_wm_efforts!(GPT_6_2_SOL_WM_EFFORTS, "gpt-6.2-sol-wm");
chatgpt_wm_efforts!(GPT_6_2_ASTRA_WM_EFFORTS, "gpt-6.2-astra-wm");
chatgpt_wm_efforts!(GPT_6_3_ASTRA_WM_EFFORTS, "gpt-6.3-astra-wm");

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
    pub const GPT_5_6_SOL_WM: ModelRef = ModelRef {
        provider: ProviderType::ChatGPT,
        id: "gpt-5.6-sol-wm",
        name: "GPT-5.6 Sol",
        rank: 9,
        efforts: GPT_5_6_SOL_WM_EFFORTS,
        default_effort_id: Some("min"),
    };
    pub const GPT_5_6_TERRA_WM: ModelRef = ModelRef {
        provider: ProviderType::ChatGPT,
        id: "gpt-5.6-terra-wm",
        name: "GPT-5.6 Terra",
        rank: 10,
        efforts: GPT_5_6_TERRA_WM_EFFORTS,
        default_effort_id: Some("standard"),
    };
    pub const GPT_5_6_LUNA_WM: ModelRef = ModelRef {
        provider: ProviderType::ChatGPT,
        id: "gpt-5.6-luna-wm",
        name: "GPT-5.6 Luna",
        rank: 11,
        efforts: GPT_5_6_LUNA_WM_EFFORTS,
        default_effort_id: Some("standard"),
    };
    pub const GPT_6_ASTRA_WM: ModelRef = ModelRef {
        provider: ProviderType::ChatGPT,
        id: "gpt-6-astra-wm",
        name: "GPT-6 Astra",
        rank: 12,
        efforts: GPT_6_ASTRA_WM_EFFORTS,
        default_effort_id: Some("min"),
    };
    pub const GPT_6_SOL_WM: ModelRef = ModelRef {
        provider: ProviderType::ChatGPT,
        id: "gpt-6-sol-wm",
        name: "GPT-6 Sol",
        rank: 13,
        efforts: GPT_6_SOL_WM_EFFORTS,
        default_effort_id: Some("min"),
    };
    pub const GPT_6_LUNA_WM: ModelRef = ModelRef {
        provider: ProviderType::ChatGPT,
        id: "gpt-6-luna-wm",
        name: "GPT-6 Luna",
        rank: 14,
        efforts: GPT_6_LUNA_WM_EFFORTS,
        default_effort_id: Some("standard"),
    };
    pub const GPT_6_1_SOL_WM: ModelRef = ModelRef {
        provider: ProviderType::ChatGPT,
        id: "gpt-6.1-sol-wm",
        name: "GPT-6.1 Sol",
        rank: 15,
        efforts: GPT_6_1_SOL_WM_EFFORTS,
        default_effort_id: Some("min"),
    };
    pub const GPT_6_1_TERRA_WM: ModelRef = ModelRef {
        provider: ProviderType::ChatGPT,
        id: "gpt-6.1-terra-wm",
        name: "GPT-6.1 Terra",
        rank: 16,
        efforts: GPT_6_1_TERRA_WM_EFFORTS,
        default_effort_id: Some("min"),
    };
    pub const GPT_6_2_THINKING_WM: ModelRef = ModelRef {
        provider: ProviderType::ChatGPT,
        id: "gpt-6-2-thinking-wm",
        name: "GPT-6.2",
        rank: 17,
        efforts: GPT_6_2_THINKING_WM_EFFORTS,
        default_effort_id: Some("standard"),
    };
    pub const GPT_6_2_SOL_WM: ModelRef = ModelRef {
        provider: ProviderType::ChatGPT,
        id: "gpt-6.2-sol-wm",
        name: "GPT-6.2 Sol",
        rank: 18,
        efforts: GPT_6_2_SOL_WM_EFFORTS,
        default_effort_id: Some("min"),
    };
    pub const GPT_6_2_ASTRA_WM: ModelRef = ModelRef {
        provider: ProviderType::ChatGPT,
        id: "gpt-6.2-astra-wm",
        name: "GPT-6.2 Astra",
        rank: 19,
        efforts: GPT_6_2_ASTRA_WM_EFFORTS,
        default_effort_id: Some("min"),
    };
    pub const GPT_6_3_ASTRA_WM: ModelRef = ModelRef {
        provider: ProviderType::ChatGPT,
        id: "gpt-6.3-astra-wm",
        name: "GPT-6.3 Astra",
        rank: 20,
        efforts: GPT_6_3_ASTRA_WM_EFFORTS,
        default_effort_id: Some("min"),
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
        Self::GPT_5_6_SOL_WM,
        Self::GPT_5_6_TERRA_WM,
        Self::GPT_5_6_LUNA_WM,
        Self::GPT_6_ASTRA_WM,
        Self::GPT_6_SOL_WM,
        Self::GPT_6_LUNA_WM,
        Self::GPT_6_1_SOL_WM,
        Self::GPT_6_1_TERRA_WM,
        Self::GPT_6_2_THINKING_WM,
        Self::GPT_6_2_SOL_WM,
        Self::GPT_6_2_ASTRA_WM,
        Self::GPT_6_3_ASTRA_WM,
    ];

    pub fn all() -> &'static [ModelRef] {
        Self::ALL
    }

    pub fn find(id: &str) -> Option<ModelRef> {
        Self::ALL.iter().copied().find(|m| m.id == id)
    }
}

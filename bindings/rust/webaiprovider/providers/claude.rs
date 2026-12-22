//! Static typed Claude model and effort catalog.

use crate::providers::{EffortRef, ModelRef};
use crate::ProviderType;

macro_rules! claude_5_efforts {
    ($name:ident, $model_id:literal) => {
        pub const $name: &[EffortRef] = &[
            EffortRef {
                provider: ProviderType::Claude,
                model_id: $model_id,
                id: "low",
                name: "Low",
                rank: 0,
            },
            EffortRef {
                provider: ProviderType::Claude,
                model_id: $model_id,
                id: "medium",
                name: "Medium",
                rank: 1,
            },
            EffortRef {
                provider: ProviderType::Claude,
                model_id: $model_id,
                id: "high",
                name: "High",
                rank: 2,
            },
            EffortRef {
                provider: ProviderType::Claude,
                model_id: $model_id,
                id: "xhigh",
                name: "Xhigh",
                rank: 3,
            },
            EffortRef {
                provider: ProviderType::Claude,
                model_id: $model_id,
                id: "max",
                name: "Max",
                rank: 4,
            },
        ];
    };
}

pub const CLAUDE_OPUS_4_6_EFFORTS: &[EffortRef] = &[
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-opus-4-6",
        id: "low",
        name: "Low",
        rank: 0,
    },
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-opus-4-6",
        id: "medium",
        name: "Medium",
        rank: 1,
    },
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-opus-4-6",
        id: "high",
        name: "High",
        rank: 2,
    },
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-opus-4-6",
        id: "max",
        name: "Max",
        rank: 3,
    },
];

claude_5_efforts!(CLAUDE_OPUS_4_7_EFFORTS, "claude-opus-4-7");
claude_5_efforts!(CLAUDE_OPUS_4_8_EFFORTS, "claude-opus-4-8");
claude_5_efforts!(CLAUDE_OPUS_5_EFFORTS, "claude-opus-5");
claude_5_efforts!(CLAUDE_OPUS_5_5_EFFORTS, "claude-opus-5-5");
claude_5_efforts!(CLAUDE_FABLE_5_2_EFFORTS, "claude-fable-5-2");
claude_5_efforts!(CLAUDE_FABLE_5_1_EFFORTS, "claude-fable-5-1");
claude_5_efforts!(CLAUDE_FABLE_5_EFFORTS, "claude-fable-5");
claude_5_efforts!(CLAUDE_SONNET_5_6_EFFORTS, "claude-sonnet-5-6");
claude_5_efforts!(CLAUDE_SONNET_5_5_EFFORTS, "claude-sonnet-5-5");
claude_5_efforts!(CLAUDE_HAIKU_5_5_EFFORTS, "claude-haiku-5-5");

pub const CLAUDE_OPUS_4_5_EFFORTS: &[EffortRef] = &[
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-opus-4-5-20251101",
        id: "low:extended",
        name: "Low Extended",
        rank: 0,
    },
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-opus-4-5-20251101",
        id: "low:off",
        name: "Low Off",
        rank: 1,
    },
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-opus-4-5-20251101",
        id: "medium:extended",
        name: "Medium Extended",
        rank: 2,
    },
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-opus-4-5-20251101",
        id: "medium:off",
        name: "Medium Off",
        rank: 3,
    },
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-opus-4-5-20251101",
        id: "high:extended",
        name: "High Extended",
        rank: 4,
    },
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-opus-4-5-20251101",
        id: "high:off",
        name: "High Off",
        rank: 5,
    },
];

pub const CLAUDE_OPUS_4_1_EFFORTS: &[EffortRef] = &[
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-opus-4-1-20250805-claude-ai",
        id: "extended",
        name: "Extended",
        rank: 0,
    },
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-opus-4-1-20250805-claude-ai",
        id: "off",
        name: "Off",
        rank: 1,
    },
];

pub const CLAUDE_SONNET_5_EFFORTS: &[EffortRef] = &[
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-sonnet-5",
        id: "low:auto",
        name: "Low Auto",
        rank: 0,
    },
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-sonnet-5",
        id: "low:off",
        name: "Low Off",
        rank: 1,
    },
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-sonnet-5",
        id: "medium:auto",
        name: "Medium Auto",
        rank: 2,
    },
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-sonnet-5",
        id: "medium:off",
        name: "Medium Off",
        rank: 3,
    },
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-sonnet-5",
        id: "high:auto",
        name: "High Auto",
        rank: 4,
    },
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-sonnet-5",
        id: "high:off",
        name: "High Off",
        rank: 5,
    },
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-sonnet-5",
        id: "xhigh:auto",
        name: "Extra High Auto",
        rank: 6,
    },
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-sonnet-5",
        id: "xhigh:off",
        name: "Extra High Off",
        rank: 7,
    },
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-sonnet-5",
        id: "max:auto",
        name: "Max Auto",
        rank: 8,
    },
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-sonnet-5",
        id: "max:off",
        name: "Max Off",
        rank: 9,
    },
];

pub const CLAUDE_SONNET_4_6_EFFORTS: &[EffortRef] = &[
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-sonnet-4-6",
        id: "low:auto",
        name: "Low Auto",
        rank: 0,
    },
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-sonnet-4-6",
        id: "low:off",
        name: "Low Off",
        rank: 1,
    },
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-sonnet-4-6",
        id: "medium:auto",
        name: "Medium Auto",
        rank: 2,
    },
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-sonnet-4-6",
        id: "medium:off",
        name: "Medium Off",
        rank: 3,
    },
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-sonnet-4-6",
        id: "high:auto",
        name: "High Auto",
        rank: 4,
    },
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-sonnet-4-6",
        id: "high:off",
        name: "High Off",
        rank: 5,
    },
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-sonnet-4-6",
        id: "max:auto",
        name: "Max Auto",
        rank: 6,
    },
    EffortRef {
        provider: ProviderType::Claude,
        model_id: "claude-sonnet-4-6",
        id: "max:off",
        name: "Max Off",
        rank: 7,
    },
];

pub struct ClaudeModels;

impl ClaudeModels {
    pub const FABLE_5_2: ModelRef = ModelRef {
        provider: ProviderType::Claude,
        id: "claude-fable-5-2",
        name: "Claude Fable 5.2",
        rank: 0,
        efforts: CLAUDE_FABLE_5_2_EFFORTS,
        default_effort_id: Some("medium"),
    };
    pub const OPUS_5_5: ModelRef = ModelRef {
        provider: ProviderType::Claude,
        id: "claude-opus-5-5",
        name: "Claude Opus 5.5",
        rank: 1,
        efforts: CLAUDE_OPUS_5_5_EFFORTS,
        default_effort_id: None,
    };
    pub const SONNET_5_6: ModelRef = ModelRef {
        provider: ProviderType::Claude,
        id: "claude-sonnet-5-6",
        name: "Claude Sonnet 5.6",
        rank: 2,
        efforts: CLAUDE_SONNET_5_6_EFFORTS,
        default_effort_id: Some("medium"),
    };
    pub const SONNET_5_5: ModelRef = ModelRef {
        provider: ProviderType::Claude,
        id: "claude-sonnet-5-5",
        name: "Claude Sonnet 5.5",
        rank: 3,
        efforts: CLAUDE_SONNET_5_5_EFFORTS,
        default_effort_id: Some("medium"),
    };
    pub const HAIKU_5_5: ModelRef = ModelRef {
        provider: ProviderType::Claude,
        id: "claude-haiku-5-5",
        name: "Claude Haiku 5.5",
        rank: 4,
        efforts: CLAUDE_HAIKU_5_5_EFFORTS,
        default_effort_id: Some("medium"),
    };
    pub const FABLE_5_1: ModelRef = ModelRef {
        provider: ProviderType::Claude,
        id: "claude-fable-5-1",
        name: "Claude Fable 5.1",
        rank: 5,
        efforts: CLAUDE_FABLE_5_1_EFFORTS,
        default_effort_id: Some("medium"),
    };
    pub const FABLE_5: ModelRef = ModelRef {
        provider: ProviderType::Claude,
        id: "claude-fable-5",
        name: "Claude Fable 5",
        rank: 6,
        efforts: CLAUDE_FABLE_5_EFFORTS,
        default_effort_id: Some("medium"),
    };
    pub const OPUS_5: ModelRef = ModelRef {
        provider: ProviderType::Claude,
        id: "claude-opus-5",
        name: "Claude Opus 5",
        rank: 7,
        efforts: CLAUDE_OPUS_5_EFFORTS,
        default_effort_id: None,
    };
    pub const OPUS_4_8: ModelRef = ModelRef {
        provider: ProviderType::Claude,
        id: "claude-opus-4-8",
        name: "Claude Opus 4.8",
        rank: 8,
        efforts: CLAUDE_OPUS_4_8_EFFORTS,
        default_effort_id: None,
    };
    pub const OPUS_4_7: ModelRef = ModelRef {
        provider: ProviderType::Claude,
        id: "claude-opus-4-7",
        name: "Claude Opus 4.7",
        rank: 9,
        efforts: CLAUDE_OPUS_4_7_EFFORTS,
        default_effort_id: None,
    };
    pub const OPUS_4_6: ModelRef = ModelRef {
        provider: ProviderType::Claude,
        id: "claude-opus-4-6",
        name: "Claude Opus 4.6",
        rank: 10,
        efforts: CLAUDE_OPUS_4_6_EFFORTS,
        default_effort_id: None,
    };
    pub const OPUS_4_5: ModelRef = ModelRef {
        provider: ProviderType::Claude,
        id: "claude-opus-4-5-20251101",
        name: "Claude Opus 4.5",
        rank: 11,
        efforts: CLAUDE_OPUS_4_5_EFFORTS,
        default_effort_id: Some("high:extended"),
    };
    pub const OPUS_4_1: ModelRef = ModelRef {
        provider: ProviderType::Claude,
        id: "claude-opus-4-1-20250805-claude-ai",
        name: "Claude Opus 4.1",
        rank: 12,
        efforts: CLAUDE_OPUS_4_1_EFFORTS,
        default_effort_id: None,
    };
    pub const OPUS_3: ModelRef = ModelRef {
        provider: ProviderType::Claude,
        id: "claude-3-opus-20240229",
        name: "Claude Opus 3",
        rank: 13,
        efforts: &[],
        default_effort_id: None,
    };
    pub const SONNET_5: ModelRef = ModelRef {
        provider: ProviderType::Claude,
        id: "claude-sonnet-5",
        name: "Claude Sonnet 5",
        rank: 14,
        efforts: CLAUDE_SONNET_5_EFFORTS,
        default_effort_id: Some("medium:auto"),
    };
    pub const SONNET_4_6: ModelRef = ModelRef {
        provider: ProviderType::Claude,
        id: "claude-sonnet-4-6",
        name: "Claude Sonnet 4.6",
        rank: 15,
        efforts: CLAUDE_SONNET_4_6_EFFORTS,
        default_effort_id: Some("medium:auto"),
    };

    pub const ALL: &'static [ModelRef] = &[
        Self::FABLE_5_2,
        Self::OPUS_5_5,
        Self::SONNET_5_6,
        Self::SONNET_5_5,
        Self::HAIKU_5_5,
        Self::FABLE_5_1,
        Self::FABLE_5,
        Self::OPUS_5,
        Self::OPUS_4_8,
        Self::OPUS_4_7,
        Self::OPUS_4_6,
        Self::OPUS_4_5,
        Self::OPUS_4_1,
        Self::OPUS_3,
        Self::SONNET_5,
        Self::SONNET_4_6,
    ];

    pub fn all() -> &'static [ModelRef] {
        Self::ALL
    }

    pub fn find(id: &str) -> Option<ModelRef> {
        Self::ALL.iter().copied().find(|m| m.id == id)
    }
}

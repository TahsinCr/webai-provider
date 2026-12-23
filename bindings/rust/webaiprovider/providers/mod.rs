//! Sealed provider markers, capability traits, and typed static model selections.

pub mod chatgpt;
pub mod claude;
pub mod gemini;
pub mod grok;

use crate::ProviderType;

mod sealed {
    pub trait Sealed {}
}

/// Subscription-neutral policy tiers matching Python's `Models` enum.
#[derive(Debug, Copy, Clone, PartialEq, Eq, Hash)]
pub enum Models {
    Auto,
    Low,
    Medium,
    High,
}

/// Strongly-typed static reasoning effort reference.
#[derive(Debug, Copy, Clone, PartialEq, Eq, Hash)]
pub struct EffortRef {
    pub provider: ProviderType,
    pub model_id: &'static str,
    pub id: &'static str,
    pub name: &'static str,
    pub rank: u8,
}

/// Strongly-typed static model reference with optional reasoning efforts.
#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub struct ModelRef {
    pub provider: ProviderType,
    pub id: &'static str,
    pub name: &'static str,
    pub rank: u8,
    pub efforts: &'static [EffortRef],
    pub default_effort_id: Option<&'static str>,
}

impl ModelRef {
    pub fn select(&self, effort: EffortRef) -> ModelSelection {
        ModelSelection {
            model: Some(self.id.to_owned()),
            effort: Some(effort.id.to_owned()),
            tier: None,
        }
    }
}

/// Unified model/effort/tier selection accepted by send and ask APIs.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct ModelSelection {
    pub model: Option<String>,
    pub effort: Option<String>,
    pub tier: Option<Models>,
}

impl From<&str> for ModelSelection {
    fn from(model: &str) -> Self {
        Self {
            model: Some(model.to_owned()),
            effort: None,
            tier: None,
        }
    }
}

impl From<String> for ModelSelection {
    fn from(model: String) -> Self {
        Self {
            model: Some(model),
            effort: None,
            tier: None,
        }
    }
}

impl From<ModelRef> for ModelSelection {
    fn from(m: ModelRef) -> Self {
        Self {
            model: Some(m.id.to_owned()),
            effort: None,
            tier: None,
        }
    }
}

impl From<EffortRef> for ModelSelection {
    fn from(e: EffortRef) -> Self {
        Self {
            model: Some(e.model_id.to_owned()),
            effort: Some(e.id.to_owned()),
            tier: None,
        }
    }
}

impl From<Models> for ModelSelection {
    fn from(tier: Models) -> Self {
        Self {
            model: None,
            effort: None,
            tier: Some(tier),
        }
    }
}

impl From<(ModelRef, EffortRef)> for ModelSelection {
    fn from((m, e): (ModelRef, EffortRef)) -> Self {
        Self {
            model: Some(m.id.to_owned()),
            effort: Some(e.id.to_owned()),
            tier: None,
        }
    }
}

/// Sealed trait identifying a generic or concrete provider marker type.
pub trait ProviderSpec: sealed::Sealed + Copy + Clone + Send + Sync + 'static {
    const PROVIDER: Option<ProviderType>;
    const NAME: &'static str;
}

/// Runtime-selected generic provider marker.
#[derive(Debug, Copy, Clone, Default, PartialEq, Eq)]
pub struct Generic;
/// ChatGPT provider marker.
#[derive(Debug, Copy, Clone, Default, PartialEq, Eq)]
pub struct ChatGPT;
/// Claude provider marker.
#[derive(Debug, Copy, Clone, Default, PartialEq, Eq)]
pub struct Claude;
/// Gemini provider marker.
#[derive(Debug, Copy, Clone, Default, PartialEq, Eq)]
pub struct Gemini;
/// Grok provider marker.
#[derive(Debug, Copy, Clone, Default, PartialEq, Eq)]
pub struct Grok;

impl sealed::Sealed for Generic {}
impl sealed::Sealed for ChatGPT {}
impl sealed::Sealed for Claude {}
impl sealed::Sealed for Gemini {}
impl sealed::Sealed for Grok {}

impl ProviderSpec for Generic {
    const PROVIDER: Option<ProviderType> = None;
    const NAME: &'static str = "generic";
}
impl ProviderSpec for ChatGPT {
    const PROVIDER: Option<ProviderType> = Some(ProviderType::ChatGPT);
    const NAME: &'static str = "chatgpt";
}
impl ProviderSpec for Claude {
    const PROVIDER: Option<ProviderType> = Some(ProviderType::Claude);
    const NAME: &'static str = "claude";
}
impl ProviderSpec for Gemini {
    const PROVIDER: Option<ProviderType> = Some(ProviderType::Gemini);
    const NAME: &'static str = "gemini";
}
impl ProviderSpec for Grok {
    const PROVIDER: Option<ProviderType> = Some(ProviderType::Grok);
    const NAME: &'static str = "grok";
}

pub trait SupportsBranch: ProviderSpec {}
impl SupportsBranch for Generic {}
impl SupportsBranch for ChatGPT {}
impl SupportsBranch for Gemini {}

pub trait SupportsMoveToProject: ProviderSpec {}
impl SupportsMoveToProject for Generic {}
impl SupportsMoveToProject for ChatGPT {}
impl SupportsMoveToProject for Claude {}
impl SupportsMoveToProject for Grok {}

pub trait SupportsMemoryShare: ProviderSpec {}
impl SupportsMemoryShare for Generic {}
impl SupportsMemoryShare for ChatGPT {}

pub trait SupportsProjects: ProviderSpec {}
impl SupportsProjects for Generic {}
impl SupportsProjects for ChatGPT {}
impl SupportsProjects for Claude {}
impl SupportsProjects for Gemini {}
impl SupportsProjects for Grok {}

pub trait SupportsWebSearch: ProviderSpec {}
impl SupportsWebSearch for Generic {}
impl SupportsWebSearch for ChatGPT {}
impl SupportsWebSearch for Claude {}
impl SupportsWebSearch for Gemini {}
impl SupportsWebSearch for Grok {}

pub trait SupportsImageGen: ProviderSpec {}
impl SupportsImageGen for Generic {}
impl SupportsImageGen for ChatGPT {}
impl SupportsImageGen for Gemini {}
impl SupportsImageGen for Grok {}

pub trait SupportsDeepResearch: ProviderSpec {}
impl SupportsDeepResearch for Generic {}
impl SupportsDeepResearch for ChatGPT {}
impl SupportsDeepResearch for Gemini {}

pub trait SupportsAudio: ProviderSpec {}
impl SupportsAudio for Generic {}
impl SupportsAudio for ChatGPT {}
impl SupportsAudio for Claude {}
impl SupportsAudio for Gemini {}
impl SupportsAudio for Grok {}

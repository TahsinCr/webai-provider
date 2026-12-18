use std::ffi::{c_int, c_void};
use std::ptr::null_mut;

use crate::sys;

use crate::error::{bytes_view, str_view, view_to_string, ErrorGuard, Result};

#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub enum OperationState {
    Pending,
    Preparing,
    Sending,
    Streaming,
    Completed,
    Failed,
    Cancelled,
}

impl OperationState {
    pub fn from_raw(raw: sys::wp_operation_state_t) -> Self {
        match raw {
            sys::WP_OP_PENDING => Self::Pending,
            sys::WP_OP_PREPARING => Self::Preparing,
            sys::WP_OP_SENDING => Self::Sending,
            sys::WP_OP_STREAMING => Self::Streaming,
            sys::WP_OP_COMPLETED => Self::Completed,
            sys::WP_OP_FAILED => Self::Failed,
            _ => Self::Cancelled,
        }
    }

    pub fn to_raw(self) -> sys::wp_operation_state_t {
        match self {
            Self::Pending => sys::WP_OP_PENDING,
            Self::Preparing => sys::WP_OP_PREPARING,
            Self::Sending => sys::WP_OP_SENDING,
            Self::Streaming => sys::WP_OP_STREAMING,
            Self::Completed => sys::WP_OP_COMPLETED,
            Self::Failed => sys::WP_OP_FAILED,
            Self::Cancelled => sys::WP_OP_CANCELLED,
        }
    }
}

#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub enum StreamEventKind {
    ThinkingBegin,
    ThinkingDelta,
    ThinkingReplace,
    ThinkingEnd,
    OutputBegin,
    OutputDelta,
    OutputReplace,
    OutputEnd,
    GenerationEnd,
    VerificationBegin,
    ResponsePartsResolved,
    SourceDiscovered,
    ArtifactDiscovered,
    ResearchPlanReady,
    ResearchProgress,
    ToolEvent,
    StatusTerminal,
    Unknown(i32),
}

impl StreamEventKind {
    pub fn from_raw(raw: sys::wp_stream_event_kind_t) -> Self {
        match raw {
            sys::WP_EVENT_THINKING_BEGIN => Self::ThinkingBegin,
            sys::WP_EVENT_THINKING_DELTA => Self::ThinkingDelta,
            sys::WP_EVENT_THINKING_REPLACE => Self::ThinkingReplace,
            sys::WP_EVENT_THINKING_END => Self::ThinkingEnd,
            sys::WP_EVENT_OUTPUT_BEGIN => Self::OutputBegin,
            sys::WP_EVENT_OUTPUT_DELTA => Self::OutputDelta,
            sys::WP_EVENT_OUTPUT_REPLACE => Self::OutputReplace,
            sys::WP_EVENT_OUTPUT_END => Self::OutputEnd,
            sys::WP_EVENT_GENERATION_END => Self::GenerationEnd,
            sys::WP_EVENT_VERIFICATION_BEGIN => Self::VerificationBegin,
            sys::WP_EVENT_RESPONSE_PARTS_RESOLVED => Self::ResponsePartsResolved,
            sys::WP_EVENT_SOURCE_DISCOVERED => Self::SourceDiscovered,
            sys::WP_EVENT_ARTIFACT_DISCOVERED => Self::ArtifactDiscovered,
            sys::WP_EVENT_RESEARCH_PLAN_READY => Self::ResearchPlanReady,
            sys::WP_EVENT_RESEARCH_PROGRESS => Self::ResearchProgress,
            sys::WP_EVENT_TOOL_EVENT => Self::ToolEvent,
            sys::WP_EVENT_STATUS_TERMINAL => Self::StatusTerminal,
            other => Self::Unknown(other),
        }
    }
}

#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub enum ResearchStatus {
    Planning,
    WaitingForApproval,
    Running,
    Paused,
    Completed,
    Cancelled,
    Failed,
}

impl ResearchStatus {
    pub fn from_raw(raw: sys::wp_research_status_t) -> Self {
        match raw {
            sys::WP_RESEARCH_PLANNING => Self::Planning,
            sys::WP_RESEARCH_WAITING_FOR_APPROVAL => Self::WaitingForApproval,
            sys::WP_RESEARCH_RUNNING => Self::Running,
            sys::WP_RESEARCH_PAUSED => Self::Paused,
            sys::WP_RESEARCH_COMPLETED => Self::Completed,
            sys::WP_RESEARCH_CANCELLED => Self::Cancelled,
            _ => Self::Failed,
        }
    }
}

#[derive(Debug, Copy, Clone, PartialEq, Eq, Default)]
pub enum ToolKind {
    #[default]
    None,
    WebSearch,
    ImageGeneration,
    DeepResearch,
}

impl ToolKind {
    pub(crate) fn to_raw(self) -> sys::wp_tool_kind_t {
        match self {
            Self::None => sys::WP_TOOL_NONE,
            Self::WebSearch => sys::WP_TOOL_WEB_SEARCH,
            Self::ImageGeneration => sys::WP_TOOL_IMAGE_GENERATION,
            Self::DeepResearch => sys::WP_TOOL_DEEP_RESEARCH,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct StreamEvent {
    pub kind: StreamEventKind,
    pub raw_kind: i32,
    pub operation_state: OperationState,
    pub raw_operation_state: i32,
    pub part_id: String,
    pub text: String,
    pub metadata_json: String,
    pub research_status: ResearchStatus,
}

#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct TimingSnapshot {
    pub dns_ms: f64,
    pub tcp_connect_ms: f64,
    pub tls_connect_ms: f64,
    pub ready_ms: f64,
    pub first_byte_ms: f64,
    pub response_wait_ms: f64,
    pub total_ms: f64,
    pub connections_reused: u64,
    pub connections_opened: u64,
}

impl From<sys::wp_timing_snapshot_t> for TimingSnapshot {
    fn from(raw: sys::wp_timing_snapshot_t) -> Self {
        Self {
            dns_ms: raw.dns_ms,
            tcp_connect_ms: raw.tcp_connect_ms,
            tls_connect_ms: raw.tls_connect_ms,
            ready_ms: raw.ready_ms,
            first_byte_ms: raw.first_byte_ms,
            response_wait_ms: raw.response_wait_ms,
            total_ms: raw.total_ms,
            connections_reused: raw.connections_reused,
            connections_opened: raw.connections_opened,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct SseFrame {
    pub event: String,
    pub data: String,
    pub id: Option<String>,
    pub retry_ms: Option<i64>,
}

pub struct SseDecoder {
    raw: *mut sys::wp_sse_decoder_t,
}

impl SseDecoder {
    pub fn new() -> Result<Self> {
        Self::with_limits(2_000_000, 65_536, false)
    }

    pub fn with_limits(
        max_event_bytes: usize,
        max_data_lines: usize,
        strict_utf8: bool,
    ) -> Result<Self> {
        let cfg = sys::wp_sse_config_t {
            struct_size: std::mem::size_of::<sys::wp_sse_config_t>() as u32,
            max_event_bytes,
            max_data_lines,
            strict_utf8: u8::from(strict_utf8),
        };
        let mut raw = null_mut();
        let mut err = ErrorGuard::new();
        let rc =
            unsafe { sys::wp_sse_decoder_create(&cfg, null_mut(), &mut raw, err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(Self { raw })
    }

    pub fn feed(&mut self, chunk: &[u8], final_chunk: bool) -> Result<Vec<SseFrame>> {
        unsafe extern "C" fn cb(frame: *const sys::wp_sse_frame_t, userdata: *mut c_void) -> c_int {
            let out = &mut *(userdata as *mut Vec<SseFrame>);
            let f = &*frame;
            out.push(SseFrame {
                event: view_to_string(f.event),
                data: view_to_string(f.data),
                id: (f.has_id != 0).then(|| view_to_string(f.id)),
                retry_ms: (f.has_retry != 0).then_some(f.retry_ms),
            });
            0
        }

        let mut frames = Vec::new();
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_sse_decoder_feed(
                self.raw,
                bytes_view(chunk),
                u8::from(final_chunk),
                Some(cb),
                (&mut frames as *mut Vec<SseFrame>).cast::<c_void>(),
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(frames)
    }
}

impl Drop for SseDecoder {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe { sys::wp_sse_decoder_destroy(self.raw) };
        }
    }
}

// SAFETY: `SseDecoder` has no thread-local affinity and requires `&mut self` for `feed()`.
unsafe impl Send for SseDecoder {}

pub struct JspbDecoder {
    raw: *mut sys::wp_jspb_decoder_t,
}

impl JspbDecoder {
    pub fn new(
        prefix: &str,
        max_frame_units: usize,
        length_includes_separator: bool,
    ) -> Result<Self> {
        let cfg = sys::wp_jspb_config_t {
            struct_size: std::mem::size_of::<sys::wp_jspb_config_t>() as u32,
            prefix: str_view(prefix),
            max_frame_units,
            length_includes_separator: u8::from(length_includes_separator),
        };
        let mut raw = null_mut();
        let mut err = ErrorGuard::new();
        let rc =
            unsafe { sys::wp_jspb_decoder_create(&cfg, null_mut(), &mut raw, err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(Self { raw })
    }

    pub fn feed(&mut self, chunk: &[u8], final_chunk: bool) -> Result<Vec<String>> {
        unsafe extern "C" fn cb(payload: sys::wp_str_view_t, userdata: *mut c_void) -> c_int {
            let out = &mut *(userdata as *mut Vec<String>);
            out.push(view_to_string(payload));
            0
        }

        let mut packets = Vec::new();
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_jspb_decoder_feed(
                self.raw,
                bytes_view(chunk),
                u8::from(final_chunk),
                Some(cb),
                (&mut packets as *mut Vec<String>).cast::<c_void>(),
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(packets)
    }
}

impl Drop for JspbDecoder {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe { sys::wp_jspb_decoder_destroy(self.raw) };
        }
    }
}

// SAFETY: `JspbDecoder` has no thread-local affinity and requires `&mut self` for `feed()`.
unsafe impl Send for JspbDecoder {}

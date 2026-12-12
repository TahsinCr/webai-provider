from __future__ import annotations

import json
import unittest
from types import SimpleNamespace

from webaiprovider import ChatRateLimit, PromptTooLong, RateLimited
from webaiprovider.providers.chatgpt.base import (
    BaseChatGPTClient,
    _ChatGPTSSEProcessor,
    _is_short_turn_without_attachments,
)
from webaiprovider.providers.claude.base import _ClaudeSSEProcessor
from webaiprovider.providers.gemini.errors import GeminiGenerationRejected
from webaiprovider.providers.gemini.generation import _GeminiFrameProcessor
from webaiprovider.providers.grok.provider import GrokWebAIProvider
from webaiprovider.transport.base import _TransportPolicy


class LimitErrorTests(unittest.TestCase):
    def test_unified_error_messages_and_metadata(self) -> None:
        r_with_delay = RateLimited(30.0, message_submitted=False, provider="ChatGPT")
        self.assertEqual(
            str(r_with_delay),
            "ChatGPT rate limit reached. Retry after 30 seconds.",
        )
        self.assertEqual(r_with_delay.code, "rate_limited")
        self.assertEqual(r_with_delay.provider, "ChatGPT")

        r_no_delay = RateLimited(None, provider="Claude")
        self.assertEqual(
            str(r_no_delay),
            "Claude rate limit reached. Please try again later.",
        )

        c_limit = ChatRateLimit(message_submitted=False, provider="Claude")
        self.assertEqual(
            str(c_limit),
            "Claude chat limit reached. Start a new chat to continue.",
        )
        self.assertEqual(c_limit.code, "chat_rate_limit")
        self.assertEqual(c_limit.provider, "Claude")

        p_limit = PromptTooLong(message_submitted=False, provider="Grok")
        self.assertEqual(
            str(p_limit),
            "Grok prompt exceeds the maximum allowed length. Shorten the prompt and try again.",
        )
        self.assertEqual(p_limit.code, "prompt_too_long")
        self.assertEqual(p_limit.provider, "Grok")

    def test_transport_http_413_maps_to_prompt_too_long(self) -> None:
        resp_413 = SimpleNamespace(status_code=413, headers={})
        with self.assertRaises(PromptTooLong) as ctx:
            _TransportPolicy.check(resp_413)
        self.assertEqual(
            str(ctx.exception),
            "Provider prompt exceeds the maximum allowed length. Shorten the prompt and try again.",
        )
        self.assertIs(ctx.exception.message_submitted, False)

    def test_chatgpt_sse_413_and_temporary_memory_limit(self) -> None:
        proc = _ChatGPTSSEProcessor("conv-1", None)
        with self.assertRaises(RateLimited) as rate_ctx:
            proc.feed_frame(
                json.dumps(
                    {
                        "error": {
                            "code": "model_rate_limit_exceeded",
                            "detail": "You've reached the current usage cap.",
                        }
                    }
                )
            )
        self.assertEqual(
            str(rate_ctx.exception),
            "ChatGPT rate limit reached. Please try again later.",
        )

        with self.assertRaises(PromptTooLong) as prompt_ctx:
            proc.feed_frame(
                json.dumps(
                    {
                        "error": {
                            "code": "message_length_exceeds_limit",
                            "detail": "The message you submitted was too long, please reload the conversation and submit something shorter.",
                        }
                    }
                )
            )
        self.assertEqual(
            str(prompt_ctx.exception),
            "ChatGPT prompt exceeds the maximum allowed length. Shorten the prompt and try again.",
        )

        with self.assertRaises(ChatRateLimit) as chat_ctx:
            proc.feed_frame(
                json.dumps(
                    {
                        "error": {
                            "code": "context_length_exceeded",
                            "message": "Maximum context length exceeded",
                        }
                    }
                )
            )
        self.assertEqual(
            str(chat_ctx.exception),
            "ChatGPT chat limit reached. Start a new chat to continue.",
        )

        fake_client = BaseChatGPTClient.__new__(BaseChatGPTClient)
        fake_client.temporary_conversations = {}
        with self.assertRaises(PromptTooLong) as http_ctx:
            fake_client._check_stream_response(SimpleNamespace(status_code=413, headers={}))
        self.assertEqual(
            str(http_ctx.exception),
            "ChatGPT prompt exceeds the maximum allowed length. Shorten the prompt and try again.",
        )

        with self.assertRaises(ChatRateLimit):
            fake_client._check_stream_response(
                SimpleNamespace(status_code=413, headers={}),
                body_bytes=json.dumps(
                    {
                        "detail": {
                            "code": "context_length_exceeded",
                            "message": "You have reached the maximum length for this conversation.",
                        }
                    }
                ).encode("utf-8"),
            )

        with self.assertRaises(ChatRateLimit):
            fake_client._check_stream_response(
                SimpleNamespace(status_code=413, headers={}),
                body_bytes=json.dumps(
                    {
                        "detail": {
                            "code": "message_length_exceeds_limit",
                            "message": "The message you submitted was too long, please reload the conversation and submit something shorter.",
                        }
                    }
                ).encode("utf-8"),
                short_turn_without_attachments=True,
            )

        with self.assertRaises(ChatRateLimit):
            fake_client._check_stream_response(
                SimpleNamespace(status_code=413, headers={}),
                short_turn_without_attachments=True,
            )

        short_proc = _ChatGPTSSEProcessor("conv-1", None, short_turn_without_attachments=True)
        with self.assertRaises(ChatRateLimit):
            short_proc.feed_frame(
                json.dumps(
                    {
                        "error": {
                            "code": "message_length_exceeds_limit",
                            "detail": "The message you submitted was too long, please reload the conversation and submit something shorter.",
                        }
                    }
                )
            )

        self.assertTrue(
            _is_short_turn_without_attachments(
                "conv-1",
                {"messages": [{"content": {"parts": ["hello"]}, "metadata": {}}]},
            )
        )
        self.assertFalse(
            _is_short_turn_without_attachments(
                None,
                {"messages": [{"content": {"parts": ["hello"]}, "metadata": {}}]},
            )
        )
        self.assertFalse(
            _is_short_turn_without_attachments(
                "conv-1",
                {
                    "messages": [
                        {
                            "content": {"parts": ["hello"]},
                            "metadata": {"attachments": [{"id": "file-1"}]},
                        }
                    ]
                },
            )
        )

        oversized = [
            {
                "id": "a1",
                "author": {"role": "assistant"},
                "content": {"content_type": "text", "parts": ["x" * 2_000_001]},
            }
        ]
        with self.assertRaises(ChatRateLimit) as mem_ctx:
            fake_client._store_temporary_conversation(
                "temp-1", "gpt-5", "hi", None, "u1", None, oversized
            )
        self.assertEqual(
            str(mem_ctx.exception),
            "ChatGPT chat limit reached. Start a new chat to continue.",
        )

    def test_claude_sse_rate_prompt_and_chat_length_limits(self) -> None:
        proc = _ClaudeSSEProcessor(timing=None, response_opened=None, action=None)
        with self.assertRaises(RateLimited) as rate_ctx:
            list(
                proc.feed_raw(
                    json.dumps(
                        {
                            "type": "error",
                            "error": {"type": "rate_limit_error", "message": "Rate limit exceeded"},
                        }
                    )
                )
            )
        self.assertEqual(
            str(rate_ctx.exception),
            "Claude rate limit reached. Please try again later.",
        )

        with self.assertRaises(PromptTooLong) as prompt_ctx:
            list(
                proc.feed_raw(
                    json.dumps(
                        {
                            "type": "error",
                            "error": {
                                "type": "invalid_request_error",
                                "message": "Prompt is too long: 210000 tokens > 200000 maximum.",
                            },
                        }
                    )
                )
            )
        self.assertEqual(
            str(prompt_ctx.exception),
            "Claude prompt exceeds the maximum allowed length. Shorten the prompt and try again.",
        )

        with self.assertRaises(ChatRateLimit) as chat_ctx:
            list(
                proc.feed_raw(
                    json.dumps(
                        {
                            "type": "error",
                            "error": {
                                "type": "invalid_request_error",
                                "message": "Your message will exceed the length limit for this chat.",
                            },
                        }
                    )
                )
            )
        self.assertEqual(
            str(chat_ctx.exception),
            "Claude chat limit reached. Start a new chat to continue.",
        )

    def test_gemini_rejection_code_1037_maps_to_rate_limited(self) -> None:
        req = SimpleNamespace(conversation_id=None)
        proc = _GeminiFrameProcessor(req, [], None)
        frame_1037 = [None, None, None, None, None, [None, None, [[None, [1037]]]]]
        with self.assertRaises(RateLimited) as rate_ctx:
            list(proc.feed_frame(frame_1037))
        self.assertEqual(
            str(rate_ctx.exception),
            "Gemini rate limit reached. Please try again later.",
        )

        frame_1060 = [None, None, None, None, None, [None, None, [[None, [1060]]]]]
        with self.assertRaises(GeminiGenerationRejected):
            list(proc.feed_frame(frame_1060))

    def test_grok_stream_rate_prompt_and_chat_limits(self) -> None:
        grok = GrokWebAIProvider.__new__(GrokWebAIProvider)
        with self.assertRaises(RateLimited) as rate_ctx:
            grok._raise_stream_error(
                {"code": "RATE_LIMIT_EXCEEDED", "message": "Too many requests", "retryAfter": 45}
            )
        self.assertEqual(
            str(rate_ctx.exception),
            "Grok rate limit reached. Retry after 45 seconds.",
        )

        with self.assertRaises(PromptTooLong) as prompt_ctx:
            grok._raise_stream_error(
                {"code": "PROMPT_TOO_LONG", "message": "Your message is too long."}
            )
        self.assertEqual(
            str(prompt_ctx.exception),
            "Grok prompt exceeds the maximum allowed length. Shorten the prompt and try again.",
        )

        with self.assertRaises(ChatRateLimit) as chat_ctx:
            grok._raise_stream_error(
                {
                    "code": "INVALID_ARGUMENT",
                    "message": "The conversation is too long. Try shortening it or starting a new one.",
                }
            )
        self.assertEqual(
            str(chat_ctx.exception),
            "Grok chat limit reached. Start a new chat to continue.",
        )


if __name__ == "__main__":
    unittest.main()

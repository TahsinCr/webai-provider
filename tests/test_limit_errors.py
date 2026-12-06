from __future__ import annotations

import json
import unittest
from types import SimpleNamespace

from webaiprovider import ChatRateLimit, RateLimited
from webaiprovider.providers.chatgpt.base import BaseChatGPTClient, _ChatGPTSSEProcessor
from webaiprovider.providers.claude.base import _ClaudeSSEProcessor
from webaiprovider.providers.gemini.errors import GeminiGenerationRejected
from webaiprovider.providers.gemini.generation import _GeminiFrameProcessor
from webaiprovider.providers.grok.provider import GrokWebAIProvider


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

    def test_chatgpt_sse_and_temporary_memory_limit(self) -> None:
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

    def test_claude_sse_rate_and_chat_length_limits(self) -> None:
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

    def test_grok_stream_rate_and_chat_limits(self) -> None:
        grok = GrokWebAIProvider.__new__(GrokWebAIProvider)
        with self.assertRaises(RateLimited) as rate_ctx:
            grok._raise_stream_error(
                {"code": "RATE_LIMIT_EXCEEDED", "message": "Too many requests", "retryAfter": 45}
            )
        self.assertEqual(
            str(rate_ctx.exception),
            "Grok rate limit reached. Retry after 45 seconds.",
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

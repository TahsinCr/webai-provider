from __future__ import annotations

import json
import unittest
from types import SimpleNamespace

from webaiprovider import (
    Artifact,
    Capability,
    ChatGPTWebAIProvider,
    DeepResearchTool,
    ImageGenerationTool,
    MemoryCredentialStore,
    OutputDelta,
    ResearchStatus,
    ResponsePartsResolved,
    ToolEvent,
    ToolPart,
    WebAIAccount,
    WebSearchTool,
)
from webaiprovider.providers.chatgpt.base import (
    BaseChatGPTClient,
    BaseChatGPTWebAIProvider,
    _ChatGPTSSEProcessor,
)
from webaiprovider.providers.chatgpt.deep_research import (
    CALL_MCP_PATH,
    call_mcp_payload,
    parse_deep_research_get_state,
    parse_venus_plan_message,
)
from webaiprovider.providers.chatgpt.formats import emit_post_send_events
from webaiprovider.providers.chatgpt.image import extract_chatgpt_image_artifacts
from webaiprovider.resources.message.protocol import (
    MessageMetadata,
    ProviderRequest,
    ResearchPlanReceived,
)
from webaiprovider.resources.response.operation import _StreamAccumulator, _StreamEventTranslator
from webaiprovider.resources.response.research import build_research_response
from webaiprovider.resources.response.response import Response


class ChatGPTToolsTests(unittest.TestCase):
    def test_chatgpt_capabilities_include_all_three_tools(self) -> None:
        account = WebAIAccount(
            id="cgpt-test",
            provider="chatgpt",
            credentials=MemoryCredentialStore({"session": "ok"}),
        )
        provider = ChatGPTWebAIProvider(account)
        self.assertIn(Capability.WEB_SEARCH, provider.capabilities)
        self.assertIn(Capability.IMAGE_GENERATION, provider.capabilities)
        self.assertIn(Capability.DEEP_RESEARCH, provider.capabilities)

    def test_finalize_send_payload_sets_tool_hints(self) -> None:
        for tool, expected_hint in (
            (WebSearchTool(), "search"),
            (ImageGenerationTool(), "picture_v2"),
            (DeepResearchTool(), "plugin:connector_openai_deep_research"),
        ):
            headers: dict[str, str] = {}
            body: dict = {
                "messages": [
                    {
                        "id": "m1",
                        "content": {"content_type": "text", "parts": ["hello"]},
                        "metadata": {},
                    }
                ]
            }
            BaseChatGPTClient._finalize_send_payload(
                headers,
                body,
                None,
                "m1",
                model="gpt-5",
                effort=None,
                temporary=False,
                tool=tool,
                prompt="hello",
            )
            self.assertEqual(body["system_hints"], [expected_hint])
            self.assertEqual(body["messages"][0]["metadata"]["system_hints"], [expected_hint])
            if isinstance(tool, DeepResearchTool):
                self.assertEqual(body["model_response_contracts"], [{"id": "web.mica.v1"}])
                self.assertIn(
                    "connector_openai_deep_research", body["messages"][0]["content"]["parts"][0]
                )

    def test_image_asset_pointer_extraction_and_empty_parts_emit(self) -> None:
        tool_msg = {
            "id": "m-tool",
            "author": {"role": "tool"},
            "channel": "final",
            "content": {
                "content_type": "multimodal_text",
                "parts": [
                    {
                        "content_type": "image_asset_pointer",
                        "asset_pointer": "sediment://file_00000000abc",
                        "mime_type": "image/png",
                        "size_bytes": 12345,
                        "width": 1024,
                        "height": 1024,
                    }
                ],
            },
        }
        from webaiprovider.providers.chatgpt.formats import text_from_parts

        self.assertEqual(text_from_parts(tool_msg["content"]["parts"]), "")
        images = extract_chatgpt_image_artifacts(tool_msg)
        self.assertEqual(len(images), 1)
        self.assertEqual(images[0]["media_type"], "image/png")
        self.assertEqual(images[0]["width"], 1024)

        events: list[object] = []
        emit_post_send_events(
            "conv-1",
            {
                "messages": [
                    {"id": "u1", "author": {"role": "user"}},
                    tool_msg,
                    {
                        "id": "a1",
                        "author": {"role": "assistant"},
                        "content": {"content_type": "reasoning_recap", "content": ""},
                    },
                ]
            },
            previous=None,
            request=ProviderRequest("draw a cat", tool=ImageGenerationTool()),
            publish=lambda item: events.append(item[1]) if item[0] == "event" else None,
        )
        meta = next(e for e in events if isinstance(e, MessageMetadata))
        self.assertEqual(meta.parts, ())
        self.assertEqual(meta.files[0]["remote_url"], "sediment://file_00000000abc")

    def test_image_asset_pointer_ignores_empty_id_and_defaults_invalid_mime(self) -> None:
        def part(pointer, mime):
            return {
                "content_type": "image_asset_pointer",
                "asset_pointer": pointer,
                "mime_type": mime,
            }

        artifacts = extract_chatgpt_image_artifacts(
            {
                "content": {
                    "content_type": "multimodal_text",
                    "parts": [part("sediment://file_fixture", 7), part("sediment://", "image/png")],
                }
            }
        )
        self.assertEqual([entry["name"] for entry in artifacts], ["file_fixture.png"])
        self.assertEqual(artifacts[0]["media_type"], "image/png")

    def test_deep_research_venus_plan_mcp_and_get_state_parsing(self) -> None:
        plan_msg = {
            "id": "m-plan",
            "author": {"role": "tool", "name": "api_tool.call_tool"},
            "channel": "commentary",
            "metadata": {
                "chatgpt_sdk": {
                    "tool_response_metadata": {
                        "async_task_conversation_id": "task_123",
                        "venus_plan": {
                            "plan_id": "plan_1",
                            "title": "Global AI",
                            "steps": ["Collect releases", "Compare benchmarks"],
                        },
                        "venus_widget_state": {
                            "status": "waiting_for_user_response_on_plan",
                            "countdown_seconds": 51,
                        },
                    }
                }
            },
        }
        state = parse_venus_plan_message(plan_msg, conversation_id="conv-dr")
        assert state is not None and state.plan is not None
        self.assertEqual(state.status, ResearchStatus.WAITING_FOR_APPROVAL)
        self.assertEqual(state.session_id, "task_123")
        self.assertEqual(state.plan.steps, ("Collect releases", "Compare benchmarks"))

        events: list[object] = []
        emit_post_send_events(
            "conv-dr",
            {"messages": [{"id": "u1", "author": {"role": "user"}}, plan_msg]},
            previous=None,
            request=ProviderRequest("research AI", tool=DeepResearchTool()),
            publish=lambda item: events.append(item[1]) if item[0] == "event" else None,
        )
        self.assertTrue(any(isinstance(e, ResearchPlanReceived) for e in events))

        mcp = call_mcp_payload("skip_sleep", "task_123", conversation_id="conv-dr")
        self.assertEqual(CALL_MCP_PATH, "/backend-api/ecosystem/call_mcp")
        self.assertEqual(mcp["params"]["name"], "skip_sleep")
        self.assertEqual(mcp["params"]["arguments"]["session_id"], "task_123")

        get_state_payload = {
            "_meta": {
                "deep_research_widget_messages": [
                    {
                        "content": {
                            "content_type": "thoughts",
                            "thoughts": [{"summary": "Checked docs"}],
                        }
                    },
                    {
                        "channel": "final",
                        "content": {"content_type": "text", "parts": ["# Final Report\n\nBody"]},
                    },
                ],
                "source_searches": [
                    {"results": [{"url": "https://openai.com/news", "title": "OpenAI News"}]}
                ],
            }
        }
        parsed = parse_deep_research_get_state(get_state_payload)
        assert parsed is not None
        resp = build_research_response(None, Response("plan", research=state), state, parsed)
        assert resp.research is not None
        self.assertEqual(resp.research.status, ResearchStatus.COMPLETED)
        self.assertEqual(len(resp.artifacts), 1)
        self.assertIsInstance(resp.artifacts[0], Artifact)
        self.assertEqual(resp.artifacts[0].mime_type, "text/markdown")
        self.assertIn("# Final Report", resp.artifacts[0].read_text())
        self.assertEqual(resp.sources[0].url, "https://openai.com/news")

    def test_tool_sdk_and_generic_tool_messages_emit_tool_events_without_leaking_output(
        self,
    ) -> None:
        parser = _ChatGPTSSEProcessor("conv_1", None)
        events = [
            {
                "conversation_id": "conv_1",
                "message": {
                    "id": "thought_1",
                    "author": {"role": "assistant"},
                    "channel": "analysis",
                    "content": {"content_type": "text", "parts": ["Check recent releases."]},
                },
            },
            {
                "conversation_id": "conv_1",
                "message": {
                    "id": "internal_1",
                    "author": {"role": "assistant"},
                    "recipient": "web",
                    "channel": "analysis",
                    "content": {"content_type": "text", "parts": ["Internal protocol"]},
                },
            },
            {
                "conversation_id": "conv_1",
                "message": {
                    "id": "call_1",
                    "author": {"role": "assistant"},
                    "recipient": "web",
                    "content": {"content_type": "code", "parts": ['search("assistvoxflow")']},
                },
            },
            {
                "conversation_id": "conv_1",
                "message": {
                    "id": "sdk_1",
                    "author": {"role": "tool", "name": "github"},
                    "recipient": "all",
                    "metadata": {"chatgpt_sdk": {"tool_name": "get_releases"}},
                    "content": {
                        "content_type": "text",
                        "parts": ['Page: turn233 [L1] {"content": "release"}'],
                    },
                },
            },
            {
                "conversation_id": "conv_1",
                "message": {
                    "id": "final_1",
                    "author": {"role": "assistant"},
                    "recipient": "all",
                    "channel": "final",
                    "content": {"content_type": "text", "parts": ["Clean final answer."]},
                },
            },
        ]
        relay_events = []
        acc = _StreamAccumulator(started_at=0.0)

        dummy_op = SimpleNamespace(
            message=SimpleNamespace(id="", remote_id="", model="gpt-5"),
            _assistant_message_id="",
            _research=None,
        )
        relay = _StreamEventTranslator(None, dummy_op)
        bound = None

        for ev in events:
            _, raw_items = parser.feed_frame(json.dumps(ev), accepts_bound=False)
            for raw in raw_items:
                bound, proto = BaseChatGPTWebAIProvider._translate_raw_event(raw, bound)
                if proto is not None:
                    for out_ev in relay.feed(proto):
                        relay_events.append(out_ev)
                        acc.record(out_ev)
        for out_ev in relay.finish():
            relay_events.append(out_ev)
            acc.record(out_ev)

        tool_events = [e for e in relay_events if isinstance(e, ToolEvent)]
        output_text = "".join(e.delta for e in relay_events if isinstance(e, OutputDelta))
        self.assertEqual(output_text, "Clean final answer.")
        self.assertEqual([t.tool for t in tool_events], ["web", "get_releases"])
        self.assertIn("Page: turn233", tool_events[1].text)
        built_parts = acc._build_parts()
        self.assertEqual(
            [part.id for part in built_parts],
            ["thinking:thought_1", "call_1", "sdk_1", "text:final_1"],
        )
        self.assertIsInstance(built_parts[2], ToolPart)
        self.assertEqual(built_parts[2].tool, "get_releases")

        post_send = []
        emit_post_send_events(
            "conv_1",
            {"messages": [event["message"] for event in events]},
            None,
            ProviderRequest("Check recent releases"),
            post_send.append,
        )
        verified = next(value for _, value in post_send if isinstance(value, MessageMetadata))
        self.assertEqual(verified.parts, tuple(built_parts))
        acc.record(ResponsePartsResolved(verified.parts))
        self.assertEqual(acc._build_parts(), built_parts)

    def test_tool_with_non_object_metadata_preserves_text(self) -> None:
        parser = _ChatGPTSSEProcessor("conv_1", None)
        _, emitted = parser.feed_frame(
            json.dumps(
                {
                    "message": {
                        "id": "tool_1",
                        "author": {"role": "tool", "name": "search"},
                        "content": {"parts": ["Result"]},
                        "metadata": ["unknown"],
                    }
                }
            ),
            accepts_bound=False,
        )
        self.assertEqual(
            [(event["tool"], event["text"]) for event in emitted], [("search", "Result")]
        )

    def test_tool_multimodal_image_stream_completes_without_visible_assistant_text(self) -> None:
        parser = _ChatGPTSSEProcessor("conv_img", None)
        tool_msg = {
            "id": "tool_img_1",
            "author": {"role": "tool", "name": "t2uay3k.sj1i4kz"},
            "recipient": "all",
            "channel": "commentary",
            "content": {
                "content_type": "multimodal_text",
                "parts": [
                    {
                        "content_type": "image_asset_pointer",
                        "asset_pointer": "sediment://file_00000000abc",
                        "width": 1024,
                        "height": 1024,
                    }
                ],
            },
            "status": "finished_successfully",
        }
        hidden_assistant_msg = {
            "id": "asst_hidden_1",
            "author": {"role": "assistant"},
            "recipient": "all",
            "channel": "final",
            "content": {"content_type": "text", "parts": [""]},
            "metadata": {"is_visually_hidden_from_conversation": True},
            "status": "finished_successfully",
        }
        done_1, emitted_1 = parser.feed_frame(
            json.dumps({"message": tool_msg}), accepts_bound=False
        )
        done_2, _ = parser.feed_frame(
            json.dumps({"message": hidden_assistant_msg}), accepts_bound=False
        )
        done_3, emitted_3 = parser.feed_frame("[DONE]", accepts_bound=False)
        self.assertFalse(done_1)
        self.assertFalse(done_2)
        self.assertEqual(emitted_1, [])
        self.assertTrue(done_3)
        self.assertIn({"type": "response_complete"}, emitted_3)
        conv_id, messages = parser.finish()
        self.assertEqual(conv_id, "conv_img")
        self.assertIn(tool_msg, messages)


if __name__ == "__main__":
    unittest.main()

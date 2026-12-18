"""Credential-free reference cases shared with the Rust and Node SDK tests."""

import json
import unittest

from webaiprovider._native import parse_conversation
from webaiprovider._native_bridge import _core, has_native_core
from webaiprovider.core.hooks import OperationHooks
from webaiprovider.core.types import OperationContext


class SdkReferenceTests(unittest.TestCase):
    def test_mutable_preparation(self):
        hooks = OperationHooks()

        @hooks.before("chat.send")
        def rewrite(ctx):
            ctx.prompt += "!"
            ctx.model = "edited"
            ctx.metadata["step"] = 1

        request = OperationContext("chat.send", "fixture", "mock", "", prompt="hello")
        prepared = hooks.run_before([hooks], "chat.send", request)
        self.assertEqual(
            (prepared.prompt, prepared.model, prepared.metadata), ("hello!", "edited", {"step": 1})
        )

    def test_array_channels(self):
        candidate = ["rc_1", ["Reply text"], *([None] * 35), [[" thought "]]]
        raw = [[["c_1", "r_1"], None, [["Prompt text"]], [[candidate]]]]
        history = parse_conversation(json.dumps([raw]), "c_1")
        self.assertEqual(
            [(m.id, m.content[0].text, m.channel) for m in history.messages],
            [
                ("r_1:user", "Prompt text", None),
                ("r_1:model:thoughts", "thought", "analysis"),
                ("r_1:model", "Reply text", "final"),
            ],
        )

    @unittest.skipUnless(has_native_core(), "Compiled _core extension is not present")
    def test_native_details_sources_artifacts_and_markdown_links(self):
        assert _core is not None
        events_json = json.dumps(
            [
                {
                    "kind": _core.WP_EVENT_SOURCE_DISCOVERED,
                    "text": "https://example.test",
                    "metadata_json": json.dumps(
                        [
                            {"web": {"uri": "https://example.test", "title": "Example"}},
                            {"file_id": "f"},
                            {"url": "https://user@example.test"},
                            {"url": "https://example.test"},
                        ]
                    ),
                },
                {
                    "kind": _core.WP_EVENT_ARTIFACT_DISCOVERED,
                    "text": "report one.txt",
                    "metadata_json": json.dumps(
                        {
                            "id": "m",
                            "role": "assistant",
                            "metadata": {
                                "output_files": [
                                    {
                                        "metadata": {
                                            "native": {
                                                "remote_url": "https://files.test/report%20one.txt?x=1",
                                                "content_type": "text/plain",
                                                "size": 10,
                                            }
                                        }
                                    },
                                    {"url": "https://files.test/report%20one.txt?x=1"},
                                    {"url": "https://user@files.test/no"},
                                    {"url": "file:///ignored"},
                                ]
                            },
                        }
                    ),
                },
            ]
        )

        sources = json.loads(
            _core.details_extract_sources(
                events_json,
                "[Doc](https://docs.example.test)",
                True,
            )
        )
        self.assertIsInstance(sources, list)
        urls = [s.get("url") for s in sources if isinstance(s, dict)]
        self.assertIn("https://example.test", urls)
        self.assertNotIn("https://user@example.test", urls)

        artifacts = json.loads(
            _core.details_extract_artifacts(
                events_json,
                "[note](sandbox:/mnt/data/n.md) [web](https://site.test)",
                True,
            )
        )
        self.assertIsInstance(artifacts, list)

        file_refs = json.loads(_core.details_extract_file_references(events_json))
        self.assertIsInstance(file_refs, list)

        links = json.loads(
            _core.markdown_scan_links("[note](sandbox:/mnt/data/n.md) [web](https://site.test)")
        )
        self.assertEqual(
            [link["url"] for link in links], ["sandbox:/mnt/data/n.md", "https://site.test"]
        )

    def test_before_can_return_a_replacement(self):
        hooks = OperationHooks()
        original = OperationContext("chat.send", "fixture", "mock", "", prompt="old")
        replacement = OperationContext("chat.send", "fixture", "mock", "", prompt="new")
        hooks.before("chat.send", lambda _: replacement)
        self.assertIs(hooks.run_before([hooks], "chat.send", original), replacement)

"""Credential-free reference cases shared with the Rust and Node SDK tests."""

import json
import re
import unittest

from webaiprovider._native import parse_conversation
from webaiprovider.core.hooks import OperationHooks
from webaiprovider.core.types import OperationContext
from webaiprovider.resources.response.artifact import FileTargetRule, files_from
from webaiprovider.resources.response.source import sources_from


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

    def test_nested_citations_and_explicit_markdown_rule(self):
        entries = [
            {"web": {"uri": "https://example.test", "title": "Example"}},
            {"file_id": "f"},
            {"url": "https://user@example.test"},
            {"url": "https://example.test"},
        ]
        sources = sources_from({"metadata": {"citations": entries}})
        self.assertEqual(
            [v.get("file_id") or v.get("url") for v in sources], ["https://example.test", "f"]
        )
        rule = FileTargetRule(
            parse_target=lambda target, _: target.startswith("sandbox:/mnt/data/"),
            markdown_link_re=re.compile(r"\[([^\]]*)\]\((sandbox:/mnt/data/[^)]+)\)"),
        )
        links = files_from("[note](sandbox:/mnt/data/n.md) [web](https://site.test)", rule=rule)
        self.assertEqual(
            [(v["name"], v["url"]) for v in links], [("note", "sandbox:/mnt/data/n.md")]
        )

    def test_nested_file_references(self):
        data = json.loads(
            '{"id":"m","role":"assistant","metadata":{"output_files":[{"metadata":{"native":{"remote_url":"https://files.test/report%20one.txt?x=1","content_type":"text/plain","size":10}}},{"url":"https://files.test/report%20one.txt?x=1"},{"url":"https://user@files.test/no"},{"url":"file:///ignored"},{"url":"https://files.test/unknown","mime_type":"bad","size":-2}]}}'
        )
        files = files_from(data)
        self.assertEqual(len(files), 2)
        self.assertEqual(files[0]["message_id"], "m")
        self.assertEqual(files[0]["name"], "report one.txt")
        self.assertEqual(files[0]["media_type"], "text/plain")
        self.assertEqual(files[0]["size_bytes"], 10)
        self.assertNotIn("media_type", files[1])
        self.assertNotIn("size_bytes", files[1])

    def test_before_can_return_a_replacement(self):
        hooks = OperationHooks()
        original = OperationContext("chat.send", "fixture", "mock", "", prompt="old")
        replacement = OperationContext("chat.send", "fixture", "mock", "", prompt="new")
        hooks.before("chat.send", lambda _: replacement)
        self.assertIs(hooks.run_before([hooks], "chat.send", original), replacement)

    def test_structured_source_order_and_generic_file_fallback(self):
        data = json.loads(
            r'{"sources":[{"url":"https://other.test"},{"file_id":"local","name":"second","filename":"first"}],"citations":[{"web":{"uri":"https://a.test/x","title":"  A\u0000B  \n  X "}}],"search_result_groups":[{"entries":[{"href":"https://g.test"}]}],"metadata":{"native":{"sources":[{"url":"https://nested.test"}]},"groundingMetadata":{"groundingChunks":[{"web":{"uri":"https://chunk.test"}}]}},"grounding_chunks":[{"web":{"uri":"https://last.test"}}],"text":{"files":[{"url":"https://f.test/n","name":" X\u0000Y ","size_bytes":null,"size":9}]}}'
        )
        sources = sources_from(data)
        self.assertEqual(
            [s.get("file_id") or s.get("url") for s in sources],
            [
                "https://a.test/x",
                "https://other.test",
                "local",
                "https://g.test",
                "https://nested.test",
                "https://chunk.test",
                "https://last.test",
            ],
        )
        self.assertEqual([sources[i]["title"] for i in (0, 2)], ["AB X", "first"])
        self.assertEqual(files_from(data), ({"name": "XY", "url": "https://f.test/n"},))
        text = "[](sandbox:/mnt/data/%C3%A7%20a.txt?ref=1) [web](https://site.test)"
        self.assertEqual(files_from(text), ())
        self.assertEqual(sources_from(text), ())
        rule = FileTargetRule(
            parse_target=lambda target, _: target.startswith("sandbox:/mnt/data/"),
            markdown_link_re=re.compile(r"\[([^\]]*)\]\((sandbox:/mnt/data/[^)]+)\)"),
        )
        self.assertEqual(files_from(text, rule=rule)[0]["name"], "ç a.txt")
